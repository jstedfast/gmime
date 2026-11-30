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

#include "gmime-dkim-result-private.h"

G_DEFINE_TYPE (GMimeDkimSignatureValidationResult, g_mime_dkim_signature_validation_result, G_TYPE_OBJECT)

static void
g_mime_dkim_signature_validation_result_finalize (GObject *object)
{
	GMimeDkimSignatureValidationResult *result = GMIME_DKIM_SIGNATURE_VALIDATION_RESULT (object);

	g_clear_object (&result->header);
	g_clear_error (&result->error);
	g_free (result->domain);
	g_free (result->selector);
	g_free (result->identity);
	g_free (result->algorithm);
	g_free (result->signature);

	G_OBJECT_CLASS (g_mime_dkim_signature_validation_result_parent_class)->finalize (object);
}

static void
g_mime_dkim_signature_validation_result_class_init (GMimeDkimSignatureValidationResultClass *klass)
{
	G_OBJECT_CLASS (klass)->finalize = g_mime_dkim_signature_validation_result_finalize;
}

static void
g_mime_dkim_signature_validation_result_init (GMimeDkimSignatureValidationResult *result)
{
	result->status = GMIME_DKIM_SIGNATURE_STATUS_PERMERROR;
	result->timestamp = -1;
	result->expires = -1;
}

/**
 * g_mime_dkim_signature_validation_result_new:
 * @status: the externally reported verification outcome
 * @domain: the signing domain
 * @selector: the signature selector
 * @header: (nullable): the original DKIM-Signature header, if available
 *
 * Records a result from a trusted external verifier. This does not verify
 * the signature or derive additional metadata from @header. Never use an
 * untrusted Authentication-Results header as evidence that a signature passed.
 *
 * Returns: (transfer full): the new result.
 */
GMimeDkimSignatureValidationResult *
g_mime_dkim_signature_validation_result_new (GMimeDkimSignatureStatus status, const char *domain,
					     const char *selector, GMimeHeader *header)
{
	GMimeDkimSignatureValidationResult *result;

	g_return_val_if_fail (status >= GMIME_DKIM_SIGNATURE_STATUS_PASS && status <= GMIME_DKIM_SIGNATURE_STATUS_PERMERROR, NULL);
	g_return_val_if_fail (domain != NULL && selector != NULL, NULL);
	g_return_val_if_fail (header == NULL || GMIME_IS_HEADER (header), NULL);

	result = g_object_new (GMIME_TYPE_DKIM_SIGNATURE_VALIDATION_RESULT, NULL);
	result->status = status;
	result->domain = g_strdup (domain);
	result->selector = g_strdup (selector);
	result->header = header ? g_object_ref (header) : NULL;

	return result;
}

/**
 * g_mime_dkim_signature_validation_result_get_status:
 * @result: a DKIM validation result
 *
 * Returns: the overall verification outcome, including policy decisions.
 */
GMimeDkimSignatureStatus
g_mime_dkim_signature_validation_result_get_status (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), GMIME_DKIM_SIGNATURE_STATUS_PERMERROR);

	return result->status;
}

/**
 * g_mime_dkim_signature_validation_result_get_cryptographic_validity:
 * @result: a DKIM validation result
 *
 * Returns: the combined cryptographic verdict. A body hash or header signature
 * mismatch is %GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID; a signature that could not be
 * verified is %GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED.
 */
GMimeDkimCryptographicValidity
g_mime_dkim_signature_validation_result_get_cryptographic_validity (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);

	return result->cryptographic_validity;
}

/**
 * g_mime_dkim_signature_validation_result_get_body_hash_status:
 * @result: a DKIM validation result
 *
 * Returns: the body hash check outcome.
 */
GMimeDkimCryptographicValidity
g_mime_dkim_signature_validation_result_get_body_hash_status (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);

	return result->body_hash_status;
}

/**
 * g_mime_dkim_signature_validation_result_get_header:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the original DKIM-Signature header.
 */
GMimeHeader *
g_mime_dkim_signature_validation_result_get_header (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->header;
}

/**
 * g_mime_dkim_signature_validation_result_get_domain:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the signing domain (d=), if known.
 */
const char *
g_mime_dkim_signature_validation_result_get_domain (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->domain;
}

/**
 * g_mime_dkim_signature_validation_result_get_selector:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the selector (s=), if known.
 */
const char *
g_mime_dkim_signature_validation_result_get_selector (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->selector;
}

/**
 * g_mime_dkim_signature_validation_result_get_identity:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the agent or user identifier (i=), if known.
 */
const char *
g_mime_dkim_signature_validation_result_get_identity (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->identity;
}

/**
 * g_mime_dkim_signature_validation_result_get_algorithm:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the algorithm name (a=), if known.
 */
const char *
g_mime_dkim_signature_validation_result_get_algorithm (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->algorithm;
}

/**
 * g_mime_dkim_signature_validation_result_get_reason:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the diagnostic message from the verification error.
 */
const char *
g_mime_dkim_signature_validation_result_get_reason (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->error ? result->error->message : NULL;
}

/**
 * g_mime_dkim_signature_validation_result_get_error:
 * @result: a DKIM validation result
 *
 * Returns: (transfer none) (nullable): the underlying verification error, if any.
 */
const GError *
g_mime_dkim_signature_validation_result_get_error (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	return result->error;
}

/**
 * g_mime_dkim_signature_validation_result_get_creation_timestamp:
 * @result: a DKIM validation result
 *
 * Returns: the signing timestamp (t=) in Unix seconds, or -1 if unknown.
 */
gint64
g_mime_dkim_signature_validation_result_get_creation_timestamp (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), -1);

	return result->timestamp;
}

/**
 * g_mime_dkim_signature_validation_result_get_expiration_timestamp:
 * @result: a DKIM validation result
 *
 * Returns: the expiration timestamp (x=) in Unix seconds, or -1 if unknown.
 */
gint64
g_mime_dkim_signature_validation_result_get_expiration_timestamp (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), -1);

	return result->expires;
}

/**
 * g_mime_dkim_signature_validation_result_get_expired:
 * @result: a DKIM validation result
 * @expired: (out) (optional): whether the signature had expired at verification time
 *
 * A signature with no x= tag is not expired. An unusable x= tag or
 * an externally supplied verdict leaves expiry unknown.
 *
 * Returns: %TRUE if the expiration state is known.
 */
gboolean
g_mime_dkim_signature_validation_result_get_expired (GMimeDkimSignatureValidationResult *result, gboolean *expired)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), FALSE);

	if (expired && result->expiry_known)
		*expired = result->expired;

	return result->expiry_known;
}

/**
 * g_mime_dkim_signature_validation_result_get_body_coverage:
 * @result: a DKIM validation result
 *
 * Returns: the coverage of the canonicalized body, independent of validity.
 */
GMimeDkimBodyCoverage
g_mime_dkim_signature_validation_result_get_body_coverage (GMimeDkimSignatureValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), GMIME_DKIM_BODY_COVERAGE_UNKNOWN);

	if (!result->has_canonicalized_length)
		return GMIME_DKIM_BODY_COVERAGE_UNKNOWN;

	if (!result->has_body_length || result->body_length == result->canonicalized_length)
		return GMIME_DKIM_BODY_COVERAGE_FULL;

	return result->body_length < result->canonicalized_length ? GMIME_DKIM_BODY_COVERAGE_PARTIAL :
		GMIME_DKIM_BODY_COVERAGE_LENGTH_EXCEEDS_BODY;
}

/**
 * g_mime_dkim_signature_validation_result_get_body_length_limit:
 * @result: a DKIM validation result
 * @length: (out) (optional): receives the signed body length limit (l=) in bytes
 *
 * Returns: %TRUE if the signature specified a known length, including zero.
 */
gboolean
g_mime_dkim_signature_validation_result_get_body_length_limit (GMimeDkimSignatureValidationResult *result, guint64 *length)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), FALSE);

	if (length && result->has_body_length)
		*length = result->body_length;

	return result->has_body_length;
}

/**
 * g_mime_dkim_signature_validation_result_get_canonicalized_body_length:
 * @result: a DKIM validation result
 * @length: (out) (optional): receives the full canonicalized body length in bytes
 *
 * Returns: %TRUE if the canonicalized length was determined, including zero.
 */
gboolean
g_mime_dkim_signature_validation_result_get_canonicalized_body_length (GMimeDkimSignatureValidationResult *result, guint64 *length)
{
	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), FALSE);

	if (length && result->has_canonicalized_length)
		*length = result->canonicalized_length;

	return result->has_canonicalized_length;
}

static const char *
status_name (GMimeDkimSignatureStatus status)
{
	switch (status) {
	case GMIME_DKIM_SIGNATURE_STATUS_PASS: return "pass";
	case GMIME_DKIM_SIGNATURE_STATUS_FAIL: return "fail";
	case GMIME_DKIM_SIGNATURE_STATUS_POLICY: return "policy";
	case GMIME_DKIM_SIGNATURE_STATUS_TEMPERROR: return "temperror";
	default: return "permerror";
	}
}

static void
add_header_property (GMimeAuthenticationMethodResult *method, const char *name, const char *value)
{
	GMimeAuthenticationMethodProperty *property;
	const char *inptr;

	if (!value || !g_utf8_validate (value, -1, NULL))
		return;

	for (inptr = value; *inptr; inptr++) {
		if (g_ascii_iscntrl (*inptr))
			return;
	}

	property = g_mime_authentication_method_property_new ("header", name, value);
	g_mime_authentication_method_result_add_property (method, property);
	g_object_unref (property);
}

/**
 * g_mime_dkim_signature_validation_result_to_authentication_method_result:
 * @result: a DKIM validation result
 *
 * Builds a dkim method result with the known header.d, header.i, header.s,
 * header.a and header.b properties. header.b identifies the signature by its
 * first eight bytes after removing folding whitespace (RFC 6008), or fewer
 * if the signature is shorter. Only non-passing results include a reason.
 *
 * Returns: (transfer full): a result suitable for an Authentication-Results header.
 */
GMimeAuthenticationMethodResult *
g_mime_dkim_signature_validation_result_to_authentication_method_result (GMimeDkimSignatureValidationResult *result)
{
	GMimeAuthenticationMethodResult *method;

	g_return_val_if_fail (GMIME_IS_DKIM_SIGNATURE_VALIDATION_RESULT (result), NULL);

	method = g_mime_authentication_method_result_new ("dkim", status_name (result->status));

	if (result->status != GMIME_DKIM_SIGNATURE_STATUS_PASS && result->error) {
		char *reason = g_utf8_make_valid (result->error->message, -1);
		char *inptr;

		for (inptr = reason; *inptr; inptr++) {
			if (g_ascii_iscntrl (*inptr))
				*inptr = ' ';
		}

		g_mime_authentication_method_result_set_reason (method, reason);
		g_free (reason);
	}

	add_header_property (method, "d", result->domain);
	add_header_property (method, "i", result->identity);
	add_header_property (method, "s", result->selector);
	add_header_property (method, "a", result->algorithm);

	if (result->signature && *result->signature)
		add_header_property (method, "b", result->signature);

	return method;
}
