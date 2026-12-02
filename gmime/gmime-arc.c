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

/* RFC 8617 validation and sealing */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <string.h>

#include "gmime-arc.h"
#include "gmime-authentication-results.h"
#include "gmime-dkim-backend-private.h"
#include "gmime-dkim-private.h"
#include "gmime-error.h"
#include "gmime-parse-utils.h"

#define MAX_INSTANCE 50

struct _GMimeArcHeaderValidationResult {
	GObject parent;
	GMimeHeader *header;
	GMimeArcChainStatus status;
	GError *error;
	gint64 created, expires;
	gboolean expiry_known, expired;
};

struct _GMimeArcValidationResult {
	GObject parent;
	GMimeArcChainStatus chain;
	GError *error;
	GMimeArcHeaderValidationResult *ams;
	GPtrArray *seals;
};

G_DEFINE_TYPE (GMimeArcHeaderValidationResult, g_mime_arc_header_validation_result, G_TYPE_OBJECT)
G_DEFINE_TYPE (GMimeArcValidationResult, g_mime_arc_validation_result, G_TYPE_OBJECT)

static void
g_mime_arc_header_validation_result_finalize (GObject *object)
{
	GMimeArcHeaderValidationResult *result = GMIME_ARC_HEADER_VALIDATION_RESULT (object);
	g_clear_object (&result->header);
	g_clear_error (&result->error);
	G_OBJECT_CLASS (g_mime_arc_header_validation_result_parent_class)->finalize (object);
}

static void
g_mime_arc_header_validation_result_class_init (GMimeArcHeaderValidationResultClass *klass)
{
	G_OBJECT_CLASS (klass)->finalize = g_mime_arc_header_validation_result_finalize;
}

static void
g_mime_arc_header_validation_result_init (GMimeArcHeaderValidationResult *result)
{
	result->created = result->expires = -1;
}

/**
 * g_mime_arc_header_validation_result_new:
 * @header: an ARC message signature or seal
 * @status: externally supplied verdict
 *
 * Does not verify the header or parse timestamps.
 *
 * Returns: (transfer full): the recorded evidence
 */
GMimeArcHeaderValidationResult *
g_mime_arc_header_validation_result_new (GMimeHeader *header, GMimeArcChainStatus status)
{
	GMimeArcHeaderValidationResult *result;

	g_return_val_if_fail (GMIME_IS_HEADER (header), NULL);
	g_return_val_if_fail (status >= GMIME_ARC_CHAIN_NONE && status <= GMIME_ARC_CHAIN_FAIL, NULL);

	result = g_object_new (GMIME_TYPE_ARC_HEADER_VALIDATION_RESULT, NULL);
	result->header = g_object_ref (header);
	result->status = status;

	return result;
}

/**
 * g_mime_arc_header_validation_result_get_header:
 * @result: header validation result
 *
 * Returns: (transfer none): the original header
 */
GMimeHeader *
g_mime_arc_header_validation_result_get_header (GMimeArcHeaderValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_HEADER_VALIDATION_RESULT (result), NULL);

	return result->header;
}

/**
 * g_mime_arc_header_validation_result_get_status:
 * @result: header validation result
 *
 * Returns: the verdict for this header, independent of other headers in the chain
 */
GMimeArcChainStatus
g_mime_arc_header_validation_result_get_status (GMimeArcHeaderValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_HEADER_VALIDATION_RESULT (result), GMIME_ARC_CHAIN_FAIL);

	return result->status;
}

/**
 * g_mime_arc_header_validation_result_get_creation_timestamp:
 * @result: header validation result
 *
 * Returns: the claimed creation time in Unix seconds, or -1 if unavailable
 */
gint64
g_mime_arc_header_validation_result_get_creation_timestamp (GMimeArcHeaderValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_HEADER_VALIDATION_RESULT (result), -1);

	return result->created;
}

/**
 * g_mime_arc_header_validation_result_get_expiration_timestamp:
 * @result: header validation result
 *
 * Returns: the newest message signature's expiration in Unix seconds, or -1 for seals or an unavailable expiration
 */
gint64
g_mime_arc_header_validation_result_get_expiration_timestamp (GMimeArcHeaderValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_HEADER_VALIDATION_RESULT (result), -1);

	return result->expires;
}

/**
 * g_mime_arc_header_validation_result_get_expired:
 * @result: header validation result
 * @expired: (out) (optional): whether the signature had expired at verification time
 *
 * Returns: %TRUE if known. A missing x= on a verified or attempted message
 * signature means not expired; an unusable x= or a seal has no expiration state.
 */
gboolean
g_mime_arc_header_validation_result_get_expired (GMimeArcHeaderValidationResult *result, gboolean *expired)
{
	g_return_val_if_fail (GMIME_IS_ARC_HEADER_VALIDATION_RESULT (result), FALSE);

	if (result->expiry_known && expired)
		*expired = result->expired;

	return result->expiry_known;
}

/**
 * g_mime_arc_header_validation_result_get_error:
 * @result: header validation result
 *
 * Returns: (transfer none) (nullable): the diagnostic for this header
 */
const GError *
g_mime_arc_header_validation_result_get_error (GMimeArcHeaderValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_HEADER_VALIDATION_RESULT (result), NULL);

	return result->error;
}

static void
g_mime_arc_validation_result_finalize (GObject *object)
{
	GMimeArcValidationResult *result = GMIME_ARC_VALIDATION_RESULT (object);

	g_clear_object (&result->ams);
	g_ptr_array_unref (result->seals);
	g_clear_error (&result->error);

	G_OBJECT_CLASS (g_mime_arc_validation_result_parent_class)->finalize (object);
}

static void
g_mime_arc_validation_result_class_init (GMimeArcValidationResultClass *klass)
{
	G_OBJECT_CLASS (klass)->finalize = g_mime_arc_validation_result_finalize;
}

static void
g_mime_arc_validation_result_init (GMimeArcValidationResult *result)
{
	result->seals = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * g_mime_arc_validation_result_get_chain:
 * @result: ARC validation result
 *
 * Returns: the verdict for the whole chain
 */
GMimeArcChainStatus
g_mime_arc_validation_result_get_chain (GMimeArcValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_VALIDATION_RESULT (result), GMIME_ARC_CHAIN_FAIL);

	return result->chain;
}

/**
 * g_mime_arc_validation_result_get_error:
 * @result: ARC validation result
 *
 * Returns: (transfer none) (nullable): the first structural or verification failure
 */
const GError *
g_mime_arc_validation_result_get_error (GMimeArcValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_VALIDATION_RESULT (result), NULL);

	return result->error;
}

/**
 * g_mime_arc_validation_result_get_message_signature:
 * @result: ARC validation result
 *
 * Returns: (transfer none) (nullable): evidence for the newest message signature, if checked
 */
GMimeArcHeaderValidationResult *
g_mime_arc_validation_result_get_message_signature (GMimeArcValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_VALIDATION_RESULT (result), NULL);

	return result->ams;
}

/**
 * g_mime_arc_validation_result_get_seal_count:
 * @result: ARC validation result
 *
 * Returns: the number of seal results
 */
guint
g_mime_arc_validation_result_get_seal_count (GMimeArcValidationResult *result)
{
	g_return_val_if_fail (GMIME_IS_ARC_VALIDATION_RESULT (result), 0);

	return result->seals->len;
}

/**
 * g_mime_arc_validation_result_get_seal:
 * @result: ARC validation result
 * @instance: one-based ARC instance number
 *
 * Returns: (transfer none) (nullable): evidence for this instance's seal, or %NULL if unavailable
 */
GMimeArcHeaderValidationResult *
g_mime_arc_validation_result_get_seal (GMimeArcValidationResult *result, guint instance)
{
	g_return_val_if_fail (GMIME_IS_ARC_VALIDATION_RESULT (result), NULL);

	return instance > 0 && instance <= result->seals->len ? result->seals->pdata[instance - 1] : NULL;
}

typedef enum {
	ARC_AUTHENTICATION_RESULTS,
	ARC_MESSAGE_SIGNATURE,
	ARC_SEAL
} ArcField;

typedef struct {
	const char *raw[3];
	guint ams_index, seal_index;
	gint64 created, expires;
	gboolean has_x;
} ArcSet;

typedef struct {
	ArcSet sets[MAX_INSTANCE + 1];
	guint highest;
} ArcChain;

static gboolean
invalid (GError **error, const char *message)
{
	g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_PROTOCOL_ERROR, message);
	return FALSE;
}

/* All three ARC fields begin with the same instance production. */
static guint
read_instance (const char *value, const char **tail, GError **error)
{
	const char *p = value, *start, *end = value + strlen (value);
	guint n;

	if (!_g_mime_parse_cfws (value, &p, end, error) || *p++ != 'i' ||
	    !_g_mime_parse_cfws (value, &p, end, error) || *p++ != '=' ||
	    !_g_mime_parse_cfws (value, &p, end, error))
		goto fail;

	start = p;

	for (n = 0; g_ascii_isdigit (*p); p++) {
		if (p - start == 2)
			goto fail;

		n = n * 10 + (*p - '0');
	}

	if (!n || n > MAX_INSTANCE || !_g_mime_parse_cfws (value, &p, end, error) || *p++ != ';')
		goto fail;

	if (tail)
		*tail = p;

	return n;

fail:
	if (error && !*error)
		invalid (error, "Invalid ARC instance (expected 1..50).");
	return 0;
}

static gboolean
valid_aar_payload (const char *value, GError **error)
{
	GMimeAuthenticationResults *ar;
	gboolean valid;
	int unused;

	if (!(ar = g_mime_authentication_results_parse (value, -1, error)))
		return FALSE;

	valid = g_mime_authentication_results_get_authentication_service_identifier (ar) &&
		!g_mime_authentication_results_get_instance (ar, &unused);
	g_object_unref (ar);

	if (!valid)
		return invalid (error, "Expected an Authentication-Results payload, without an instance.");

	return TRUE;
}

/* Accept pre-folded local assessments (e.g. from a header formatter), but
 * never let local input add another header or terminate the header block. */
static gboolean
valid_aar_wire (const char *aar, GError **error)
{
	const guchar *inptr = (const guchar *) aar;
	gsize column = 0;

	while (*inptr) {
		if (*inptr == '\r' && inptr[1] == '\n' && (inptr[2] == ' ' || inptr[2] == '\t')) {
			inptr += 2;
			column = 0;
			continue;
		}

		if (++column > 998 || *inptr == 127 || (*inptr < 32 && *inptr != '\t'))
			return invalid (error, "Invalid control byte, line break or overlong ARC-Authentication-Results line.");

		inptr++;
	}

	if (!g_utf8_validate (aar, -1, NULL))
		return invalid (error, "Invalid UTF-8 in ARC-Authentication-Results.");

	return TRUE;
}

static gboolean
collect (GPtrArray *fields_raw, ArcChain *chain, gboolean failed, GError **error)
{
	static const char * const names[] = { "ARC-Authentication-Results", "ARC-Message-Signature", "ARC-Seal" };
	guint j, field, instance;

	for (j = 0; j < fields_raw->len; j++) {
		const char *raw = fields_raw->pdata[j];
		const char *colon = strchr (raw, ':');
		const char *tail;
		gsize len = colon - raw;
		ArcSet *set;

		/* Match the DKIM reader's treatment of obsolete WSP before ':';
		 * otherwise a malformed duplicate could disappear from the chain. */
		while (len && (raw[len - 1] == ' ' || raw[len - 1] == '\t'))
			len--;

		for (field = ARC_AUTHENTICATION_RESULTS; field <= ARC_SEAL; field++) {
			if (len == strlen (names[field]) && !g_ascii_strncasecmp (raw, names[field], len))
				break;
		}

		if (field > ARC_SEAL)
			continue;

		if (!(instance = read_instance (colon + 1, &tail, error)))
			return FALSE;

		chain->highest = MAX (instance, chain->highest);
		set = &chain->sets[instance];

		if (set->raw[field]) {
			/* Duplicate seals would make the most recent cv ambiguous. */
			if (!failed || field == ARC_SEAL)
				return invalid (error, "Duplicate field in ARC set.");
		}

		set->raw[field] = raw;

		if (field == ARC_MESSAGE_SIGNATURE)
			set->ams_index = j;
		else if (field == ARC_SEAL)
			set->seal_index = j;

		if (!failed && field == ARC_AUTHENTICATION_RESULTS && !valid_aar_payload (tail, error))
			return FALSE;

		if (!failed && field == ARC_MESSAGE_SIGNATURE) {
			/* Even a superseded Arc-Message-Signature must identify its set unambiguously. */
			GHashTable *tags = _g_mime_dkim_parse_tags (raw, error);

			if (!tags)
				return FALSE;

			_g_mime_dkim_read_timestamps (tags, &set->created, &set->expires);
			set->has_x = g_hash_table_contains (tags, "x");
			g_hash_table_unref (tags);
		}
	}

	return TRUE;
}

static gboolean
complete_chain (const ArcChain *chain, GError **error)
{
	guint n;

	for (n = 1; n <= chain->highest; n++) {
		const ArcSet *set = &chain->sets[n];
		GHashTable *tags = NULL;
		const char *cv;

		if (!set->raw[ARC_AUTHENTICATION_RESULTS] || !set->raw[ARC_MESSAGE_SIGNATURE] || !set->raw[ARC_SEAL])
			return invalid (error, "Missing field or gap in ARC chain.");

		if (!(tags = _g_mime_dkim_parse_tags (set->raw[ARC_SEAL], error)))
			return FALSE;

		cv = g_hash_table_lookup (tags, "cv");

		/* The first custodian saw no chain. Every subsequent custodian
		 * must attest to having validated the chain at receipt. */
		gboolean valid = cv && !g_ascii_strcasecmp (cv, n == 1 ? "none" : "pass");
		g_hash_table_unref (tags);

		if (!valid)
			return invalid (error, "Invalid or failed ARC chain validation status.");
	}

	return TRUE;
}

static void
seal_digest (const ArcChain *chain, guint first, guint last, const char *empty_seal, guint8 digest[32])
{
	GChecksum *sum = g_checksum_new (G_CHECKSUM_SHA256);
	gsize length = 32;
	guint n;

	/* RFC 8617 5.1.1: instance order, not transport header order. All
	 * earlier b= values remain intact. Only the seal being checked has
	 * an empty b= and, like a DKIM-Signature, no terminating CRLF. */
	for (n = first; n <= last; n++) {
		const ArcSet *set = &chain->sets[n];

		_g_mime_dkim_hash_header (sum, set->raw[ARC_AUTHENTICATION_RESULTS], TRUE, TRUE);
		_g_mime_dkim_hash_header (sum, set->raw[ARC_MESSAGE_SIGNATURE], TRUE, TRUE);
		_g_mime_dkim_hash_header (sum, n == last ? empty_seal : set->raw[ARC_SEAL], TRUE, n != last);
	}

	g_checksum_get_digest (sum, digest, &length);
	g_checksum_free (sum);
}

static gboolean
verify_seal (const ArcChain *chain, guint n, GResolver *resolver, GHashTable *cache, GCancellable *cancellable,
	     GMimeArcHeaderValidationResult *result, GError **error)
{
	const char *a, *d, *s, *b, *t, *raw = chain->sets[n].raw[ARC_SEAL];
	GHashTable *tags = _g_mime_dkim_parse_tags (raw, error);
	GBytes *signature = NULL, *key = NULL;
	GError *verify_error = NULL;
	char *empty_seal = NULL;
	gboolean valid = FALSE;
	gboolean ed25519;
	guint8 digest[32];
	gint64 ignored;

	if (!tags)
		return FALSE;

	_g_mime_dkim_read_timestamps (tags, &result->created, &ignored);
	a = g_hash_table_lookup (tags, "a");
	d = g_hash_table_lookup (tags, "d");
	s = g_hash_table_lookup (tags, "s");
	b = g_hash_table_lookup (tags, "b");
	t = g_hash_table_lookup (tags, "t");

	ed25519 = a && !g_ascii_strcasecmp (a, "ed25519-sha256");

	if ((!ed25519 && (!a || g_ascii_strcasecmp (a, "rsa-sha256"))) ||
	    !d || !_g_mime_dkim_valid_domain (d, FALSE) || !s || !_g_mime_dkim_valid_domain (s, TRUE) ||
	    !b || !(signature = _g_mime_dkim_decode_base64 (b)) ||
	    (t && (!*t || strlen (t) > 12 || strspn (t, "0123456789") != strlen (t))) ||
	    g_hash_table_contains (tags, "h")) {
		invalid (error, "Invalid or unsupported ARC-Seal tag.");
		goto done;
	}

	if (!(empty_seal = _g_mime_dkim_strip_b (raw, error)))
		goto done;

	seal_digest (chain, 1, n, empty_seal, digest);

	if (!(key = _g_mime_dkim_lookup_key_full (resolver, cache, d, s, ed25519, FALSE, cancellable, error)))
		goto done;

	valid = _g_mime_dkim_verify_digest (ed25519, key, digest, signature, &verify_error);

	if (!valid) {
		if (verify_error)
			g_propagate_error (error, verify_error);
		else
			invalid (error, "ARC-Seal signature mismatch.");
	}

done:
	g_clear_pointer (&key, g_bytes_unref);
	g_clear_pointer (&signature, g_bytes_unref);
	g_free (empty_seal);
	g_hash_table_unref (tags);

	return valid;
}

/**
 * g_mime_arc_verify:
 * @message: Received message, before local changes.
 * @resolver: (nullable): TXT resolver, or %NULL for the default resolver.
 * @flags: expiration policy for the newest message signature
 * @cancellable: (nullable): Cancellation object.
 * @error: return location for cancellation or an error serializing message headers
 *
 * Verifies the most recent ARC-Message-Signature and all ARC seals. No DNS requests are
 * needed for a message with no ARC sets. Do not treat PASS as a policy
 * decision. DNS errors and invalid signatures produce a failing result, not
 * %NULL. Individual seal diagnostics remain available when the AMS fails.
 * Expiration is advisory unless explicitly rejected after successful verification.
 *
 * Returns: (transfer full) (nullable): the validation result, or %NULL on operational failure
 */
GMimeArcValidationResult *
g_mime_arc_verify (GMimeMessage *message, GResolver *resolver, GMimeArcVerifyFlags flags, GCancellable *cancellable, GError **error)
{
	GMimeArcValidationResult *result;
	GMimeArcHeaderValidationResult *ams;
	const ArcSet *latest;
	ArcChain chain = { 0 };
	GHashTable *cache = NULL;
	GPtrArray *objects, *fields;
	gint64 now = g_get_real_time () / G_USEC_PER_SEC;
	guint n;

	g_return_val_if_fail (GMIME_IS_MESSAGE (message), NULL);
	g_return_val_if_fail (!(flags & ~GMIME_ARC_VERIFY_FLAGS_REJECT_EXPIRED_MESSAGE_SIGNATURES), NULL);

	if (g_cancellable_set_error_if_cancelled (cancellable, error))
		return NULL;

	objects = g_ptr_array_new_with_free_func (g_object_unref);

	if (!(fields = _g_mime_dkim_get_headers_full (message, objects, error))) {
		g_ptr_array_unref (objects);
		return NULL;
	}

	result = g_object_new (GMIME_TYPE_ARC_VALIDATION_RESULT, NULL);

	if (!collect (fields, &chain, FALSE, &result->error) || !complete_chain (&chain, &result->error)) {
		result->chain = GMIME_ARC_CHAIN_FAIL;
		goto done;
	}

	if (!chain.highest)
		goto done;

	/* An intermediary can legitimately rewrite a subject or body. Only the last
	 * Arc-Message-Signature authenticates the message in its current form. */
	cache = _g_mime_dkim_lookup_cache_new ();
	resolver = resolver ? g_object_ref (resolver) : g_resolver_get_default ();
	latest = &chain.sets[chain.highest];
	ams = result->ams = g_mime_arc_header_validation_result_new (objects->pdata[latest->ams_index], GMIME_ARC_CHAIN_FAIL);
	ams->created = latest->created;
	ams->expires = latest->expires;
	ams->expiry_known = !latest->has_x || ams->expires >= 0;
	ams->expired = ams->expires >= 0 && ams->expires < now;

	if (_g_mime_dkim_verify_header (message, fields, latest->ams_index, TRUE, resolver, cache, cancellable, &ams->error)) {
		if (ams->expired && (flags & GMIME_ARC_VERIFY_FLAGS_REJECT_EXPIRED_MESSAGE_SIGNATURES))
			invalid (&ams->error, "signature expired");
		else
			ams->status = GMIME_ARC_CHAIN_PASS;
	}

	if (ams->error) {
		if (g_error_matches (ams->error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_propagate_error (error, g_steal_pointer (&ams->error));
			g_clear_object (&result);
			goto done;
		}

		result->error = g_error_copy (ams->error);
	}

	/* A valid last seal alone does not authenticate any earlier sealer. */
	for (n = 1; n <= chain.highest; n++)
		g_ptr_array_add (result->seals, g_mime_arc_header_validation_result_new (objects->pdata[chain.sets[n].seal_index], GMIME_ARC_CHAIN_FAIL));

	for (n = chain.highest; n > 0; n--) {
		GMimeArcHeaderValidationResult *seal = result->seals->pdata[n - 1];

		if (verify_seal (&chain, n, resolver, cache, cancellable, seal, &seal->error)) {
			seal->status = GMIME_ARC_CHAIN_PASS;
		} else if (g_error_matches (seal->error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
			g_propagate_error (error, g_steal_pointer (&seal->error));
			g_clear_object (&result);
			goto done;
		} else if (!result->error) {
			result->error = g_error_copy (seal->error);
		}
	}

	result->chain = result->error ? GMIME_ARC_CHAIN_FAIL : GMIME_ARC_CHAIN_PASS;

done:
	if (cache) {
		g_hash_table_unref (cache);
		g_object_unref (resolver);
	}

	g_ptr_array_unref (fields);
	g_ptr_array_unref (objects);

	return result;
}

/* Fold only inside b=; folds there disappear when verifying this seal. */
static void
append_signature (GString *out, GBytes *signature)
{
	char *base64 = g_base64_encode (g_bytes_get_data (signature, NULL), g_bytes_get_size (signature));
	gsize i, len = strlen (base64);

	for (i = 0; i < len; i += 64) {
		g_string_append (out, "\r\n\t");
		g_string_append_len (out, base64 + i, MIN (len - i, 64));
	}

	g_free (base64);
}

/**
 * g_mime_arc_seal:
 * @message: Outgoing message, after any local changes.
 * @received_status: Result of verifying the incoming message **before**
 *   local changes. Never take this from an untrusted message header.
 * @authentication_results: Local Authentication-Results payload without a
 *   header name, instance or final newline (e.g. "mx.example; spf=pass").
 *   Legal CRLF folds are preserved.
 * @domain: Signing domain.
 * @selector: Signing selector.
 * @algorithm: Signing algorithm.
 * @private_key: PEM private key.
 * @header_canon: ARC-Message-Signature header canonicalization.
 * @body_canon: ARC-Message-Signature body canonicalization.
 * @headers: (array zero-terminated=1) (nullable): ARC-Message-Signature header list or %NULL for defaults.
 * @error: (nullable): Error on failure.
 *
 * Prepends a complete ARC set in place. A FAIL seal covers only the new set. Refuses
 * to extend a terminal failed chain or one where the next instance cannot safely be
 * determined.
 *
 * Returns: %TRUE on success.
 */
gboolean
g_mime_arc_seal (GMimeMessage *message, GMimeArcChainStatus received_status,
		 const char *authentication_results, const char *domain, const char *selector,
		 GMimeDkimAlgorithm algorithm, GBytes *private_key,
		 GMimeDkimCanonicalization header_canon, GMimeDkimCanonicalization body_canon,
		 const char * const *headers, GError **error)
{
	gboolean ed25519 = algorithm == GMIME_DKIM_ALGORITHM_ED25519_SHA256;
	gboolean failed = received_status == GMIME_ARC_CHAIN_FAIL;
	char *aar = NULL, *ams = NULL, *seal = NULL;
	GMimeHeader *set[3] = { NULL, NULL, NULL };
	GBytes *signature = NULL;
	gboolean result = FALSE;
	ArcChain chain = { 0 };
	GPtrArray *fields;
	guint8 digest[32];
	GString *out;
	guint n;

	g_return_val_if_fail (GMIME_IS_MESSAGE (message) && authentication_results && domain && selector && private_key, FALSE);

	if (received_status < GMIME_ARC_CHAIN_NONE || received_status > GMIME_ARC_CHAIN_FAIL ||
	    (!ed25519 && algorithm != GMIME_DKIM_ALGORITHM_RSA_SHA256) ||
	    !_g_mime_dkim_valid_domain (domain, FALSE) || !_g_mime_dkim_valid_domain (selector, TRUE)) {
		invalid (error, "Invalid ARC sealing parameters.");
		return FALSE;
	}

	if (!(fields = _g_mime_dkim_get_headers (message, error)))
		return FALSE;

	if (!collect (fields, &chain, failed, error))
		goto done;

	if ((!chain.highest) != (received_status == GMIME_ARC_CHAIN_NONE) || chain.highest == MAX_INSTANCE) {
		invalid (error, "ARC status or next instance inconsistent with outgoing message.");
		goto done;
	}

	if (!failed && !complete_chain (&chain, error))
		goto done;

	if (failed && chain.sets[chain.highest].raw[ARC_SEAL]) {
		GHashTable *tags = _g_mime_dkim_parse_tags (chain.sets[chain.highest].raw[ARC_SEAL], error);
		const char *cv;

		if (!tags)
			goto done;

		cv = g_hash_table_lookup (tags, "cv");
		gboolean terminal = cv && !g_ascii_strcasecmp (cv, "fail");

		g_hash_table_unref (tags);

		if (terminal) {
			invalid (error, "Cannot extend a terminally failed ARC chain.");
			goto done;
		}
	}

	n = chain.highest + 1;
	aar = g_strdup_printf ("ARC-Authentication-Results: i=%u; %s", n, authentication_results);

	if (!valid_aar_wire (aar, error) || !valid_aar_payload (authentication_results, error))
		goto done;

	ams = _g_mime_dkim_sign_header (message, fields, n, domain, selector, algorithm, private_key,
					header_canon, body_canon, headers, error);

	if (!ams)
		goto done;

	seal = g_strdup_printf ("ARC-Seal: i=%u; cv=%s; a=%s;\r\n\td=%s; s=%s;\r\n\tt=%" G_GINT64_FORMAT "; b=",
				n, failed ? "fail" : (n == 1 ? "none" : "pass"),
				ed25519 ? "ed25519-sha256" : "rsa-sha256", domain, selector,
				g_get_real_time () / G_USEC_PER_SEC);
	chain.sets[n].raw[ARC_AUTHENTICATION_RESULTS] = aar;
	chain.sets[n].raw[ARC_MESSAGE_SIGNATURE] = ams;

	/* There need not be a deterministic set of earlier fields when a
	 * chain is malformed. RFC 8617 §5.1.2 binds only this hop on FAIL. */
	seal_digest (&chain, failed ? n : 1, n, seal, digest);

	if (!(signature = _g_mime_dkim_sign_digest (ed25519, private_key, digest, error)))
		goto done;

	out = g_string_new (seal);
	append_signature (out, signature);
	set[0] = _g_mime_dkim_create_header (out->str, error);
	g_string_free (out, TRUE);

	if (!set[0] || !(set[1] = _g_mime_dkim_create_header (ams, error)) ||
	    !(set[2] = _g_mime_dkim_create_header (aar, error)))
		goto done;

	for (int i = 2; i >= 0; i--)
		g_mime_header_list_insert_header (g_mime_entity_get_header_list ((GMimeEntity *) message), 0, set[i]);

	result = TRUE;

done:
	for (int i = 0; i < 3; i++)
		g_clear_object (&set[i]);

	g_free (seal);
	g_free (ams);
	g_free (aar);
	g_clear_pointer (&signature, g_bytes_unref);
	g_ptr_array_unref (fields);

	return result;
}
