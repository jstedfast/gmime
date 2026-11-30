/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */
/*  GMime
 *  Copyright (C) Jeffrey Stedfast
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

#include <string.h>

#include <gmime/gmime.h>

static gboolean
verify_file (const char *path, GResolver *resolver, GMimeDmarcVerifier *verifier)
{
	GMimeAuthenticationMethodResult *method;
	GMimeHeaderList *headers;
	GMimeDmarcResult *result;
	GMimeMessage *message;
	GError *error = NULL;
	GPtrArray *signatures;
	char *formatted;
	GArray *ids;

	if (!(message = g_mime_message_load_from_file (NULL, path, &error))) {
		g_printerr ("%s: %s\n", path, error->message);
		g_error_free (error);
		return FALSE;
	}

	g_print ("%s:\n", path);

	headers = g_mime_entity_get_header_list (GMIME_ENTITY (message));
	ids = g_array_new (FALSE, FALSE, sizeof (GMimeDmarcIdentifier));
	signatures = g_ptr_array_new_with_free_func (g_object_unref);

	for (int i = 0; i < g_mime_header_list_get_count (headers); i++) {
		GMimeHeader *header = g_mime_header_list_get_header_at (headers, i);
		GMimeDkimSignatureValidationResult *signature;
		GMimeDmarcIdentifier id;

		if (g_mime_header_get_id (header) != GMIME_HEADER_DKIM_SIGNATURE)
			continue;

		if (ids->len == g_mime_dmarc_verifier_get_max_dkim_signatures (verifier)) {
			g_print ("  DKIM verification limit reached; remaining signatures skipped\n");
			break;
		}

		signature = g_mime_dkim_verify (message, header, resolver, GMIME_DKIM_VERIFY_FLAGS_NONE, NULL, &error);
		if (!signature) {
			g_printerr ("%s: %s\n", path, error->message);
			g_error_free (error);
			g_array_unref (ids);
			g_ptr_array_unref (signatures);
			g_object_unref (message);
			return FALSE;
		}
		g_mime_dmarc_identifier_from_dkim_result (&id, signature);
		g_array_append_val (ids, id);
		g_ptr_array_add (signatures, signature);
		method = g_mime_dkim_signature_validation_result_to_authentication_method_result (signature);
		formatted = g_mime_authentication_method_result_to_string (method);
		g_print ("  %s\n", formatted);
		g_free (formatted);
		g_object_unref (method);
	}

	if (!ids->len)
		g_print ("  DKIM: NO SIGNATURE\n");

	/* A receiver can also pass its SPF check for the SMTP MAIL FROM domain.
	 * That transaction is unavailable in a message file; only aligned DKIM
	 * can pass DMARC here. Never substitute incoming Authentication-Results. */
	result = g_mime_dmarc_verifier_verify_with_results (verifier, message, (GMimeDmarcIdentifier *) ids->data,
							    ids->len, NULL, NULL, &error);
	if (result) {
		method = g_mime_dmarc_result_to_authentication_method_result (result);
		formatted = g_mime_authentication_method_result_to_string (method);

		g_print ("  %s\n", formatted);

		if (g_mime_dmarc_result_get_dkim_aligned (result))
			g_print ("  aligned d=%s\n", g_mime_dmarc_result_get_aligned_dkim_result (result)->domain);

		if (g_mime_dmarc_result_get_errors (result))
			g_print ("  DMARC diagnostic flags: 0x%x\n", (guint) g_mime_dmarc_result_get_errors (result));

		g_free (formatted);
		g_object_unref (method);
	} else {
		g_printerr ("%s: %s\n", path, error->message);
		g_error_free (error);
	}

	g_array_unref (ids);
	g_ptr_array_unref (signatures);
	g_object_unref (message);

	if (!result)
		return FALSE;

	g_mime_dmarc_result_free (result);

	return TRUE;
}

int
main (int argc, char **argv)
{
	GMimeDmarcVerifier *verifier;
	GResolver *resolver;
	int status = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp (argv[i], "--help") || !strcmp (argv[i], "-h")) {
			g_print ("Usage: dkim-verifier FILE.eml [FILE.eml ...]\n");
			return 0;
		}
	}

	if (argc == 1) {
		g_printerr ("Usage: dkim-verifier FILE.eml [FILE.eml ...]\n");
		return 1;
	}

	g_mime_init ();

	resolver = g_resolver_get_default ();
	verifier = g_mime_dmarc_verifier_new (resolver);

	for (int i = 1; i < argc; i++) {
		if (!verify_file (argv[i], resolver, verifier))
			status = 1;
	}

	g_object_unref (verifier);
	g_object_unref (resolver);

	g_mime_shutdown ();

	return status;
}
