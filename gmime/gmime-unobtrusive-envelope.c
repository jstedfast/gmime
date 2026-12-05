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

#include "gmime-unobtrusive-private.h"
#include "gmime-object-private.h"
#include "gmime-table-private.h"

typedef struct {
	GMimeHeader *from, *content_type, *encoding, *mime_version;
	gboolean leading_sig;
} EnvelopeHeaders;

/* Check RFC 5322 section 2.2 framing before trusting the object-level
 * header boundaries to locate the leading Sig fields. */
static gboolean
field_is_framed (GMimeHeader *header)
{
	const char *name = g_mime_header_get_name (header);
	const guint8 *raw;
	gsize i, len;

	if (header->invalid || !header->raw_name || !header->raw_value)
		return FALSE;

	raw = g_bytes_get_data (header->raw_name, &len);
	if (!len || strlen (name) != len || memcmp (raw, name, len))
		return FALSE;

	for (i = 0; i < len; i++) {
		if (raw[i] < 33 || raw[i] > 126 || raw[i] == ':')
			return FALSE;
	}

	/* A raw-value setter can put an entire second field in one header
	 * object. The object-level field count must agree with the wire. */
	raw = g_bytes_get_data (header->raw_value, &len);
	if (!len || raw[len - 1] != '\n')
		return FALSE;

	for (i = 0; i + 1 < len; i++) {
		if (raw[i] == '\r' && raw[i + 1] != '\n')
			return FALSE;

		if (raw[i] == '\n' && raw[i + 1] != ' ' && raw[i + 1] != '\t')
			return FALSE;
	}

	return TRUE;
}

/* Collect the fields needed for draft-03 section 6.1 eligibility and
 * enforce the leading position of every protected Sig (section 4.2). */
static gboolean
collect_headers (GMimeEntity *entity, EnvelopeHeaders *fields, gboolean is_protected)
{
	GMimeHeaderList *headers = g_mime_entity_get_header_list (entity);
	int i, count = g_mime_header_list_get_count (headers);
	gboolean past_sig_block = FALSE;

	for (i = 0; i < count; i++) {
		GMimeHeader *header = g_mime_header_list_get_header_at (headers, i);
		const char *name = g_mime_header_get_name (header);
		GMimeHeader **slot;

		if (!field_is_framed (header))
			return FALSE;

		if (!g_ascii_strcasecmp (name, "Sig")) {
			/* FIXME(draft-03): Section 4.2 forbids a Sig after a
			 * non-Sig field. GMime treats the whole envelope as
			 * ineligible in that case. A malformed *leading* Sig,
			 * by contrast, is excluded without invalidating siblings.
			 *
			 * Is a late Sig grounds for rejection, or should a verifier
			 * check leading signatures with the late field left in the
			 * payload? Stripping it too would change section 6.2's
			 * signed range.
			 * 
			 * I favor rejection: it enforces the ordering rule without
			 * giving late metadata a second meaning. */
			if (is_protected) {
				if (past_sig_block)
					return FALSE;

				fields->leading_sig = TRUE;
			}

			continue;
		}

		past_sig_block = TRUE;

		switch (g_mime_header_get_id (header)) {
		case GMIME_HEADER_FROM: slot = &fields->from; break;
		case GMIME_HEADER_CONTENT_TYPE: slot = &fields->content_type; break;
		case GMIME_HEADER_CONTENT_TRANSFER_ENCODING: slot = &fields->encoding; break;
		case GMIME_HEADER_MIME_VERSION: slot = &fields->mime_version; break;
		default: continue;
		}

		/* FIXME(draft-03): For section 6.1 we reject repeated From,
		 * Content-Type, Content-Transfer-Encoding or MIME-Version,
		 * even when both values are identical.
		 * 
		 * Should all repeats make the envelope ineligible, or may
		 * matching copies count as one? If so, must their bytes match
		 * or only their parsed values?
		 * 
		 * I favor rejection unless equivalence is specified per field:
		 * a verifier and a renderer must agree on both author and MIME
		 * interpretation. Neither first-wins nor last-wins ensures that. */
		if (*slot)
			return FALSE;

		*slot = header;
	}

	return !is_protected || fields->leading_sig;
}

/* Unfold an eligibility field without decoding or repairing its syntax
 * (RFC 5322 section 2.2.3). Its physical lines were checked above. */
static char *
ascii_field (GMimeHeader *header)
{
	const guint8 *data;
	gsize i, length;
	GString *value;

	if (!header || !header->raw_value)
		return NULL;

	data = g_bytes_get_data (header->raw_value, &length);
	if (!length || length > G_MAXINT)
		return NULL;

	value = g_string_sized_new (length);

	for (i = 0; i < length; i++) {
		if (data[i] == '\r' || data[i] == '\n')
			continue; /* already checked by field_is_framed() */

		if ((data[i] < 32 && data[i] != '\t') || data[i] >= 127) {
			g_string_free (value, TRUE);
			return NULL;
		}

		g_string_append_c (value, data[i]);
	}

	return g_strstrip (g_string_free (value, FALSE));
}

/* Extract one ASCII addr-spec for the draft-03 section 6.1 From comparison.
 * Accept a subset of RFC 5322 section 3.4.1 rather than repair the sender. */
static char *
sender (GMimeHeader *header)
{
	char *text = ascii_field (header);
	char *inptr, *address, *domain;
	gboolean angle;

	if (!text)
		return NULL;

	angle = strchr (text, '<') != NULL;
	inptr = text;

	if (angle) {
		while (*inptr != '<') {
			if (*inptr == '"') {
				inptr++;

				while (*inptr && *inptr != '"') {
					if (*inptr == '\\' && !*++inptr)
						goto invalid;
					inptr++;
				}

				if (!*inptr++)
					goto invalid;
			} else {
				if (!is_atom (*inptr))
					goto invalid;

				do {
					inptr++;
				} while (is_atom (*inptr));
			}

			while (*inptr == ' ' || *inptr == '\t')
				inptr++;
		}

		inptr++;
	}

	address = inptr;

	do {
		if (!is_atom (*inptr))
			goto invalid;

		do {
			inptr++;
		} while (is_atom (*inptr));

		if (*inptr != '.')
			break;

		inptr++;
	} while (TRUE);

	if (inptr - address > 64 || *inptr++ != '@')
		goto invalid;

	domain = inptr;

	do {
		const char *label = inptr;

		if (!g_ascii_isalnum (*inptr))
			goto invalid;

		do {
			inptr++;
		} while (g_ascii_isalnum (*inptr) || *inptr == '-');

		if (inptr - label > 63 || inptr[-1] == '-')
			goto invalid;

		if (*inptr != '.')
			break;

		inptr++;
	} while (TRUE);

	if (inptr - domain > 253 || inptr - address > 254 ||
	    (angle ? (*inptr != '>' || inptr[1]) : *inptr != '\0'))
		goto invalid;

	*inptr = '\0';
	if (strstr (address, "=?"))
		goto invalid;

	memmove (text, address, inptr - address + 1);

	return text;

 invalid:
	g_free (text);
	return NULL;
}

/* Check only parameters used to interpret the envelope (draft-03 section 6.1). */
static gboolean
valid_content_type (GMimeEntity *entity, gboolean protected_part)
{
	GMimeContentType *type = g_mime_entity_get_content_type (entity);
	gboolean multipart = GMIME_IS_MULTIPART (entity);
	const char *inptr, *boundary, *hp = NULL;
	GMimeParamList *params;
	gsize len;
	int i;

	if (!type || multipart != g_mime_content_type_is_type (type, "multipart", "*"))
		return FALSE;

	/* FIXME(draft-03): Should section 6.1 reject all repeated hp or
	 * boundary parameters, or use MIME precedence even for conflicting
	 * values?
	 *
	 * We currently accept equivalent parsed values, but not conflicting
	 * ones: the header protection and part boundaries must be unambiguous. */
	params = g_mime_content_type_get_parameters (type);
	boundary = NULL;

	for (i = 0; i < g_mime_param_list_length (params); i++) {
		GMimeParam *param = g_mime_param_list_get_parameter_at (params, i);
		const char **slot;

		if (protected_part && !g_ascii_strcasecmp (param->name, "hp"))
			slot = &hp;
		else if (multipart && !g_ascii_strcasecmp (param->name, "boundary"))
			slot = &boundary;
		else
			continue;

		if (param->conflicting_value || (*slot && strcmp (*slot, param->value)))
			return FALSE;

		*slot = param->value;
	}

	if (protected_part && g_strcmp0 (hp, "clear"))
		return FALSE;

	if (!multipart)
		return TRUE;

	len = boundary ? strlen (boundary) : 0;
	if (!len || len > 70 || boundary[len - 1] == ' ')
		return FALSE;

	for (inptr = boundary; *inptr; inptr++) {
		if (!is_bchar (*inptr))
			return FALSE;
	}

	return TRUE;
}

/* Check transfer encodings, including RFC 2045 section 6.4's restriction
 * on encodings for multipart entities. */
static gboolean
valid_encoding (GMimeEntity *entity, GMimeHeader *header)
{
	gboolean valid;
	char *encoding;

	if (!header)
		return TRUE;

	if (!(encoding = ascii_field (header)))
		return FALSE;

	valid = !g_ascii_strcasecmp (encoding, "7bit") ||
		!g_ascii_strcasecmp (encoding, "8bit") ||
		!g_ascii_strcasecmp (encoding, "binary") ||
		(!GMIME_IS_MULTIPART (entity) && (!g_ascii_strcasecmp (encoding, "base64") ||
						 !g_ascii_strcasecmp (encoding, "quoted-printable")));
	g_free (encoding);

	return valid;
}

/* Match a stored outer delimiter, including optional transport padding,
 * against the declared boundary (RFC 2046 section 5.1.1). */
static gboolean
valid_delimiter (GBytes *bytes, const char *boundary, gboolean closing)
{
	gsize i, len, n = strlen (boundary);
	const guint8 *raw;

	if (!bytes)
		return TRUE; /* Writer-generated, using the validated boundary. */

	raw = g_bytes_get_data (bytes, &len);
	if (len < n + 2 || memcmp (raw, "--", 2) || memcmp (raw + 2, boundary, n))
		return FALSE;

	i = n + 2;
	if (closing) {
		if (len - i < 2 || memcmp (raw + i, "--", 2))
			return FALSE;
		i += 2;
	}

	while (i < len && (raw[i] == ' ' || raw[i] == '\t'))
		i++;

	/* The reader stores the closing delimiter's newline in the epilogue. */
	return closing ? i == len : (len - i == 1 && raw[i] == '\n') ||
		(len - i == 2 && raw[i] == '\r' && raw[i + 1] == '\n');
}

/* Detect an immediate second cryptographic layer (draft-03 section 4.1.1),
 * not an ordinary signed attachment further down the MIME tree. */
static gboolean
direct_crypto_layer (GMimeEntity *part)
{
	GMimeContentType *type = g_mime_entity_get_content_type (part);

	if (g_mime_content_type_is_type (type, "multipart", "signed") ||
	    g_mime_content_type_is_type (type, "multipart", "encrypted") ||
	    g_mime_content_type_is_type (type, "application", "pkcs7-mime") ||
	    g_mime_content_type_is_type (type, "application", "x-pkcs7-mime"))
		return TRUE;

	/* A second unobtrusive wrapper is also a layer. Do not walk ordinary
	 * attachments or use their signatures to authenticate the parent. */
	if (g_mime_content_type_is_type (type, "multipart", "mixed") &&
	    g_mime_multipart_get_count (GMIME_MULTIPART (part)) == 1) {
		GMimeEntity *child = g_mime_multipart_get_part (GMIME_MULTIPART (part), 0);
		GMimeHeaderList *headers = g_mime_entity_get_header_list (child);

		if (g_mime_header_list_get_count (headers)) {
			GMimeHeader *first = g_mime_header_list_get_header_at (headers, 0);
			return !g_ascii_strcasecmp (g_mime_header_get_name (first), "Sig");
		}
	}

	return FALSE;
}

/* Check draft-03 section 6.1 envelope eligibility, not signature validity
 * or the relationship between the signing key and the claimed sender. */
gboolean
_g_mime_uosig_eligible (GMimeMessage *message)
{
	EnvelopeHeaders outer = { 0 }, inner = { 0 };
	GMimeMultipartPrivate *priv;
	GMimeEntity *root, *part;
	char *outside, *inside;
	const char *boundary;
	gboolean match;

	if (!GMIME_IS_MESSAGE (message))
		return FALSE;

	root = g_mime_message_get_mime_part (message);
	if (!GMIME_IS_MULTIPART (root) || g_mime_multipart_get_count (GMIME_MULTIPART (root)) != 1)
		return FALSE;

	/* FIXME(draft-03): Section 6.1 requires one top-level subpart but does
	 * not mention a closing delimiter. Section 6.2 ends the signed bytes
	 * just before the CRLF preceding that delimiter.
	 * 
	 * If the outer multipart ends at EOF instead, should we skip verification
	 * or use EOF as the end of the protected part? GMime skips verification:
	 * the draft does not define an EOF fallback. */
	priv = _g_mime_multipart_get_private (GMIME_MULTIPART (root));
	if (!priv->write_end_boundary)
		return FALSE;

	part = g_mime_multipart_get_part (GMIME_MULTIPART (root), 0);
	if (!collect_headers (GMIME_ENTITY (message), &outer, FALSE) ||
	    !collect_headers (root, &outer, FALSE) || !collect_headers (part, &inner, TRUE) ||
	    !g_mime_entity_get_header_list (part)->has_body_separator ||
	    !outer.content_type || !inner.content_type ||
	    !valid_content_type (root, FALSE) || !valid_content_type (part, TRUE))
		return FALSE;

	boundary = g_mime_entity_get_content_type_parameter (root, "boundary");
	if (!valid_delimiter (priv->raw_end_boundary, boundary, TRUE) ||
	    (priv->raw_boundaries && !valid_delimiter (priv->raw_boundaries->pdata[0], boundary, FALSE)))
		return FALSE;

	/* Section 6.1 specifies no "type" hint on the multipart/mixed wrapper. */
	if (!g_mime_content_type_is_type (g_mime_entity_get_content_type (root), "multipart", "mixed") ||
	    !valid_encoding (root, outer.encoding) || !valid_encoding (part, inner.encoding) ||
	    direct_crypto_layer (part))
		return FALSE;

	/* FIXME(draft-03): For section 6.1 we compare one ASCII dot-atom
	 * mailbox per From, ignoring display names and ASCII case in both
	 * local-part and DNS domain. Domain literals, U-labels, non-ASCII
	 * local-parts and multi-author From are currently ineligible.
	 *
	 * Is RFC 9788 section 4.4.5 intended, or must local-parts match
	 * byte-for-byte? How should literals and internationalized addresses
	 * compare? For multiple authors, must the complete sets match or is
	 * one shared mailbox enough? I favor the RFC 9788 rule for single
	 * mailboxes and rejecting unsupported forms until comparison is
	 * defined. One shared address cannot vouch for the other authors;
	 * even an exact From match does not bind the signing key to anyone. */
	outside = sender (outer.from);
	inside = sender (inner.from);

	match = outside && inside && !g_ascii_strcasecmp (outside, inside);

	g_free (outside);
	g_free (inside);

	return match;
}
