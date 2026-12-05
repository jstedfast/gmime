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

#include "gmime-internal.h"
#include "gmime-dkim-private.h"
#include "gmime-unobtrusive-private.h"

#define MAX_PAYLOAD (64U * 1024 * 1024)
#define MAX_SIG_FIELD (1024U * 1024)

/* Reconstruct an unfolded Sig field for the DKIM tag-list parser, leaving
 * whitespace within b= for the Base64 decoder (draft-03 section 4.2). */
static char *
unfold_sig_field (GBytes *bytes)
{
	gsize len, i;
	const guint8 *inptr = g_bytes_get_data (bytes, &len);
	GString *text;

	if (!len || len > MAX_SIG_FIELD)
		return NULL;

	text = g_string_sized_new (len + 4);
	g_string_append (text, "Sig:");

	for (i = 0; i < len; i++) {
		if (inptr[i] == '\r' && i + 1 < len && inptr[i + 1] == '\n')
			i++;

		if (inptr[i] == '\n') {
			if (i + 1 == len)
				break;

			if (inptr[i + 1] == ' ' || inptr[i + 1] == '\t')
				continue;
		} else if ((inptr[i] >= 32 && inptr[i] < 127) || inptr[i] == '\t') {
			g_string_append_c (text, inptr[i]);
			continue;
		}

		g_string_free (text, TRUE);
		return NULL;
	}

	return g_string_free (text, FALSE);
}

/* Extract the mechanism and detached signature from one field (draft-03
 * sections 4.2 and 6.2). Do not interpret the signature bytes here. */
GBytes *
_g_mime_uosig_decode (GBytes *raw_value, char *type, GError **error)
{
	char *field = unfold_sig_field (raw_value);
	const char *mechanism, *encoded;
	GBytes *signature = NULL;
	GHashTable *tags;

	/* FIXME(draft-03): Should Sig use DKIM tag=value syntax (RFC 6376
	 * section 3.2) or MIME parameter syntax (RFC 2045 section 5.1)?
	 * Section 4.2's wording about folding b resembles DKIM section 3.5,
	 * suggesting DKIM, but it does not say which grammar to use.
	 *
	 * Under MIME, T="p" means t=p; under DKIM, T is a different tag and
	 * quotes are literal. Conversely, DKIM accepts bare b=/w==, but
	 * MIME requires quotes around /w==. Please identify the grammar and
	 * any exceptions so verifiers agree on whether to use the signature.
	 * For now GMime uses DKIM tag lists, including duplicate rejection. */
	if (field) {
		tags = _g_mime_dkim_parse_tags (field, NULL);
		g_free (field);

		if (tags) {
			mechanism = g_hash_table_lookup (tags, "t");
			encoded = g_hash_table_lookup (tags, "b");

			if (mechanism && mechanism[0] && !mechanism[1] && encoded)
				signature = _g_mime_dkim_decode_base64 (encoded);

			if (signature)
				*type = mechanism[0];

			g_hash_table_unref (tags);
		}
	}

	if (!signature)
		g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR, "Malformed unobtrusive Sig field.");

	return signature;
}

/* Exclude the leading Sig block (draft-03 section 6.2), then canonicalize
 * the protected headers and body without decoding MIME content (section 5.5). */
GBytes *
_g_mime_uosig_payload (GMimeEntity *part, GError **error)
{
	GMimeFormatOptions *options = _g_mime_format_options_clone (NULL, FALSE);
	GMimeStream *stream = g_mime_stream_mem_new ();
	GByteArray *wire = g_mime_stream_mem_get_byte_array ((GMimeStreamMem *) stream);
	GMimeHeaderList *headers = g_mime_entity_get_header_list (part);
	gsize pos = 0, start = 0, body, end, span, i, extra = 0;
	gboolean leading = TRUE, skip = FALSE;
	GBytes *payload = NULL;
	GByteArray *canonical;
	int count = 0;

	/* Serialize the child, not the wrapper: RFC 2046 assigns the framing
	 * newline to the outer delimiter. Never mutate the child's header list. */
	g_mime_format_options_set_newline_format (options, GMIME_NEWLINE_FORMAT_DOS);
	g_mime_format_options_set_ensure_newline (options, FALSE);
	g_mime_stream_set_bounds (stream, 0, MAX_PAYLOAD);

	if (_g_mime_writer_write_for_signature (part, options, stream, NULL, error) < 0)
		goto done;

	while (pos < wire->len) {
		const guint8 *line = wire->data + pos;
		const guint8 *lf = memchr (line, '\n', wire->len - pos);
		gsize len;

		if (!lf)
			break;

		len = lf - line;
		if (len && line[len - 1] == '\r')
			len--;

		pos = lf - wire->data + 1;
		if (!len)
			goto found_separator;

		if (*line != ' ' && *line != '\t') {
			GMimeHeader *header;

			if (count >= g_mime_header_list_get_count (headers))
				break;

			header = g_mime_header_list_get_header_at (headers, count++);
			skip = len >= 4 && !g_ascii_strncasecmp ((const char *) line, "Sig:", 4);

			if (skip != (g_ascii_strcasecmp (g_mime_header_get_name (header), "Sig") == 0) || (skip && !leading))
				break;

			leading = skip;
		}

		if (skip)
			start = pos;
	}

	g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR, "Invalid protected header section.");
	goto done;

found_separator:
	if (count != g_mime_header_list_get_count (headers)) {
		g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR, "Ambiguous protected header section.");
		goto done;
	}

	body = pos;
	end = wire->len;

	/* FIXME(draft-03): I read section 5.5 as a body-only rule: keep the
	 * headers and separator, and map both "hello" and "hello\r\n\r\n"
	 * to "hello\r\n". An empty body contributes two octets; the entire
	 * signed part is not just two octets. The outer delimiter's CRLF is
	 * framing, not a body terminator (section 6.2).
	 *
	 * Is lossless conversion limited to multipart/signed parts already in
	 * canonical form, or should an absent final newline stay absent? The
	 * no-final-newline vector verifies over "hello", not "hello\r\n".
	 * 
	 * I favor the body-only rule and documenting that conversion limit:
	 * it tolerates changed trailing empty lines and gives verifiers one
	 * byte sequence to check, without retrying a second interpretation. */
	while (end > body && wire->data[end - 1] == '\n') {
		end--;

		if (end > body && wire->data[end - 1] == '\r')
			end--;
	}

	for (i = start; i < end; i++) {
		if (wire->data[i] == '\n' && (i == start || wire->data[i - 1] != '\r'))
			extra++;
	}

	if (end - start + extra + 2 > MAX_PAYLOAD) {
		g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_INVALID_OPERATION, "Canonical payload exceeds 64 MiB.");
		goto done;
	}

	canonical = g_byte_array_sized_new (end - start + extra + 2);
	span = start;

	for (i = start; extra && i < end; i++) {
		if (wire->data[i] == '\n' && (i == start || wire->data[i - 1] != '\r')) {
			g_byte_array_append (canonical, wire->data + span, i - span);
			g_byte_array_append (canonical, (const guint8 *) "\r", 1);
			span = i;
			extra--;
		}
	}

	g_byte_array_append (canonical, wire->data + span, end - span);
	g_byte_array_append (canonical, (const guint8 *) "\r\n", 2);
	payload = g_byte_array_free_to_bytes (canonical);

done:
	g_object_unref (stream);
	g_mime_format_options_unref (options);

	return payload;
}
