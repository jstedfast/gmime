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

#ifdef ENABLE_CRYPTO

#include <string.h>
#include "gmime-gpgme.h"
#include "gmime-internal.h"
#include "gmime-object-private.h"
#include "gmime-unobtrusive-private.h"

#define MAX_CONTEXTS 32
#define MAX_FIELD (64U * 1024)
#define MAX_SIGS (1024U * 1024)
#define MAX_COPY (16U * 1024 * 1024)

typedef struct {
	GMimeFormatOptions *format;
	GMimeHeaderList *outer;
	gsize remaining;
	guint parts, fields;
} SigningCopy;

/* Report a composition failure rather than return a partially signed
 * message from the draft-03 section 5.2 operation. */
static gboolean
reject (GError **error, const char *reason)
{
	g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_INVALID_OPERATION, reason);
	return FALSE;
}

/* Check the physical lines that will be signed for draft-03 section 5.4
 * transport hazards, including trailing whitespace and mbox From lines. */
static gboolean
transport_safe (const guint8 *inptr, gsize n)
{
	gsize i, col = 0;

	for (i = 0; i < n; i++) {
		if (!col && n - i >= 5 && !memcmp (inptr + i, "From ", 5))
			return FALSE;

		if (inptr[i] == '\r' && i + 1 < n && inptr[i + 1] == '\n')
			continue;

		if (inptr[i] == '\n') {
			gsize end = i && inptr[i - 1] == '\r' ? i - 1 : i;

			if (col && (inptr[end - 1] == ' ' || inptr[end - 1] == '\t'))
				return FALSE;

			col = 0;
		} else if (++col > 998 || (inptr[i] < 32 && inptr[i] != '\t') || inptr[i] >= 127) {
			return FALSE;
		}
	}

	return !col || (inptr[n - 1] != ' ' && inptr[n - 1] != '\t');
}

/* Require one well-framed RFC 5322 section 2.2 field before copying it
 * into the protected headers. */
static gboolean
valid_field (GMimeHeader *h, GBytes *value)
{
	gsize i, n, name_len = strlen (h->name);
	const guint8 *inptr;

	if (h->invalid || !name_len || name_len >= 998 || name_len != g_bytes_get_size (h->raw_name) ||
	    memcmp (h->name, g_bytes_get_data (h->raw_name, NULL), name_len))
		return FALSE;

	for (i = 0; i < name_len; i++) {
		if ((guchar) h->name[i] <= 32 || (guchar) h->name[i] >= 127 || h->name[i] == ':')
			return FALSE;
	}

	inptr = g_bytes_get_data (value, &n);
	if (!n || inptr[n - 1] != '\n')
		return FALSE;

	for (i = 0; i < n; i++) {
		if (inptr[i] == '\n' && i + 1 < n && inptr[i + 1] != ' ' && inptr[i + 1] != '\t')
			return FALSE;

		if (!inptr[i] || (inptr[i] == '\r' && (i + 1 == n || inptr[i + 1] != '\n')))
			return FALSE;
	}

	return TRUE;
}

/* Check RFC 2045 sections 6.7 and 6.8 before handing input to a tolerant MIME
 * decoder. In particular, passing corrupt Base64 through as "already safe"
 * would permit arbitrary MIME delimiter lines in the supposedly encoded body. */
static gboolean
valid_encoding (GMimeContentEncoding encoding, const guint8 *inptr, gsize n)
{
	gsize i, symbols = 0, padding = 0;

	if (encoding == GMIME_CONTENT_ENCODING_BASE64) {
		for (i = 0; i < n; i++) {
			if (inptr[i] == ' ' || inptr[i] == '\t' || inptr[i] == '\r' || inptr[i] == '\n')
				continue;

			if (inptr[i] == '=') {
				if (++padding > 2)
					return FALSE;
			} else if (padding || !(g_ascii_isalnum (inptr[i]) || inptr[i] == '+' || inptr[i] == '/')) {
				return FALSE;
			}

			symbols++;
		}

		return !(symbols % 4);
	}

	if (encoding == GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE) {
		for (i = 0; i < n; i++) {
			if (inptr[i] == '=') {
				if (++i == n)
					return FALSE;

				if (inptr[i] != '\n' && inptr[i] != '\r') {
					if (!g_ascii_isxdigit (inptr[i]) || ++i == n || !g_ascii_isxdigit (inptr[i]))
						return FALSE;
					continue;
				}
			}

			if (inptr[i] == '\r') {
				if (++i == n || inptr[i] != '\n')
					return FALSE;
			} else if ((inptr[i] < 32 && inptr[i] != '\n' && inptr[i] != '\t') || inptr[i] >= 127) {
				return FALSE;
			}
		}

		return TRUE;
	}

	return encoding >= GMIME_CONTENT_ENCODING_UNSPECIFIED && encoding <= GMIME_CONTENT_ENCODING_BINARY;
}

/* Copy the intended outgoing headers into the protected part and wrapper
 * (draft-03 section 5.2), respecting Bcc omission (RFC 9788 section 5.1). */
static gboolean
copy_headers (SigningCopy *state, GMimeEntity *source, GMimeEntity *target, gboolean top, GError **error)
{
	GMimeHeaderList *src = g_mime_entity_get_header_list (source);
	GMimeHeaderList *dest = g_mime_entity_get_header_list (target);
	int i;

	for (i = 0; i < g_mime_header_list_get_count (src); i++) {
		GMimeHeader *h = g_mime_header_list_get_header_at (src, i), *copy;
		const char *name = h->name;
		gboolean structural = !g_ascii_strncasecmp (name, "Content-", 8) ||
			h->id == GMIME_HEADER_MIME_VERSION;
		gboolean blind = top && (h->id == GMIME_HEADER_BCC || h->id == GMIME_HEADER_RESENT_BCC);
		GBytes *value;
		gsize n;

		if (++state->fields > 8192 || h->invalid)
			return reject (error, "Too many headers or invalid MIME header.");

		if (!h->raw_value)
			continue; /* Unset composer placeholder. */

		if (g_bytes_get_size (h->raw_value) > MAX_FIELD)
			return reject (error, "Header exceeds signing limit.");

		if (!valid_field (h, h->raw_value))
			return reject (error, "Malformed header in signing input.");

		if (top && !g_ascii_strcasecmp (name, "Sig"))
			continue;

		if (top && g_mime_format_options_is_hidden_header (state->format, name)) {
			if (structural || h->id == GMIME_HEADER_FROM)
				return reject (error, "Cannot hide a structural or required header.");
			continue;
		}

		if (blind) {
			const guint8 *inptr = g_bytes_get_data (h->raw_value, &n);
			gsize j;

			for (j = 0; j < n; j++) {
				if (!strchr (" \t\r\n", inptr[j]))
					return reject (error, "Explicitly hide nonempty Bcc and Resent-Bcc fields.");
			}
		}

		if (structural && g_mime_header_list_contains (dest, name))
			return reject (error, "Ambiguous duplicate MIME structural header.");

		if (blind)
			value = g_bytes_new_static ("\r\n", 2);
		else if (h->id == GMIME_HEADER_FROM)
			value = g_bytes_ref (h->raw_value); /* Do not repair the sender before checking eligibility. */
		else if (!(value = _g_mime_header_get_formatted_value (h, state->format, error)))
			return FALSE;

		n = g_bytes_get_size (value) + strlen (name) + 1;
		if (!valid_field (h, value) || n > MAX_FIELD || n > state->remaining) {
			g_bytes_unref (value);
			return reject (error, "Invalid or oversized formatted header.");
		}

		state->remaining -= n;

		copy = g_mime_header_clone (h);

		if (!g_mime_header_set_raw_value (copy, value, error)) {
			g_bytes_unref (value);
			g_object_unref (copy);
			return FALSE;
		}

		g_bytes_unref (value);
		g_mime_header_list_add (dest, copy);

		if (top && !structural) {
			GMimeHeader *outer = g_mime_header_clone (copy);

			g_mime_header_list_add (state->outer, outer);
			g_object_unref (outer);
		}

		g_object_unref (copy);
	}

	return TRUE;
}

/* Prepare a leaf for transit (draft-03 section 5.4) using an independent
 * view so copying its content does not rewind the caller's stream. */
static gboolean
copy_leaf (SigningCopy *state, GMimePart *source, GMimePart *dest, GError **error)
{
	GMimeContent *content = g_mime_part_get_content (source), *copy;
	GMimeStream *backing, *reader, *store = g_mime_stream_mem_new ();
	GMimeContentEncoding stored = GMIME_CONTENT_ENCODING_UNSPECIFIED;
	GByteArray *bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (store));
	gboolean text = g_mime_content_type_is_type (g_mime_entity_get_content_type (GMIME_ENTITY (dest)), "text", "*");
	gboolean ok = FALSE;
	gint64 start, end;

	if (content) {
		if (G_OBJECT_TYPE (content) != GMIME_TYPE_CONTENT || !(backing = g_mime_content_get_stream (content))) {
			reject (error, "Cannot snapshot this MIME content.");
			goto done;
		}

		stored = g_mime_content_get_encoding (content);
		g_mime_stream_get_bounds (backing, &start, &end);

		if (!(reader = g_mime_stream_substream (backing, start, end, NULL, error)))
			goto done;

		g_mime_stream_set_bounds (store, 0, state->remaining + 1);
		end = g_mime_stream_write_to_stream (reader, store, NULL, error);
		g_object_unref (reader);

		if (end < 0)
			goto done;

		if (bytes->len > state->remaining) {
			reject (error, "MIME content exceeds signing copy limit.");
			goto done;
		}

		state->remaining -= bytes->len;
		g_mime_stream_set_bounds (store, 0, bytes->len);
	}

	if (!valid_encoding (stored, bytes->data, bytes->len)) {
		reject (error, "Unsupported or malformed stored transfer encoding.");
		goto done;
	}

	copy = g_mime_content_new_with_stream (store, stored);
	g_mime_part_set_content (dest, copy);
	g_object_unref (copy);

	/* A canonical trailing CRLF cannot add/remove decoded text in Base64.
	 * Try QP for text with an already stable line ending; fall back if its
	 * physical output still has From lines, padding or other unsafe bytes. */
	if (text && stored <= GMIME_CONTENT_ENCODING_BINARY && bytes->len >= 3 &&
	    bytes->data[bytes->len - 1] == '\n' && bytes->data[bytes->len - 2] == '\r' &&
	    bytes->data[bytes->len - 3] != '\n') {
		GMimeStream *test = g_mime_stream_mem_new ();
		GByteArray *wire = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (test));
		ssize_t written;

		g_mime_part_set_content_encoding (dest, GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE);
		g_mime_stream_set_bounds (test, 0, 4 * MAX_COPY + 1);
		written = g_mime_entity_write_content_to_stream (GMIME_ENTITY (dest), state->format, test, NULL, error);
		ok = written >= 0 && transport_safe (wire->data, wire->len);
		g_object_unref (test);

		if (written < 0 || ok)
			goto done;
	}

	g_mime_part_set_content_encoding (dest, GMIME_CONTENT_ENCODING_BASE64);
	ok = TRUE;

done:
	g_object_unref (store);

	return ok;
}

/* Preserve transport-safe multipart preamble and epilogue bytes without
 * introducing a delimiter collision (RFC 2046 section 5.1.1). */
static gboolean
copy_framing (SigningCopy *state, GBytes *bytes, GBytes **dest, GError **error)
{
	const guint8 *inptr;
	gsize i, n;

	if (!bytes)
		return TRUE;

	inptr = g_bytes_get_data (bytes, &n);
	if (n > state->remaining || !transport_safe (inptr, n))
		return reject (error, "Unsafe multipart preamble or epilogue.");

	for (i = 0; i + 1 < n; i++) {
		if ((!i || inptr[i - 1] == '\n') && inptr[i] == '-' && inptr[i + 1] == '-')
			return reject (error, "Multipart framing contains a possible delimiter.");
	}

	state->remaining -= n;
	*dest = g_bytes_ref (bytes);

	return TRUE;
}

/* Build the independent MIME tree prepared in draft-03 section 5.2,
 * rejecting layers that cannot safely be wrapped or re-encoded. */
static GMimeEntity *
copy_part (SigningCopy *state, GMimeEntity *src, guint depth, GError **error)
{
	GMimeContentType *type = g_mime_entity_get_content_type (src);
	gboolean multipart = GMIME_IS_MULTIPART (src);
	GMimeEntity *dest;
	GType base;

	base = multipart ? GMIME_TYPE_MULTIPART : GMIME_TYPE_PART;

	if (!type || depth > 32 || ++state->parts > 1024 ||
	    (!multipart && !GMIME_IS_PART (src)) ||
	    GMIME_ENTITY_GET_CLASS (src)->write_to_stream !=
	    GMIME_ENTITY_CLASS (g_type_class_peek (base))->write_to_stream ||
	    multipart != g_mime_content_type_is_type (type, "multipart", "*") ||
	    g_mime_content_type_is_type (type, "message", "*") ||
	    g_mime_content_type_is_type (type, "multipart", "signed") ||
	    g_mime_content_type_is_type (type, "multipart", "encrypted") ||
	    g_mime_content_type_is_type (type, "application", "pkcs7-mime") ||
	    g_mime_content_type_is_type (type, "application", "x-pkcs7-mime") ||
	    g_mime_content_type_is_type (type, "application", "pgp-encrypted") ||
	    g_mime_content_type_is_type (type, "application", "pgp-signature") ||
	    g_mime_content_type_is_type (type, "application", "pkcs7-signature") ||
	    g_mime_content_type_is_type (type, "application", "x-pkcs7-signature") ||
	    g_mime_entity_get_content_type_parameter (src, "hp")) {
		reject (error, "Unsupported protected, embedded, or oversized MIME structure.");
		return NULL;
	}

	if (multipart)
		dest = GMIME_ENTITY (g_mime_multipart_new_with_subtype (g_mime_content_type_get_media_subtype (type)));
	else
		dest = GMIME_ENTITY (g_mime_part_new_with_type (g_mime_content_type_get_media_type (type),
								g_mime_content_type_get_media_subtype (type)));

	g_mime_header_list_clear (g_mime_entity_get_header_list (dest));
	if (!copy_headers (state, src, dest, depth == 0, error))
		goto fail;

	if (!g_mime_header_list_contains (g_mime_entity_get_header_list (dest), "Content-Type")) {
		GMimeContentType *clone = g_mime_content_type_clone (type);

		g_mime_entity_set_content_type (dest, clone);
		g_object_unref (clone);
	}

	if (multipart) {
		GMimeMultipart *mp = GMIME_MULTIPART (src);
		GMimeMultipartPrivate *priv = _g_mime_multipart_get_private (mp);
		GMimeMultipartPrivate *out = _g_mime_multipart_get_private (GMIME_MULTIPART (dest));
		int i, n = g_mime_multipart_get_count (mp);
		char *boundary;

		if (!n || !priv->write_end_boundary ||
		    (priv->preamble && !priv->raw_preamble) || (priv->epilogue && !priv->raw_epilogue) ||
		    g_mime_header_list_contains (g_mime_entity_get_header_list (src), "Content-Transfer-Encoding")) {
			reject (error, "Cannot safely prepare multipart framing.");
			goto fail;
		}

		if (!copy_framing (state, priv->raw_preamble, &out->raw_preamble, error) ||
		    !copy_framing (state, priv->raw_epilogue, &out->raw_epilogue, error))
			goto fail;

		/* Neither a Base64 nor a QP body can emit a literal "=-". Keep
		 * generated markers distinct even if the random suffix repeats. */
		g_mime_multipart_set_boundary (GMIME_MULTIPART (dest), NULL);
		boundary = g_strdup_printf ("=-%u-%s", state->parts, g_mime_multipart_get_boundary (GMIME_MULTIPART (dest)));
		g_mime_multipart_set_boundary (GMIME_MULTIPART (dest), boundary);
		g_free (boundary);

		for (i = 0; i < n; i++) {
			GMimeEntity *child = copy_part (state, g_mime_multipart_get_part (mp, i), depth + 1, error);

			if (!child)
				goto fail;

			g_mime_multipart_add (GMIME_MULTIPART (dest), child);
			g_object_unref (child);
		}
	} else {
		if (g_mime_header_list_contains (g_mime_entity_get_header_list (src), "Content-Transfer-Encoding") &&
		    g_mime_part_get_content_encoding (GMIME_PART (dest)) == GMIME_CONTENT_ENCODING_UNSPECIFIED) {
			reject (error, "Cannot prepare an unknown MIME transfer encoding.");
			goto fail;
		}

		if (!copy_leaf (state, GMIME_PART (src), GMIME_PART (dest), error))
			goto fail;

		if (!depth && g_mime_part_get_openpgp_data (GMIME_PART (dest)) != GMIME_OPENPGP_DATA_NONE) {
			reject (error, "Cannot wrap an inline OpenPGP envelope.");
			goto fail;
		}
	}

	return dest;

fail:
	g_object_unref (dest);
	return NULL;
}

/* Match each detached result to a requested key: draft-03 section 5.2
 * step 6 calls for a signature from every signer, not just one. */
static gboolean
all_signers_present (gpgme_ctx_t ctx, gpgme_sign_result_t result)
{
	guint i, count = gpgme_signers_count (ctx), seen = 0;
	gboolean matched[MAX_CONTEXTS] = { FALSE };
	gpgme_new_signature_t sig;

	if (!result || result->invalid_signers || !count || count > MAX_CONTEXTS)
		return FALSE;

	for (sig = result->signatures; sig; sig = sig->next) {
		if (!sig->fpr || sig->type != GPGME_SIG_MODE_DETACH || ++seen > count)
			return FALSE;

		for (i = 0; i < count; i++) {
			gpgme_subkey_t sub;
			gpgme_key_t key;

			if (matched[i] || !(key = gpgme_signers_enum (ctx, i)))
				continue;

			for (sub = key->subkeys; sub; sub = sub->next) {
				if (sub->fpr && !g_ascii_strcasecmp (sub->fpr, sig->fpr)) {
					matched[i] = TRUE;
					break;
				}
			}

			gpgme_key_unref (key);

			if (matched[i])
				break;
		}

		if (i == count)
			return FALSE;
	}

	return seen == count;
}

/* Make a detached signature (draft-03 sections 5.6 and 5.7) and store its
 * binary result in a folded Sig field (section 4.2). */
static gboolean
sign_field (gpgme_ctx_t ctx, GMimeStream *input, GMimeHeaderList *headers, guint index,
	    gsize *total, GError **error)
{
	int armor = gpgme_get_armor (ctx), textmode = gpgme_get_textmode (ctx);
	GMimeStream *out = g_mime_stream_mem_new ();
	GByteArray *bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (out));
	gpgme_sign_result_t result = NULL;
	gboolean ok;

	g_mime_stream_set_bounds (out, 0, MAX_FIELD);

	gpgme_set_armor (ctx, FALSE);
	gpgme_set_textmode (ctx, FALSE);
	ok = g_mime_gpgme_sign (ctx, GPGME_SIG_MODE_DETACH, input, out, &result, error);
	gpgme_set_textmode (ctx, textmode);
	gpgme_set_armor (ctx, armor);

	if (ok && (!all_signers_present (ctx, result) || !bytes->len))
		ok = reject (error, "Backend did not produce every requested signature.");

	if (result)
		gpgme_result_unref (result);

	if (ok) {
		char *encoded = g_base64_encode (bytes->data, bytes->len);
		GString *field = g_string_new ("Sig: t=");
		gsize i, n = strlen (encoded);
		GMimeHeader *header;

		/* Section 5.2's t=p for CMS is a confirmed editorial error. */
		g_string_append_c (field, gpgme_get_protocol (ctx) == GPGME_PROTOCOL_CMS ? 'c' : 'p');
		g_string_append (field, "; b=");

		for (i = 0; i < n; i += 64) {
			if (i > 0)
				g_string_append (field, "\r\n\t");

			g_string_append_len (field, encoded + i, MIN (64, n - i));
		}

		g_string_append (field, "\r\n");
		g_free (encoded);

		if (field->len > MAX_FIELD || field->len > MAX_SIGS - *total) {
			ok = reject (error, "Unobtrusive signature fields exceed signing limit.");
		} else if ((header = g_mime_header_parse (NULL, (const guint8 *) field->str, field->len, error))) {
			g_mime_header_list_insert_header (headers, index, header);
			g_object_unref (header);
			*total += field->len;
		} else {
			ok = FALSE;
		}

		g_string_free (field, TRUE);
	}

	g_object_unref (out);

	return ok;
}

/**
 * g_mime_message_sign_unobtrusive: (skip)
 * @message: an unsigned message
 * @contexts: (array length=n_contexts) (transfer none): explicit OpenPGP or CMS signing contexts
 * @n_contexts: number of contexts, from 1 to 32
 * @format: (nullable): outgoing header formatting and omission policy
 * @error: return location for an error, or %NULL
 *
 * Constructs the single-child multipart/mixed message from draft-03 section 5.2.
 * Nonempty Bcc and Resent-Bcc must be explicitly hidden. Each context must
 * have configured signers; use one signer per CMS context. Contexts are
 * borrowed exclusively during synchronous execution. Armor and text mode
 * are restored even on failure. Backend/network policy belongs to the caller.
 *
 * Serialize the result without further filtering or transport preparation.
 * Changes to protected content require signing again. Signing is bounded
 * in memory and rejects unsupported MIME structures rather than changing
 * their meaning (including embedded messages and cryptographic containers).
 *
 * Returns: (transfer full) (nullable): a new signed message, or %NULL on error
 **/
GMimeMessage *
g_mime_message_sign_unobtrusive (GMimeMessage *message, const gpgme_ctx_t *contexts, gsize n_contexts,
				 GMimeFormatOptions *format, GError **error)
{
	GMimeEntity *src, *part = NULL, *prepared = NULL;
	GBytes *payload = NULL, *check = NULL;
	GMimeParserOptions *parse = NULL;
	GMimeMultipart *wrapper = NULL;
	GMimeMessage *output = NULL;
	GMimeStream *input = NULL;
	SigningCopy state = { 0 };
	gboolean ok = FALSE;
	const guint8 *inptr;
	gsize i, n, total = 0;

	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	if (!GMIME_IS_MESSAGE (message) || !(src = g_mime_message_get_mime_part (message)) ||
	    !contexts || !n_contexts || n_contexts > MAX_CONTEXTS ||
	    g_mime_format_options_is_hidden_header (format, "Sig") ||
	    g_mime_format_options_is_hidden_header (format, "From") ||
	    g_mime_format_options_is_hidden_header (format, "MIME-Version") ||
	    g_mime_format_options_is_hidden_header (format, "Content-Type") ||
	    g_mime_format_options_is_hidden_header (format, "Content-Transfer-Encoding")) {
		reject (error, "Invalid signing request or hidden required header.");
		return NULL;
	}

	for (i = 0; i < n_contexts; i++) {
		gpgme_ctx_t ctx = contexts[i];

		if (!ctx || !gpgme_signers_count (ctx) || gpgme_signers_count (ctx) > MAX_CONTEXTS ||
		    (gpgme_get_protocol (ctx) != GPGME_PROTOCOL_OpenPGP &&
		     !(gpgme_get_protocol (ctx) == GPGME_PROTOCOL_CMS && gpgme_signers_count (ctx) == 1))) {
			reject (error, "Expected an OpenPGP or CMS context with explicit signers.");
			return NULL;
		}
	}

	output = g_mime_message_new (FALSE);
	state.outer = g_mime_entity_get_header_list (GMIME_ENTITY (output));
	state.remaining = MAX_COPY;
	state.format = g_mime_format_options_clone (format);
	g_mime_format_options_set_newline_format (state.format, GMIME_NEWLINE_FORMAT_DOS);
	g_mime_format_options_set_ensure_newline (state.format, FALSE);

	if (!(part = copy_part (&state, src, 0, error)) ||
	    !copy_headers (&state, GMIME_ENTITY (message), part, TRUE, error))
		goto done;

	if (!g_mime_header_list_contains (state.outer, "From")) {
		reject (error, "Missing From field.");
		goto done;
	}

	if (!g_mime_header_list_contains (state.outer, "Date") && !g_mime_format_options_is_hidden_header (format, "Date")) {
		GDateTime *now = g_date_time_new_now_utc ();

		g_mime_message_set_date (output, now);
		g_date_time_unref (now);
		g_mime_entity_set_header (part, "Date", g_mime_entity_get_header (GMIME_ENTITY (output), "Date"), NULL);
	}

	if (!g_mime_header_list_contains (state.outer, "Message-ID") && !g_mime_format_options_is_hidden_header (format, "Message-ID")) {
		char *id = g_mime_utils_generate_message_id ("gmime.invalid");

		g_mime_message_set_message_id (output, id);
		g_free (id);
		g_mime_entity_set_header (part, "Message-ID", g_mime_entity_get_header (GMIME_ENTITY (output), "Message-ID"), NULL);
	}

	g_mime_entity_set_content_type_parameter (part, "hp", "clear");

	if (!(payload = _g_mime_uosig_payload (part, error)))
		goto done;

	g_clear_object (&part);

	inptr = g_bytes_get_data (payload, &n);
	if (!transport_safe (inptr, n)) {
		reject (error, "Prepared MIME entity contains transport-unsafe lines.");
		goto done;
	}

	parse = g_mime_parser_options_new ();
	g_mime_parser_options_set_max_header_length (parse, MAX_FIELD);

	if (!(input = g_mime_stream_mem_new_with_buffer ((const char *) inptr, n, error)) ||
	    !(prepared = g_mime_entity_load (parse, input, NULL, error)))
		goto done;

	wrapper = g_mime_multipart_new ();

	if (g_strstr_len ((const char *) inptr, n, g_mime_multipart_get_boundary (wrapper))) {
		reject (error, "Generated wrapper boundary collides with protected content.");
		goto done;
	}

	g_mime_multipart_add (wrapper, prepared);
	g_mime_message_set_mime_part (output, GMIME_ENTITY (wrapper));

	/* Validate the sender and envelope before invoking a private key. The
	 * structural check needs a leading Sig field; this one never escapes. */
	g_mime_entity_prepend_header (prepared, "Sig", "t=p; b=AA==", NULL);

	if (!_g_mime_uosig_eligible (output)) {
		reject (error, "Message does not satisfy unobtrusive signature eligibility.");
		goto done;
	}

	g_mime_entity_remove_header (prepared, "Sig");

	for (i = 0; i < n_contexts; i++) {
		if (g_mime_stream_reset (input, NULL, error) < 0 ||
		    !sign_field (contexts[i], input, g_mime_entity_get_header_list (prepared), i, &total, error))
			goto done;
	}

	if (!_g_mime_uosig_eligible (output)) {
		reject (error, "Message does not satisfy unobtrusive signature eligibility.");
		goto done;
	}

	if (!(check = _g_mime_uosig_payload (prepared, error)))
		goto done;

	if (!g_bytes_equal (payload, check)) {
		reject (error, "Prepared entity did not preserve its signed bytes.");
		goto done;
	}

	ok = TRUE;

done:
	g_clear_pointer (&parse, g_mime_parser_options_unref);
	g_clear_pointer (&check, g_bytes_unref);
	g_clear_pointer (&payload, g_bytes_unref);
	g_clear_object (&input);
	g_clear_object (&wrapper);
	g_clear_object (&part);
	g_clear_object (&prepared);
	g_mime_format_options_unref (state.format);

	if (!ok)
		g_clear_object (&output);

	return output;
}

#endif /* ENABLE_CRYPTO */
