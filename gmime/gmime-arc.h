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

#ifndef GMIME_ARC_H
#define GMIME_ARC_H

#include <gmime/gmime-dkim.h>

G_BEGIN_DECLS

/**
 * GMimeArcChainStatus:
 * @GMIME_ARC_CHAIN_NONE: No ARC fields were present.
 * @GMIME_ARC_CHAIN_PASS: The latest AMS and every seal verified.
 * @GMIME_ARC_CHAIN_FAIL: The chain did not verify.
 *
 * A passing chain authenticates custody, not the sender, the truth of an
 * assessment, or the trustworthiness of a custodian.
 */
typedef enum {
	GMIME_ARC_CHAIN_NONE,
	GMIME_ARC_CHAIN_PASS,
	GMIME_ARC_CHAIN_FAIL
} GMimeArcChainStatus;

/**
 * GMimeArcVerifyFlags:
 * @GMIME_ARC_VERIFY_FLAGS_NONE: Report expiration without rejecting the signature.
 * @GMIME_ARC_VERIFY_FLAGS_REJECT_EXPIRED_MESSAGE_SIGNATURES: Reject an otherwise
 * valid newest ARC-Message-Signature whose expiration is known to have passed.
 */
typedef enum {
	GMIME_ARC_VERIFY_FLAGS_NONE = 0,
	GMIME_ARC_VERIFY_FLAGS_REJECT_EXPIRED_MESSAGE_SIGNATURES = 1 << 0
} GMimeArcVerifyFlags;

#define GMIME_TYPE_ARC_HEADER_VALIDATION_RESULT (g_mime_arc_header_validation_result_get_type ())

G_DECLARE_FINAL_TYPE (GMimeArcHeaderValidationResult, g_mime_arc_header_validation_result, GMIME, ARC_HEADER_VALIDATION_RESULT, GObject)

#define GMIME_TYPE_ARC_VALIDATION_RESULT (g_mime_arc_validation_result_get_type ())

G_DECLARE_FINAL_TYPE (GMimeArcValidationResult, g_mime_arc_validation_result, GMIME, ARC_VALIDATION_RESULT, GObject)

GMimeArcHeaderValidationResult *g_mime_arc_header_validation_result_new (GMimeHeader *header, GMimeArcChainStatus status);
GMimeHeader *g_mime_arc_header_validation_result_get_header (GMimeArcHeaderValidationResult *result);
GMimeArcChainStatus g_mime_arc_header_validation_result_get_status (GMimeArcHeaderValidationResult *result);
gint64 g_mime_arc_header_validation_result_get_creation_timestamp (GMimeArcHeaderValidationResult *result);
gint64 g_mime_arc_header_validation_result_get_expiration_timestamp (GMimeArcHeaderValidationResult *result);
gboolean g_mime_arc_header_validation_result_get_expired (GMimeArcHeaderValidationResult *result, gboolean *expired);
const GError *g_mime_arc_header_validation_result_get_error (GMimeArcHeaderValidationResult *result);

GMimeArcChainStatus g_mime_arc_validation_result_get_chain (GMimeArcValidationResult *result);
const GError *g_mime_arc_validation_result_get_error (GMimeArcValidationResult *result);
GMimeArcHeaderValidationResult *g_mime_arc_validation_result_get_message_signature (GMimeArcValidationResult *result);
guint g_mime_arc_validation_result_get_seal_count (GMimeArcValidationResult *result);
GMimeArcHeaderValidationResult *g_mime_arc_validation_result_get_seal (GMimeArcValidationResult *result, guint instance);

GMimeArcValidationResult *g_mime_arc_verify (GMimeMessage *message, GResolver *resolver, GMimeArcVerifyFlags flags,
					     GCancellable *cancellable, GError **error);

gboolean g_mime_arc_seal (GMimeMessage *message, GMimeArcChainStatus received_status,
			 const char *authentication_results, const char *domain, const char *selector,
			 GMimeDkimAlgorithm algorithm, GBytes *private_key,
			 GMimeDkimCanonicalization header_canon, GMimeDkimCanonicalization body_canon,
			 const char * const *headers, GError **error);

G_END_DECLS

#endif
