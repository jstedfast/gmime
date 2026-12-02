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

#include <errno.h>
#include <gmime/gmime.h>
#include "gmime/gmime-object-private.h"
#include "testsuite.h"

typedef struct {
	GInputStream parent;
	int *calls;
	int error;
	GCancellable *expected_cancellable;
} CloseInput;

typedef GInputStreamClass CloseInputClass;

typedef struct {
	GOutputStream parent;
	int *calls;
	int error;
	GCancellable *expected_cancellable;
} CloseOutput;

typedef GOutputStreamClass CloseOutputClass;

G_DEFINE_TYPE (CloseInput, close_input, G_TYPE_INPUT_STREAM)
G_DEFINE_TYPE (CloseOutput, close_output, G_TYPE_OUTPUT_STREAM)

static gssize
input_read (GInputStream *stream, void *buffer, gsize count, GCancellable *cancellable, GError **error)
{
	g_assert_true (cancellable == ((CloseInput *) stream)->expected_cancellable);
	g_set_error_literal (error, G_FILE_ERROR, G_FILE_ERROR_NOMEM, "input read failure");
	return -1;
}

static gssize
output_write (GOutputStream *stream, const void *buffer, gsize count, GCancellable *cancellable, GError **error)
{
	g_assert_true (cancellable == ((CloseOutput *) stream)->expected_cancellable);
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "output write failure");
	return -1;
}

static gboolean
input_close (GInputStream *stream, GCancellable *cancellable, GError **error)
{
	CloseInput *input = (CloseInput *) stream;

	g_assert_true (cancellable == input->expected_cancellable);
	(*input->calls)++;
	if (input->error < 0)
		return TRUE;
	g_set_error_literal (error, G_IO_ERROR, input->error, "input close failure");
	return FALSE;
}

static gboolean
output_close (GOutputStream *stream, GCancellable *cancellable, GError **error)
{
	CloseOutput *output = (CloseOutput *) stream;

	g_assert_true (cancellable == output->expected_cancellable);
	(*output->calls)++;
	if (output->error < 0)
		return TRUE;
	g_set_error_literal (error, G_IO_ERROR, output->error, "output close failure");
	return FALSE;
}

static void
input_finalize (GObject *object)
{
	G_OBJECT_CLASS (close_input_parent_class)->finalize (object);
	errno = EINTR;
}

static void
output_finalize (GObject *object)
{
	G_OBJECT_CLASS (close_output_parent_class)->finalize (object);
	errno = EINTR;
}

static void
close_input_class_init (CloseInputClass *klass)
{
	klass->read_fn = input_read;
	klass->close_fn = input_close;
	G_OBJECT_CLASS (klass)->finalize = input_finalize;
}

static void
close_output_class_init (CloseOutputClass *klass)
{
	klass->write_fn = output_write;
	klass->close_fn = output_close;
	G_OBJECT_CLASS (klass)->finalize = output_finalize;
}

static void
close_input_init (CloseInput *input)
{
	input->error = -1;
}

static void
close_output_init (CloseOutput *output)
{
	output->error = -1;
}

static void
test_gio_close (gboolean finalize)
{
	static const struct {
		int input_error, output_error, expected;
	} cases[] = {
		{ -1, -1, 0 },
		{ G_IO_ERROR_PERMISSION_DENIED, -1, EACCES },
		{ -1, G_IO_ERROR_NO_SPACE, ENOSPC },
		{ G_IO_ERROR_PERMISSION_DENIED, G_IO_ERROR_NO_SPACE, EACCES },
		{ G_IO_ERROR_FAILED, G_IO_ERROR_FAILED, EIO },
		{ G_IO_ERROR_NOT_FOUND, -1, ENOENT },
		{ G_IO_ERROR_EXISTS, -1, EEXIST },
		{ G_IO_ERROR_IS_DIRECTORY, -1, EISDIR },
		{ G_IO_ERROR_NOT_DIRECTORY, -1, ENOTDIR },
		{ G_IO_ERROR_NOT_EMPTY, -1, ENOTEMPTY },
		{ G_IO_ERROR_FILENAME_TOO_LONG, -1, ENAMETOOLONG },
		{ G_IO_ERROR_TOO_MANY_LINKS, -1, EMLINK },
		{ G_IO_ERROR_INVALID_ARGUMENT, -1, EINVAL },
#ifdef ENOTSUP
		{ G_IO_ERROR_NOT_SUPPORTED, -1, ENOTSUP },
#endif
#ifdef ECANCELED
		{ G_IO_ERROR_CANCELLED, -1, ECANCELED },
#endif
		{ G_IO_ERROR_READ_ONLY, -1, EROFS },
#ifdef ETIMEDOUT
		{ G_IO_ERROR_TIMED_OUT, -1, ETIMEDOUT },
#endif
		{ G_IO_ERROR_BUSY, -1, EBUSY },
		{ G_IO_ERROR_WOULD_BLOCK, -1, EAGAIN }
	};
	guint i, owner;

	for (owner = 0; owner < 2; owner++) {
		for (i = 0; i < G_N_ELEMENTS (cases); i++) {
			GFile *file = g_file_new_for_path (".");
			GFile *weak_file = file;
			GMimeStream *stream = g_mime_stream_gio_new (file);
			GMimeStreamGIOPrivate *priv = _g_mime_stream_gio_get_private (GMIME_STREAM_GIO (stream));
			CloseInput *input = g_object_new (close_input_get_type (), NULL);
			CloseOutput *output = g_object_new (close_output_get_type (), NULL);
			int input_calls = 0, output_calls = 0;
			GCancellable *token = finalize ? NULL : g_cancellable_new ();
			GError *error = NULL;

			g_object_add_weak_pointer (G_OBJECT (file), (gpointer *) &weak_file);
			input->calls = &input_calls;
			input->error = cases[i].input_error;
			input->expected_cancellable = token;
			output->calls = &output_calls;
			output->error = cases[i].output_error;
			output->expected_cancellable = token;
			priv->istream = G_INPUT_STREAM (input);
			priv->ostream = G_OUTPUT_STREAM (output);
			g_mime_stream_gio_set_owner (GMIME_STREAM_GIO (stream), owner);
			g_assert_cmpint (g_mime_stream_gio_get_owner (GMIME_STREAM_GIO (stream)), ==, owner);

			if (!finalize) {
				errno = 0;
				g_assert_cmpint (g_mime_stream_close (stream, token, &error), ==, cases[i].expected ? -1 : 0);
				if (cases[i].expected) {
					gboolean first = cases[i].input_error >= 0;
					int code = first ? cases[i].input_error : cases[i].output_error;
					g_assert_cmpint (errno, ==, cases[i].expected);
					g_assert_error (error, G_IO_ERROR, code);
					g_assert_cmpstr (error->message, ==, first ? "input close failure" : "output close failure");
					g_clear_error (&error);
				} else {
					g_assert_no_error (error);
				}
				g_assert_cmpint (input_calls, ==, 1);
				g_assert_cmpint (output_calls, ==, 1);
				g_assert_null (priv->istream);
				g_assert_null (priv->ostream);
				g_assert_null (priv->file);
				g_assert_cmpint (g_mime_stream_close (stream, NULL, NULL), ==, 0);
			}
			g_object_unref (stream);
			g_clear_object (&token);
			g_assert_cmpint (weak_file == NULL, ==, owner);
			g_assert_cmpint (input_calls, ==, 1);
			g_assert_cmpint (output_calls, ==, 1);
			if (!owner)
				g_object_unref (file);
			g_assert_null (weak_file);
		}
	}
}

static void
test_gio_lifetime (void)
{
	GFile *file = g_file_new_for_path (".");
	GFile *weak_file = file;
	GMimeStream *parent, *sub;

	g_object_add_weak_pointer (G_OBJECT (file), (gpointer *) &weak_file);
	parent = g_mime_stream_gio_new_with_bounds (file, 0, 10);
	sub = g_mime_stream_substream (parent, 1, 3, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_false (g_mime_stream_gio_get_owner (GMIME_STREAM_GIO (sub)));
	g_object_unref (parent);
	g_assert_nonnull (weak_file);
	g_assert_cmpint (g_mime_stream_close (sub, NULL, NULL), ==, 0);
	g_assert_nonnull (weak_file);
	g_object_unref (sub);
	g_assert_null (weak_file);
}

static void
test_gio_unseekable (void)
{
	GCancellable *token = g_cancellable_new ();
	GMimeStreamGIOPrivate *priv;
	GError *error = NULL;
	GMimeStream *stream;
	CloseOutput *output;
	CloseInput *input;
	int calls;
	guint writing;
	char buf[1];

	for (writing = 0; writing < 2; writing++) {
		stream = g_mime_stream_gio_new (g_file_new_for_path ("."));
		g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 1);
		priv = _g_mime_stream_gio_get_private (GMIME_STREAM_GIO (stream));
		calls = 0;
		if (writing) {
			output = g_object_new (close_output_get_type (), NULL);
			output->calls = &calls;
			output->expected_cancellable = token;
			priv->ostream = G_OUTPUT_STREAM (output);
			g_assert_cmpint (g_mime_stream_write (stream, "x", 1, token, &error), ==, -1);
			g_assert_cmpint (errno, ==, ENOSPC);
			g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
			g_assert_cmpstr (error->message, ==, "output write failure");
			output->expected_cancellable = NULL;
		} else {
			input = g_object_new (close_input_get_type (), NULL);
			input->calls = &calls;
			input->expected_cancellable = token;
			priv->istream = G_INPUT_STREAM (input);
			g_assert_cmpint (g_mime_stream_read (stream, buf, 1, token, &error), ==, -1);
			g_assert_cmpint (errno, ==, EIO);
			g_assert_error (error, G_FILE_ERROR, G_FILE_ERROR_NOMEM);
			g_assert_cmpstr (error->message, ==, "input read failure");
			input->expected_cancellable = NULL;
		}
		g_clear_error (&error);
		g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EINVAL);
		g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EINVAL);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EINVAL);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 1);
		g_object_unref (stream);
		g_assert_cmpint (calls, ==, 1);
	}
	g_object_unref (token);
}

static void
test_wrappers (void)
{
	GMimeStream *source, *wrapper;
	GByteArray *bytes;
	guint owner, finalize, flush;

	for (finalize = 0; finalize < 2; finalize++) {
		for (flush = 0; flush < 2; flush++) {
			source = g_mime_stream_mem_new ();
			bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (source));
			wrapper = g_mime_stream_buffer_new (source, GMIME_STREAM_BUFFER_BLOCK_WRITE);
			g_assert_cmpint (g_mime_stream_write (wrapper, "abc", 3, NULL, NULL), ==, 3);
			g_assert_cmpuint (bytes->len, ==, 0);
			if (flush)
				g_assert_cmpint (g_mime_stream_flush (wrapper, NULL, NULL), ==, 0);
			if (!finalize) {
				g_assert_cmpint (g_mime_stream_close (wrapper, NULL, NULL), ==, 0);
				g_assert_cmpint (g_mime_stream_close (wrapper, NULL, NULL), ==, 0);
			}
			g_object_unref (wrapper);
			g_assert_cmpuint (bytes->len, ==, flush ? 3 : 0);
			g_assert_cmpint (g_mime_stream_write (source, "x", 1, NULL, NULL), ==, 1);
			g_object_unref (source);
		}

		source = g_mime_stream_mem_new ();
		wrapper = GMIME_STREAM (g_mime_stream_cat_new ());
		g_assert_cmpint (g_mime_stream_cat_add_source (GMIME_STREAM_CAT (wrapper), source), ==, 0);
		g_assert_cmpint (g_mime_stream_cat_add_source (GMIME_STREAM_CAT (wrapper), source), ==, 0);
		if (!finalize) {
			g_assert_cmpint (g_mime_stream_close (wrapper, NULL, NULL), ==, 0);
			g_assert_cmpint (g_mime_stream_close (wrapper, NULL, NULL), ==, 0);
		}
		g_object_unref (wrapper);
		g_assert_cmpint (g_mime_stream_write (source, "x", 1, NULL, NULL), ==, 1);
		g_object_unref (source);

		for (owner = 0; owner < 2; owner++) {
			source = g_mime_stream_mem_new ();
			wrapper = GMIME_STREAM (g_mime_stream_filter_new (source));
			g_mime_stream_filter_set_owner (GMIME_STREAM_FILTER (wrapper), owner);
			g_assert_cmpint (g_mime_stream_write (wrapper, "abc", 3, NULL, NULL), ==, 3);
			if (!finalize) {
				g_assert_cmpint (g_mime_stream_close (wrapper, NULL, NULL), ==, 0);
				g_assert_cmpint (g_mime_stream_close (wrapper, NULL, NULL), ==, 0);
			}
			g_object_unref (wrapper);
			errno = 0;
			g_assert_cmpint (g_mime_stream_write (source, "x", 1, NULL, NULL), ==, owner && !finalize ? -1 : 1);
			if (owner && !finalize)
				g_assert_cmpint (errno, ==, EBADF);
			g_object_unref (source);
		}
	}
}

int
main (int argc, char **argv)
{
	g_mime_init ();
	testsuite_init (argc, argv);
	testsuite_start ("Stream close contracts");
	testsuite_check ("GIO closes both streams, preserves the first error and releases each reference once");
	test_gio_close (FALSE);
	testsuite_check_passed ();
	testsuite_check ("GIO finalization closes and releases resources even on failure");
	test_gio_close (TRUE);
	testsuite_check_passed ();
	testsuite_check ("GIO substreams retain their parent's lifetime");
	test_gio_lifetime ();
	testsuite_check_passed ();
	testsuite_check ("GIO propagates backend errors and rejects seeking on unseekable streams");
	test_gio_unseekable ();
	testsuite_check_passed ();
	testsuite_check ("Buffer, concatenation and filter close/finalization ownership");
	test_wrappers ();
	testsuite_check_passed ();
	testsuite_end ();
	g_mime_shutdown ();
	return testsuite_exit ();
}
