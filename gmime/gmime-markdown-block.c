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

#include <errno.h>
#include <string.h>

#include "gmime-markdown-private.h"
#include "gmime-text-private.h"

typedef struct {
	const char *marker;
	gsize length, indent;
	gboolean fresh;
} MarkdownPrefix;

typedef struct {
	MarkdownState *state;
	GMimeStream *output;
	GArray *prefixes;
	GString *prefix;
	GString *buffer;
	gsize length, lines, list_end;
	guint depth, gap_depth, list_level;
	char list_marker;
	gboolean gap;
} MarkdownBlocks;

static gboolean markdown_blocks_render_node (MarkdownBlocks *blocks, MarkdownNode *n);
static gboolean markdown_blocks_render_children (MarkdownBlocks *blocks, MarkdownNode *parent);

static gboolean
markdown_tag_is_heading (const char *name)
{
	return name && name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2];
}

gboolean
markdown_tag_is_block (const char *name)
{
	static const char *const names[] = {
		"address", "article", "aside", "blockquote", "body", "caption", "center",
		"col", "colgroup", "dd", "details", "dialog", "dir", "div", "dl", "dt",
		"fieldset", "figcaption", "figure", "footer", "form", "header", "hgroup",
		"hr", "html", "legend", "li", "listing", "main", "menu", "nav", "ol",
		"p", "plaintext", "pre", "section", "summary", "table", "tbody", "td",
		"textarea", "tfoot", "th", "thead", "tr", "ul", "xmp"
	};

	if (!name)
		return FALSE;

	if (markdown_tag_is_heading (name))
		return TRUE;

	for (guint i = 0; i < G_N_ELEMENTS (names); i++) {
		if (!strcmp (name, names[i]))
			return TRUE;
	}

	return FALSE;
}

static gboolean
markdown_blocks_fail (MarkdownBlocks *blocks, const char *message)
{
	g_set_error_literal (blocks->state->error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT, message);
	return FALSE;
}

static gboolean
markdown_blocks_fail_output_limit (MarkdownBlocks *blocks)
{
	return markdown_blocks_fail (blocks, "The Markdown output length limit has been exceeded.");
}

static gboolean
markdown_blocks_flush (MarkdownBlocks *blocks)
{
	if (!_g_mime_text_write (blocks->output, blocks->buffer->str, blocks->buffer->len, blocks->state->error))
		return FALSE;

	g_string_truncate (blocks->buffer, 0);

	return TRUE;
}

static gboolean
markdown_blocks_write (MarkdownBlocks *blocks, const char *text, gsize len)
{
	const char *end = text + len;
	gsize count = 0;

	for (const char *inptr = text; inptr < end; inptr++) {
		if ((*inptr & 0xc0) != 0x80)
			count++;
	}

	if (count > blocks->state->output_limit - blocks->length)
		return markdown_blocks_fail_output_limit (blocks);

	blocks->length += count;

	if (len >= 8192)
		return markdown_blocks_flush (blocks) && _g_mime_text_write (blocks->output, text, len, blocks->state->error);

	g_string_append_len (blocks->buffer, text, len);

	return blocks->buffer->len < 8192 || markdown_blocks_flush (blocks);
}

/* Bound the temporary paragraph/cell buffer without rescanning its prefix
 * after each inline. Allow room for the two outer spaces removed by trim. */
static gboolean
markdown_blocks_check_size (MarkdownBlocks *blocks, gsize bytes)
{
	gsize lower_bound = bytes / 4;

	return lower_bound <= 2 || lower_bound - 2 <= blocks->state->output_limit - blocks->length || markdown_blocks_fail_output_limit (blocks);
}

static void
markdown_blocks_separate (MarkdownBlocks *blocks)
{
	if (blocks->lines) {
		if (!blocks->gap || blocks->prefixes->len < blocks->gap_depth)
			blocks->gap_depth = blocks->prefixes->len;

		blocks->gap = TRUE;
	}
}

static void
markdown_blocks_push_prefix (MarkdownBlocks *blocks, const char *marker)
{
	gsize len = marker ? strlen (marker) : 0;
	MarkdownPrefix prefix = { marker, len, len, TRUE };

	g_array_append_val (blocks->prefixes, prefix);
}

static void
markdown_blocks_pop_prefix (MarkdownBlocks *blocks)
{
	g_array_set_size (blocks->prefixes, blocks->prefixes->len - 1);
	blocks->gap_depth = MIN (blocks->gap_depth, blocks->prefixes->len);
}

/* A null marker denotes a quote. Adjacent quote levels share their final
 * space; intervening list indentation must not be coalesced with them. */
static void
markdown_blocks_build_prefix (MarkdownBlocks *blocks, guint levels, gboolean consume, gboolean blank)
{
	gboolean quote = FALSE;

	g_string_truncate (blocks->prefix, 0);

	for (guint i = 0; i < levels; i++) {
		MarkdownPrefix *p = &g_array_index (blocks->prefixes, MarkdownPrefix, i);

		if (p->marker) {
			if (quote)
				g_string_append_c (blocks->prefix, ' ');

			if (p->fresh && consume)
				g_string_append_len (blocks->prefix, p->marker, p->length);
			else
				for (gsize j = 0; j < p->indent; j++)
					g_string_append_c (blocks->prefix, ' ');

			if (consume)
				p->fresh = FALSE;

			quote = FALSE;
		} else {
			g_string_append_c (blocks->prefix, '>');
			quote = TRUE;
		}
	}

	if (quote && !blank)
		g_string_append_c (blocks->prefix, ' ');

	if (blank) {
		while (blocks->prefix->len && blocks->prefix->str[blocks->prefix->len - 1] == ' ')
			g_string_truncate (blocks->prefix, blocks->prefix->len - 1);
	}
}

static gboolean
markdown_blocks_begin_line (MarkdownBlocks *blocks, gboolean blank)
{
	if (blocks->gap) {
		markdown_blocks_build_prefix (blocks, blocks->gap_depth, FALSE, TRUE);

		if (!markdown_blocks_write (blocks, blocks->prefix->str, blocks->prefix->len) || !markdown_blocks_write (blocks, "\n", 1))
			return FALSE;

		blocks->gap = FALSE;
	}

	markdown_blocks_build_prefix (blocks, blocks->prefixes->len, TRUE, blank);

	return markdown_blocks_write (blocks, blocks->prefix->str, blocks->prefix->len);
}

static gboolean
markdown_blocks_end_line (MarkdownBlocks *blocks)
{
	blocks->lines++;

	return markdown_blocks_write (blocks, "\n", 1);
}

static gboolean
markdown_blocks_write_line (MarkdownBlocks *blocks, const char *text, gsize len)
{
	return markdown_blocks_begin_line (blocks, len == 0) && markdown_blocks_write (blocks, text, len) && markdown_blocks_end_line (blocks);
}

static gboolean
markdown_blocks_append_inlines (MarkdownBlocks *blocks, GString *text, MarkdownNode *first, MarkdownNode *stop)
{
	for (MarkdownNode *node = first; node != stop; node = node->next) {
		if (!markdown_inline_renderer_render_node (blocks->state, node, text) || !markdown_blocks_check_size (blocks, text->len))
			return FALSE;
	}

	return TRUE;
}

/* Only bare spaces from the inline renderer are wrap points. Protected
 * spaces in links and code spans are restored after tokenization. */
static gboolean
markdown_blocks_write_prose (MarkdownBlocks *blocks, GString *text)
{
	const char *hard = blocks->state->hard_break == GMIME_MARKDOWN_HARD_BREAK_TWO_SPACES ? "  " : "\\";
	const gsize hard_len = strlen (hard);
	gboolean open = FALSE, join = FALSE;
	char *inptr = text->str;
	gsize col = 0;

	while (*inptr) {
		const char *start;
		gsize chars = 0;

		if (*inptr == ' ') {
			inptr++;
			continue;
		}

		if (*inptr == '\n') {
			char *next = inptr + 1;

			while (*next == ' ')
				next++;

			if (!open && !markdown_blocks_begin_line (blocks, FALSE))
				return FALSE;

			/* Neither syntax works at paragraph end, and a line made
			 * only of spaces is a paragraph boundary, not a break. */
			if (!*next || (hard_len == 2 && (!open || join))) {
				if (!markdown_blocks_write (blocks, "<br>", 4))
					return FALSE;

				if (!open)
					col = blocks->prefix->len;

				col += 4;
				open = join = TRUE;
				inptr = next;
				continue;
			}

			if (!markdown_blocks_write (blocks, hard, hard_len) || !markdown_blocks_end_line (blocks))
				return FALSE;

			inptr++;
			open = join = FALSE;
			continue;
		}

		start = inptr;

		while (*inptr && *inptr != ' ' && *inptr != '\n') {
			if (*inptr == '\1')
				*inptr = ' ';

			if ((*inptr & 0xc0) != 0x80)
				chars++;

			inptr++;
		}

		if (open && !join && blocks->state->width &&
		    (col >= blocks->state->width || chars > blocks->state->width - col - 1)) {
			if (!markdown_blocks_end_line (blocks))
				return FALSE;

			open = FALSE;
		}

		if (!open) {
			if (!markdown_blocks_begin_line (blocks, FALSE))
				return FALSE;

			col = blocks->prefix->len;
			open = TRUE;
		} else if (!join) {
			if (!markdown_blocks_write (blocks, " ", 1))
				return FALSE;

			col++;
		}

		if (!markdown_blocks_write (blocks, start, inptr - start))
			return FALSE;

		col += chars;
		join = FALSE;
	}

	return !open || markdown_blocks_end_line (blocks);
}

static gboolean
markdown_blocks_render_paragraph (MarkdownBlocks *blocks, MarkdownNode *first, MarkdownNode *stop)
{
	GString *text = g_string_new (NULL);
	gboolean ok = markdown_blocks_append_inlines (blocks, text, first, stop) && markdown_blocks_write_prose (blocks, text);

	g_string_free (text, TRUE);

	return ok;
}

static gboolean
markdown_blocks_render_heading (MarkdownBlocks *blocks, MarkdownNode *node)
{
	GString *text = g_string_new (NULL);
	gboolean ok = FALSE;
	char *start, *end;

	if (!markdown_blocks_append_inlines (blocks, text, node->first, NULL))
		goto done;

	start = text->str;
	end = start + text->len;

	while (start != end && *start == ' ')
		start++;

	while (start != end && end[-1] == ' ')
		end--;

	if (start == end) {
		ok = TRUE;
		goto done;
	}

	if (!markdown_blocks_begin_line (blocks, FALSE) || !markdown_blocks_write (blocks, "######", node->name[1] - '0') || !markdown_blocks_write (blocks, " ", 1))
		goto done;

	/* A physical LF ends an ATX heading. Only this constant inline tag is
	 * generated; literal source markup was escaped by the inline pass. */
	for (char *inptr = start; inptr < end; inptr++) {
		if (*inptr == '\1') {
			*inptr = ' ';
		} else if (*inptr == '\n') {
			if (!markdown_blocks_write (blocks, start, inptr - start) || !markdown_blocks_write (blocks, "<br>", 4))
				goto done;

			start = inptr + 1;
		}
	}

	ok = markdown_blocks_write (blocks, start, end - start) && markdown_blocks_end_line (blocks);

done:
	g_string_free (text, TRUE);
	return ok;
}

static gboolean
markdown_node_is_list (MarkdownNode *node)
{
	return markdown_node_is_named (node, "ol") || markdown_node_is_named (node, "ul") || markdown_node_is_named (node, "dir") || markdown_node_is_named (node, "menu");
}

static gboolean
markdown_node_is_preformatted (MarkdownNode *node)
{
	return markdown_node_is_named (node, "pre") || markdown_node_is_named (node, "listing") || markdown_node_is_named (node, "plaintext") ||
		markdown_node_is_named (node, "xmp") || markdown_node_is_named (node, "textarea");
}

typedef struct {
	MarkdownNode *parent, *next;
	gsize initial, before;
	guint gap_depth;
	gboolean gap, pending, prefixed;
} MarkdownGroup;

static gboolean
markdown_blocks_render_children (MarkdownBlocks *blocks, MarkdownNode *parent)
{
	GArray *groups = g_array_new (FALSE, FALSE, sizeof (MarkdownGroup));
	MarkdownGroup root = { .parent = parent, .next = parent->first, .initial = blocks->lines };
	guint prefix_depth = blocks->prefixes->len;
	gboolean ok = TRUE;

	/* Ordinary block structure needs no C recursion, including quotes
	 * (whose markers have to survive on each line of a descendant). */
	g_array_append_val (groups, root);

	while (groups->len && ok) {
		MarkdownGroup *group = &g_array_index (groups, MarkdownGroup, groups->len - 1);
		MarkdownNode *node = group->next;

		if (group->pending && blocks->lines == group->before) {
			blocks->gap = group->gap;
			blocks->gap_depth = group->gap_depth;
		}

		if (!node) {
			if (group->prefixed)
				markdown_blocks_pop_prefix (blocks);

			g_array_set_size (groups, groups->len - 1);
			continue;
		}

		group->pending = TRUE;
		group->before = blocks->lines;
		group->gap = blocks->gap;
		group->gap_depth = blocks->gap_depth;
		group->next = node->next;

		/* Non-1 ordered markers cannot interrupt a paragraph. A blank
		 * line keeps a nested <ol start=...> from becoming item text. */
		if (blocks->lines != group->initial && !(markdown_node_is_named (group->parent, "li") && markdown_node_is_list (node) && !markdown_node_is_named (node, "ol")))
			markdown_blocks_separate (blocks);

		if (!markdown_tag_is_block (node->name)) {
			while (group->next && !markdown_tag_is_block (group->next->name))
				group->next = group->next->next;

			ok = markdown_blocks_render_paragraph (blocks, node, group->next);
		} else if (markdown_node_is_list (node) || markdown_node_is_preformatted (node) || markdown_tag_is_heading (node->name) || markdown_node_is_named (node, "hr") || markdown_node_is_named (node, "table")) {
			ok = markdown_blocks_render_node (blocks, node);
		} else {
			MarkdownGroup child = { .parent = node, .next = node->first, .initial = blocks->lines };

			if (markdown_node_is_named (node, "blockquote") || markdown_node_is_named (node, "dd")) {
				markdown_blocks_push_prefix (blocks, markdown_node_is_named (node, "dd") ? ": " : NULL);
				child.prefixed = TRUE;
			}

			g_array_append_val (groups, child);
		}
	}

	g_array_set_size (blocks->prefixes, prefix_depth);
	g_array_free (groups, TRUE);

	return ok;
}

static MarkdownNode *
markdown_node_next_descendant (MarkdownNode *root, MarkdownNode *node)
{
	if (node->first)
		return node->first;

	while (node != root && !node->next)
		node = node->parent;

	return node == root ? NULL : node->next;
}

static char *
markdown_node_get_code_language (MarkdownNode *node)
{
	const char *attr = markdown_node_get_attribute (node, "class");
	const char *inptr = attr;

	while (inptr && *inptr) {
		const char *start;

		while (g_ascii_isspace (*inptr))
			inptr++;

		start = inptr;
		while (*inptr && !g_ascii_isspace (*inptr))
			inptr++;

		if (inptr - start > 9 && inptr - start <= 73 && !strncmp (start, "language-", 9)) {
			const char *q = start + 9;

			while (q < inptr && (g_ascii_isalnum (*q) || strchr ("+_.-", *q)))
				q++;

			if (q == inptr)
				return g_strndup (start + 9, inptr - start - 9);
		}
	}

	return NULL;
}

static gboolean
markdown_blocks_render_preformatted (MarkdownBlocks *blocks, MarkdownNode *root)
{
	GString *text = g_string_new (NULL), *fence = g_string_new (NULL);
	char *info = markdown_node_get_code_language (root);
	gboolean initial = root->skip_initial_lf;
	gboolean cr = FALSE, ok = FALSE;
	gsize longest = 2, run = 0;
	const char *inptr, *end;

	for (MarkdownNode *node = root->first; node; node = markdown_node_next_descendant (root, node)) {
		if (!info && markdown_node_is_named (node, "code") && node->parent == root)
			info = markdown_node_get_code_language (node);

		inptr = node->text ? node->text : markdown_node_is_named (node, "br") ? "\n" : NULL;
		if (!inptr)
			continue;

		if (markdown_node_is_named (node, "br"))
			cr = FALSE;

		while (*inptr) {
			char c = *inptr++;

			if (c == '\n' && cr) {
				cr = FALSE;
				continue;
			}

			if ((cr = c == '\r'))
				c = '\n';

			if (initial) {
				initial = FALSE;

				if (c == '\n')
					continue;
			}

			if (c == '`') {
				run++;
				longest = MAX (longest, run);
			} else {
				run = 0;
			}

			g_string_append_c (text, c);

			if (!markdown_blocks_check_size (blocks, text->len))
				goto done;
		}
	}

	g_string_set_size (fence, longest + 1);
	memset (fence->str, '`', fence->len);

	if (!markdown_blocks_begin_line (blocks, FALSE) || !markdown_blocks_write (blocks, fence->str, fence->len) ||
	    (info && !markdown_blocks_write (blocks, info, strlen (info))) || !markdown_blocks_end_line (blocks))
		goto done;

	inptr = text->str;
	end = inptr + text->len;

	while (inptr < end) {
		const char *lf = memchr (inptr, '\n', end - inptr);

		if (!markdown_blocks_write_line (blocks, inptr, (lf ? lf : end) - inptr))
			goto done;

		inptr = lf ? lf + 1 : end;
	}

	ok = markdown_blocks_write_line (blocks, fence->str, fence->len);

done:
	g_string_free (fence, TRUE);
	g_string_free (text, TRUE);
	g_free (info);

	return ok;
}

static gboolean
markdown_parse_integer (const char *str, gint64 *value)
{
	char *end;
	gint64 n;

	if (!str)
		return FALSE;

	while (g_ascii_isspace (*str))
		str++;

	errno = 0;
	n = g_ascii_strtoll (str, &end, 10);
	if (end == str || errno == ERANGE)
		return FALSE;

	while (g_ascii_isspace (*end))
		end++;

	if (*end)
		return FALSE;

	*value = n;

	return TRUE;
}

static gboolean
markdown_blocks_render_list (MarkdownBlocks *blocks, MarkdownNode *node)
{
	gboolean ordered = markdown_node_is_named (node, "ol"), first = TRUE;
	gboolean reverse = ordered && node->tag && g_mime_html_token_lookup_attribute (node->tag, "reversed");
	gboolean adjacent = blocks->list_end == blocks->lines && blocks->prefixes->len == blocks->list_level;
	char delimiter = adjacent && blocks->list_marker == '.' ? ')' : '.';
	char bullet = adjacent && blocks->list_marker == '-' ? '*' : '-';
	gint64 number = 1;
	char last = 0;

	if (reverse) {
		number = 0;

		for (MarkdownNode *item = node->first; item; item = item->next) {
			if (markdown_node_is_named (item, "li"))
				number++;
		}
	}

	if (ordered)
		markdown_parse_integer (markdown_node_get_attribute (node, "start"), &number);

	for (MarkdownNode *item = node->first; item; item = item->next) {
		gboolean label = FALSE, ok = TRUE;
		char marker[64];
		gsize before;

		if (!markdown_node_is_named (item, "li")) {
			if (markdown_tag_is_block (item->name)) {
				if (!markdown_blocks_render_node (blocks, item))
					return FALSE;
			} else if (!markdown_blocks_render_paragraph (blocks, item, item->next)) {
				return FALSE;
			}

			continue;
		}

		if (ordered) {
			gint64 explicit_number;

			if (markdown_parse_integer (markdown_node_get_attribute (item, "value"), &explicit_number) && number != explicit_number) {
				if (!first)
					delimiter = delimiter == '.' ? ')' : '.';

				number = explicit_number;
			}

			label = reverse || number < 0 || number > 999999999;
			last = label ? bullet : delimiter;

			if (label)
				g_snprintf (marker, sizeof marker, "%c %" G_GINT64_FORMAT "\\. ", last, number);
			else
				g_snprintf (marker, sizeof marker, "%" G_GINT64_FORMAT "%c ", number, last);

			if (reverse && number > G_MININT64)
				number--;
			else if (!reverse && number < G_MAXINT64)
				number++;
		} else {
			last = bullet;
			g_snprintf (marker, sizeof marker, "%c ", bullet);
		}

		first = FALSE;
		before = blocks->lines;
		markdown_blocks_push_prefix (blocks, marker);

		if (label) {
			MarkdownNode *head = item->first;

			g_array_index (blocks->prefixes, MarkdownPrefix, blocks->prefixes->len - 1).indent = 2;

			while (head && head->text && !head->text[strspn (head->text, " \r\n\t\f")])
				head = head->next;

			if (head && markdown_tag_is_block (head->name) && !markdown_node_is_named (head, "p")) {
				ok = markdown_blocks_write_line (blocks, "", 0);
				markdown_blocks_separate (blocks);
			}
		}

		if (ok)
			ok = markdown_blocks_render_node (blocks, item);

		if (ok && before == blocks->lines)
			ok = markdown_blocks_write_line (blocks, "", 0);

		markdown_blocks_pop_prefix (blocks);

		if (!ok)
			return FALSE;
	}

	if (last) {
		blocks->list_end = blocks->lines;
		blocks->list_level = blocks->prefixes->len;
		blocks->list_marker = last;
	}

	return TRUE;
}

static gboolean
markdown_node_is_whitespace (MarkdownNode *node)
{
	if (!node->text)
		return FALSE;

	for (const char *inptr = node->text; *inptr; inptr++) {
		if (!g_ascii_isspace (*inptr))
			return FALSE;
	}

	return TRUE;
}

static gboolean
markdown_node_is_row_group (MarkdownNode *n)
{
	return markdown_node_is_named (n, "thead") || markdown_node_is_named (n, "tbody") || markdown_node_is_named (n, "tfoot");
}

/* Iterate table children and the children of row groups, never descending
 * into a cell (a nested table belongs to that cell, not to this table). */
static MarkdownNode *
markdown_table_next_node (MarkdownNode *table, MarkdownNode *node)
{
	if ((markdown_node_is_row_group (node) || markdown_node_is_named (node, "colgroup")) && node->first)
		return node->first;

	while (node != table && !node->next)
		node = node->parent;

	return node == table ? NULL : node->next;
}

static gboolean
markdown_node_is_cell (MarkdownNode *node)
{
	return markdown_node_is_named (node, "td") || markdown_node_is_named (node, "th");
}

static gboolean
markdown_node_has_span (MarkdownNode *node, const char *name)
{
	const char *attr = markdown_node_get_attribute (node, name);

	return attr && strcmp (attr, "1");
}

static gboolean
markdown_node_is_simple_cell (MarkdownNode *node)
{
	MarkdownNode *code = NULL, *n = node->first;
	gboolean slash = FALSE;

	while (n) {
		if (markdown_tag_is_block (n->name))
			return FALSE;

		if (!code && (markdown_node_is_named (n, "code") || markdown_node_is_named (n, "kbd") || markdown_node_is_named (n, "tt") || markdown_node_is_named (n, "samp"))) {
			code = n;
			slash = FALSE;
		} else if (code && n->text) {
			for (const char *inptr = n->text; *inptr; inptr++) {
				/* Pipe-table parsers disagree on backslash parity. A
				 * code span cannot use an entity to preserve that slash. */
				if (*inptr == '|' && slash)
					return FALSE;

				slash = *inptr == '\\';
			}
		} else if (markdown_node_is_named (n, "br")) {
			slash = FALSE;
		}

		if (n->first) {
			n = n->first;
			continue;
		}

		for (;;) {
			if (n == code)
				code = NULL;

			if (n == node)
				return TRUE;

			if (n->next) {
				n = n->next;
				break;
			}

			n = n->parent;
		}
	}

	return TRUE;
}

static gboolean
markdown_blocks_write_cell_text (MarkdownBlocks *blocks, MarkdownNode *node)
{
	GString *text = g_string_new (NULL);
	char *start, *inptr, *end;
	gsize backslashes = 0;
	gboolean ok = FALSE;

	if (!markdown_blocks_append_inlines (blocks, text, node->first, NULL))
		goto done;

	start = text->str;
	end = start + text->len;

	while (start != end && *start == ' ')
		start++;

	while (start != end && end[-1] == ' ')
		end--;

	for (inptr = start; inptr < end; inptr++) {
		if (*inptr == '\n') {
			if (!markdown_blocks_write (blocks, start, inptr - start) || !markdown_blocks_write (blocks, "<br>", 4))
				goto done;

			start = inptr + 1;
		} else if (*inptr == '|' && backslashes % 2 == 0) {
			if (!markdown_blocks_write (blocks, start, inptr - start) || !markdown_blocks_write (blocks, "\\", 1))
				goto done;

			start = inptr;
		} else if (*inptr == '\1') {
			*inptr = ' ';
		}

		backslashes = *inptr == '\\' ? backslashes + 1 : 0;
	}

	ok = markdown_blocks_write (blocks, start, end - start);

done:
	g_string_free (text, TRUE);
	return ok;
}

static gboolean
markdown_blocks_write_table_row (MarkdownBlocks *blocks, MarkdownNode *row, gsize columns, gboolean separator)
{
	MarkdownNode *node = row ? row->first : NULL;

	if (!markdown_blocks_begin_line (blocks, FALSE) || !markdown_blocks_write (blocks, "|", 1))
		return FALSE;

	for (gsize i = 0; i < columns; i++) {
		while (node && !markdown_node_is_cell (node))
			node = node->next;

		if (!markdown_blocks_write (blocks, " ", 1) || (separator && !markdown_blocks_write (blocks, "---", 3)) ||
		    (node && !markdown_blocks_write_cell_text (blocks, node)) || !markdown_blocks_write (blocks, " |", 2))
			return FALSE;

		if (node)
			node = node->next;
	}

	return markdown_blocks_end_line (blocks);
}

static gboolean
markdown_blocks_write_fallback_row (MarkdownBlocks *blocks, MarkdownNode *row, gsize index)
{
	const char *const spans[] = { "rowspan", "colspan" };
	char label[96];
	gsize col = 0;

	g_snprintf (label, sizeof label, "Row %" G_GSIZE_FORMAT ":", index);

	if (!markdown_blocks_write_line (blocks, label, strlen (label)))
		return FALSE;

	for (MarkdownNode *node = row->first; node; node = node->next) {
		GString *description;
		gboolean ok;

		if (!markdown_node_is_cell (node)) {
			if (!markdown_node_is_whitespace (node) && !markdown_blocks_render_node (blocks, node))
				return FALSE;

			continue;
		}

		g_snprintf (label, sizeof label, "%s %" G_GSIZE_FORMAT,
			    markdown_node_is_named (node, "th") ? "Header" : "Cell", ++col);

		description = g_string_new (label);

		for (guint i = 0; i < G_N_ELEMENTS (spans); i++) {
			gint64 span;

			if (markdown_node_has_span (node, spans[i]) && markdown_parse_integer (markdown_node_get_attribute (node, spans[i]), &span))
				g_string_append_printf (description, " (%s %" G_GINT64_FORMAT ")", spans[i], span);
		}

		g_string_append_c (description, ':');
		markdown_blocks_push_prefix (blocks, "- ");
		ok = markdown_blocks_write_line (blocks, description->str, description->len);
		g_string_free (description, TRUE);

		if (ok && node->first) {
			markdown_blocks_separate (blocks);
			ok = markdown_blocks_render_children (blocks, node);
		}

		markdown_blocks_pop_prefix (blocks);

		if (!ok)
			return FALSE;
	}

	return TRUE;
}

static gboolean
markdown_blocks_render_table (MarkdownBlocks *blocks, MarkdownNode *root)
{
	gboolean simple = TRUE, caption = FALSE;
	gsize columns = 0, rows = 0, index = 0;
	MarkdownNode *header = NULL;

	for (MarkdownNode *node = root->first; node; node = markdown_table_next_node (root, node)) {
		if (markdown_node_is_named (node, "caption")) {
			gsize before = blocks->lines;

			if (caption)
				markdown_blocks_separate (blocks);

			if (!markdown_blocks_render_children (blocks, node))
				return FALSE;

			caption |= before != blocks->lines;
		} else if (markdown_node_is_named (node, "tr")) {
			gsize cols = 0, heads = 0;

			for (MarkdownNode *n = node->first; n; n = n->next) {
				if (markdown_node_is_whitespace (n))
					continue;

				if (!markdown_node_is_cell (n) || markdown_node_has_span (n, "rowspan") || markdown_node_has_span (n, "colspan"))
					simple = FALSE;

				cols++;

				if (markdown_node_is_named (n, "th"))
					heads++;

				if (simple && !markdown_node_is_simple_cell (n))
					simple = FALSE;
			}

			if (!cols)
				simple = FALSE;

			if (!rows && heads && cols == heads)
				header = node;
			else if (heads)
				simple = FALSE;

			columns = MAX (columns, cols);
			rows++;
		} else if (!markdown_node_is_row_group (node) && !markdown_node_is_named (node, "col") && !markdown_node_is_named (node, "colgroup") && !markdown_node_is_whitespace (node)) {
			simple = FALSE;
		}
	}

	if (caption)
		markdown_blocks_separate (blocks);

	if (simple && rows &&
	    (!markdown_blocks_write_table_row (blocks, header, columns, FALSE) || !markdown_blocks_write_table_row (blocks, NULL, columns, TRUE)))
		return FALSE;

	for (MarkdownNode *node = root->first; node; node = markdown_table_next_node (root, node)) {
		if (markdown_node_is_named (node, "tr")) {
			if (!simple) {
				if (index)
					markdown_blocks_separate (blocks);

				if (!markdown_blocks_write_fallback_row (blocks, node, ++index))
					return FALSE;
			} else if (node != header && !markdown_blocks_write_table_row (blocks, node, columns, FALSE)) {
				return FALSE;
			}
		} else if (!simple && !markdown_node_is_row_group (node) && !markdown_node_is_named (node, "caption") && !markdown_node_is_named (node, "col") &&
			   !markdown_node_is_named (node, "colgroup") && !markdown_node_is_whitespace (node) && !markdown_blocks_render_node (blocks, node)) {
			return FALSE;
		}
	}

	return TRUE;
}

static gboolean
markdown_blocks_render_node (MarkdownBlocks *blocks, MarkdownNode *node)
{
	gboolean ok;

	/* Only lists and tables retain layout-specific state on the C stack.
	 * Ordinary element depth is governed by the tokenizer's public limit. */
	gboolean complex = markdown_node_is_list (node) || markdown_node_is_named (node, "table");

	if (complex && blocks->depth >= 128)
		return markdown_blocks_fail (blocks, "The Markdown nested list/table layout limit has been exceeded.");

	if (complex)
		blocks->depth++;

	if (!markdown_tag_is_block (node->name)) {
		ok = markdown_blocks_render_paragraph (blocks, node, node->next);
	} else if (markdown_node_is_named (node, "blockquote") || markdown_node_is_named (node, "dd")) {
		markdown_blocks_push_prefix (blocks, markdown_node_is_named (node, "dd") ? ": " : NULL);
		ok = markdown_blocks_render_children (blocks, node);
		markdown_blocks_pop_prefix (blocks);
	} else if (markdown_tag_is_heading (node->name)) {
		ok = markdown_blocks_render_heading (blocks, node);
	} else if (markdown_node_is_named (node, "hr")) {
		ok = markdown_blocks_write_line (blocks, "---", 3);
	} else if (markdown_node_is_preformatted (node)) {
		ok = markdown_blocks_render_preformatted (blocks, node);
	} else if (markdown_node_is_list (node)) {
		ok = markdown_blocks_render_list (blocks, node);
	} else if (markdown_node_is_named (node, "table")) {
		ok = markdown_blocks_render_table (blocks, node);
	} else {
		ok = markdown_blocks_render_children (blocks, node);
	}

	if (complex)
		blocks->depth--;

	return ok;
}

gboolean
markdown_blocks_render_document (MarkdownState *state, MarkdownNode *root, GMimeStream *output)
{
	MarkdownBlocks blocks = { 0 };
	gboolean ok;

	blocks.state = state;
	blocks.output = output;
	blocks.prefixes = g_array_new (FALSE, FALSE, sizeof (MarkdownPrefix));
	blocks.prefix = g_string_new (NULL);
	blocks.buffer = g_string_sized_new (8192);

	ok = markdown_blocks_render_node (&blocks, root) && markdown_blocks_flush (&blocks);

	g_string_free (blocks.buffer, TRUE);
	g_string_free (blocks.prefix, TRUE);
	g_array_free (blocks.prefixes, TRUE);

	return ok;
}
