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

#include "gmime-gpgme-private.h"
#include "gmime-unobtrusive-private.h"

typedef struct {
	GBytes *raw;
	gpgme_verify_result_t native;
	GError *error;
} SigField;

struct _GMimeUnobtrusiveVerification {
	GArray *fields;
	GBytes *payload;
};

typedef struct {
	const guint8 *data;
	gsize len;
} Span;

/* RFC 5652 section 3 uses BER. Delimit exactly one definite or indefinite
 * length value, including its own end-of-contents marker but not its parent's.
 * Only the outer SignedData framing is interpreted here, not certificates,
 * signed attributes, algorithms or cryptographic signature values. */
static gboolean
ber_take (Span *input, guint8 tag, Span *value, guint depth)
{
	gsize n, len;
	Span tail;

	if (depth >= 32 || input->len < 2 || input->data[0] != tag || !tag || (tag & 31) == 31)
		return FALSE;

	len = input->data[1];
	tail.data = input->data + 2;
	tail.len = input->len - 2;

	if (len == 0x80) {
		if (!(tag & 0x20))
			return FALSE;

		value->data = tail.data;
		while (tail.len >= 2 && tail.data[0] != 0) {
			Span child;

			if (!ber_take (&tail, tail.data[0], &child, depth + 1))
				return FALSE;
		}

		if (tail.len < 2 || tail.data[0] || tail.data[1])
			return FALSE;

		value->len = tail.data - value->data;
		input->data = tail.data + 2;
		input->len = tail.len - 2;
		return TRUE;
	}

	if (len & 0x80) {
		n = len & 0x7f;
		if (n > sizeof (gsize) || n > tail.len)
			return FALSE;

		tail.len -= n;
		len = 0;

		while (n--)
			len = (len << 8) | *tail.data++;
	}

	if (len > tail.len)
		return FALSE;

	value->data = tail.data;
	value->len = len;

	input->data = tail.data + len;
	input->len = tail.len - len;

	return TRUE;
}

/* Match a CMS content-type OID under the PKCS #7 arc (RFC 5652 section 3). */
static gboolean
ber_oid (Span *input, guint8 last)
{
	static const guint8 pkcs7[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07 };
	Span value;

	return ber_take (input, 0x06, &value, 0) && value.len == sizeof (pkcs7) + 1 &&
		!memcmp (value.data, pkcs7, sizeof (pkcs7)) && value.data[sizeof (pkcs7)] == last;
}

/* Count SignerInfo entries only in detached SignedData (draft-03 section 5.7;
 * RFC 5652 sections 5.1 and 5.2). */
static guint
cms_signers (Span input)
{
	Span info, wrapper, data, encap, signers, value;
	guint count = 0;

	/* Require id-signedData and an id-data EncapsulatedContentInfo
	 * containing ONLY its OID. Even an explicitly present empty eContent
	 * is not detached. Supplying external data to GPGME is not this check. */
	if (!ber_take (&input, 0x30, &info, 0) || input.len || !ber_oid (&info, 2) ||
	    !ber_take (&info, 0xa0, &wrapper, 0) || info.len ||
	    !ber_take (&wrapper, 0x30, &data, 0) || wrapper.len ||
	    !ber_take (&data, 0x02, &value, 0) || !ber_take (&data, 0x31, &value, 0) ||
	    !ber_take (&data, 0x30, &encap, 0) || !ber_oid (&encap, 1) || encap.len)
		return 0;

	if (data.len && data.data[0] == 0xa0 && !ber_take (&data, 0xa0, &value, 0))
		return 0;

	if (data.len && data.data[0] == 0xa1 && !ber_take (&data, 0xa1, &value, 0))
		return 0;

	if (!ber_take (&data, 0x31, &signers, 0) || data.len)
		return 0;

	while (signers.len) {
		if (!ber_take (&signers, 0x30, &value, 0))
			return 0;
		count++;
	}

	return count;
}

/* Count complete OpenPGP Signature packets rather than assuming each Sig
 * contains one signer (draft-03 section 6.6; RFC 9580 sections 4.2 and 5.2). */
static guint
pgp_signers (Span input)
{
	guint count = 0;

	while (input.len >= 2) {
		guint8 tag = *input.data++;
		guint32 len = 0;
		guint n = 0;

		input.len--;
		if (tag == 0xc2) {
			len = *input.data++;
			input.len--;

			if (len == 255) {
				len = 0;
				n = 4;
			} else if (len >= 224) {
				return 0;
			} else if (len >= 192) {
				if (!input.len)
					return 0;

				len = ((len - 192) << 8) + *input.data++ + 192;
				input.len--;
			}
		} else if ((tag & 0xfc) == 0x88 && (tag & 3) != 3) {
			n = 1U << (tag & 3);
		} else {
			return 0;
		}

		if (n > input.len)
			return 0;

		input.len -= n;
		while (n--)
			len = (len << 8) | *input.data++;

		if (!len || len > input.len)
			return 0;

		input.data += len;
		input.len -= len;
		count++;
	}

	return input.len ? 0 : count;
}

/* Verify one field against the shared canonical bytes and retain all native
 * signer records, independently of other fields (draft-03 sections 6.2 and 6.6). */
static void
verify_signature (SigField *field, char type, GBytes *signature, GBytes *payload,
		  gpgme_ctx_t pgp, gpgme_ctx_t cms)
{
	gpgme_ctx_t ctx = type == 'p' ? pgp : cms;
	gpgme_data_t sig = NULL, text = NULL;
	guint expected, reported = 0;
	gpgme_signature_t signer;
	gpgme_error_t status;
	const char *data;
	Span input;
	gsize len;

	if (type != 'p' && type != 'c') {
		g_set_error_literal (&field->error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED,
				     "Unsupported Sig mechanism.");
		return;
	}

	if (!ctx) {
		g_set_error_literal (&field->error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED,
				     "No verification context for this Sig mechanism.");
		return;
	}

	if (!_g_mime_gpgme_check_protocol (ctx, type == 'p' ? GPGME_PROTOCOL_OpenPGP : GPGME_PROTOCOL_CMS,
					   &field->error))
		return;

	input.data = g_bytes_get_data (signature, &input.len);
	expected = type == 'p' ? pgp_signers (input) : cms_signers (input);
	if (!expected) {
		g_set_error_literal (&field->error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR,
				     "Expected a binary detached signature without embedded content.");
		return;
	}

	/* Independent cursors over the same immutable bytes; no per-field
	 * copies, and no backend reads from the original message or its streams. */
	data = g_bytes_get_data (payload, &len);
	status = gpgme_data_new_from_mem (&text, data, len, 0);

	if (!status)
		status = gpgme_data_new_from_mem (&sig, (const char *) input.data, input.len, 0);

	if (!status) {
		status = gpgme_op_verify (ctx, sig, text, NULL);

		if ((field->native = gpgme_op_verify_result (ctx)))
			gpgme_result_ref (field->native);
	}

	if (sig)
		gpgme_data_release (sig);

	if (text)
		gpgme_data_release (text);

	if (status) {
		g_set_error (&field->error, GMIME_GPGME_ERROR, status, "GPGME verification failed: %s",
			     gpgme_strerror (status));
		return;
	}

	/* Engines may skip unsupported signatures. Keep any valid sibling
	 * result available even when there is no native record for every packet. */
	for (signer = field->native ? field->native->signatures : NULL; signer; signer = signer->next)
		reported++;

	if (reported != expected)
		g_set_error_literal (&field->error, GMIME_ERROR, GMIME_ERROR_PROTOCOL_ERROR,
				     "GPGME did not report the expected number of signatures.");
}

/* Release the evidence retained for one independently evaluated Sig
 * (draft-03 section 6.6). */
static void
sig_field_clear (gpointer data)
{
	SigField *field = data;

	g_clear_pointer (&field->raw, g_bytes_unref);

	if (field->native)
		gpgme_result_unref (field->native);

	g_clear_error (&field->error);
}

/* Snapshot only the leading Sig fields, in wire order, before processing
 * the common payload (draft-03 sections 4.2 and 6.2). */
static gboolean
snapshot_fields (GArray *fields, GMimeHeaderList *headers, GError **error)
{
	int i, n = g_mime_header_list_get_count (headers);
	gsize total = 0;

	for (i = 0; i < n; i++) {
		GMimeHeader *header = g_mime_header_list_get_header_at (headers, i);
		SigField field = { NULL, NULL, NULL };
		gsize len;

		if (g_ascii_strcasecmp (g_mime_header_get_name (header), "Sig"))
			break;

		field.raw = g_mime_header_get_raw_value (header);
		len = field.raw ? g_bytes_get_size (field.raw) : 0;

		if (i >= 32 || len > 1024 * 1024 - total) {
			g_clear_pointer (&field.raw, g_bytes_unref);
			g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_HEADER_TOO_LONG,
					     "Too many or too large unobtrusive signature fields.");
			return FALSE;
		}

		g_array_append_val (fields, field);
		total += len;
	}

	return TRUE;
}

/**
 * g_mime_message_verify_unobtrusive: (skip)
 * @message: the message to examine
 * @pgp: (nullable): borrowed OpenPGP context
 * @cms: (nullable): borrowed CMS context
 * @error: (optional): return location for an operation error
 *
 * Evaluates each leading Sig independently over the same canonical payload
 * (draft-03 sections 6.2 and 6.6).
 * Contexts are borrowed for synchronous, exclusive use; their current native
 * results may be replaced. An unsigned or ineligible message returns an
 * ineligible result. A missing context, malformed field, or backend failure
 * affects only the corresponding field. At most 32 fields and 1 MiB of raw
 * Sig values in total are processed. Inspect each field error and every
 * native signer record. Neither eligibility nor completion authenticates
 * a sender.
 *
 * Returns: (transfer full) (nullable): verification evidence, or %NULL on
 * operation failure (including payload I/O or aggregate resource limits).
 * Release with g_mime_unobtrusive_verification_free().
 */
GMimeUnobtrusiveVerification *
g_mime_message_verify_unobtrusive (GMimeMessage *message, gpgme_ctx_t pgp, gpgme_ctx_t cms, GError **error)
{
	GMimeUnobtrusiveVerification *result;
	GMimeHeaderList *headers;
	GMimeEntity *part;
	guint i;

	g_return_val_if_fail (GMIME_IS_MESSAGE (message), NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	result = g_new0 (GMimeUnobtrusiveVerification, 1);
	result->fields = g_array_new (FALSE, FALSE, sizeof (SigField));
	g_array_set_clear_func (result->fields, sig_field_clear);

	if (!_g_mime_uosig_eligible (message))
		return result;

	part = g_mime_multipart_get_part (GMIME_MULTIPART (g_mime_message_get_mime_part (message)), 0);
	headers = g_mime_entity_get_header_list (part);

	if (!snapshot_fields (result->fields, headers, error))
		goto fail;

	result->payload = _g_mime_uosig_payload (part, error);
	if (!result->payload) {
		if (error && !*error)
			g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_GENERAL, "Cannot obtain signed payload.");
		goto fail;
	}

	for (i = 0; i < result->fields->len; i++) {
		SigField *field = &g_array_index (result->fields, SigField, i);
		GBytes *signature = NULL;
		char type = 0;

		if (field->raw)
			signature = _g_mime_uosig_decode (field->raw, &type, &field->error);

		g_clear_pointer (&field->raw, g_bytes_unref);

		if (signature) {
			verify_signature (field, type, signature, result->payload, pgp, cms);
			g_bytes_unref (signature);
		} else if (!field->error) {
			g_set_error_literal (&field->error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR, "Malformed Sig field.");
		}
	}

	return result;

 fail:
	g_mime_unobtrusive_verification_free (result);
	return NULL;
}

/**
 * g_mime_unobtrusive_verification_free: (skip)
 * @result: (transfer full) (nullable): evidence to release
 *
 * Releases the payload and signer evidence retained during draft-03
 * section 6.2 verification.
 */
void
g_mime_unobtrusive_verification_free (GMimeUnobtrusiveVerification *result)
{
	if (result) {
		g_array_unref (result->fields);
		g_clear_pointer (&result->payload, g_bytes_unref);
		g_free (result);
	}
}

/**
 * g_mime_unobtrusive_verification_is_eligible: (skip)
 * @result: verification evidence
 *
 * Returns: whether the envelope met the draft-03 section 6.1 checks, independent of
 * signature validity or trust.
 */
gboolean
g_mime_unobtrusive_verification_is_eligible (GMimeUnobtrusiveVerification *result)
{
	g_return_val_if_fail (result != NULL, FALSE);

	return result->payload != NULL;
}

/**
 * g_mime_unobtrusive_verification_get_count: (skip)
 * @result: verification evidence
 *
 * Returns: number of leading Sig fields (draft-03 section 4.2) in wire order, including fields
 * which could not be verified. One field can have multiple native signers.
 */
guint
g_mime_unobtrusive_verification_get_count (GMimeUnobtrusiveVerification *result)
{
	g_return_val_if_fail (result != NULL, 0);

	return result->fields->len;
}

/**
 * g_mime_unobtrusive_verification_get_signature: (skip)
 * @result: verification evidence
 * @index: zero-based field index
 *
 * Inspect each signer in the native result (draft-03 section 6.6).
 *
 * Returns: (transfer none) (nullable): the native result, including partial
 * diagnostic results on failure. Borrowed until @result is freed.
 */
gpgme_verify_result_t
g_mime_unobtrusive_verification_get_signature (GMimeUnobtrusiveVerification *result, guint index)
{
	g_return_val_if_fail (result && index < result->fields->len, NULL);

	return g_array_index (result->fields, SigField, index).native;
}

/**
 * g_mime_unobtrusive_verification_get_error: (skip)
 * @result: verification evidence
 * @index: zero-based field index
 *
 * A diagnostic for one field is not a message-wide verdict (draft-03 sections 6.5 and 6.6).
 *
 * Returns: (transfer none) (nullable): a field processing error, or %NULL
 * if fully processed. Individual bad signatures can be reported in the
 * native signer status rather than as a field error.
 */
const GError *
g_mime_unobtrusive_verification_get_error (GMimeUnobtrusiveVerification *result, guint index)
{
	g_return_val_if_fail (result && index < result->fields->len, NULL);

	return g_array_index (result->fields, SigField, index).error;
}

/**
 * g_mime_unobtrusive_verification_get_payload: (skip)
 * @result: verification evidence
 *
 * The byte sequence uses draft-03 section 5.5 canonicalization.
 *
 * Returns: (transfer full) (nullable): a new reference to the canonical
 * payload snapshot, or %NULL if ineligible. This is not an authenticated
 * message view. Release with g_bytes_unref().
 */
GBytes *
g_mime_unobtrusive_verification_get_payload (GMimeUnobtrusiveVerification *result)
{
	g_return_val_if_fail (result != NULL, NULL);

	return result->payload ? g_bytes_ref (result->payload) : NULL;
}

#endif /* ENABLE_CRYPTO */
