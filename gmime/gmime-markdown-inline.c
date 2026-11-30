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

#define ATOMIC_SPACE '\001'

enum {
	STRONG = 1,
	EMPH = 2,
	STRIKE = 4,
	LINK = 8
};

typedef struct {
	MarkdownNode *node;
	GString *parent;
	guint kind;
} MarkdownCapture;

typedef struct {
	MarkdownState *state;
	GString *out;
	gsize cap;
	gboolean failed;
	guint active, depth;
	MarkdownCapture stack[4]; /* Equivalent nested styles and nested links are transparent. */
} MarkdownInlineRenderer;

static gboolean
markdown_inline_renderer_check_capacity (MarkdownInlineRenderer *renderer, gsize n)
{
	if (renderer->failed)
		return FALSE;

	if (renderer->out->len <= renderer->cap && n <= renderer->cap - renderer->out->len)
		return TRUE;

	renderer->failed = TRUE;

	g_set_error_literal (renderer->state->error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT,
			     "The Markdown output length limit has been exceeded.");
	return FALSE;
}

static void
markdown_inline_renderer_append (MarkdownInlineRenderer *renderer, const char *text, gsize n)
{
	if (markdown_inline_renderer_check_capacity (renderer, n))
		g_string_append_len (renderer->out, text, n);
}

static void
markdown_inline_renderer_append_byte (MarkdownInlineRenderer *renderer, char c)
{
	if (markdown_inline_renderer_check_capacity (renderer, 1))
		g_string_append_c (renderer->out, c);
}

static void
markdown_inline_renderer_append_literal (MarkdownInlineRenderer *renderer, const char *text)
{
	markdown_inline_renderer_append (renderer, text, strlen (text));
}

static gboolean
markdown_char_is_html_space (char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static void
markdown_inline_renderer_append_space (MarkdownInlineRenderer *renderer)
{
	if (!renderer->out->len || !strchr (" \n\001", renderer->out->str[renderer->out->len - 1]))
		markdown_inline_renderer_append_byte (renderer, ' ');
}

static gboolean
markdown_text_is_word_start (GString *text, gsize at)
{
	return !at || strchr (" \n\001", text->str[at - 1]) != NULL;
}

static gboolean
markdown_text_ends_in_ordered_marker (GString *text)
{
	gsize i = text->len;

	while (i && text->len - i < 9 && g_ascii_isdigit (text->str[i - 1]))
		i--;

	return i < text->len && markdown_text_is_word_start (text, i);
}

static gboolean
markdown_char_is_entity_body (char c)
{
	return g_ascii_isalnum (c) || c == '#';
}

/* Character references require a semicolon in CommonMark. Inspect the
 * output, not the current token: "&amp;" can straddle transparent tags. */
static gboolean
markdown_text_ends_in_entity_body (GString *text)
{
	gsize i = text->len;

	while (i && text->len - i < 32 && markdown_char_is_entity_body (text->str[i - 1]))
		i--;

	return i > 0 && i < text->len && text->str[i - 1] == '&';
}

static gboolean
markdown_text_starts_with_entity (const char *text)
{
	const char *inptr = text + 1;

	while (inptr - text <= 32 && markdown_char_is_entity_body (*inptr))
		inptr++;

	return inptr > text + 1 && *inptr == ';';
}

static void
markdown_inline_renderer_append_entity (MarkdownInlineRenderer *renderer, gunichar c)
{
	char buf[12];
	int n = g_snprintf (buf, sizeof (buf), "&#%u;", (unsigned int) c);

	markdown_inline_renderer_append (renderer, buf, n);
}

static gunichar markdown_text_last_char (const char *start, const char *end);
static gboolean markdown_char_is_whitespace (gunichar c);
static gboolean markdown_char_is_punctuation (gunichar c);

/* Character references have punctuation on both ends in Markdown source
 * but display the original scalar. Use them at otherwise impossible
 * delimiter boundaries (e.g. word<strong>!</strong>word). */
static gboolean
markdown_text_ends_in_delimiter (GString *text)
{
	gsize i = text->len, j;
	char mark;

	if (!i || !strchr ("*_~", (mark = text->str[i - 1])))
		return FALSE;

	while (i && text->str[i - 1] == mark)
		i--;

	j = i;
	while (j && text->str[j - 1] == '\\')
		j--;

	if ((i - j) % 2)
		return text->len - i > 1;

	return mark == '_' || markdown_char_is_punctuation (markdown_text_last_char (text->str, text->str + i));
}

static void
markdown_inline_renderer_append_text (MarkdownInlineRenderer *renderer, const char *text)
{
	while (*text && !renderer->failed) {
		guchar c = *text;

		if (markdown_char_is_html_space (c)) {
			markdown_inline_renderer_append_space (renderer);

			do {
				text++;
			} while (markdown_char_is_html_space (*text));
		} else if (c < 32 || c == 127) {
			markdown_inline_renderer_append_entity (renderer, c);
			text++;
		} else {
			gsize n = g_utf8_next_char (text) - text;

			if (markdown_text_ends_in_delimiter (renderer->out) && !markdown_char_is_whitespace (g_utf8_get_char (text)) && !markdown_char_is_punctuation (g_utf8_get_char (text))) {
				markdown_inline_renderer_append_entity (renderer, g_utf8_get_char (text));
			} else {
				if (strchr ("\\`*_[]<>|~", c) ||
				    (c == ';' && markdown_text_ends_in_entity_body (renderer->out)) ||
				    (strchr ("#-+=", c) && markdown_text_is_word_start (renderer->out, renderer->out->len)) ||
				    ((c == '.' || c == ')') && markdown_text_ends_in_ordered_marker (renderer->out)))
					markdown_inline_renderer_append_byte (renderer, '\\');

				markdown_inline_renderer_append (renderer, text, n);
			}

			text += n;
		}
	}
}

static guint
markdown_node_get_style (MarkdownNode *node)
{
	if (markdown_node_is_named (node, "b") || markdown_node_is_named (node, "strong"))
		return STRONG;

	if (markdown_node_is_named (node, "em") || markdown_node_is_named (node, "i") || markdown_node_is_named (node, "u"))
		return EMPH;

	if (markdown_node_is_named (node, "del") || markdown_node_is_named (node, "s") || markdown_node_is_named (node, "strike"))
		return STRIKE;

	return 0;
}

static gboolean
markdown_node_is_code (MarkdownNode *node)
{
	return markdown_node_is_named (node, "code") || markdown_node_is_named (node, "tt") || markdown_node_is_named (node, "kbd") || markdown_node_is_named (node, "samp");
}

static MarkdownNode *
markdown_node_next_after_subtree (MarkdownNode *node, MarkdownNode *root)
{
	while (node != root && !node->next)
		node = node->parent;

	return node == root ? NULL : node->next;
}

static gunichar
markdown_text_last_char (const char *start, const char *end)
{
	return end > start ? g_utf8_get_char (g_utf8_prev_char (end)) : '\n';
}

static gboolean
markdown_char_is_whitespace (gunichar c)
{
	return c == ATOMIC_SPACE || g_unichar_isspace (c);
}

static gboolean
markdown_char_is_punctuation (gunichar c)
{
	return (c < 128 && g_ascii_ispunct (c)) || g_unichar_ispunct (c);
}

static gboolean
markdown_delimiter_is_left_flanking (gunichar left, gunichar right)
{
	return !markdown_char_is_whitespace (right) && (!markdown_char_is_punctuation (right) || markdown_char_is_whitespace (left) || markdown_char_is_punctuation (left));
}

static gboolean
markdown_text_ends_in_marker (GString *text, const char *mark)
{
	gsize n = strlen (mark), i = text->len, j;

	while (i && text->str[i - 1] == *mark)
		i--;

	for (j = i; j && text->str[j - 1] == '\\'; j--)
		;

	return text->len - i == n + (i - j) % 2;
}

static void
markdown_inline_renderer_format_line (MarkdownInlineRenderer *renderer, guint kind, const char *inptr, const char *end, gunichar next, gboolean plain)
{
	const char *mark = kind == EMPH ? "_" : kind == STRONG ? "**" : "~~";
	const char *tail = end;
	gunichar last, c;

	/* Move HTML whitespace outside delimiters. NBSP and other Unicode
	 * whitespace are not collapsible, but still cannot flank a delimiter. */
	while (inptr < end && markdown_char_is_whitespace (g_utf8_get_char (inptr))) {
		const char *nextc = g_utf8_next_char (inptr);

		if (*inptr == ' ')
			markdown_inline_renderer_append_space (renderer);
		else
			markdown_inline_renderer_append (renderer, inptr, nextc - inptr);

		inptr = nextc;
	}

	if (inptr == end)
		return;

	while (markdown_char_is_whitespace (markdown_text_last_char (inptr, tail)))
		tail = g_utf8_prev_char (tail);

	last = markdown_text_last_char (renderer->out->str, renderer->out->str + renderer->out->len);

	/* Keep Unicode letters visible even in a plain-text editor. Where
	 * CommonMark cannot emphasize adjoining punctuation, put the literal
	 * punctuation outside the style rather than encoding the next letter.
	 * Never split a generated construct or character reference this way. */
	if (plain && !memchr (inptr, '&', tail - inptr)) {
		const char *nextc = inptr;

		if (!markdown_char_is_whitespace (last) && !markdown_char_is_punctuation (last) && markdown_char_is_punctuation (g_utf8_get_char (inptr))) {
			while (nextc < tail && (markdown_char_is_punctuation (g_utf8_get_char (nextc)) || markdown_char_is_whitespace (g_utf8_get_char (nextc))))
				nextc = g_utf8_next_char (nextc);

			markdown_inline_renderer_append (renderer, inptr, nextc - inptr);
			inptr = nextc;
			last = markdown_text_last_char (renderer->out->str, renderer->out->str + renderer->out->len);
		}

		if (tail == end && !markdown_char_is_whitespace (next) && !markdown_char_is_punctuation (next)) {
			while (tail > inptr && (markdown_char_is_punctuation (markdown_text_last_char (inptr, tail)) || markdown_char_is_whitespace (markdown_text_last_char (inptr, tail))))
				tail = g_utf8_prev_char (tail);
		}

		if (inptr == tail) {
			markdown_inline_renderer_append (renderer, inptr, end - inptr);
			return;
		}
	}

	c = g_utf8_get_char (inptr);
	if (tail < end)
		next = g_utf8_get_char (tail);

	if (!markdown_delimiter_is_left_flanking (last, c)) {
		gsize pos = g_utf8_prev_char (renderer->out->str + renderer->out->len) - renderer->out->str;

		g_string_truncate (renderer->out, pos);
		markdown_inline_renderer_append_entity (renderer, last);
		last = ';';
	}

	if (kind == EMPH && last != '*' && ((!markdown_char_is_whitespace (last) && !markdown_char_is_punctuation (last)) || (!markdown_char_is_whitespace (next) && !markdown_char_is_punctuation (next)) ||
					  (last == '_' && !markdown_text_ends_in_marker (renderer->out, "_"))))
		mark = "*";

	if (kind == STRONG && last == '*' && !markdown_text_ends_in_marker (renderer->out, "**"))
		mark = "__";

	if (last == '*' && !markdown_char_is_punctuation (c) && !markdown_char_is_whitespace (next) && !markdown_char_is_punctuation (next)) {
		gsize prev = kind == EMPH ? 2 : 1;

		if ((kind == EMPH || kind == STRONG) && renderer->out->len > prev &&
		    markdown_text_ends_in_marker (renderer->out, prev == 2 ? "**" : "*") &&
		    !markdown_char_is_punctuation (markdown_text_last_char (renderer->out->str, renderer->out->str + renderer->out->len - prev)))
			mark = kind == EMPH ? "*" : "**";
	}

	if (*mark && last == (gunichar) *mark && markdown_text_ends_in_marker (renderer->out, mark)) {
		g_string_truncate (renderer->out, renderer->out->len - strlen (mark));
	} else {
		markdown_inline_renderer_append_literal (renderer, mark);
	}

	markdown_inline_renderer_append (renderer, inptr, tail - inptr);
	markdown_inline_renderer_append_literal (renderer, mark);
	markdown_inline_renderer_append (renderer, tail, end - tail);
}

static gboolean
markdown_inline_renderer_has_usable_href (MarkdownInlineRenderer *renderer, const char *href)
{
	return renderer->state->links && href && *href && (!renderer->state->skip_fragments || href[0] != '#');
}

static void
markdown_inline_renderer_append_destination (MarkdownInlineRenderer *renderer, const char *inptr)
{
	static const char hex[] = "0123456789ABCDEF";

	for (; *inptr && !renderer->failed; inptr++) {
		guchar c = *inptr;

		if (c <= 32 || c == 127 || strchr ("<>\"\\|", c)) {
			char esc[] = { '%', hex[c >> 4], hex[c & 15] };

			markdown_inline_renderer_append (renderer, esc, sizeof (esc));
		} else if (c == '&' && markdown_text_starts_with_entity (inptr)) {
			markdown_inline_renderer_append_literal (renderer, "&amp;");
		} else {
			if (c == '(' || c == ')')
				markdown_inline_renderer_append_byte (renderer, '\\');

			markdown_inline_renderer_append_byte (renderer, c);
		}
	}
}

static void
markdown_inline_renderer_end_link (MarkdownInlineRenderer *renderer, const char *url, const char *title)
{
	markdown_inline_renderer_append_literal (renderer, "](");
	markdown_inline_renderer_append_destination (renderer, url);

	if (title && *title) {
		markdown_inline_renderer_append_literal (renderer, "\001\"");

		for (; *title && !renderer->failed; title++) {
			guchar c = *title;

			if (c == ' ') {
				markdown_inline_renderer_append_byte (renderer, ATOMIC_SPACE);
			} else if (c < 32 || c == 127) {
				markdown_inline_renderer_append_entity (renderer, c);
			} else if (c == '&' && markdown_text_starts_with_entity (title)) {
				markdown_inline_renderer_append_literal (renderer, "&amp;");
			} else {
				if (strchr ("\\\"<>", c))
					markdown_inline_renderer_append_byte (renderer, '\\');
				markdown_inline_renderer_append_byte (renderer, c);
			}
		}

		markdown_inline_renderer_append_byte (renderer, '"');
	}

	markdown_inline_renderer_append_byte (renderer, ')');
}

static gboolean
markdown_url_is_autolink (const char *url)
{
	const char *inptr = url;

	if (!g_ascii_isalpha (*inptr++))
		return FALSE;

	while (g_ascii_isalnum (*inptr) || *inptr == '+' || *inptr == '-' || *inptr == '.')
		inptr++;

	if (*inptr != ':' || inptr - url < 2 || inptr - url > 32)
		return FALSE;

	for (inptr++; *inptr; inptr++) {
		if ((guchar) *inptr <= 32 || *inptr == 127 || strchr ("<>\\\"|", *inptr))
			return FALSE;
	}

	return TRUE;
}

static gboolean
markdown_text_is_email_address (const char *text)
{
	const char *start = text;
	const char *inptr = text;

	while (*inptr && (g_ascii_isalnum (*inptr) || strchr (".!#$%&'*+/=?^_`{|}~-", *inptr)))
		inptr++;

	if (inptr == start || *inptr++ != '@')
		return FALSE;

	for (;;) {
		start = inptr;

		while (g_ascii_isalnum (*inptr) || *inptr == '-')
			inptr++;

		if (inptr == start || inptr - start > 63 || *start == '-' || inptr[-1] == '-')
			return FALSE;

		if (*inptr != '.')
			return *inptr == '\0';

		inptr++;
	}
}

static void
markdown_inline_renderer_append_atom (MarkdownInlineRenderer *renderer, const char *atom, const char *end)
{
	const char *inptr;

	for (inptr = atom; inptr < end && !renderer->failed; inptr++) {
		if (*inptr == ' ' || *inptr == '\n') {
			markdown_inline_renderer_append (renderer, atom, inptr - atom);
			markdown_inline_renderer_append_byte (renderer, ATOMIC_SPACE);
			atom = inptr + 1;
		}
	}

	markdown_inline_renderer_append (renderer, atom, end - atom);
}

static void
markdown_inline_renderer_render_image (MarkdownInlineRenderer *renderer, MarkdownNode *n)
{
	const char *src = markdown_node_get_attribute (n, "src");
	const char *alt = markdown_node_get_attribute (n, "alt");
	gsize pos;

	if (renderer->state->images == GMIME_MARKDOWN_IMAGE_OMIT)
		return;

	if (renderer->state->images == GMIME_MARKDOWN_IMAGE_ALT || !src || !*src) {
		if (alt)
			markdown_inline_renderer_append_text (renderer, alt);
		return;
	}

	markdown_inline_renderer_append_literal (renderer, "![");
	pos = renderer->out->len;

	if (alt)
		markdown_inline_renderer_append_text (renderer, alt);

	for (; pos < renderer->out->len; pos++) {
		if (renderer->out->str[pos] == ' ')
			renderer->out->str[pos] = ATOMIC_SPACE;
	}

	markdown_inline_renderer_end_link (renderer, src, markdown_node_get_attribute (n, "title"));
}

static void
markdown_inline_renderer_render_code (MarkdownInlineRenderer *renderer, MarkdownNode *root)
{
	gboolean nonspace = FALSE, cr = FALSE, pad;
	GString *parent = renderer->out, *buf;
	gsize run = 0, longest = 0, i;
	MarkdownNode *n;

	renderer->out = buf = g_string_new (NULL);

	for (n = root->first; n && !renderer->failed; n = n->first ? n->first : markdown_node_next_after_subtree (n, root)) {
		const char *p = n->text;

		if (n->name && !markdown_node_is_named (n, "br"))
			continue;

		if (n->name)
			p = "\n";

		while (*p && !renderer->failed) {
			char c = *p++;

			if (c == '\n' && cr) {
				cr = FALSE;
				continue;
			}

			cr = c == '\r';

			if (c == '\r' || c == '\n' || c == ' ')
				markdown_inline_renderer_append_byte (renderer, ATOMIC_SPACE);
			else if (c == ATOMIC_SPACE)
				markdown_inline_renderer_append_literal (renderer, "\\x01");
			else
				markdown_inline_renderer_append_byte (renderer, c);

			if (c == '`') {
				run++;
				longest = MAX (longest, run);
			} else {
				run = 0;
			}

			nonspace |= c != ' ' && c != '\r' && c != '\n';
		}
	}

	renderer->out = parent;

	if (buf->len) {
		/* Adjacent code spans have no delimiter boundary in CommonMark:
		 * their touching backtick runs would become one literal run. */
		if (renderer->out->len && renderer->out->str[renderer->out->len - 1] == '`')
			markdown_inline_renderer_append_space (renderer);

		pad = buf->str[0] == '`' || buf->str[buf->len - 1] == '`' ||
			(nonspace && buf->str[0] == ATOMIC_SPACE && buf->str[buf->len - 1] == ATOMIC_SPACE);

		for (i = 0; i <= longest && !renderer->failed; i++)
			markdown_inline_renderer_append_byte (renderer, '`');

		if (pad)
			markdown_inline_renderer_append_byte (renderer, ATOMIC_SPACE);

		markdown_inline_renderer_append (renderer, buf->str, buf->len);

		if (pad)
			markdown_inline_renderer_append_byte (renderer, ATOMIC_SPACE);

		for (i = 0; i <= longest && !renderer->failed; i++)
			markdown_inline_renderer_append_byte (renderer, '`');
	}

	g_string_free (buf, TRUE);
}

static gboolean
markdown_inline_renderer_enter_node (MarkdownInlineRenderer *renderer, MarkdownNode *n)
{
	guint kind;

	if (!n->name) {
		markdown_inline_renderer_append_text (renderer, n->text);
		return FALSE;
	}

	if (markdown_node_is_named (n, "br")) {
		if (renderer->active & LINK)
			markdown_inline_renderer_append_space (renderer);
		else
			markdown_inline_renderer_append_byte (renderer, '\n');
		return FALSE;
	}

	if (markdown_node_is_code (n)) {
		markdown_inline_renderer_render_code (renderer, n);
		return FALSE;
	}

	if (markdown_node_is_named (n, "img")) {
		markdown_inline_renderer_render_image (renderer, n);
		return FALSE;
	}

	if (markdown_node_is_named (n, "q")) {
		markdown_inline_renderer_append_byte (renderer, '"');
		return TRUE;
	}

	kind = markdown_node_get_style (n);

	if (markdown_node_is_named (n, "a") && !(renderer->active & LINK)) {
		const char *href = markdown_node_get_attribute (n, "href"), *title = markdown_node_get_attribute (n, "title");

		if (markdown_inline_renderer_has_usable_href (renderer, href)) {
			const char *label = !n->first ? href :
				n->first == n->last && !n->first->name ? n->first->text : NULL;

			if (label && (!title || !*title) && markdown_url_is_autolink (href) &&
			    (!strcmp (label, href) ||
			     (!g_ascii_strncasecmp (href, "mailto:", 7) && !strcmp (label, href + 7) &&
			      markdown_text_is_email_address (label)))) {
				markdown_inline_renderer_append_byte (renderer, '<');
				markdown_inline_renderer_append_literal (renderer, label);
				markdown_inline_renderer_append_byte (renderer, '>');
				return FALSE;
			}

			kind = LINK;
		}
	}

	if (kind && !(renderer->active & kind)) {
		MarkdownCapture *capture = &renderer->stack[renderer->depth++];

		capture->parent = renderer->out;
		capture->node = n;
		capture->kind = kind;

		renderer->out = g_string_new (NULL);
		renderer->active |= kind;
	}

	return TRUE;
}

static void
markdown_inline_renderer_leave_node (MarkdownInlineRenderer *renderer, MarkdownNode *n)
{
	if (renderer->depth && renderer->stack[renderer->depth - 1].node == n) {
		MarkdownCapture *capture = &renderer->stack[--renderer->depth];
		GString *buf = renderer->out;
		const char *p = buf->str, *end = p + buf->len;
		renderer->out = capture->parent;
		renderer->active &= ~capture->kind;

		if (capture->kind == LINK) {
			const char *url = markdown_node_get_attribute (n, "href");
			gboolean trailing = end > p && end[-1] == ' ';

			if (*p == ' ') {
				markdown_inline_renderer_append_space (renderer);
				p++;
			}

			if (end > p && trailing)
				end--;

			/* A literal exclamation followed by a generated link must
			 * not turn the link into an image. */
			if (renderer->out->len && renderer->out->str[renderer->out->len - 1] == '!') {
				g_string_truncate (renderer->out, renderer->out->len - 1);
				markdown_inline_renderer_append_literal (renderer, "\\!");
			}

			markdown_inline_renderer_append_byte (renderer, '[');

			if (p == end) {
				gsize pos = renderer->out->len;

				markdown_inline_renderer_append_text (renderer, url);

				for (; pos < renderer->out->len; pos++) {
					if (renderer->out->str[pos] == ' ')
						renderer->out->str[pos] = ATOMIC_SPACE;
				}
			} else {
				markdown_inline_renderer_append_atom (renderer, p, end);
			}

			markdown_inline_renderer_end_link (renderer, url, markdown_node_get_attribute (n, "title"));

			if (trailing)
				markdown_inline_renderer_append_space (renderer);
		} else {
			while (p < end && !renderer->failed) {
				const char *lf = memchr (p, '\n', end - p);
				gunichar next = !lf && n->next && n->next->text && *n->next->text ?
					g_utf8_get_char (n->next->text) : '\n';

				markdown_inline_renderer_format_line (renderer, capture->kind, p, lf ? lf : end, next,
					     n->first && n->first == n->last && !n->first->name);

				if (!lf)
					break;

				markdown_inline_renderer_append_byte (renderer, '\n');
				p = lf + 1;
			}
		}

		g_string_free (buf, TRUE);
	} else if (markdown_node_is_named (n, "q")) {
		markdown_inline_renderer_append_byte (renderer, '"');
	} else if (markdown_node_is_named (n, "abbr")) {
		const char *title = markdown_node_get_attribute (n, "title");

		if (title && *title) {
			markdown_inline_renderer_append_space (renderer);
			markdown_inline_renderer_append_byte (renderer, '(');
			markdown_inline_renderer_append_text (renderer, title);
			markdown_inline_renderer_append_byte (renderer, ')');
		}
	}
}

gboolean
markdown_inline_renderer_render_node (MarkdownState *state, MarkdownNode *node, GString *out)
{
	MarkdownInlineRenderer renderer = { 0 };
	MarkdownNode *n = node;

	renderer.state = state;
	renderer.out = out;

	/* The final writer counts scalars, after edge whitespace is removed.
	 * Avoid repeatedly rescanning the accumulated paragraph for each child. */
	renderer.cap = state->output_limit <= (G_MAXSSIZE - 16) / 4 ? state->output_limit * 4 + 16 : G_MAXSSIZE;

	while (n && !renderer.failed) {
		if (markdown_inline_renderer_enter_node (&renderer, n) && n->first) {
			n = n->first;
			continue;
		}

		for (;;) {
			markdown_inline_renderer_leave_node (&renderer, n);

			if (n == node || renderer.failed) {
				n = NULL;
				break;
			}

			if (n->next) {
				n = n->next;
				break;
			}

			n = n->parent;
		}
	}

	while (renderer.depth) {
		g_string_free (renderer.out, TRUE);
		renderer.out = renderer.stack[--renderer.depth].parent;
	}

	return !renderer.failed;
}
