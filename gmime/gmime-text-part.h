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


#ifndef __GMIME_TEXT_PART_H__
#define __GMIME_TEXT_PART_H__

#include <gmime/gmime-part.h>

G_BEGIN_DECLS

#define GMIME_TYPE_TEXT_PART            (g_mime_text_part_get_type ())


/**
 * GMimeTextFormat:
 * @GMIME_TEXT_FORMAT_PLAIN: Plain text.
 * @GMIME_TEXT_FORMAT_TEXT: An alias for plain text.
 * @GMIME_TEXT_FORMAT_FLOWED: Flowed text.
 * @GMIME_TEXT_FORMAT_HTML: HTML.
 * @GMIME_TEXT_FORMAT_ENRICHED: Enriched text.
 * @GMIME_TEXT_FORMAT_COMPRESSED_RICH_TEXT: Compressed rich text.
 * @GMIME_TEXT_FORMAT_RICH_TEXT: Rich text (RTF).
 * @GMIME_TEXT_FORMAT_MARKDOWN: Markdown (text/markdown).
 *
 * Text formats.
 **/
typedef enum {
	GMIME_TEXT_FORMAT_PLAIN,
	GMIME_TEXT_FORMAT_TEXT = GMIME_TEXT_FORMAT_PLAIN,
	GMIME_TEXT_FORMAT_FLOWED,
	GMIME_TEXT_FORMAT_HTML,
	GMIME_TEXT_FORMAT_ENRICHED,
	GMIME_TEXT_FORMAT_COMPRESSED_RICH_TEXT,
	GMIME_TEXT_FORMAT_RICH_TEXT,
	GMIME_TEXT_FORMAT_MARKDOWN
} GMimeTextFormat;

/**
 * GMimeTextEncodingConfidence:
 * @GMIME_TEXT_ENCODING_CONFIDENCE_UNDEFINED: No encoding was detected.
 * @GMIME_TEXT_ENCODING_CONFIDENCE_TENTATIVE: An encoding was tentatively detected.
 * @GMIME_TEXT_ENCODING_CONFIDENCE_CERTAIN: An explicit charset or BOM was found.
 * @GMIME_TEXT_ENCODING_CONFIDENCE_IRRELEVANT: The part has no content.
 *
 * Confidence in a detected text encoding, not a statistical probability.
 * HTML meta declarations give tentative confidence.
 **/
typedef enum {
	GMIME_TEXT_ENCODING_CONFIDENCE_UNDEFINED,
	GMIME_TEXT_ENCODING_CONFIDENCE_TENTATIVE,
	GMIME_TEXT_ENCODING_CONFIDENCE_CERTAIN,
	GMIME_TEXT_ENCODING_CONFIDENCE_IRRELEVANT
} GMimeTextEncodingConfidence;

/**
 * GMimeTextPart:
 *
 * A text MIME part object.
 **/
G_DECLARE_DERIVABLE_TYPE (GMimeTextPart, g_mime_text_part, GMIME, TEXT_PART, GMimePart)

struct _GMimeTextPartClass {
	GMimePartClass parent_class;
};


/* constructors */
GMimeTextPart *g_mime_text_part_new (void);
GMimeTextPart *g_mime_text_part_new_with_subtype (const char *subtype);
GMimeTextPart *g_mime_text_part_new_with_format (GMimeTextFormat format);

GMimeTextFormat g_mime_text_part_get_format (GMimeTextPart *mime_part);
gboolean g_mime_text_part_is_plain (GMimeTextPart *mime_part);
gboolean g_mime_text_part_is_flowed (GMimeTextPart *mime_part);
gboolean g_mime_text_part_is_html (GMimeTextPart *mime_part);
gboolean g_mime_text_part_is_markdown (GMimeTextPart *mime_part);
gboolean g_mime_text_part_is_enriched (GMimeTextPart *mime_part);
gboolean g_mime_text_part_is_rich_text (GMimeTextPart *mime_part);

void g_mime_text_part_set_charset (GMimeTextPart *mime_part, const char *charset);
const char *g_mime_text_part_get_charset (GMimeTextPart *mime_part);

gboolean g_mime_text_part_try_detect_encoding (GMimeTextPart *mime_part, char **charset,
					      GMimeTextEncodingConfidence *confidence, GError **error);

void g_mime_text_part_set_text (GMimeTextPart *mime_part, const char *text);
gboolean g_mime_text_part_set_text_with_charset (GMimeTextPart *mime_part, const char *charset,
					       const char *text, GError **error);
char *g_mime_text_part_get_text (GMimeTextPart *mime_part);
char *g_mime_text_part_get_text_with_charset (GMimeTextPart *mime_part, const char *charset, GError **error);
char *g_mime_text_part_get_text_with_encoding (GMimeTextPart *mime_part, char **used_charset, GError **error);

G_END_DECLS

#endif /* __GMIME_TEXT_PART_H__ */
