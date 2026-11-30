/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */
/*  GMime
 *  Copyright (C) Jeffrey Stedfast
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public License
 *  as published by the Free Software Foundation; either version 2.1
 *  of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free
 *  Software Foundation, 51 Franklin Street, Fifth Floor, Boston, MA
 *  02110-1301, USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <string.h>

#include "gmime-markdown-private.h"
#include "gmime-html-tree-private.h"

/**
 * SECTION: gmime-html-to-markdown
 * @title: GMimeHtmlToMarkdown
 * @section_id: gmime-GMimeHtmlToMarkdown
 * @short_description: Render HTML as Markdown for reading or editing
 *
 * Converts HTML to CommonMark with GFM tables and strikethrough. URLs are
 * data: the converter does not resolve or fetch them and is not a sanitizer.
 * The inherited header and footer are caller-supplied Markdown, copied
 * verbatim outside the body length limits.
 **/

struct _GMimeHtmlToMarkdown {
	GMimeTextConverter parent_instance;
	MarkdownState settings;
	gsize input_limit;
	guint depth;
};

G_DEFINE_FINAL_TYPE (GMimeHtmlToMarkdown, g_mime_html_to_markdown, GMIME_TYPE_TEXT_CONVERTER)

typedef struct _MarkdownFrame MarkdownFrame;

struct _MarkdownFrame {
	char *name;
	MarkdownFrame *same;
	guint64 serial;
	GList *open_link, *inline_link;
	MarkdownNode *block, *outer, *span;
	GMimeHtmlToken *tag;
	guint64 generation;
	gboolean hidden;
};

typedef struct {
	MarkdownNode root, *block, *fresh_pre;
	GQueue open, styles;
	GHashTable *names;
	GPtrArray *nodes, *reopen;
	guint64 serial, generation;
	gsize budget;
	guint hidden, max_depth;
	gboolean failed;
	GError **error;
} MarkdownTree;

const char *
markdown_node_get_attribute (MarkdownNode *node, const char *name)
{
	const GMimeHtmlAttribute *attr = node->tag ? g_mime_html_token_lookup_attribute (node->tag, name) : NULL;

	return attr ? g_mime_html_attribute_get_value (attr) : NULL;
}

static void
markdown_node_free (gpointer data)
{
	MarkdownNode *node = data;

	if (node->tag)
		g_mime_html_token_unref (node->tag);

	g_free (node->name);
	g_free (node);
}

static MarkdownNode *
markdown_tree_append_node (MarkdownTree *tree, MarkdownNode *parent, GMimeHtmlToken *token, gboolean text)
{
	MarkdownNode *node;

	if (tree->failed)
		return NULL;

	/* Many small markup tokens can cost more to retain than their source.
	 * Charge recovered/cloned nodes too, independently of final output. */
	if (tree->budget < sizeof (MarkdownNode) + sizeof (gpointer) + 32) {
		tree->failed = TRUE;
		g_set_error_literal (tree->error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT,
				     "The Markdown working storage limit has been exceeded.");
		return NULL;
	}

	tree->budget -= sizeof (MarkdownNode) + sizeof (gpointer) + 32;
	node = g_new0 (MarkdownNode, 1);
	node->parent = parent;
	node->tag = g_mime_html_token_ref (token);

	if (text)
		node->text = g_mime_html_token_get_data (token);
	else
		node->name = g_ascii_strdown (g_mime_html_token_get_name (token), -1);

	if (parent->last)
		parent->last->next = node;
	else
		parent->first = node;

	parent->last = node;
	g_ptr_array_add (tree->nodes, node);

	return node;
}

/* A paragraph belongs to the enclosing block, not to an inline delimiter.
 * Reopen active spans lazily at the new location. The generation cache makes
 * ordinary appends constant-time even with deeply nested formatting. */
static MarkdownNode *
markdown_tree_get_inline_parent (MarkdownTree *tree, GList *link)
{
	MarkdownNode *parent = tree->block;

	while (link) {
		MarkdownFrame *frame = link->data;

		if (frame->generation == tree->generation) {
			parent = frame->span;
			break;
		}

		g_ptr_array_add (tree->reopen, frame);
		link = link->prev;
	}

	while (tree->reopen->len) {
		MarkdownFrame *frame = g_ptr_array_index (tree->reopen, tree->reopen->len - 1);

		g_ptr_array_set_size (tree->reopen, tree->reopen->len - 1);

		if (!(parent = markdown_tree_append_node (tree, parent, frame->tag, FALSE)))
			return NULL;

		frame->span = parent;
		frame->generation = tree->generation;
	}

	return parent;
}

static void
markdown_tree_remove_frame (MarkdownTree *tree, MarkdownFrame *frame)
{
	if (frame->same)
		g_hash_table_replace (tree->names, frame->same->name, frame->same);
	else
		g_hash_table_remove (tree->names, frame->name);

	if (frame->inline_link) {
		/* A childless anchor or abbreviation still has a destination or
		 * expansion. Delay materializing it so a block child doesn't get
		 * both an empty placeholder and a second copy around its label. */
		if (!frame->span && !tree->failed && (!strcmp (frame->name, "a") || !strcmp (frame->name, "abbr")))
			markdown_tree_get_inline_parent (tree, frame->inline_link);

		if (frame->inline_link->next)
			tree->generation++;

		g_queue_delete_link (&tree->styles, frame->inline_link);
	}

	if (frame->block) {
		tree->block = frame->outer;
		tree->generation++;
	}

	if (frame->hidden)
		tree->hidden--;

	g_queue_delete_link (&tree->open, frame->open_link);
	g_mime_html_token_unref (frame->tag);
	g_free (frame->name);
	g_free (frame);
}

static void
markdown_tree_close_frame (MarkdownTree *tree, MarkdownFrame *frame)
{
	if (frame) {
		while (tree->open.tail->data != frame)
			markdown_tree_remove_frame (tree, tree->open.tail->data);

		markdown_tree_remove_frame (tree, frame);
	}
}

static gboolean
markdown_tag_matches_any (const char *name, const char *words)
{
	gsize length = strlen (name);

	while (*words) {
		const char *end = strchr (words, '|');
		gsize n = end ? (gsize) (end - words) : strlen (words);

		if (length == n && !memcmp (words, name, n))
			return TRUE;

		words += n + (end != NULL);
	}

	return FALSE;
}

/* The tokenizer can pop formatting with a paragraph, then reconstruct it
 * without issuing a new start tag. Keep those spans active for the next
 * text node, but never carry them through a hidden or scoped container. */
static gboolean
markdown_tree_reconstruct_paragraph (MarkdownTree *tree, MarkdownFrame *paragraph)
{
	if (!paragraph || tree->hidden || !paragraph->block || tree->open.tail == paragraph->open_link)
		return FALSE;

	for (GList *link = tree->open.tail; link != paragraph->open_link; link = link->prev) {
		MarkdownFrame *frame = link->data;

		if (!frame->inline_link || !markdown_tag_matches_any (frame->name, "a|b|strong|em|i|u|s|strike|code|tt"))
			return FALSE;
	}

	markdown_tree_remove_frame (tree, paragraph);

	return TRUE;
}

static void
markdown_tree_close_scoped (MarkdownTree *tree, const char *name, const char *const *scopes)
{
	MarkdownFrame *frame = g_hash_table_lookup (tree->names, name);

	if (!frame)
		return;

	while (*scopes) {
		MarkdownFrame *scope = g_hash_table_lookup (tree->names, *scopes);

		if (scope && scope->serial > frame->serial)
			return;

		scopes++;
	}

	markdown_tree_close_frame (tree, frame);
}

static gboolean
markdown_tree_start_tag (MarkdownTree *tree, GMimeHtmlToken *token, const char *name, gboolean foreign)
{
	static const char *const p_scope[] = { "template", "table", "td", "th", "caption", "button", "object", NULL };
	static const char *const li_scope[] = { "template", "ul", "ol", "dir", "menu", NULL };
	static const char *const dl_scope[] = { "template", "dl", NULL };
	static const char *const table_scope[] = { "template", "table", NULL };
	static const char *const cell_scope[] = { "template", "table", "tr", NULL };
	static const char *const template_scope[] = { "template", NULL };

	gboolean block = !foreign && markdown_tag_is_block (name);
	gboolean hide = g_mime_html_token_lookup_attribute (token, "hidden") ||
		markdown_tag_matches_any (name, "script|style|title|iframe|noframes|template");
	gboolean empty = foreign ? g_mime_html_token_is_empty_element (token) :
		markdown_tag_matches_any (name, "area|base|basefont|bgsound|br|col|embed|frame|hr|img|input|keygen|link|meta|param|source|track|wbr");
	MarkdownNode *node = NULL;
	MarkdownFrame *frame;

	if (block)
		markdown_tree_close_scoped (tree, "p", p_scope);

	if (!foreign) {
		if (!strcmp (name, "li"))
			markdown_tree_close_scoped (tree, "li", li_scope);
		else if (markdown_tag_matches_any (name, "dd|dt")) {
			markdown_tree_close_scoped (tree, "dd", dl_scope);
			markdown_tree_close_scoped (tree, "dt", dl_scope);
		} else if (!strcmp (name, "tr")) {
			markdown_tree_close_scoped (tree, "tr", table_scope);
		} else if (markdown_tag_matches_any (name, "td|th")) {
			markdown_tree_close_scoped (tree, "td", cell_scope);
			markdown_tree_close_scoped (tree, "th", cell_scope);
		} else if (markdown_tag_matches_any (name, "h1|h2|h3|h4|h5|h6")) {
			for (char heading[] = "h1"; heading[1] <= '6'; heading[1]++)
				markdown_tree_close_scoped (tree, heading, template_scope);
		} else if (!strcmp (name, "a")) {
			markdown_tree_close_scoped (tree, "a", template_scope);
		}
	}

	if (!tree->hidden && !hide) {
		if (block) {
			node = markdown_tree_append_node (tree, tree->block, token, FALSE);
		} else if (!foreign && markdown_tag_matches_any (name, "br|img")) {
			MarkdownNode *parent = markdown_tree_get_inline_parent (tree, tree->styles.tail);
			return parent && markdown_tree_append_node (tree, parent, token, FALSE);
		}

		if (block && !node)
			return FALSE;
	}

	if (empty || (g_mime_html_token_is_empty_element (token) &&
		      g_mime_html_token_get_tag_id (token) == GMIME_HTML_TAG_UNKNOWN && strcmp (name, "template")))
		return TRUE;

	if (tree->open.length >= tree->max_depth) {
		g_set_error_literal (tree->error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT,
				     "The HTML element depth limit has been exceeded.");
		return FALSE;
	}

	frame = g_new0 (MarkdownFrame, 1);
	frame->tag = g_mime_html_token_ref (token);
	frame->name = g_strdup (name);
	frame->serial = ++tree->serial;
	frame->same = g_hash_table_lookup (tree->names, name);

	g_hash_table_replace (tree->names, frame->name, frame);
	g_queue_push_tail (&tree->open, frame);

	frame->open_link = tree->open.tail;
	frame->hidden = hide;

	if (hide)
		tree->hidden++;

	if (node) {
		if (markdown_tag_matches_any (name, "pre|listing|textarea"))
			tree->fresh_pre = node;

		frame->outer = tree->block;
		tree->block = frame->block = node;
		tree->generation++;
	} else if (!foreign && !tree->hidden && markdown_tag_matches_any (name, "a|abbr|b|strong|em|i|u|s|strike|del|code|tt|kbd|samp|q")) {
		g_queue_push_tail (&tree->styles, frame);
		frame->inline_link = tree->styles.tail;
	}

	return TRUE;
}

static gboolean
markdown_tree_read_token (MarkdownTree *tree, GMimeHtmlTokenizer *tokenizer, GMimeHtmlToken *token, const char *name)
{
	GMimeHtmlTokenKind kind = g_mime_html_token_get_kind (token);
	gboolean tag = kind == GMIME_HTML_TOKEN_TAG, end = tag && g_mime_html_token_is_end_tag (token);
	MarkdownFrame *ending = end ? g_hash_table_lookup (tree->names, name) : NULL;
	gboolean ending_style = ending && ending->inline_link;
	guint64 ending_block = ending && ending->block ? ending->serial : 0;
	const GMimeHtmlClosedElement *closed;
	gboolean recovered = FALSE;
	gsize count;

	closed = _g_mime_html_tokenizer_get_closed_elements (tokenizer, &count);

	/* Only the immediately following text token is eligible: a comment or
	 * tag between <pre> and LF makes that LF part of the visible content. */
	if (tree->fresh_pre) {
		tree->fresh_pre->skip_initial_lf = kind == GMIME_HTML_TOKEN_DATA;
		tree->fresh_pre = NULL;
	}

	if (tag && (!strcmp (name, "p") || (!end && markdown_tag_matches_any (name, "address|article|aside|blockquote|div|"
							    "footer|header|main|nav|section|h1|h2|h3|h4|h5|h6"))) &&
	    g_mime_html_tokenizer_get_namespace (tokenizer) == GMIME_HTML_NAMESPACE_HTML &&
	    _g_mime_html_tokenizer_get_tag_disposition (tokenizer) == GMIME_HTML_TAG_DISPOSITION_NORMAL)
		recovered = markdown_tree_reconstruct_paragraph (tree, g_hash_table_lookup (tree->names, "p"));

	for (gsize i = 0; i < count; i++) {
		if (recovered)
			break;

		for (guint j = 0; j < closed[i].count; j++) {
			MarkdownFrame *frame = g_hash_table_lookup (tree->names, closed[i].name);

			if (!frame)
				break;

			/* Crossing inline end tags close only the named style. Reopen
			 * the other style around subsequent text, with balanced syntax. */
			if (frame->inline_link && (ending_style || frame->serial < ending_block))
				break;

			markdown_tree_close_frame (tree, frame);
		}
	}

	_g_mime_html_tokenizer_clear_closed_elements (tokenizer);

	if (tree->failed)
		return FALSE;

	if (tag) {
		GMimeHtmlTagDisposition disposition = _g_mime_html_tokenizer_get_tag_disposition (tokenizer);

		if (disposition == GMIME_HTML_TAG_DISPOSITION_IGNORED ||
		    disposition == GMIME_HTML_TAG_DISPOSITION_ATTRIBUTES_MERGED)
			return TRUE;

		if (end && strcmp (name, "br")) {
			MarkdownFrame *frame = g_hash_table_lookup (tree->names, name);

			if (recovered)
				return TRUE;

			if (!frame && markdown_tag_matches_any (name, "h1|h2|h3|h4|h5|h6")) {
				for (char heading[] = "h1"; heading[1] <= '6'; heading[1]++) {
					MarkdownFrame *candidate = g_hash_table_lookup (tree->names, heading);

					if (candidate && (!frame || candidate->serial > frame->serial))
						frame = candidate;
				}
			}

			if (frame && frame->inline_link)
				markdown_tree_remove_frame (tree, frame);
			else
				markdown_tree_close_frame (tree, frame);

			return TRUE;
		}

		return markdown_tree_start_tag (tree, token, name, g_mime_html_tokenizer_get_namespace (tokenizer) != GMIME_HTML_NAMESPACE_HTML);
	}

	if (!tree->hidden && !_g_mime_html_tokenizer_get_in_frameset (tokenizer) &&
	    (kind == GMIME_HTML_TOKEN_DATA || kind == GMIME_HTML_TOKEN_CDATA)) {
		if (memchr (g_mime_html_token_get_data (token), 0, g_mime_html_token_get_data_length (token))) {
			g_set_error_literal (tree->error, G_CONVERT_ERROR, G_CONVERT_ERROR_EMBEDDED_NUL,
					     "The HTML text contains an embedded NUL.");
			return FALSE;
		}

		MarkdownNode *parent = markdown_tree_get_inline_parent (tree, tree->styles.tail);

		return parent && markdown_tree_append_node (tree, parent, token, TRUE);
	}

	return TRUE;
}

static gboolean
g_mime_html_to_markdown_convert (GMimeTextConverter *base, GMimeStream *input, GMimeStream *output, GError **error)
{
	GMimeHtmlToMarkdown *self = GMIME_HTML_TO_MARKDOWN (base);
	const char *header = g_mime_text_converter_get_header (base), *footer = g_mime_text_converter_get_footer (base);
	MarkdownTree tree = { .root = { .name = "body" }, .generation = 1, .error = error, .max_depth = self->depth };
	MarkdownState settings = self->settings;
	GMimeHtmlTokenizer *tokenizer;
	gboolean ok = TRUE;

	if (header && !_g_mime_text_write (output, header, strlen (header), error))
		return FALSE;

	tree.block = &tree.root;
	tree.names = g_hash_table_new (g_str_hash, g_str_equal);
	tree.nodes = g_ptr_array_new_with_free_func (markdown_node_free);
	tree.reopen = g_ptr_array_new ();
	tree.budget = MAX ((gsize) 65536, MIN (G_MAXSIZE / 8, self->input_limit) * 8);
	settings.error = error;

	tokenizer = g_mime_html_tokenizer_new (input);
	g_mime_html_tokenizer_set_decode_character_references (tokenizer, TRUE);
	g_mime_html_tokenizer_set_scripting_enabled (tokenizer, FALSE);
	g_mime_html_tokenizer_set_formatting_recovery_enabled (tokenizer, TRUE);
	g_mime_html_tokenizer_set_ignore_truncated_tags (tokenizer, TRUE);
	g_mime_html_tokenizer_set_max_element_depth (tokenizer, self->depth);
	g_mime_html_tokenizer_set_limit_exceeded_behavior (tokenizer, GMIME_HTML_LIMIT_EXCEEDED_BEHAVIOR_FAIL);
	_g_mime_html_tokenizer_set_max_input_length (tokenizer, self->input_limit);
	_g_mime_html_tokenizer_set_track_closed_elements (tokenizer, TRUE);

	while (ok && !tree.failed) {
		GMimeHtmlToken *token = NULL;
		char *name;

		ok = g_mime_html_tokenizer_read_next_token (tokenizer, &token, error);
		if (!ok || !token)
			break;

		name = g_mime_html_token_get_kind (token) == GMIME_HTML_TOKEN_TAG ? g_ascii_strdown (g_mime_html_token_get_name (token), -1) : NULL;
		ok = markdown_tree_read_token (&tree, tokenizer, token, name);
		g_free (name);
		g_mime_html_token_unref (token);
	}

	tree.failed |= !ok;

	while (tree.open.tail)
		markdown_tree_remove_frame (&tree, tree.open.tail->data);

	g_object_unref (tokenizer);
	g_hash_table_destroy (tree.names);
	g_ptr_array_unref (tree.reopen);

	if ((ok = !tree.failed))
		ok = markdown_blocks_render_document (&settings, &tree.root, output);

	g_ptr_array_unref (tree.nodes);

	return ok && (!footer || _g_mime_text_write (output, footer, strlen (footer), error));
}

static void
g_mime_html_to_markdown_class_init (GMimeHtmlToMarkdownClass *klass)
{
	GMimeTextConverterClass *base = GMIME_TEXT_CONVERTER_CLASS (klass);

	base->input_format = GMIME_TEXT_FORMAT_HTML;
	base->output_format = GMIME_TEXT_FORMAT_MARKDOWN;
	base->convert = g_mime_html_to_markdown_convert;
}

static void
g_mime_html_to_markdown_init (GMimeHtmlToMarkdown *self)
{
	self->settings.width = 78;
	self->settings.links = self->settings.skip_fragments = TRUE;
	self->settings.images = GMIME_MARKDOWN_IMAGE_MARKDOWN;
	self->settings.hard_break = GMIME_MARKDOWN_HARD_BREAK_BACKSLASH;
	self->depth = 4096;
	self->input_limit = 16 * 1024 * 1024;
	self->settings.output_limit = 64 * 1024 * 1024;
}

/**
 * g_mime_html_to_markdown_new:
 *
 * Returns: (transfer full): a new HTML-to-Markdown converter.
 **/
GMimeHtmlToMarkdown *
g_mime_html_to_markdown_new (void)
{
	return g_object_new (GMIME_TYPE_HTML_TO_MARKDOWN, NULL);
}

/**
 * g_mime_html_to_markdown_get_max_line_length:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: the soft wrap target in Unicode scalar values, initially 78.
 **/
guint
g_mime_html_to_markdown_get_max_line_length (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), 0);

	return converter->settings.width;
}

/**
 * g_mime_html_to_markdown_set_max_line_length:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: soft wrap target, or zero to disable wrapping
 *
 * Prefixes and generated Markdown count toward the width. Indivisible
 * syntax, table rows and code can exceed it.
 **/
void
g_mime_html_to_markdown_set_max_line_length (GMimeHtmlToMarkdown *converter, guint value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));

	converter->settings.width = value;
}

/**
 * g_mime_html_to_markdown_get_output_link_urls:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: whether link destinations are included, initially %TRUE.
 **/
gboolean
g_mime_html_to_markdown_get_output_link_urls (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), FALSE);

	return converter->settings.links;
}

/**
 * g_mime_html_to_markdown_set_output_link_urls:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: whether to include destinations in addition to link labels
 **/
void
g_mime_html_to_markdown_set_output_link_urls (GMimeHtmlToMarkdown *converter, gboolean value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));

	converter->settings.links = !!value;
}

/**
 * g_mime_html_to_markdown_get_skip_fragment_links:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: whether fragment-only links are rendered as labels, initially %TRUE.
 **/
gboolean
g_mime_html_to_markdown_get_skip_fragment_links (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), FALSE);

	return converter->settings.skip_fragments;
}

/**
 * g_mime_html_to_markdown_set_skip_fragment_links:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: whether to omit fragment-only destinations
 **/
void
g_mime_html_to_markdown_set_skip_fragment_links (GMimeHtmlToMarkdown *converter, gboolean value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));

	converter->settings.skip_fragments = !!value;
}

/**
 * g_mime_html_to_markdown_get_image_mode:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: the image rendering mode, initially %GMIME_MARKDOWN_IMAGE_MARKDOWN.
 **/
GMimeMarkdownImageMode
g_mime_html_to_markdown_get_image_mode (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), GMIME_MARKDOWN_IMAGE_MARKDOWN);

	return converter->settings.images;
}

/**
 * g_mime_html_to_markdown_set_image_mode:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: how to render images
 **/
void
g_mime_html_to_markdown_set_image_mode (GMimeHtmlToMarkdown *converter, GMimeMarkdownImageMode value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));
	g_return_if_fail (value >= GMIME_MARKDOWN_IMAGE_MARKDOWN && value <= GMIME_MARKDOWN_IMAGE_OMIT);

	converter->settings.images = value;
}

/**
 * g_mime_html_to_markdown_get_hard_break:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: the hard break syntax, initially %GMIME_MARKDOWN_HARD_BREAK_BACKSLASH.
 **/
GMimeMarkdownHardBreak
g_mime_html_to_markdown_get_hard_break (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), GMIME_MARKDOWN_HARD_BREAK_BACKSLASH);

	return converter->settings.hard_break;
}

/**
 * g_mime_html_to_markdown_set_hard_break:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: Markdown syntax to use for HTML line breaks
 **/
void
g_mime_html_to_markdown_set_hard_break (GMimeHtmlToMarkdown *converter, GMimeMarkdownHardBreak value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));
	g_return_if_fail (value == GMIME_MARKDOWN_HARD_BREAK_BACKSLASH || value == GMIME_MARKDOWN_HARD_BREAK_TWO_SPACES);

	converter->settings.hard_break = value;
}

/**
 * g_mime_html_to_markdown_get_max_element_depth:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: the maximum number of open elements, initially 4096.
 **/
guint
g_mime_html_to_markdown_get_max_element_depth (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), 0);

	return converter->depth;
}

/**
 * g_mime_html_to_markdown_set_max_element_depth:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: maximum element depth from 1 to %G_MAXINT
 **/
void
g_mime_html_to_markdown_set_max_element_depth (GMimeHtmlToMarkdown *converter, guint value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));
	g_return_if_fail (value > 0 && value <= G_MAXINT);

	converter->depth = value;
}

/**
 * g_mime_html_to_markdown_get_max_input_length:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: the input limit in Unicode scalar values, initially 16 Mi.
 **/
gsize
g_mime_html_to_markdown_get_max_input_length (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), 0);

	return converter->input_limit;
}

/**
 * g_mime_html_to_markdown_set_max_input_length:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: maximum number of input Unicode scalars, greater than zero
 **/
void
g_mime_html_to_markdown_set_max_input_length (GMimeHtmlToMarkdown *converter, gsize value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));
	g_return_if_fail (value > 0);

	converter->input_limit = value;
}

/**
 * g_mime_html_to_markdown_get_max_output_length:
 * @converter: a #GMimeHtmlToMarkdown
 *
 * Returns: the output limit in Unicode scalar values, initially 64 Mi.
 **/
gsize
g_mime_html_to_markdown_get_max_output_length (GMimeHtmlToMarkdown *converter)
{
	g_return_val_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter), 0);

	return converter->settings.output_limit;
}

/**
 * g_mime_html_to_markdown_set_max_output_length:
 * @converter: a #GMimeHtmlToMarkdown
 * @value: maximum number of generated body Unicode scalars, greater than zero
 **/
void
g_mime_html_to_markdown_set_max_output_length (GMimeHtmlToMarkdown *converter, gsize value)
{
	g_return_if_fail (GMIME_IS_HTML_TO_MARKDOWN (converter));
	g_return_if_fail (value > 0);

	converter->settings.output_limit = value;
}
