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

#ifndef __GMIME_HTML_TO_MARKDOWN_H__
#define __GMIME_HTML_TO_MARKDOWN_H__

#include <gmime/gmime-text-converter.h>

G_BEGIN_DECLS

/**
 * GMimeMarkdownImageMode:
 * @GMIME_MARKDOWN_IMAGE_MARKDOWN: Emit a Markdown image (the default).
 * @GMIME_MARKDOWN_IMAGE_ALT: Keep only the alternative text.
 * @GMIME_MARKDOWN_IMAGE_OMIT: Omit the image and its alternative text.
 *
 * Selects how HTML images appear in the Markdown output.
 **/
typedef enum {
	GMIME_MARKDOWN_IMAGE_MARKDOWN,
	GMIME_MARKDOWN_IMAGE_ALT,
	GMIME_MARKDOWN_IMAGE_OMIT
} GMimeMarkdownImageMode;

/**
 * GMimeMarkdownHardBreak:
 * @GMIME_MARKDOWN_HARD_BREAK_BACKSLASH: Emit a backslash before LF (the default).
 * @GMIME_MARKDOWN_HARD_BREAK_TWO_SPACES: Emit two spaces before LF.
 *
 * Selects the Markdown syntax for explicit HTML line breaks.
 **/
typedef enum {
	GMIME_MARKDOWN_HARD_BREAK_BACKSLASH,
	GMIME_MARKDOWN_HARD_BREAK_TWO_SPACES
} GMimeMarkdownHardBreak;

#define GMIME_TYPE_HTML_TO_MARKDOWN (g_mime_html_to_markdown_get_type ())

/**
 * GMimeHtmlToMarkdown:
 *
 * Renders HTML as Markdown with GFM tables and strikethrough. Link and
 * image destinations are untrusted data; conversion never fetches them.
 **/
G_DECLARE_FINAL_TYPE (GMimeHtmlToMarkdown, g_mime_html_to_markdown, GMIME, HTML_TO_MARKDOWN, GMimeTextConverter)

GMimeHtmlToMarkdown *g_mime_html_to_markdown_new (void);

guint g_mime_html_to_markdown_get_max_line_length (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_max_line_length (GMimeHtmlToMarkdown *converter, guint value);

gboolean g_mime_html_to_markdown_get_output_link_urls (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_output_link_urls (GMimeHtmlToMarkdown *converter, gboolean value);

GMimeMarkdownImageMode g_mime_html_to_markdown_get_image_mode (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_image_mode (GMimeHtmlToMarkdown *converter, GMimeMarkdownImageMode value);

gboolean g_mime_html_to_markdown_get_skip_fragment_links (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_skip_fragment_links (GMimeHtmlToMarkdown *converter, gboolean value);

GMimeMarkdownHardBreak g_mime_html_to_markdown_get_hard_break (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_hard_break (GMimeHtmlToMarkdown *converter, GMimeMarkdownHardBreak value);

guint g_mime_html_to_markdown_get_max_element_depth (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_max_element_depth (GMimeHtmlToMarkdown *converter, guint value);

gsize g_mime_html_to_markdown_get_max_input_length (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_max_input_length (GMimeHtmlToMarkdown *converter, gsize value);

gsize g_mime_html_to_markdown_get_max_output_length (GMimeHtmlToMarkdown *converter);
void g_mime_html_to_markdown_set_max_output_length (GMimeHtmlToMarkdown *converter, gsize value);

G_END_DECLS

#endif
