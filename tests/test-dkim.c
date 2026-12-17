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

#include "gmime/gmime-dkim.h"
#include "testsuite.h"
#include <string.h>

/* RFC 8463 Appendix A. Both published signatures are checked over the
 * complete wire message, not over a hash constructed by the test. */
static const char message[] =
	"DKIM-Signature: v=1; a=ed25519-sha256; c=relaxed/relaxed;\r\n"
	" d=football.example.com; i=@football.example.com;\r\n"
	" q=dns/txt; s=brisbane; t=1528637909; h=from : to :\r\n"
	" subject : date : message-id : from : subject : date;\r\n"
	" bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=;\r\n"
	" b=/gCrinpcQOoIfuHNQIbq4pgh9kyIK3AQUdt9OdqQehSwhEIug4D11Bus\r\n"
	" Fa3bT3FY5OsU7ZbnKELq+eXdp1Q1Dw==\r\n"
	"DKIM-Signature: v=1; a=rsa-sha256; c=relaxed/relaxed;\r\n"
	" d=football.example.com; i=@football.example.com;\r\n"
	" q=dns/txt; s=test; t=1528637909; h=from : to : subject :\r\n"
	" date : message-id : from : subject : date;\r\n"
	" bh=2jUSOH9NhtVGCQWNr9BrIAPreKQjO6Sn7XIkfJVOzv8=;\r\n"
	" b=F45dVWDfMbQDGHJFlXUNB2HKfbCeLRyhDXgFpEL8GwpsRe0IeIixNTe3\r\n"
	" DhCVlUrSjV4BwcVcOF6+FF3Zo9Rpo1tFOeS9mPYQTnGdaSGsgeefOsk2Jz\r\n"
	" dA+L10TeYt9BgDfQNZtKdN1WO//KgIqXP7OdEFE4LjFYNcUxZQ4FADY+8=\r\n"
	"From: Joe SixPack <joe@football.example.com>\r\n"
	"To: Suzie Q <suzie@shopping.example.net>\r\n"
	"Subject: Is dinner ready?\r\n"
	"Date: Fri, 11 Jul 2003 21:00:37 -0700 (PDT)\r\n"
	"Message-ID: <20030712040037.46341.5F8J@football.example.com>\r\n\r\n"
	"Hi.\r\n\r\nWe lost the game.  Are you hungry yet?\r\n\r\nJoe.\r\n\r\n";

static const char pem[] =
	"-----BEGIN PRIVATE KEY-----\n"
	"MC4CAQAwBQYDK2VwBCIEIJ1hsZ3v/VpguoRK9JLsLMREScVpezJpGXA7rAMcrn9g\n"
	"-----END PRIVATE KEY-----\n";

typedef struct {
	GResolver parent;
	gboolean strict, temporary_failure, revoked;
	gboolean invalid_point, include_good_key;
	const char *key_policy;
	guint lookups;
	guint cancel_on_lookup;
} DkimTestResolver;
typedef GResolverClass DkimTestResolverClass;
G_DEFINE_TYPE (DkimTestResolver, dkim_test_resolver, G_TYPE_RESOLVER)

static GList *
lookup (GResolver *resolver, const char *name, GResolverRecordType type, GCancellable *cancel, GError **error)
{
	DkimTestResolver *test = (DkimTestResolver *) resolver;
	const char *txt[3] = { NULL, NULL, NULL };

	test->lookups++;
	g_assert_cmpint (type, ==, G_RESOLVER_RECORD_TXT);
	if (test->lookups == test->cancel_on_lookup) {
		g_cancellable_cancel (cancel);
		g_cancellable_set_error_if_cancelled (cancel, error);
		return NULL;
	}
	if (test->temporary_failure) {
		g_set_error_literal (error, G_RESOLVER_ERROR, G_RESOLVER_ERROR_TEMPORARY_FAILURE, "Temporary DNS failure");
		return NULL;
	} else if (!strcmp (name, "_dmarc.football.example.com.")) {
		txt[0] = "v=DMARC1; p=reject; psd=n; adkim=s";
	} else if (!strcmp (name, "20120113._domainkey.gmail.com.")) {
		/* Archived key from MimeKit's TestData/dkim/gmail.pub. */
		txt[0] = "v=DKIM1; k=rsa; p=MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEA1Kd87/UeJjenpabgbFwh+"
			"eBCsSTrqmwIYYvywlbhbqoo2DymndFkbjOVIPIldNs/m40KF+yzMn1skyoxcTUGCQs8g3FgD2A"
			"p3ZB5DekAo5wMmk4wimDO+U8QzI3SD07y2+07wlNWwIt8svnxgdxGkVbbhzY8i+RQ9DpSVpPbF"
			"7ykQxtKXkv/ahW3KjViiAH+ghvvIhkx4xYSIc9oSwVmAl5OctMEeWUwg8Istjqz8BZeTWbf41f"
			"bNhte7Y+YqZOwq1Sd0DbvYAD9NOZK9vlfuac0598HY+vtSBczUiKERHv1yRbcaQtZFh5wtiRrN"
			"04BLUTD21MycBX5jYchHjPY/wIDAQAB";
	} else if (!strcmp (name, "weak._domainkey.football.example.com.")) {
		/* A well-formed 512-bit RSA SubjectPublicKeyInfo. */
		txt[0] = "v=DKIM1; k=rsa; p=MFwwDQYJKoZIhvcNAQEBBQADSwAwSAJBALaLXciUkLk0mJgRUmb5eQzpHO4zrVsiAiEPawDlBIRN"
			"pab87/mnQhFLR/bc9JC9jQTcbxTQzyla1xG5KvQ/MjUCAwEAAQ==";
	} else if (!strcmp (name, "brisbane._domainkey.football.example.com.")) {
		GList *records = NULL;
		if (test->revoked) {
			txt[0] = "v=DKIM1; k=ed25519; p=";
			return g_list_prepend (NULL, g_variant_ref_sink (g_variant_new ("(^as)", txt)));
		}
		if (test->invalid_point) {
			txt[0] = "v=DKIM1; k=ed25519; p=11qYAYKxCrfVS/7TyWQHO7PvpcghaiMlrwIaaPcHURo=";
			records = g_list_prepend (NULL, g_variant_ref_sink (g_variant_new ("(^as)", txt)));
			if (!test->include_good_key)
				return records;
		}
		txt[0] = "v=DKIM1; k=ed25519; p=11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
		txt[1] = test->key_policy ? test->key_policy : test->strict ? "; t=s" : NULL;
		return g_list_append (records, g_variant_ref_sink (g_variant_new ("(^as)", txt)));
	} else {
		g_assert_cmpstr (name, ==, "test._domainkey.football.example.com.");
		txt[0] = "v=DKIM1; k=rsa; p=MIGfMA0GCSqGSIb3DQEBAQUAA4GNADCBiQKBgQDkHlOQoBTzWR"
			"iGs5V6NpP3idY6Wk08a5qhdR6wy5bdOKb2jLQiY/J16JYi0Qvx/byYzCNb3W91y3FutAC"
			"DfzwQ/BC/e/8uBsCR+yz1Lxj+PL6lHvqMKrM3rG4hstT5QjvHO9PzoxZyVYLzBfO2EeC3"
			"Ip3G+2kryOTIKT+l/K4w3QIDAQAB";
	}
	return g_list_prepend (NULL, g_variant_ref_sink (g_variant_new ("(^as)", txt)));
}

static void dkim_test_resolver_init (DkimTestResolver *test) { }
static void dkim_test_resolver_class_init (DkimTestResolverClass *klass) { klass->lookup_records = lookup; }

static GMimeHeader *
signature_header (GMimeMessage *message, guint index)
{
	GMimeHeaderList *headers = g_mime_entity_get_header_list (GMIME_ENTITY (message));

	for (int i = 0; i < g_mime_header_list_get_count (headers); i++) {
		GMimeHeader *header = g_mime_header_list_get_header_at (headers, i);
		if (g_mime_header_get_id (header) == GMIME_HEADER_DKIM_SIGNATURE && !index--)
			return header;
	}
	g_assert_not_reached ();
}

static GMimeDkimSignatureValidationResult *
check_signature (GMimeMessage *message, GMimeHeader *header, GResolver *resolver)
{
	GError *error = NULL;
	GMimeDkimSignatureValidationResult *result = g_mime_dkim_verify (message, header, resolver, GMIME_DKIM_VERIFY_FLAGS_NONE, NULL, &error);

	g_assert_no_error (error);
	g_assert_nonnull (result);
	g_assert_true (g_mime_dkim_signature_validation_result_get_header (result) == header);
	return result;
}

static gboolean
verify (const char *text, guint index, GResolver *resolver)
{
	GMimeMessage *parsed = testsuite_parse_message (text, strlen (text));
	GMimeDkimSignatureValidationResult *result = check_signature (parsed, signature_header (parsed, index), resolver);
	gboolean ok = g_mime_dkim_signature_validation_result_get_status (result) == GMIME_DKIM_SIGNATURE_STATUS_PASS;
	if (!ok) {
		const GError *error = g_mime_dkim_signature_validation_result_get_error (result);
		g_assert_nonnull (error);
		g_test_message ("%s", error->message);
	}
	g_object_unref (result);
	g_object_unref (parsed);
	return ok;
}

static char *
replace (const char *text, const char *search, const char *with)
{
	const char *p = strstr (text, search);
	char *prefix = NULL;
	g_assert_nonnull (p);
	prefix = g_strndup (text, p - text);
	char *result = g_strconcat (prefix, with, p + strlen (search), NULL);
	g_free (prefix);
	return result;
}

static GMimeDkimSignatureValidationResult *
verify_result (const char *text, guint index, GResolver *resolver)
{
	GMimeMessage *parsed = testsuite_parse_message (text, strlen (text));
	GMimeDkimSignatureValidationResult *result = check_signature (parsed, signature_header (parsed, index), resolver);

	g_object_unref (parsed);
	return result;
}

static void
test_verify_all (void)
{
	const char *second = strstr (message + 1, "DKIM-Signature:");
	char *first = g_strndup (message, second - message);
	char *changed = replace (first, "s=brisbane", "s=BRISBANE");
	char *wire = g_strconcat (first, changed, second, NULL);
	GMimeMessage *parsed = testsuite_parse_message (wire, strlen (wire));
	DkimTestResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GCancellable *cancel = g_cancellable_new ();
	GError *error = NULL;
	GPtrArray *results;

	/* The second signature queries the same DNS name, but changing its s=
	 * tag invalidates its header signature. The third uses a distinct key. */
	resolver->temporary_failure = TRUE;
	results = g_mime_dkim_verify_all (parsed, 2, G_RESOLVER (resolver), GMIME_DKIM_VERIFY_FLAGS_NONE, NULL, &error);
	g_assert_no_error (error);
	g_assert_cmpuint (results->len, ==, 2);
	g_assert_cmpuint (resolver->lookups, ==, 1);
	for (guint i = 0; i < results->len; i++)
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (results->pdata[i]), ==, GMIME_DKIM_SIGNATURE_STATUS_TEMPERROR);
	g_ptr_array_unref (results);

	resolver->temporary_failure = FALSE;
	results = g_mime_dkim_verify_all (parsed, 10, G_RESOLVER (resolver), GMIME_DKIM_VERIFY_FLAGS_NONE, NULL, &error);
	g_assert_no_error (error);
	g_assert_cmpuint (results->len, ==, 3);
	g_assert_cmpuint (resolver->lookups, ==, 3);
	for (guint i = 0; i < results->len; i++) {
		g_assert_true (g_mime_dkim_signature_validation_result_get_header (results->pdata[i]) == signature_header (parsed, i));
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (results->pdata[i]), ==,
				 i == 1 ? GMIME_DKIM_SIGNATURE_STATUS_FAIL : GMIME_DKIM_SIGNATURE_STATUS_PASS);
	}
	g_ptr_array_unref (results);

	resolver->cancel_on_lookup = resolver->lookups + 2;
	results = g_mime_dkim_verify_all (parsed, 10, G_RESOLVER (resolver), GMIME_DKIM_VERIFY_FLAGS_NONE, cancel, &error);
	g_assert_null (results);
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error (&error);
	g_object_unref (parsed);

	parsed = g_mime_message_new (FALSE);
	results = g_mime_dkim_verify_all (parsed, 10, G_RESOLVER (resolver), GMIME_DKIM_VERIFY_FLAGS_NONE, NULL, &error);
	g_assert_no_error (error);
	g_assert_cmpuint (results->len, ==, 0);
	g_assert_cmpuint (resolver->lookups, ==, 5);
	g_ptr_array_unref (results);
	g_object_unref (parsed);
	g_object_unref (cancel);
	g_object_unref (resolver);
	g_free (wire);
	g_free (changed);
	g_free (first);
}

static void
test_result_outcomes (void)
{
	static const struct {
		const char *search, *replacement;
		GMimeDkimSignatureStatus status;
		GMimeDkimCryptographicValidity crypto, body;
	} cases[] = {
		{ "game.", "game!", GMIME_DKIM_SIGNATURE_STATUS_FAIL, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID },
		{ "dinner", "lunch", GMIME_DKIM_SIGNATURE_STATUS_FAIL, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID },
		{ "v=1", "v=2", GMIME_DKIM_SIGNATURE_STATUS_PERMERROR, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED },
		{ "ed25519-sha256", "rsa-sha1", GMIME_DKIM_SIGNATURE_STATUS_POLICY, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED }
	};
	DkimTestResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GMimeDkimSignatureValidationResult *result = verify_result (message, 1, G_RESOLVER (resolver));
	gboolean expired;
	guint64 length;

	/* The result retains the selected signature and its metadata after the
	 * parsed message is released; index 1 is the RFC vector's RSA signature. */
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PASS);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_hash_status (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID);
	g_assert_cmpstr (g_mime_dkim_signature_validation_result_get_domain (result), ==, "football.example.com");
	g_assert_cmpstr (g_mime_dkim_signature_validation_result_get_identity (result), ==, "@football.example.com");
	g_assert_cmpstr (g_mime_dkim_signature_validation_result_get_selector (result), ==, "test");
	g_assert_cmpstr (g_mime_dkim_signature_validation_result_get_algorithm (result), ==, "rsa-sha256");
	g_assert_nonnull (g_mime_dkim_signature_validation_result_get_header (result));
	g_assert_nonnull (strstr (g_mime_header_get_value (g_mime_dkim_signature_validation_result_get_header (result)), "s=test;"));
	g_assert_null (g_mime_dkim_signature_validation_result_get_error (result));
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_creation_timestamp (result), ==, 1528637909);
	g_assert_true (g_mime_dkim_signature_validation_result_get_expired (result, &expired));
	g_assert_false (expired);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_coverage (result), ==, GMIME_DKIM_BODY_COVERAGE_FULL);
	g_assert_false (g_mime_dkim_signature_validation_result_get_body_length_limit (result, &length));
	g_object_unref (result);

	for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
		char *wire = replace (message, cases[i].search, cases[i].replacement);
		result = verify_result (wire, 0, G_RESOLVER (resolver));
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, cases[i].status);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, cases[i].crypto);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_hash_status (result), ==, cases[i].body);
		g_assert_nonnull (g_mime_dkim_signature_validation_result_get_reason (result));
		g_object_unref (result);
		g_free (wire);
	}

	char *weak = replace (message, "s=test", "s=weak");
	result = verify_result (weak, 1, G_RESOLVER (resolver));
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_POLICY);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_hash_status (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID);
	g_object_unref (result);
	g_free (weak);

	resolver->temporary_failure = TRUE;
	result = verify_result (message, 0, G_RESOLVER (resolver));
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_TEMPERROR);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);
	g_assert_error (g_mime_dkim_signature_validation_result_get_error (result), G_RESOLVER_ERROR, G_RESOLVER_ERROR_TEMPORARY_FAILURE);
	g_object_unref (result);
	g_object_unref (resolver);
}

static void
test_result_authentication_results (void)
{
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	char *folded = replace (message, "b=F45dVWDf", "b= F45d\r\n\tVWDf");
	GMimeDkimSignatureValidationResult *result = verify_result (folded, 1, resolver);
	GMimeAuthenticationMethodResult *method = g_mime_dkim_signature_validation_result_to_authentication_method_result (result);
	const char *prefix = NULL;

	g_assert_cmpstr (g_mime_authentication_method_result_get_method (method), ==, "dkim");
	g_assert_cmpstr (g_mime_authentication_method_result_get_result (method), ==, "pass");
	for (int i = 0; i < g_mime_authentication_method_result_get_property_count (method); i++) {
		GMimeAuthenticationMethodProperty *property = g_mime_authentication_method_result_get_property (method, i);
		if (!strcmp (g_mime_authentication_method_property_get_property_type (property), "header") &&
		    !strcmp (g_mime_authentication_method_property_get_property (property), "b"))
			prefix = g_mime_authentication_method_property_get_value (property);
	}
	g_assert_cmpstr (prefix, ==, "F45dVWDf");
	g_object_unref (method);
	g_object_unref (result);
	g_free (folded);
	g_object_unref (resolver);
}

static void
test_dmarc_identity (void)
{
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GMimeDmarcVerifier *verifier = g_mime_dmarc_verifier_new (resolver);
	char *tampered = replace (message, "lost the game", "won the game");
	const char *inputs[] = { message, tampered };

	for (guint i = 0; i < G_N_ELEMENTS (inputs); i++) {
		GMimeMessage *parsed = testsuite_parse_message (inputs[i], strlen (inputs[i]));
		GError *error = NULL;
		GMimeDmarcResult *result = g_mime_dmarc_verifier_verify (verifier, parsed, NULL, NULL, &error);

		g_assert_no_error (error);
		g_assert_nonnull (result);
		g_assert_cmpint (g_mime_dmarc_result_get_status (result), ==, i ? GMIME_DMARC_STATUS_FAIL : GMIME_DMARC_STATUS_PASS);
		g_assert_cmpint (g_mime_dmarc_result_get_dkim_aligned (result), ==, !i);
		g_mime_dmarc_result_free (result);
		g_object_unref (parsed);
	}
	g_free (tampered);
	g_object_unref (verifier);
	g_object_unref (resolver);
}

static void
test_rfc (void)
{
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	char *fold = replace (message, "Subject: Is dinner", "SuBJECT \t:\tIs\r\n\t dinner");
	char *body_wsp = replace (fold, "game.  Are", "game.\t Are");
	char *body_change = replace (message, "game.", "game!");
	char *header_change = replace (message, "dinner", "lunch");
	char *insertion = replace (message, "To: Suzie", "Subject: Inserted\r\nTo: Suzie");
	char *bad_ed = replace (message, "/gCr", "AgCr");

	for (guint i = 0; i < 2; i++) {
		g_assert_true (verify (message, i, resolver));
		g_assert_true (verify (body_wsp, i, resolver));
		g_assert_false (verify (body_change, i, resolver));
		g_assert_false (verify (header_change, i, resolver));
		g_assert_false (verify (insertion, i, resolver));
	}
	g_assert_false (verify (bad_ed, 0, resolver));
	g_assert_true (verify (bad_ed, 1, resolver));
	g_free (bad_ed);
	g_free (insertion);
	g_free (header_change);
	g_free (body_change);
	g_free (body_wsp);
	g_free (fold);
	g_object_unref (resolver);
}

static void
test_key_policy_refresh (void)
{
	static const char *const policies[] = { "; h=sha1", "; s=other", "; h=sha256; s=email" };
	DkimTestResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);

	/* Populate the parsed-key cache, then change DNS without changing p=. */
	g_assert_true (verify (message, 0, G_RESOLVER (resolver)));
	for (guint i = 0; i < G_N_ELEMENTS (policies); i++) {
		resolver->key_policy = policies[i];
		g_assert_cmpint (verify (message, 0, G_RESOLVER (resolver)), ==, i == 2);
	}

	resolver->key_policy = NULL;
	resolver->revoked = TRUE;
	g_assert_false (verify (message, 0, G_RESOLVER (resolver)));
	resolver->revoked = FALSE;
	resolver->invalid_point = TRUE;
	g_assert_false (verify (message, 0, G_RESOLVER (resolver)));
	resolver->invalid_point = FALSE;
	g_assert_true (verify (message, 0, G_RESOLVER (resolver)));
	g_assert_cmpuint (resolver->lookups, ==, 7);
	g_object_unref (resolver);
}

static void
test_prefix (void)
{
	/* Independently computed Ed25519 signature over simple/simple bytes.
	 * Folding inside b= disappears, but the semicolon and extension after
	 * it stay in the hash. l=3 ends in the middle of a body line. */
	static const char vector[] =
		"DKIM-Signature: v=1; a=ed25519-sha256; d=football.example.com;\r\n"
		" s=brisbane; h=from:x-slot:x-slot; l=3; i=me@sub.football.example.com;\r\n"
		" bh=tdQEXD9Gb6kf4sxqvnkjKhpXzfEE96JucW4KHieJ33g=; b= \r\n"
		" cNX0mKy2fL8RZDU1qfF2QPOnoPH8FWTjaywk5+MATZn1b7cRdI7D6vNdvzg+A1pHQJbXPJuf581iSWb2AVpyBg==\t; ext=test\r\n"
		"X-Slot: first\r\nFrom: A\r\nX-Slot: second\r\n\r\nABC some unsigned tail";
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	char *prefix = replace (vector, "ABC", "XBC");
	char *tail = replace (vector, "some unsigned tail", "changed");
	char *ext = replace (vector, "ext=test", "ext=TEST");
	char *slot = replace (vector, "first", "First");
	g_assert_true (verify (vector, 0, resolver));
	g_assert_true (verify (tail, 0, resolver));
	g_assert_false (verify (prefix, 0, resolver));
	g_assert_false (verify (ext, 0, resolver));
	g_assert_false (verify (slot, 0, resolver));
	((DkimTestResolver *) resolver)->strict = TRUE;
	g_assert_false (verify (vector, 0, resolver));
	GMimeDkimSignatureValidationResult *result = verify_result (vector, 0, resolver);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PERMERROR);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);
	g_object_unref (result);
	g_free (slot);
	g_free (ext);
	g_free (tail);
	g_free (prefix);
	g_object_unref (resolver);
}

static void
test_result_expiration (void)
{
	/* Independently signed with the fixture's Ed25519 key. Both t= and x=
	 * are covered by b=; adding x= to an existing signature would invalidate it. */
	static const char expired[] =
		"DKIM-Signature: v=1; a=ed25519-sha256; c=relaxed/simple; d=football.example.com;\r\n"
		" s=brisbane; t=1000; x=1001; h=from; l=3; bh=Jv/ViGJTkGo2p+oPbiYFb8NkcmJstIlLyxAKNNxp0ds=;\r\n"
		" b=ym4gZWrXpRhq0+4/YdVO9v7Tc3Fy6fr59/54tLw10AegERd9llXyGCs4iGCSeTMgtQfDe398hIjraSrCpqv7Ag==\r\n"
		"From: a\r\n\r\nA\r\n";
	DkimTestResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GMimeMessage *parsed = testsuite_parse_message (expired, sizeof expired - 1);
	gboolean is_expired;
	GMimeDkimSignatureValidationResult *result;
	GError *error = NULL;

	result = check_signature (parsed, signature_header (parsed, 0), G_RESOLVER (resolver));
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PERMERROR);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_hash_status (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);
	g_assert_true (g_mime_dkim_signature_validation_result_get_expired (result, &is_expired));
	g_assert_true (is_expired);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_coverage (result), ==, GMIME_DKIM_BODY_COVERAGE_UNKNOWN);
	g_assert_cmpuint (resolver->lookups, ==, 0);
	g_object_unref (result);

	for (int tampered = 0; tampered <= 1; tampered++) {
		if (tampered) {
			char *changed = replace (expired, "From: a", "From: b");
			g_object_unref (parsed);
			parsed = testsuite_parse_message (changed, strlen (changed));
			g_free (changed);
		}
		result = g_mime_dkim_verify (parsed, signature_header (parsed, 0), G_RESOLVER (resolver),
					     GMIME_DKIM_VERIFY_FLAGS_VERIFY_EXPIRED_SIGNATURES, NULL, &error);
		g_assert_no_error (error);
		g_assert_nonnull (result);
		g_assert_true (g_mime_dkim_signature_validation_result_get_expired (result, &is_expired));
		g_assert_true (is_expired);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_creation_timestamp (result), ==, 1000);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_expiration_timestamp (result), ==, 1001);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_hash_status (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID);
		if (tampered) {
			g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_FAIL);
			g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_INVALID);
		} else {
			g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PERMERROR);
			g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==, GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_VALID);
		}
		g_object_unref (result);
	}
	g_object_unref (parsed);
	g_object_unref (resolver);
}

static void
test_result_coverage (void)
{
	static const char format[] =
		"DKIM-Signature: v=1; a=ed25519-sha256; c=relaxed/simple; d=football.example.com;\r\n"
		" s=brisbane; h=from; l=%u; bh=%s;\r\n b=%s\r\nFrom: a\r\n\r\nA\r\n%s\r\n";
	static const char body_hash[] = "Jv/ViGJTkGo2p+oPbiYFb8NkcmJstIlLyxAKNNxp0ds=";
	static const char signature[] = "YDGSrKjxfAV89K3Znwm5v3Z07qWrXvO7ERYcPDfRJ0wCTrOir5tP4EcuVLoqFLOh1VA8gTbn5xZSz4yYLaGxDA==";
	static const struct {
		guint limit, canonicalized;
		const char *tail, *hash, *signature;
		GMimeDkimSignatureStatus status;
	} cases[] = {
		{ 3, 3, "", body_hash, signature, GMIME_DKIM_SIGNATURE_STATUS_PASS },
		{ 3, 6, "B\r\n", body_hash, signature, GMIME_DKIM_SIGNATURE_STATUS_PASS },
		{ 0, 3, "", "47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU=",
		  "EXkkQeTwaDO1f8LXEEj6/vZdV2q1TcesM3a4BzKjogZNemYFMRGCrDVI9OFt3Ab5xupz8AyCMtNOZBMsqbkuDA==", GMIME_DKIM_SIGNATURE_STATUS_PASS },
		{ 4, 3, "", body_hash, signature, GMIME_DKIM_SIGNATURE_STATUS_PERMERROR }
	};
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);

	for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
		char *wire = g_strdup_printf (format, cases[i].limit, cases[i].hash, cases[i].signature, cases[i].tail);
		guint64 signed_length, canonicalized;
		GMimeDkimSignatureValidationResult *result = verify_result (wire, 0, resolver);

		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, cases[i].status);
		g_assert_true (g_mime_dkim_signature_validation_result_get_body_length_limit (result, &signed_length));
		g_assert_cmpuint (signed_length, ==, cases[i].limit);
		g_assert_true (g_mime_dkim_signature_validation_result_get_canonicalized_body_length (result, &canonicalized));
		g_assert_cmpuint (canonicalized, ==, cases[i].canonicalized);
		GMimeDkimBodyCoverage coverage = cases[i].limit > canonicalized ? GMIME_DKIM_BODY_COVERAGE_LENGTH_EXCEEDS_BODY :
			cases[i].limit == canonicalized ? GMIME_DKIM_BODY_COVERAGE_FULL : GMIME_DKIM_BODY_COVERAGE_PARTIAL;
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_body_coverage (result), ==, coverage);
		if (coverage == GMIME_DKIM_BODY_COVERAGE_LENGTH_EXCEEDS_BODY)
			g_assert_cmpint (g_mime_dkim_signature_validation_result_get_cryptographic_validity (result), ==,
					 GMIME_DKIM_CRYPTOGRAPHIC_VALIDITY_NOT_VERIFIED);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_creation_timestamp (result), ==, -1);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_expiration_timestamp (result), ==, -1);
		g_object_unref (result);
		g_free (wire);
	}
	g_object_unref (resolver);
}

static void
test_numeric_diagnostics (void)
{
	static const struct {
		const char *tags;
		gint64 creation, expiration;
	} cases[] = {
		{ "t=123; x=123", 123, -1 },
		{ "t=12 3; x=253402300800", -1, -1 },
		{ "t=123; t=123; malformed; x=456", -1, 456 },
		{ "x=456; malformed; x=456; t=123", 123, -1 }
	};
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
		char *wire = g_strdup_printf ("DKIM-Signature: %s; l=0\r\nFrom: a\r\n\r\n", cases[i].tags);
		GMimeDkimSignatureValidationResult *result = verify_result (wire, 0, resolver);
		gboolean expired;
		guint64 length;
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PERMERROR);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_creation_timestamp (result), ==, cases[i].creation);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_expiration_timestamp (result), ==, cases[i].expiration);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_expired (result, &expired), ==, cases[i].expiration >= 0);
		if (cases[i].expiration >= 0)
			g_assert_true (expired);
		g_assert_true (g_mime_dkim_signature_validation_result_get_body_length_limit (result, &length));
		g_assert_cmpuint (length, ==, 0);
		g_object_unref (result);
		g_free (wire);
	}
	g_object_unref (resolver);
}

static void
test_result_missing (void)
{
	DkimTestResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GMimeMessage *parsed = testsuite_parse_message (message, strlen (message));
	GMimeMessage *copy = testsuite_parse_message (message, strlen (message));
	GMimeHeaderList *headers = g_mime_entity_get_header_list (GMIME_ENTITY (parsed));
	GMimeHeader *invalid[] = { g_mime_header_list_get_header (headers, "From"), signature_header (copy, 0) };

	for (guint i = 0; i < G_N_ELEMENTS (invalid); i++) {
		GError *error = NULL;
		g_assert_null (g_mime_dkim_verify (parsed, invalid[i], G_RESOLVER (resolver), GMIME_DKIM_VERIFY_FLAGS_NONE, NULL, &error));
		g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
		g_clear_error (&error);
	}
	g_object_unref (copy);
	g_object_unref (parsed);
	g_assert_cmpuint (resolver->lookups, ==, 0);
	g_object_unref (resolver);
}

static void
test_malformed (void)
{
	static const char * const changes[][2] = {
		{ "v=1", "v=2" }, { "v=1", "V=1" }, { "v=1", "v=1; v=1" },
		{ "v=1", "v=1;; x=5" }, { "v=1", "v=1; 0=abc" },
		{ "v=1", "v=1; tag=x; tag=y" }, { "v=1", "v=1; x=1528637909" },
		{ "v=1", "v=1; x=1528637910" }, { "v=1", "v=1; l=999" },
		{ "v=1", "v=1; l=-1" }, { "v=1", "v=1; l=18446744073709551616" },
		{ "i=@football.example.com", "i=@notfootball.example.com" },
		{ "d=football", "d=-x.football" }, { "s=brisbane", "s=." },
		{ "q=dns/txt", "q=other" }, { "ed25519-sha256", "rsa-sha1" },
		{ "h=from : to :\r\n subject : date : message-id : from : subject : date", "h=subject" },
		{ "From: Joe", "X-From: Joe" }, { "From: Joe", "From: Other\r\nFrom: Joe" },
		{ "b=/gCr", "b=?gCr" }, { "bh=2jUS", "bh=2 US" },
	};
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	for (guint i = 0; i < G_N_ELEMENTS (changes); i++) {
		char *s = replace (message, changes[i][0], changes[i][1]);
		g_assert_false (verify (s, 0, resolver));
		g_free (s);
	}
	g_assert_cmpuint (((DkimTestResolver *) resolver)->lookups, ==, 0);
	g_object_unref (resolver);
}

static void
test_sign (void)
{
	static const char binary[] = "From: Foo <a@example.com>\r\nX-Test: a\r\n\tb\r\n\r\n"
		"\r\n \tdata\t \0\xff  \r\n \t\r\n";
	static const char * const headers[] = { "From", "X-Test", "X-Test", NULL };
	static const char * const no_from[] = { "To", NULL };
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GBytes *key = g_bytes_new_static (pem, sizeof pem - 1);
	GMimeMessage *input = testsuite_parse_message (binary, sizeof binary - 1);
	GError *error = NULL;
	for (int hc = 0; hc <= 1; hc++) {
		for (int bc = 0; bc <= 1; bc++) {
			GBytes *output;
			GMimeMessage *parsed;
			gsize len;
			const char *data;
			g_assert_true (g_mime_dkim_sign (input, "football.example.com", "brisbane",
				GMIME_DKIM_ALGORITHM_ED25519_SHA256, key, hc, bc, headers, &error));
			g_assert_no_error (error);
			output = testsuite_serialize_message (input);
			data = g_bytes_get_data (output, &len);
			g_assert_cmpuint (len, >, sizeof binary - 1);
			g_assert_cmpmem (data + len - sizeof binary + 1, sizeof binary - 1, binary, sizeof binary - 1);
			parsed = testsuite_parse_message (data, len);
			GMimeDkimSignatureValidationResult *result = check_signature (parsed, signature_header (parsed, 0), resolver);
			g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PASS);
			g_object_unref (result);
			g_object_unref (parsed);
			g_bytes_unref (output);
		}
	}
	g_assert_false (g_mime_dkim_sign (input, "football.example.com", "brisbane",
		GMIME_DKIM_ALGORITHM_ED25519_SHA256, key, 0, 0, no_from, &error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_clear_error (&error);
	g_object_unref (input);
	g_bytes_unref (key);
	g_object_unref (resolver);
}

static void
test_constructed (void)
{
	GMimeMessage *msg = g_mime_message_new (TRUE);
	GMimeTextPart *part = g_mime_text_part_new ();
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GBytes *key = g_bytes_new_static (pem, sizeof pem - 1);
	GError *error = NULL;
	GBytes *wire;
	GMimeMessage *parsed;

	g_assert_true (g_mime_message_add_mailbox (msg, GMIME_ADDRESS_TYPE_FROM, "Joe", "joe@example.com", &error));
	g_mime_text_part_set_text (part, "First line\nSecond line.\n");
	g_mime_message_set_mime_part (msg, GMIME_ENTITY (part));
	g_assert_true (g_mime_dkim_sign (msg, "football.example.com", "brisbane", GMIME_DKIM_ALGORITHM_ED25519_SHA256,
					key, GMIME_DKIM_CANONICALIZATION_SIMPLE, GMIME_DKIM_CANONICALIZATION_SIMPLE, NULL, &error));
	wire = testsuite_serialize_message (msg);
	parsed = testsuite_parse_message (g_bytes_get_data (wire, NULL), g_bytes_get_size (wire));
	GMimeDkimSignatureValidationResult *result = check_signature (parsed, signature_header (parsed, 0), resolver);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PASS);
	g_object_unref (result);
	g_mime_entity_set_content_type_parameter (g_mime_message_get_mime_part (parsed), "charset", "iso-8859-1");
	result = check_signature (parsed, signature_header (parsed, 0), resolver);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_FAIL);
	g_object_unref (result);
	g_object_unref (parsed);
	g_bytes_unref (wire);
	g_bytes_unref (key);
	g_object_unref (resolver);
	g_object_unref (part);
	g_object_unref (msg);
}

static void
test_resolver_edges (void)
{
	DkimTestResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GMimeMessage *parsed = testsuite_parse_message (message, strlen (message));
	GCancellable *cancel = g_cancellable_new ();
	GError *error = NULL;

	g_cancellable_cancel (cancel);
	GMimeHeader *header = signature_header (parsed, 0);
	g_assert_null (g_mime_dkim_verify (parsed, header, G_RESOLVER (resolver), GMIME_DKIM_VERIFY_FLAGS_NONE, cancel, &error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error (&error);
	g_assert_cmpuint (resolver->lookups, ==, 0);

	resolver->invalid_point = TRUE;
	GMimeDkimSignatureValidationResult *result = check_signature (parsed, header, G_RESOLVER (resolver));
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), !=, GMIME_DKIM_SIGNATURE_STATUS_PASS);
	g_assert_nonnull (g_mime_dkim_signature_validation_result_get_error (result));
	g_object_unref (result);
	/* GMime rejects multiple syntactically valid key records rather than
	 * selecting one by trial verification. */
	resolver->include_good_key = TRUE;
	result = check_signature (parsed, header, G_RESOLVER (resolver));
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PERMERROR);
	g_assert_error (g_mime_dkim_signature_validation_result_get_error (result), G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_object_unref (result);
	g_object_unref (cancel);
	g_object_unref (parsed);
	g_object_unref (resolver);
}

static void
test_google_message (gconstpointer path)
{
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	GError *error = NULL;
	GMimeMessage *parsed = g_mime_message_load_from_file (NULL, path, NULL, &error);
	g_assert_no_error (error);
	g_assert_nonnull (parsed);
	GMimeDkimSignatureValidationResult *result = check_signature (parsed, signature_header (parsed, 0), resolver);
	g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PASS);
	g_object_unref (result);
	g_assert_cmpuint (((DkimTestResolver *) resolver)->lookups, ==, 1);
	g_object_unref (parsed);
	g_object_unref (resolver);
}

static void
test_many_headers (void)
{
	/* Independently signed over "from:a\r\n", then x-test:<number>\r\n
	 * in descending order. Missing and oversigned occurrences add no bytes. */
	static const struct { guint count; const char *sig; } vectors[] = {
		{ 0, "fqO70CnVMBYE7YEAeDNkA38EBymFjDCCRosBeJWmWGpv+QDlbnnJL5YjBejrSygJlwEAWhXsboPnS/DTVR/TCA==" },
		{ 1000, "XoRnkeotdIwi6nq69hAvNufauYaAobUjjTHP7rjmJOFzMXvtXnB3e4XhrxOvhxpBbNsM0UfazgiLYfH54ZAUDA==" },
		{ 2000, "UdmM4ryt8+4YDWK5daLuBTsxFjuC6Bnd8zaMKfDZ5x06nMvKM7G700gHnK/rhvYDCR0adHz7wIliRuapKoJjCA==" },
		{ 4000, "rbxu5c9VgafleyKvGCTCCbUzrT5P1LBr97xk8urqM++eBmdXaB2dbWVUAYkTpqOKdDQeGW3gT678yc3iY5KiCg==" },
		{ 8000, "L3/xeVssoS8Og/S+2l5v6Qdpz7wVeClPljOz2sku7D0/SHS7mVPms6gBlN/CzZsWv2fGKzmqwr6u5aeg6fn4BQ==" },
		{ 16000, "rYfYEqi5NVNO/+jc037RiGRUwU2ugb/LBL37ScAg+s/hFLLg23WXsMR7SIYZm2rQJEQM0INjva4SZm4JoOJDDw==" }
	};
	GResolver *resolver = g_object_new (dkim_test_resolver_get_type (), NULL);
	for (guint n = 0; n < G_N_ELEMENTS (vectors); n++) {
		GString *msg = g_string_new ("From: a\r\n");
		GString *sig = g_string_new (" v=1; a=ed25519-sha256; c=relaxed/relaxed; d=football.example.com;"
					     " s=brisbane; t=2147483648; x=999999999999; h=from");
		GMimeHeader *header = g_mime_header_new ("DKIM-Signature", "", NULL);
		GError *error = NULL;
		for (guint i = 0; i < vectors[n].count; i++) {
			g_string_append_printf (msg, "X-Test: %u\r\n", i);
			g_string_append (sig, ":x-test:x-missing");
		}
		if (vectors[n].count)
			g_string_append (sig, ":x-test");
		g_string_append_printf (sig, "; bh=47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU=; b=%s\r\n", vectors[n].sig);
		g_string_append (msg, "\r\n");
		GMimeMessage *parsed = testsuite_parse_message (msg->str, msg->len);
		GBytes *raw = g_string_free_to_bytes (sig);
		g_assert_true (g_mime_header_set_raw_value (header, raw, &error));
		g_mime_header_list_insert_header (g_mime_entity_get_header_list (GMIME_ENTITY (parsed)), 0, header);
		GMimeDkimSignatureValidationResult *result = check_signature (parsed, header, resolver);
		g_assert_cmpint (g_mime_dkim_signature_validation_result_get_status (result), ==, GMIME_DKIM_SIGNATURE_STATUS_PASS);
		g_object_unref (result);
		g_bytes_unref (raw);
		g_object_unref (header);
		g_object_unref (parsed);
		g_string_free (msg, TRUE);
	}
	g_object_unref (resolver);
}

static void
test_empty (void)
{
	/* RFC 6376 §3.4.3/4: an empty body hashes one CRLF under simple
	 * canonicalization, and zero bytes under relaxed canonicalization. */
	static const char *const hashes[] = {
		"bh=frcCV1k9oG9oKj3dpUqdJg1PxRT2RSN/XKdLCPjaYaY=",
		"bh=47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU="
	};
	static const char empty[] = "From: Joe\r\n";
	GBytes *key = g_bytes_new_static (pem, sizeof pem - 1);
	GMimeMessage *input = testsuite_parse_message (empty, sizeof empty - 1);
	GError *error = NULL;
	for (int bc = 0; bc <= 1; bc++) {
		const char *value;
		g_assert_true (g_mime_dkim_sign (input, "football.example.com", "brisbane",
			GMIME_DKIM_ALGORITHM_ED25519_SHA256, key, 0, bc, NULL, &error));
		g_assert_no_error (error);
		value = g_mime_entity_get_header (GMIME_ENTITY (input), "DKIM-Signature");
		g_assert_nonnull (strstr (value, hashes[bc]));
	}
	g_object_unref (input);
	g_bytes_unref (key);
}

int
main (int argc, char **argv)
{
	g_test_init (&argc, &argv, NULL);
	g_mime_init ();
	const char *data_dir = argc > 1 ? argv[argc - 1] : "data/dkim";
	char *parent = g_path_get_dirname (data_dir);
	static const char *const files[] = { "gmail.msg", "related.msg", "multipart-no-end-boundary.msg" };
	for (guint i = 0; i < G_N_ELEMENTS (files); i++) {
		char *name = g_strdup_printf ("/dkim/google/%s", files[i]);
		char *path = g_build_filename (parent, "roundtrip", "dkim", files[i], NULL);
		g_test_add_data_func_full (name, path, test_google_message, g_free);
		g_free (name);
	}
	g_free (parent);
	g_test_add_func ("/dkim/resolver-edges", test_resolver_edges);
	g_test_add_func ("/dkim/many-headers", test_many_headers);
	g_test_add_func ("/dkim/rfc8463", test_rfc);
	g_test_add_func ("/dkim/dmarc-identity", test_dmarc_identity);
	g_test_add_func ("/dkim/prefix", test_prefix);
	g_test_add_func ("/dkim/key-policy-refresh", test_key_policy_refresh);
	g_test_add_func ("/dkim/result/outcomes", test_result_outcomes);
	g_test_add_func ("/dkim/verify-all", test_verify_all);
	g_test_add_func ("/dkim/result/authentication-results", test_result_authentication_results);
	g_test_add_func ("/dkim/result/missing", test_result_missing);
	g_test_add_func ("/dkim/result/numeric-diagnostics", test_numeric_diagnostics);
	g_test_add_func ("/dkim/result/expiration", test_result_expiration);
	g_test_add_func ("/dkim/result/coverage", test_result_coverage);
	g_test_add_func ("/dkim/malformed", test_malformed);
	g_test_add_func ("/dkim/sign", test_sign);
	g_test_add_func ("/dkim/constructed", test_constructed);
	g_test_add_func ("/dkim/empty-body", test_empty);
	int result = g_test_run ();
	g_mime_shutdown ();
	return result;
}
