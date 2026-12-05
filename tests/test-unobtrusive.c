/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */


#include <string.h>
#include "gmime/gmime-unobtrusive-private.h"

/* Exercise draft-03 section 4.2 folding and the prototype's provisional
 * tag grammar, including malformed and duplicate required parameters. */
static void
test_fields (void)
{
	static const char *bad[] = {
		"b=YQ==", "t=p;b=", "t=p;t=c;b=YQ==", "b=YQ==;t=p;b=YQ==",
		"t=\"p\";b=YQ==", "T=p;b=YQ==", "T=\"p\";b=YQ==",
		"t=p;B=YQ==", "t=p;b=\"YQ==\"", "t=p;b=YQ==;x=1;x=2",
		"t=p;b=YQ", "t=p;b=YR==", "t=p;b=Y!Q==",
		"t=\"p\";T=p;b=YQ==", "t=\"p\" b=YQ==",
		"t*=us-ascii''p;b=YQ==", "t=\"=?us-ascii?q?p?=\";b=YQ==",
		"t=p;b=Y\rQ==", "t=p;b=Y\nQ==", "t=p;b=YQ==\r\nFrom: other"
	};
	static const struct {
		const char *field;
		char type;
	} good[] = {
		{ "t=p;b=YQ==", 'p' },
		{ " x=future; b=Y\r\n Q=\t=; t=c;\r\n", 'c' },
		{ "T=c;t=P;B=ignored;b=YQ==", 'P' }
	};
	GError *error = NULL;
	char type = 0;
	GBytes *raw, *decoded;
	guint i;

	for (i = 0; i < G_N_ELEMENTS (good); i++) {
		raw = g_bytes_new_static (good[i].field, strlen (good[i].field));
		decoded = _g_mime_uosig_decode (raw, &type, &error);
		g_assert_no_error (error);
		g_assert_cmpint (type, ==, good[i].type);
		g_assert_cmpmem (g_bytes_get_data (decoded, NULL), g_bytes_get_size (decoded), "a", 1);
		g_bytes_unref (decoded);
		g_bytes_unref (raw);
	}

	for (i = 0; i < G_N_ELEMENTS (bad); i++) {
		raw = g_bytes_new_static (bad[i], strlen (bad[i]));
		g_assert_null (_g_mime_uosig_decode (raw, &type, &error));
		g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
		g_clear_error (&error);
		g_bytes_unref (raw);
	}
}

/* Check the bytes remaining after Sig removal and body-tail normalization
 * (draft-03 sections 6.2 and 5.5), including nested MIME delimiter padding. */
static void
test_payload (void)
{
	static const char *inputs[] = { "", "hello", "hello\n\n", "hello\r", "x \n \t\n\n",
		"--inner \t\nContent-Type: text/plain\r\n\r\nhello\n--inner--\t \r\n" };
	static const char *expected[] = { "\r\n", "hello\r\n", "hello\r\n", "hello\r\r\n", "x \r\n \t\r\n",
		"--inner \t\r\nContent-Type: text/plain\r\n\r\nhello\r\n--inner--\t \r\n" };
	guint i;

	for (i = 0; i < G_N_ELEMENTS (inputs); i++) {
		const char *headers = i == G_N_ELEMENTS (inputs) - 1 ?
			"Content-Type: multipart/mixed; boundary=inner; hp=clear\r\n" :
			"Content-Type: text/plain; hp=clear\r\n";
		char *wire = g_strconcat ("Sig: malformed\nSig: t=p;\n b=YQ==\n", headers,
					  "X-Text: one\r\n two\r\n\r\n", inputs[i], NULL);
		char *canonical = g_strconcat (headers, "X-Text: one\r\n two\r\n\r\n", expected[i], NULL);
		GError *error = NULL;
		GMimeStream *stream = g_mime_stream_mem_new_with_buffer (wire, strlen (wire), &error);
		GMimeEntity *entity = g_mime_entity_load (NULL, stream, NULL, &error);
		GBytes *actual;

		g_assert_no_error (error);
		actual = _g_mime_uosig_payload (entity, &error);
		g_assert_no_error (error);
		g_assert_cmpmem (g_bytes_get_data (actual, NULL), g_bytes_get_size (actual), canonical, strlen (canonical));

		g_bytes_unref (actual);
		g_object_unref (entity);
		g_object_unref (stream);
		g_free (canonical);
		g_free (wire);
	}
}

/* Check structural eligibility without asking a crypto backend to verify
 * any signatures (draft-03 section 6.1). */
static void
test_envelope (void)
{
	static const struct {
		const char *outer, *fields, *type, *tail;
		gboolean eligible;
		const char *outer_params;
	} cases[] = {
		{ "a@example.com", "Sig: bad\nFrom: A <a@example.com>\n", "hp=clear", "--b--", TRUE },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\n", "name*=utf-8''report.txt; hp=\"clear\"", "--b--", TRUE },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\n", "hp=clear; HP=\"clear\"", "--b--", TRUE },
		{ "b@example.com", "Sig: bad\nFrom: a@example.com\n", "hp=clear", "--b--", FALSE },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\nSig: late\n", "hp=clear", "--b--", FALSE },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\n", "hp=clear; hp=other", "--b--", FALSE },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\n", "hp=clear", "--b--", FALSE, "; boundary=other" },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\n", "hp=clear", "", FALSE },
		{ "a@example.com", "Sig: bad\nFrom: a@example.com\n", "hp=clear", "--b\n\nother\n--b--", FALSE }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		GError *error = NULL;
		char *wire = g_strdup_printf ("From: %s\nContent-Type: multipart/mixed; boundary=b%s\n\n--b\n"
			"%sContent-Type: text/plain; %s\n\ntext\n%s", cases[i].outer,
			cases[i].outer_params ? cases[i].outer_params : "", cases[i].fields,
			cases[i].type, cases[i].tail);
		GMimeStream *stream = g_mime_stream_mem_new_with_buffer (wire, strlen (wire), &error);
		GMimeMessage *message = g_mime_message_load (NULL, stream, NULL, &error);

		g_assert_no_error (error);
		g_assert_cmpint (_g_mime_uosig_eligible (message), ==, cases[i].eligible);

		g_object_unref (message);
		g_object_unref (stream);
		g_free (wire);
	}
}

/* Run the backend-independent draft-03 section 4.2, 5.5 and 6.1 cases. */
int
main (int argc, char **argv)
{
	int result;

	g_test_init (&argc, &argv, NULL);
	g_mime_init ();

	g_test_add_func ("/unobtrusive/fields", test_fields);
	g_test_add_func ("/unobtrusive/payload", test_payload);
	g_test_add_func ("/unobtrusive/envelope", test_envelope);

	result = g_test_run ();
	g_mime_shutdown ();

	return result;
}
