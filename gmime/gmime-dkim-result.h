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

#ifndef GMIME_DKIM_RESULT_H
#define GMIME_DKIM_RESULT_H

#include <gmime/gmime-authentication-results.h>
#include <gmime/gmime-header.h>

G_BEGIN_DECLS

/**
 * GMimeDkimSignatureStatus:
 * @GMIME_DKIM_SIGNATURE_STATUS_PASS: The signature passed verification.
 * @GMIME_DKIM_SIGNATURE_STATUS_FAIL: The signature failed verification.
 * @GMIME_DKIM_SIGNATURE_STATUS_POLICY: The signature did not meet local policy.
 * @GMIME_DKIM_SIGNATURE_STATUS_TEMPERROR: A temporary error prevented verification.
 * @GMIME_DKIM_SIGNATURE_STATUS_PERMERROR: A permanent error prevented verification.
 *
 * Overall verification outcome for one DKIM-Signature header.
 */
typedef enum {
	GMIME_DKIM_SIGNATURE_STATUS_PASS,
	GMIME_DKIM_SIGNATURE_STATUS_FAIL,
	GMIME_DKIM_SIGNATURE_STATUS_POLICY,
	GMIME_DKIM_SIGNATURE_STATUS_TEMPERROR,
	GMIME_DKIM_SIGNATURE_STATUS_PERMERROR
} GMimeDkimSignatureStatus;

/**
 * GMimeDkimCryptographicValidity:
 * @GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED: No check result is available.
 * @GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID: The checked value matched.
 * @GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID: The checked value did not match.
 *
 * Outcome of a cryptographic check, independent of local policy.
 */
typedef enum {
	GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED,
	GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID,
	GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID
} GMimeDkimCryptographicValidity;

/**
 * GMimeDkimBodyCoverage:
 * @GMIME_DKIM_BODY_COVERAGE_UNKNOWN: The canonicalized body was not measured.
 * @GMIME_DKIM_BODY_COVERAGE_FULL: The whole canonicalized body was selected.
 * @GMIME_DKIM_BODY_COVERAGE_PARTIAL: Only a prefix of the canonicalized body was selected.
 * @GMIME_DKIM_BODY_COVERAGE_LENGTH_EXCEEDS_BODY: The declared limit exceeds the measured length.
 *
 * Coverage describes the message, not whether the signature authenticated it.
 */
typedef enum {
	GMIME_DKIM_BODY_COVERAGE_UNKNOWN,
	GMIME_DKIM_BODY_COVERAGE_FULL,
	GMIME_DKIM_BODY_COVERAGE_PARTIAL,
	GMIME_DKIM_BODY_COVERAGE_LENGTH_EXCEEDS_BODY
} GMimeDkimBodyCoverage;

#define GMIME_TYPE_DKIM_SIGNATURE_VALIDATION_RESULT (g_mime_dkim_signature_validation_result_get_type ())

/**
 * GMimeDkimSignatureValidationResult:
 *
 * The outcome of verifying a single DKIM signature and the metadata available
 * from its header. A malformed signature may yield only partial metadata.
 */
G_DECLARE_FINAL_TYPE (GMimeDkimSignatureValidationResult, g_mime_dkim_signature_validation_result, GMIME, DKIM_SIGNATURE_VALIDATION_RESULT, GObject)

GMimeDkimSignatureValidationResult *g_mime_dkim_signature_validation_result_new (GMimeDkimSignatureStatus status,
										const char *domain, const char *selector,
										GMimeHeader *header);

GMimeDkimSignatureStatus g_mime_dkim_signature_validation_result_get_status (GMimeDkimSignatureValidationResult *result);
GMimeDkimCryptographicValidity g_mime_dkim_signature_validation_result_get_cryptographic_validity (GMimeDkimSignatureValidationResult *result);
GMimeDkimCryptographicValidity g_mime_dkim_signature_validation_result_get_body_hash_status (GMimeDkimSignatureValidationResult *result);
const char *g_mime_dkim_signature_validation_result_get_domain (GMimeDkimSignatureValidationResult *result);
const char *g_mime_dkim_signature_validation_result_get_selector (GMimeDkimSignatureValidationResult *result);
const char *g_mime_dkim_signature_validation_result_get_identity (GMimeDkimSignatureValidationResult *result);
const char *g_mime_dkim_signature_validation_result_get_algorithm (GMimeDkimSignatureValidationResult *result);
GMimeHeader *g_mime_dkim_signature_validation_result_get_header (GMimeDkimSignatureValidationResult *result);
const char *g_mime_dkim_signature_validation_result_get_reason (GMimeDkimSignatureValidationResult *result);
const GError *g_mime_dkim_signature_validation_result_get_error (GMimeDkimSignatureValidationResult *result);
gint64 g_mime_dkim_signature_validation_result_get_creation_timestamp (GMimeDkimSignatureValidationResult *result);
gint64 g_mime_dkim_signature_validation_result_get_expiration_timestamp (GMimeDkimSignatureValidationResult *result);
gboolean g_mime_dkim_signature_validation_result_get_expired (GMimeDkimSignatureValidationResult *result, gboolean *expired);
GMimeDkimBodyCoverage g_mime_dkim_signature_validation_result_get_body_coverage (GMimeDkimSignatureValidationResult *result);
gboolean g_mime_dkim_signature_validation_result_get_body_length_limit (GMimeDkimSignatureValidationResult *result, guint64 *length);
gboolean g_mime_dkim_signature_validation_result_get_canonicalized_body_length (GMimeDkimSignatureValidationResult *result, guint64 *length);

GMimeAuthenticationMethodResult *g_mime_dkim_signature_validation_result_to_authentication_method_result (GMimeDkimSignatureValidationResult *result);

G_END_DECLS

#endif /* GMIME_DKIM_RESULT_H */
