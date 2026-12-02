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


#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <glib.h>
#include <glib/gstdio.h>

#include <stdlib.h>
#ifdef ENABLE_THREADS
#include <pthread.h>
#endif
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef G_OS_UNIX
#include <sys/un.h>
#endif

#include "testsuite.h"

GMimeMessage *
testsuite_parse_message (const char *data, gsize length)
{
	GMimeStream *stream = g_mime_stream_mem_new_with_buffer (data, length, NULL);
	GError *error = NULL;
	GMimeMessage *message = g_mime_message_load_with_storage (NULL, stream, GMIME_CONTENT_STORAGE_SOURCE, NULL, &error);

	g_assert_no_error (error);
	g_assert_nonnull (message);
	g_object_unref (stream);
	return message;
}

GBytes *
testsuite_serialize_message (GMimeMessage *message)
{
	GMimeFormatOptions *options = g_mime_format_options_new ();
	GMimeStream *stream = g_mime_stream_mem_new ();
	GByteArray *array = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (stream));
	GBytes *bytes;

	g_mime_format_options_set_newline_format (options, GMIME_NEWLINE_FORMAT_DOS);
	g_assert_cmpint (g_mime_entity_write_to_stream (GMIME_ENTITY (message), options, stream, NULL, NULL), >=, 0);
	bytes = g_bytes_new (array->data, array->len);
	g_object_unref (stream);
	g_mime_format_options_unref (options);
	return bytes;
}


static struct _stack *stack = NULL;
static int total_errors = 0;
static int total_tests = 0;
int verbose = 0;

typedef struct {
	GBytes *bytes;
	char *text;
} HeaderText;

static void
header_text_free (gpointer data)
{
	HeaderText *cached = data;

	g_bytes_unref (cached->bytes);
	g_free (cached->text);
	g_free (cached);
}

/* Text-only fixtures must not hide embedded NULs in byte-backed headers. */
static const char *
header_text (GMimeHeader *header, GBytes *bytes, const char *key)
{
	HeaderText *cached = g_object_get_data (G_OBJECT (header), key);
	gsize length;
	const char *data;

	if (!bytes) {
		g_object_set_data (G_OBJECT (header), key, NULL);
		return NULL;
	}

	if (cached && cached->bytes == bytes) {
		g_bytes_unref (bytes);
		return cached->text;
	}

	data = g_bytes_get_data (bytes, &length);
	g_assert_true (!length || !memchr (data, 0, length));
	cached = g_new (HeaderText, 1);
	cached->bytes = bytes;
	cached->text = length ? g_strndup (data, length) : g_strdup ("");
	g_object_set_data_full (G_OBJECT (header), key, cached, header_text_free);

	return cached->text;
}

const char *
testsuite_header_raw_text (GMimeHeader *header)
{
	return header_text (header, g_mime_header_get_raw_value (header), "gmime-test-raw-value");
}

const char *
testsuite_header_raw_name (GMimeHeader *header)
{
	return header_text (header, g_mime_header_get_raw_name (header), "gmime-test-raw-name");
}

void
testsuite_header_set_raw_text (GMimeHeader *header, const char *text)
{
	GBytes *bytes = g_bytes_new (text, strlen (text));
	GError *error = NULL;
	gboolean success;

	success = g_mime_header_set_raw_value (header, bytes, &error);
	g_assert_no_error (error);
	g_assert_true (success);
	g_bytes_unref (bytes);
}

enum {
	TEST,
	CHECK
};

typedef enum {
	UNKNOWN,
	PASSED,
	WARNING,
	FAILED
} status_t;

struct _stack {
	struct _stack *next;
	char *message;
	int type;
	union {
		struct {
			int failures;
			int warnings;
			int passed;
		} test;
		struct {
			status_t status;
		} check;
	} v;
};

#ifdef ENABLE_THREADS
static pthread_key_t key;

static void
key_data_destroy (void *user_data)
{
	ExceptionEnv *stack = user_data;
	ExceptionEnv *parent;
	
	while (stack != NULL) {
		parent = stack->parent;
		g_free (stack);
		stack = parent;
	}
}

#define exception_env_set(env) pthread_setspecific (key, env)
#define exception_env_get()    pthread_getspecific (key)
#else
static ExceptionEnv *exenv = NULL;

#define exception_env_set(env) exenv = (env)
#define exception_env_get()    exenv
#endif


void
testsuite_init (int argc, char **argv)
{
	int i, j;
	
	for (i = 1; i < argc; i++) {
		if (argv[i][0] == '-' && argv[i][1] != '-') {
			for (j = 1; argv[i][j]; j++) {
				if (argv[i][j] == 'v')
					verbose++;
			}
		}
	}
	
#ifdef ENABLE_THREADS
	pthread_key_create (&key, key_data_destroy);
#endif
}

int
testsuite_exit (void)
{
	return total_errors;
}


void
testsuite_printf (FILE *out, int verbosity, const char *fmt, ...)
{
	va_list ap;
	
	if (verbose < verbosity)
		return;
	
	va_start (ap, fmt);
	vfprintf (out, fmt, ap);
	va_end (ap);
}

void
testsuite_start (const char *test)
{
	struct _stack *s;
	
	s = g_new (struct _stack, 1);
	s->next = stack;
	stack = s;
	
	s->type = TEST;
	s->message = g_strdup (test);
	s->v.test.failures = 0;
	s->v.test.warnings = 0;
	s->v.test.passed = 0;
}

void
testsuite_end (void)
{
	struct _stack *s = stack;
	
	if (verbose > 0) {
		fputs ("Testing ", stdout);
		fputs (s->message, stdout);
		
		if (stack->v.test.failures > 0) {
			fprintf (stdout, ": failed (%d errors, %d warnings)\n",
				 stack->v.test.failures,
				 stack->v.test.warnings);
		} else if (stack->v.test.warnings > 0) {
			fprintf (stdout, ": passed (%d warnings)\n",
				 stack->v.test.warnings);
		} else if (stack->v.test.passed > 0) {
			fputs (": passed\n", stdout);
		} else {
			fputs (": no tests performed\n", stdout);
		}
	}
	
	stack = stack->next;
	g_free (s->message);
	g_free (s);
}

void
testsuite_check (const char *checking, ...)
{
	struct _stack *s;
	va_list ap;
	
	g_assert (stack != NULL && stack->type == TEST);
	
	s = g_new (struct _stack, 1);
	s->next = stack;
	stack = s;
	
	s->type = CHECK;
	s->v.check.status = UNKNOWN;
	
	va_start (ap, checking);
	s->message = g_strdup_vprintf (checking, ap);
	va_end (ap);
}

static void
testsuite_check_pop (void)
{
	struct _stack *s = stack;
	
	g_assert (stack != NULL && stack->type == CHECK);
	
	if (verbose > 1) {
		fputs ("Checking ", stdout);
		fputs (s->message, stdout);
		fputs ("... ", stdout);
		
		switch (stack->v.check.status) {
		case PASSED:
			fputs ("PASSED\n", stdout);
			break;
		case WARNING:
			fputs ("WARNING\n", stdout);
			break;
		case FAILED:
			fputs ("FAILED\n", stdout);
			break;
		default:
			g_assert_not_reached ();
		}
	}
	
	stack = stack->next;
	g_free (s->message);
	g_free (s);
}

void
testsuite_check_failed (const char *fmt, ...)
{
	va_list ap;
	
	g_assert (stack != NULL && stack->type == CHECK);
	
	if (verbose > 0) {
		fprintf (stderr, "FAILED: %s: ", stack->message);
		va_start (ap, fmt);
		vfprintf (stderr, fmt, ap);
		va_end (ap);
		fputc ('\n', stderr);
	}
	
	stack->v.check.status = FAILED;
	
	testsuite_check_pop ();
	
	stack->v.test.failures++;
	total_errors++;
	total_tests++;
}

void
testsuite_check_warn (const char *fmt, ...)
{
	va_list ap;
	
	g_assert (stack != NULL && stack->type == CHECK);
	
	if (verbose > 2) {
		va_start (ap, fmt);
		vfprintf (stderr, fmt, ap);
		va_end (ap);
		fputc ('\n', stderr);
	}
	
	stack->v.check.status = WARNING;
	
	testsuite_check_pop ();
	
	stack->v.test.warnings++;
	total_tests++;
}

void
testsuite_check_passed (void)
{
	g_assert (stack != NULL && stack->type == CHECK);
	
	stack->v.check.status = PASSED;
	
	testsuite_check_pop ();
	
	stack->v.test.passed++;
	total_tests++;
}

int
testsuite_total_errors (void)
{
	return total_errors;
}


Exception *
exception_new (const char *fmt, ...)
{
	Exception *ex;
	va_list ap;
	
	ex = g_new (Exception, 1);
	va_start (ap, fmt);
	ex->message = g_strdup_vprintf (fmt, ap);
	va_end (ap);
	
	return ex;
}

void
exception_free (Exception *ex)
{
	g_free (ex->message);
	g_free (ex);
}

void
g_try (ExceptionEnv *env)
{
	ExceptionEnv *penv = exception_env_get ();
	
	env->parent = penv;
	env->ex = NULL;
	
	exception_env_set (env);
}

void
g_throw (Exception *ex)
{
	ExceptionEnv *env;
	
	if (!(env = exception_env_get ())) {
		fprintf (stderr, "Uncaught exception: %s\n", ex->message);
		abort ();
	}
	
	env->ex = ex;
	exception_env_set (env->parent);
	longjmp (env->env, 1);
}

/* in versions of gpg before 2.1.16, the only mechanism to override
   the session key was --override-session-key, which leaks its
   argument to the process table.

   in 2.1.16, gpg introduced --override-session-key-fd, which is what
   gmime uses to be safe.
*/

#define v2_1_16 ((2 << 24) | (1 << 16) | (16 << 8))

static int
get_gpg_version (const char *path)
{
	const char vheader[] = " (GnuPG) ";
	int v, n = 0, version = 0;
	const char *inptr;
	char buffer[128];
	char *command;
	FILE *gpg;
	
	g_return_val_if_fail (path != NULL, -1);
	
	command = g_strdup_printf ("%s --version", path);
	gpg = popen (command, "r");
	g_free (command);
	
	if (gpg == NULL)
		return -1;
	
	inptr = fgets (buffer, 128, gpg);
	pclose (gpg);

	if (!(inptr = strstr (inptr, vheader)))
		return -1;
	
	inptr += sizeof (vheader) - 1;
	while (*inptr >= '0' && *inptr <= '9' && n < 4) {
		v = 0;
		
		while (*inptr >= '0' && *inptr <= '9' && (v < 25 || (v == 25 && *inptr < '6'))) {
			v = (v * 10) + (*inptr - '0');
			inptr++;
		}
		
		version = (version << 8) + v;
		n++;
		
		if (*inptr != '.')
			break;
		
		inptr++;
	}
	
	if (n == 0)
		return -1;
	
	if (n < 4)
		version = version << ((4 - n) * 8);
	
	return version;
}

gboolean
testsuite_can_safely_override_session_key (const char *gpg)
{
	return get_gpg_version (gpg) >= v2_1_16;
}

static char *gnupg_home = NULL;
static char *saved_gnupg_home = NULL;
static gboolean gnupg_uses_agent = FALSE;

static gboolean
run_gpg_command (char **argv)
{
	GError *error = NULL;
	int status;

	if (!g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL,
			   NULL, NULL, NULL, NULL, &status, &error) ||
	    !g_spawn_check_wait_status (status, &error)) {
		fprintf (stderr, "%s failed: %s\n", argv[0], error->message);
		g_error_free (error);
		return FALSE;
	}

	return TRUE;
}

static gboolean
write_gpg_config (const char *name, const char *config)
{
	char *path = g_build_filename (gnupg_home, name, NULL);
	GError *error = NULL;
	gboolean success;
	char *text;

#if DEBUG_GNUPG
	text = g_strdup_printf ("%slog-file socket://%s/S.log\ndebug 1024\nverbose\n",
				config, gnupg_home);
#else
	text = g_strdup (config);
#endif

	success = g_file_set_contents (path, text, -1, &error);
	if (!success) {
		fprintf (stderr, "Cannot write %s: %s\n", path, error->message);
		g_error_free (error);
	}

	g_free (path);
	g_free (text);

	return success;
}

static void
cleanup_gpghome (void)
{
	if (testsuite_destroy_gpghome () != EXIT_SUCCESS)
		fprintf (stderr, "Failed to clean up the test GnuPG home.\n");
}

int
testsuite_setup_gpghome (const char *gpg, const char *name)
{
	static gboolean cleanup_registered = FALSE;
	char *argv[] = { (char *) gpg, "--list-keys", NULL };
	char *template, *basename;

	g_return_val_if_fail (name != NULL, EXIT_FAILURE);
	g_return_val_if_fail (gnupg_home == NULL, EXIT_FAILURE);

	basename = g_strdup_printf ("gmime-%s-XXXXXX", name);
	template = g_build_filename (g_get_tmp_dir (), basename, NULL);
#ifdef G_OS_UNIX
	/* Nested test TMPDIRs can exceed the agent's Unix-domain socket limit. */
	if (strlen (template) + sizeof ("/S.gpg-agent.browser") > sizeof (((struct sockaddr_un *) 0)->sun_path)) {
		g_free (template);
		template = g_build_filename ("/tmp", basename, NULL);
	}
#endif
	g_free (basename);
	gnupg_home = g_mkdtemp (template);
	if (!gnupg_home) {
		fprintf (stderr, "Cannot create a test GnuPG home in %s: %s\n", template, g_strerror (errno));
		g_free (template);
		return EXIT_FAILURE;
	}
	gnupg_home = g_strdup (gnupg_home);
	g_free (template);

	saved_gnupg_home = g_strdup (g_getenv ("GNUPGHOME"));
	g_setenv ("GNUPGHOME", gnupg_home, TRUE);
	gnupg_uses_agent = get_gpg_version (gpg) >= ((2 << 24) | (1 << 16));

	if (!cleanup_registered) {
		if (atexit (cleanup_gpghome) != 0) {
			fprintf (stderr, "Cannot register test GnuPG home cleanup.\n");
			goto fail;
		}
		cleanup_registered = TRUE;
	}
	
	/* disable environment variables that gpg-agent uses for pinentry */
	g_unsetenv ("DBUS_SESSION_BUS_ADDRESS");
	g_unsetenv ("DISPLAY");
	g_unsetenv ("GPG_TTY");

	if (!write_gpg_config ("gpg.conf", gnupg_uses_agent ? "pinentry-mode loopback\n" : "") ||
	    !write_gpg_config ("gpgsm.conf", "disable-crl-checks\n"))
		goto fail;

#if DEBUG_GNUPG
	if (!write_gpg_config ("gpg-agent.conf", "") || !write_gpg_config ("dirmngr.conf", ""))
		goto fail;
#endif

	if (!run_gpg_command (argv))
		goto fail;

	return EXIT_SUCCESS;

fail:
	cleanup_gpghome ();
	return EXIT_FAILURE;
}

int
testsuite_destroy_gpghome (void)
{
	char *kill_argv[] = { "gpgconf", "--homedir", gnupg_home, "--kill", "all", NULL };
	char *remove_argv[] = { "/bin/rm", "-rf", "--", gnupg_home, NULL };

	if (!gnupg_home)
		return EXIT_SUCCESS;

	if (gnupg_uses_agent && !run_gpg_command (kill_argv))
		return EXIT_FAILURE;

	if (!run_gpg_command (remove_argv))
		return EXIT_FAILURE;

	if (saved_gnupg_home)
		g_setenv ("GNUPGHOME", saved_gnupg_home, TRUE);
	else
		g_unsetenv ("GNUPGHOME");

	g_clear_pointer (&saved_gnupg_home, g_free);
	g_clear_pointer (&gnupg_home, g_free);

	return EXIT_SUCCESS;
}


static void test_stream_onebyte_class_init (TestStreamOneByteClass *klass);
static void test_stream_onebyte_init (TestStreamOneByte *stream, TestStreamOneByteClass *klass);
static void test_stream_onebyte_finalize (GObject *object);

static ssize_t stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error);
static ssize_t stream_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error);
static int stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error);
static int stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error);
static gboolean stream_eos (GMimeStream *stream);
static int stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error);
static gint64 stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error);
static gint64 stream_tell (GMimeStream *stream, GError **error);
static gint64 stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error);
static GMimeStream *stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error);

static GMimeStreamClass *parent_class = NULL;

GType
test_stream_onebyte_get_type (void)
{
	static GType type = 0;
	
	if (!type) {
		static const GTypeInfo info = {
			sizeof (TestStreamOneByteClass),
			NULL, /* base_class_init */
			NULL, /* base_class_finalize */
			(GClassInitFunc) test_stream_onebyte_class_init,
			NULL, /* class_finalize */
			NULL, /* class_data */
			sizeof (TestStreamOneByte),
			0,    /* n_preallocs */
			(GInstanceInitFunc) test_stream_onebyte_init,
		};
		
		type = g_type_register_static (GMIME_TYPE_STREAM, "TestStreamOneByte", &info, 0);
	}
	
	return type;
}


static void
test_stream_onebyte_class_init (TestStreamOneByteClass *klass)
{
	GMimeStreamClass *stream_class = GMIME_STREAM_CLASS (klass);
	GObjectClass *object_class = G_OBJECT_CLASS (klass);
	
	parent_class = g_type_class_ref (GMIME_TYPE_STREAM);
	
	object_class->finalize = test_stream_onebyte_finalize;
	
	stream_class->read = stream_read;
	stream_class->write = stream_write;
	stream_class->flush = stream_flush;
	stream_class->close = stream_close;
	stream_class->eos = stream_eos;
	stream_class->reset = stream_reset;
	stream_class->seek = stream_seek;
	stream_class->tell = stream_tell;
	stream_class->length = stream_length;
	stream_class->substream = stream_substream;
}

static void
test_stream_onebyte_init (TestStreamOneByte *stream, TestStreamOneByteClass *klass)
{
	stream->source = NULL;
}

static void
test_stream_onebyte_finalize (GObject *object)
{
	TestStreamOneByte *stream = (TestStreamOneByte *) object;
	
	if (stream->source)
		g_object_unref (stream->source);
	
	G_OBJECT_CLASS (parent_class)->finalize (object);
}


static ssize_t
stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_read (test->source, buf, MIN (len, 1), cancellable, error);
}

static ssize_t
stream_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	size_t nwritten = 0;
	
	while (nwritten < len) {
		if (g_mime_stream_write (test->source, buf + nwritten, 1, cancellable, error) > 0)
			nwritten++;
	}
	
	return (ssize_t) nwritten;
}

static int
stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_flush (test->source, cancellable, error);
}

static int
stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_close (test->source, cancellable, error);
}

static gboolean
stream_eos (GMimeStream *stream)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_eos (test->source);
}

static int
stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_reset (test->source, cancellable, error);
}

static gint64
stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_seek (test->source, offset, whence, cancellable, error);
}

static gint64
stream_tell (GMimeStream *stream, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_tell (test->source, error);
}

static gint64
stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	return g_mime_stream_length (test->source, cancellable, error);
}

static GMimeStream *
stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error)
{
	TestStreamOneByte *test = (TestStreamOneByte *) stream;
	
	/* The public wrapper attaches the returned substream to this stream. */
	return GMIME_STREAM_GET_CLASS (test->source)->substream (test->source, start, end, cancellable, error);
}


/**
 * test_stream_onebyte_new:
 * @source: source stream
 *
 * Creates a new TestStreamOneByte object.
 *
 * Returns: a new test stream with source @source.
 **/
GMimeStream *
test_stream_onebyte_new (GMimeStream *source)
{
	TestStreamOneByte *test;
	gint64 start, end;
	
	g_return_val_if_fail (GMIME_IS_STREAM (source), NULL);
	
	test = g_object_new (TEST_TYPE_STREAM_ONEBYTE, NULL);
	
	test->source = source;
	g_object_ref (source);
	
	g_mime_stream_get_bounds (source, &start, &end);
	g_mime_stream_construct ((GMimeStream *) test, start, end);
	
	return (GMimeStream *) test;
}


#ifdef BUILD
int main (int argc, char **argv)
{
	testsuite_init (argc, argv);
	
	testsuite_start ("test-suite implementation");
	
	testsuite_check ("exceptions work");
	try {
		if (TRUE)
			throw (exception_new ("ApplicationException"));
		testsuite_check_passed ();
	} catch (ex) {
		testsuite_check_failed ("Caught %s", ex->message);
	} finally;
	
#if 0
	/* try */ {
		ExceptionEnv __env = { NULL, };
		if (setjmp (__env.env) == 0) {
			if (TRUE) {
				__env.ex = exception_new ("ApplicationException");
				longjmp (__env.env, 1);
			}
			testsuite_check_passed ();
		} /* catch */ else {
			Exception *ex = __env.ex;
			if (ex != NULL) {
				testsuite_check_failed (ex->message);
			} /* finally */ }
		exception_free (__env.ex);
	};
#endif
	
	testsuite_end ();
	
	return testsuite_exit ();
}
#endif
