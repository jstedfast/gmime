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
#include <gmime/gmime-object-private.h>
#endif

#include <errno.h>
#include <string.h>
#include <gmime/gmime.h>
#include <gmime/gmime-reader-private.h>

#include "testsuite.h"

typedef struct {
	TestStreamOneByte parent_instance;
	gsize chunk, bytes_read, fail_after;
	guint reads, resets, closes;
	gboolean nonseekable, unset_errno, zero_read;
	gint64 origin;
	const char *read_buffer;
	gsize read_length;
} ReaderInput;

typedef TestStreamOneByteClass ReaderInputClass;

G_DEFINE_TYPE (ReaderInput, reader_input, TEST_TYPE_STREAM_ONEBYTE)

static ssize_t
reader_input_read (GMimeStream *stream, char *buffer, size_t length, GCancellable *cancellable, GError **error)
{
	ReaderInput *input = (ReaderInput *) stream;
	ssize_t nread;

	input->reads++;
	input->read_buffer = buffer;
	input->read_length = 0;
	if (input->zero_read)
		return 0;
	if (input->bytes_read == input->fail_after) {
		errno = input->unset_errno ? 0 : EIO;
		return -1;
	}
	length = MIN (length, MIN (input->chunk, input->fail_after - input->bytes_read));
	nread = g_mime_stream_read (input->parent_instance.source, buffer, length, cancellable, error);
	if (nread > 0) {
		input->bytes_read += nread;
		input->read_length = nread;
	}
	return nread;
}

static gint64
reader_input_tell (GMimeStream *stream, GError **error)
{
	ReaderInput *input = (ReaderInput *) stream;

	if (input->nonseekable) {
		errno = ESPIPE;
		return -1;
	}
	return input->origin + g_mime_stream_tell (input->parent_instance.source, error);
}

static int
reader_input_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	((ReaderInput *) stream)->resets++;
	return g_mime_stream_reset (((ReaderInput *) stream)->parent_instance.source, cancellable, error);
}

static int
reader_input_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	((ReaderInput *) stream)->closes++;
	return 0;
}

static void
reader_input_class_init (ReaderInputClass *klass)
{
	GMimeStreamClass *stream_class = GMIME_STREAM_CLASS (klass);

	stream_class->read = reader_input_read;
	stream_class->tell = reader_input_tell;
	stream_class->reset = reader_input_reset;
	stream_class->close = reader_input_close;
}

static void
reader_input_init (ReaderInput *input)
{
	input->chunk = G_MAXSIZE;
	input->fail_after = G_MAXSIZE;
}

static ReaderInput *
new_input (const char *data, gsize length, gsize chunk)
{
	ReaderInput *input = g_object_new (reader_input_get_type (), NULL);

	input->parent_instance.source = g_mime_stream_mem_new_with_buffer (data, length, NULL);
	input->chunk = chunk;
	return input;
}

typedef struct {
	GMimeReader parent_instance;
	GString *trace;
	GByteArray *content, *boundary;
	guint entities, max_entities, content_chunks;
	gsize max_chunk;
	guint stage, fail_stage, release_stage;
	GCancellable *cancel_at_second_callback;
	gboolean no_error, error_on_success, release;
	GMimeReaderNewLineFormat newline_format;
	gboolean trace_newlines, trace_reads, input_slices;
} TestReader;

typedef GMimeReaderClass TestReaderClass;

G_DEFINE_TYPE (TestReader, test_reader, GMIME_TYPE_READER)

static gboolean
record_callback (TestReader *reader, GError **error)
{
	reader->stage++;
	if (reader->stage == 2 && reader->cancel_at_second_callback) {
		g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*!priv->reading*");
		g_assert_false (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, NULL));
		g_test_assert_expected_messages ();
		g_cancellable_cancel (reader->cancel_at_second_callback);
	}
	if (reader->release || reader->stage == reader->release_stage) {
		reader->release = FALSE;
		g_object_unref (reader);
	}
	if (reader->stage != reader->fail_stage)
		return TRUE;
	if (!reader->no_error)
		g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED, "Callback stopped.");
	return reader->error_on_success;
}

static gboolean
test_headers_begin (GMimeReader *reader, gint64 offset, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_assert_cmpint (g_mime_reader_tell (reader), ==, offset);
	g_string_append_printf (test->trace, "B:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", offset, line);
	return record_callback (test, error);
}

static gboolean
test_header_read (GMimeReader *reader, const guint8 *buffer, gsize length,
		  gsize name_length, gsize field_length, gboolean invalid,
		  gint64 offset, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;
	char *encoded = g_base64_encode (buffer, length);

	g_assert_cmpint (g_mime_reader_tell (reader), ==, offset + length);
	g_string_append_printf (test->trace, "H:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GSIZE_FORMAT ":%" G_GSIZE_FORMAT ":%d:%s;",
				offset, line, name_length, field_length, invalid, encoded);
	g_free (encoded);
	return record_callback (test, error);
}

static gboolean
test_headers_end (GMimeReader *reader, gint64 begin, guint64 begin_line,
		  gint64 end, guint64 end_line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_assert_cmpint (g_mime_reader_tell (reader), ==, end);
	g_string_append_printf (test->trace, "E:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", begin, begin_line, end, end_line);
	return record_callback (test, error);
}

static gboolean
test_body_separator (GMimeReader *reader, gint64 begin, guint64 line, gint64 end, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_assert_cmpint (g_mime_reader_tell (reader), ==, end);
	g_string_append_printf (test->trace, "S:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ";", begin, line, end);
	return record_callback (test, error);
}

static void
test_reader_finalize (GObject *object)
{
	g_string_free (((TestReader *) object)->trace, TRUE);
	g_byte_array_unref (((TestReader *) object)->content);
	g_byte_array_unref (((TestReader *) object)->boundary);
	G_OBJECT_CLASS (test_reader_parent_class)->finalize (object);
}

static gboolean
test_entity_begin (GMimeReader *reader, GMimeReaderEntityType type, GMimeContentType *content_type,
		   gint64 begin, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;
	char *mime = g_mime_content_type_get_mime_type (content_type);

	test->entities++;
	test->max_entities = MAX (test->max_entities, test->entities);
	g_string_append_printf (test->trace, "I:%d:%s:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", type, mime, begin, line);
	g_free (mime);
	return record_callback (test, error);
}

static gboolean
test_entity_end (GMimeReader *reader, GMimeReaderEntityType type, GMimeContentType *content_type,
		 gint64 begin, guint64 line, gint64 headers_end, gint64 end, guint64 lines, GError **error)
{
	TestReader *test = (TestReader *) reader;

	test->entities--;
	g_string_append_printf (test->trace, "O:%d:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ":%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";",
				type, begin, line, headers_end, end, lines);
	if (test->trace_reads) {
		char *mime = g_mime_content_type_get_mime_type (content_type);

		g_string_append_printf (test->trace, "T:%s;", mime);
		g_free (mime);
	}
	return record_callback (test, error);
}

static gboolean
test_content_begin (GMimeReader *reader, GMimeReaderContentType type, gint64 begin, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_byte_array_set_size (test->content, 0);
	g_string_append_printf (test->trace, "C:%d:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", type, begin, line);
	return record_callback (test, error);
}

static gboolean
test_content_read (GMimeReader *reader, GMimeReaderContentType type, const guint8 *buffer, gsize length, GError **error)
{
	TestReader *test = (TestReader *) reader;

	if (test->input_slices) {
		ReaderInput *input = (ReaderInput *) _g_mime_reader_get_stream (reader);

		/* These cases consume each read completely, retaining at most CRLF. */
		g_assert_cmpuint ((guintptr) buffer, >=, (guintptr) input->read_buffer - 2);
		g_assert_cmpuint ((guintptr) buffer + length, <=, (guintptr) input->read_buffer + input->read_length);
	}
	g_byte_array_append (test->content, buffer, length);
	test->content_chunks++;
	test->max_chunk = MAX (test->max_chunk, length);
	if (test->trace_reads) {
		char *encoded = g_base64_encode (buffer, length);

		g_string_append_printf (test->trace, "R:%d:%s;", type, encoded);
		g_free (encoded);
	}
	return record_callback (test, error);
}

static gboolean
test_content_end (GMimeReader *reader, GMimeReaderContentType type, gint64 begin, guint64 line,
		  gint64 end, guint64 lines, GMimeReaderNewLineFormat newline_format, GError **error)
{
	TestReader *test = (TestReader *) reader;
	char *encoded = g_base64_encode (test->content->data, test->content->len);

	g_string_append_printf (test->trace, "D:%d:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%s;", type, begin, line, end, lines, encoded);
	g_free (encoded);
	if (type == GMIME_READER_CONTENT_PART)
		test->newline_format = newline_format;
	else
		g_assert_cmpint (newline_format, ==, GMIME_READER_NEWLINE_UNKNOWN);
	if (test->trace_newlines)
		g_string_append_printf (test->trace, "F:%d:%d;", type, newline_format);
	return record_callback (test, error);
}

static gboolean
test_boundary_begin (GMimeReader *reader, gboolean final, gint64 begin, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_byte_array_set_size (test->boundary, 0);
	g_string_append_printf (test->trace, "J:%d:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", final, begin, line);
	return record_callback (test, error);
}

static gboolean
test_boundary_read (GMimeReader *reader, gboolean final, const guint8 *buffer, gsize length,
		    gint64 begin, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_byte_array_append (test->boundary, buffer, length);
	if (test->trace_reads) {
		char *encoded = g_base64_encode (buffer, length);

		g_string_append_printf (test->trace, "Q:%d:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT
					":%s;", final, begin, line, encoded);
		g_free (encoded);
	}
	return record_callback (test, error);
}

static gboolean
test_boundary_end (GMimeReader *reader, gboolean final, gint64 begin, guint64 line, gint64 end, GError **error)
{
	TestReader *test = (TestReader *) reader;
	char *encoded = g_base64_encode (test->boundary->data, test->boundary->len);

	g_string_append_printf (test->trace, "K:%d:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ":%s;", final, begin, line, end, encoded);
	g_free (encoded);
	return record_callback (test, error);
}

static gboolean
test_message_begin (GMimeReader *reader, gint64 begin, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_string_append_printf (test->trace, "M:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", begin, line);
	return record_callback (test, error);
}

static gboolean
test_message_end (GMimeReader *reader, gint64 begin, guint64 line, gint64 headers_end,
		  gint64 end, guint64 lines, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_string_append_printf (test->trace, "N:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ":%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";",
				begin, line, headers_end, end, lines);
	return record_callback (test, error);
}

static gboolean
test_marker_begin (GMimeReader *reader, gint64 begin, guint64 line, GError **error)
{
	TestReader *test = (TestReader *) reader;

	g_byte_array_set_size (test->boundary, 0);
	g_string_append_printf (test->trace, "V:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ";", begin, line);
	return record_callback (test, error);
}

static gboolean
test_marker_read (GMimeReader *reader, const guint8 *buffer, gsize length, GError **error)
{
	TestReader *test = (TestReader *) reader;

	test->max_chunk = MAX (test->max_chunk, length);
	g_byte_array_append (test->boundary, buffer, length);
	if (test->trace_reads) {
		char *encoded = g_base64_encode (buffer, length);

		g_string_append_printf (test->trace, "U:%s;", encoded);
		g_free (encoded);
	}
	return record_callback (test, error);
}

static gboolean
test_marker_end (GMimeReader *reader, gint64 begin, guint64 line, gint64 end, GError **error)
{
	TestReader *test = (TestReader *) reader;
	char *encoded = g_base64_encode (test->boundary->data, test->boundary->len);

	g_string_append_printf (test->trace, "W:%" G_GINT64_FORMAT ":%" G_GUINT64_FORMAT ":%"
				G_GINT64_FORMAT ":%s;", begin, line, end, encoded);
	g_free (encoded);
	return record_callback (test, error);
}

static void
test_reader_class_init (TestReaderClass *klass)
{
	G_OBJECT_CLASS (klass)->finalize = test_reader_finalize;
	klass->headers_begin = test_headers_begin;
	klass->header_read = test_header_read;
	klass->headers_end = test_headers_end;
	klass->body_separator = test_body_separator;
	klass->entity_begin = test_entity_begin;
	klass->entity_end = test_entity_end;
	klass->content_begin = test_content_begin;
	klass->content_read = test_content_read;
	klass->content_end = test_content_end;
	klass->boundary_begin = test_boundary_begin;
	klass->boundary_read = test_boundary_read;
	klass->boundary_end = test_boundary_end;
	klass->message_begin = test_message_begin;
	klass->message_end = test_message_end;
	klass->marker_begin = test_marker_begin;
	klass->marker_read = test_marker_read;
	klass->marker_end = test_marker_end;
}

static void
test_reader_init (TestReader *reader)
{
	reader->trace = g_string_new (NULL);
	reader->content = g_byte_array_new ();
	reader->boundary = g_byte_array_new ();
}

static TestReader *
new_reader (ReaderInput *input, GMimeParserOptions *options)
{
	TestReader *reader = g_object_new (test_reader_get_type (), NULL);

	g_mime_reader_set_options ((GMimeReader *) reader, options);
	g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) input);
	return reader;
}

static void
test_headers (void)
{
	static const gsize chunks[] = { 1, 2, 3, 5, 7, 127, 128, 129, 4095, 4096, 4097, G_MAXSIZE };
	static const char wire[] = "X \t: a\r\n\tb\nBad header\n\nbody";
	GMimeParserOptions *options = g_mime_parser_options_new ();
	char *first = g_base64_encode ((const guint8 *) "X \t: a\r\n\tb\n", 11);
	char *second = g_base64_encode ((const guint8 *) "Bad header\n", 11);
	char *expected = g_strdup_printf ("B:0:1;H:0:1:1:3:0:%s;H:11:3:11:11:1:%s;S:22:4:23;E:0:1:23:5;",
					  first, second);
	guint i;

	for (i = 0; i < G_N_ELEMENTS (chunks); i++) {
		ReaderInput *input = new_input (wire, sizeof (wire) - 1, chunks[i]);
		TestReader *reader = new_reader (input, options);
		GError *error = NULL;

		g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpstr (reader->trace->str, ==, expected);
		g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, 23);
		g_assert_false (g_mime_reader_eos ((GMimeReader *) reader));
		g_assert_cmpuint (input->resets, ==, 0);
		g_assert_cmpuint (input->closes, ==, 0);
		g_object_unref (reader);
		g_object_unref (input);
	}
	g_free (first);
	g_free (second);
	g_free (expected);
	g_mime_parser_options_unref (options);
}

static void
test_reader_edge_cases (void)
{
	static const struct {
		const char *wire;
		gsize length;
		gboolean success;
		guint callbacks;
	} cases[] = {
		{ "", 0, TRUE, 1 },
		{ "\n", 1, TRUE, 3 },
		{ "\r", 1, TRUE, 3 },
		{ "\r\n", 2, TRUE, 3 },
		{ "X: v", 4, TRUE, 3 },
		{ "X: v\n", 5, TRUE, 3 },
		{ "garbage", 7, FALSE, 1 },
		{ "garbage\n", 8, FALSE, 1 },
		{ "From sender\nX: v\n\n", 18, FALSE, 2 },
		{ "\xef\xbb\xbfX: v\n\n", 9, FALSE, 1 },
		{ "X\xff: v\n\n", 7, FALSE, 1 },
		{ "X: a\0b\n\n", 8, TRUE, 4 },
		{ "X: a\n\xff: b\n\n", 11, TRUE, 5 },
		{ "X: v\nF\n", 7, TRUE, 4 }
	};
	static const gsize chunks[] = { 1, 2, 3, 127, 128, 4096, G_MAXSIZE };
	guint i, j;

	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		for (j = 0; j < G_N_ELEMENTS (chunks); j++) {
			ReaderInput *input = new_input (cases[i].wire, cases[i].length, chunks[j]);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_cmpint (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error), ==, cases[i].success);
			g_assert_cmpuint (reader->stage, ==, cases[i].callbacks);
			if (cases[i].success)
				g_assert_no_error (error);
			else
				g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
			if (i == 11)
				g_assert_nonnull (strstr (reader->trace->str, "H:0:1:1:1:0:WDogYQBiCg==;"));
			if (i == 12)
				g_assert_nonnull (strstr (reader->trace->str, "H:5:2:5:5:1:/zogYgo=;"));
			g_clear_error (&error);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}

	for (i = 4094; i <= 4226; i++) {
		GString *wire = g_string_new ("X: ");

		for (j = 0; j < i; j++)
			g_string_append_c (wire, 'a');
		g_string_append (wire, "\r\n\tfold\r\n\r\nbody");
		for (j = 0; j < G_N_ELEMENTS (chunks); j++) {
			ReaderInput *input = new_input (wire->str, wire->len, chunks[j]);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpuint (reader->stage, ==, 4);
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, wire->len - 4);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_string_free (wire, TRUE);
	}
}

static void
test_reader_limits_and_errors (void)
{
	static const char wire[] = "X: a\r\n\tb\r\n\r\nbody";
	GMimeParserOptions *options = g_mime_parser_options_new ();
	guint limit, stage, missing_errno;

	for (limit = 1; limit <= 12; limit++) {
		ReaderInput *input = new_input (wire, sizeof (wire) - 1, 1);
		TestReader *reader;
		GError *error = NULL;
		gboolean result;

		g_mime_parser_options_set_max_header_length (options, limit);
		reader = new_reader (input, options);
		/* Changing the original options must not change the reader's copy. */
		g_mime_parser_options_set_max_header_length (options, 1);
		result = g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error);
		g_assert_cmpint (result, ==, limit >= 10);
		if (result) {
			g_assert_no_error (error);
		} else {
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
			g_clear_error (&error);
		}
		g_object_unref (reader);
		g_object_unref (input);
	}
	g_mime_parser_options_unref (options);

	for (stage = 1; stage <= 4; stage++) {
		guint mode;

		for (mode = 0; mode < 3; mode++) {
			ReaderInput *input = new_input (wire, sizeof (wire) - 1, 1);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;
			guint reads;

			reader->fail_stage = stage;
			reader->no_error = mode == 1;
			reader->error_on_success = mode == 2;
			g_assert_false (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, (mode == 1 ? GMIME_ERROR_GENERAL : GMIME_ERROR_NOT_SUPPORTED));
			g_clear_error (&error);
			reads = input->reads;
			g_assert_false (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, (mode == 1 ? GMIME_ERROR_GENERAL : GMIME_ERROR_NOT_SUPPORTED));
			g_assert_cmpuint (input->reads, ==, reads);
			g_assert_cmpuint (reader->stage, ==, stage);
			g_clear_error (&error);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}

	for (missing_errno = 0; missing_errno < 2; missing_errno++) {
		gsize offset;

		for (offset = 0; offset < 12; offset++) {
			ReaderInput *input = new_input (wire, sizeof (wire) - 1, 1);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			input->fail_after = offset;
			input->unset_errno = missing_errno;
			g_assert_false (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
			g_clear_error (&error);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
}

static void
test_reader_cancellation (void)
{
	static const char wire[] = "X: one\r\nY: two\r\n\r\nbody";
	ReaderInput *input = new_input (wire, sizeof (wire) - 1, G_MAXSIZE);
	TestReader *reader = new_reader (input, NULL);
	GCancellable *cancellable = g_cancellable_new ();
	GError *error = NULL;

	reader->cancel_at_second_callback = cancellable;
	g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, cancellable, &error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error (&error);
	g_assert_cmpuint (reader->stage, ==, 2);
	g_assert_cmpuint (input->bytes_read, ==, sizeof (wire) - 1);
	g_assert_false (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error (&error);
	g_assert_cmpuint (reader->stage, ==, 2);

	reader->cancel_at_second_callback = NULL;
	g_object_unref (cancellable);
	g_assert_cmpint (g_mime_stream_reset ((GMimeStream *) input, NULL, NULL), ==, 0);
	g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) input);
	g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	g_object_unref (reader);
	g_object_unref (input);
}

static void
test_reader_state (void)
{
	const char *wire = "X: a\n\nY: b\n\n";
	ReaderInput *input = new_input (wire, strlen (wire), G_MAXSIZE);
	TestReader *reader = new_reader (input, NULL);
	GError *error = NULL;
	GMimeReader *weak;
	guint reads;

	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	reads = input->reads;
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	/* The second block is buffered; its read-ahead only probes EOF. */
	g_assert_cmpuint (input->reads, ==, reads + 1);
	g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, 12);
	g_assert_nonnull (strstr (reader->trace->str, "B:6:3;"));
	g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
	g_assert_true (g_str_has_suffix (reader->trace->str, "B:12:5;"));

	/* Reinitialization clears sticky failures and starts a new line origin. */
	g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) input);
	g_string_truncate (reader->trace, 0);
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_cmpstr (reader->trace->str, ==, "B:12:1;");
	g_object_unref (reader);
	g_object_unref (input);

	input = new_input ("garbage", 7, 1);
	reader = new_reader (input, NULL);
	g_assert_false (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_clear_error (&error);
	g_object_unref (input);
	input = new_input ("X: a\n", 5, 1);
	input->nonseekable = TRUE;
	g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) input);
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, 5);
	g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
	g_object_unref (reader);
	g_object_unref (input);

	input = new_input ("\n", 1, 1);
	input->origin = 100;
	reader = new_reader (input, NULL);
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_cmpstr (reader->trace->str, ==, "B:100:1;S:100:1:101;E:100:1:101:2;");
	g_object_unref (reader);

	input->origin = G_MAXINT64;
	/* Reset only the test source, never the reader's stream. */
	g_mime_stream_reset (input->parent_instance.source, NULL, NULL);
	reader = new_reader (input, NULL);
	g_assert_false (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
	g_clear_error (&error);
	g_object_unref (reader);
	g_object_unref (input);

	input = new_input (wire, strlen (wire), 1);
	reader = new_reader (input, NULL);
	weak = (GMimeReader *) reader;
	g_object_add_weak_pointer (G_OBJECT (reader), (gpointer *) &weak);
	reader->release = TRUE;
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_null (weak);
	g_object_unref (input);

	input = new_input (wire, strlen (wire), 1);
	input->zero_read = TRUE;
	reader = new_reader (input, NULL);
	g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
	g_assert_cmpstr (reader->trace->str, ==, "B:0:1;");
	g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
	g_assert_cmpuint (input->reads, ==, 1);
	g_object_unref (reader);
	g_object_unref (input);
}

static void
test_reader_default_callbacks (void)
{
	static const char wire[] = "X: a\r\n\tb\r\n\r\n";
	GMimeParserOptions *options = g_mime_parser_options_new ();
	ReaderInput *input = new_input (wire, sizeof (wire) - 1, 1);
	GMimeReader *reader;
	GError *error = NULL;

	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*GMIME_IS_READER*");
	g_assert_null (g_mime_reader_get_options ((GMimeReader *) input));
	g_test_assert_expected_messages ();
	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*GMIME_IS_READER*");
	g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) input), ==, -1);
	g_test_assert_expected_messages ();

	g_mime_parser_options_set_detect_openpgp (options, TRUE);
	reader = g_mime_reader_new (options, (GMimeStream *) input);
	g_mime_parser_options_set_detect_openpgp (options, FALSE);
	g_assert_true (g_mime_parser_options_get_detect_openpgp (g_mime_reader_get_options (reader)));
	g_assert_true (g_mime_reader_read_headers (reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_cmpint (g_mime_reader_tell (reader), ==, sizeof (wire) - 1);
	g_assert_false (g_mime_reader_eos (reader));
	g_assert_true (g_mime_reader_read_headers (reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_true (g_mime_reader_eos (reader));
	g_assert_cmpuint (input->resets, ==, 0);
	g_assert_cmpuint (input->closes, ==, 0);
	g_mime_reader_set_options (reader, g_mime_reader_get_options (reader));
	g_assert_true (g_mime_parser_options_get_detect_openpgp (g_mime_reader_get_options (reader)));
	g_mime_reader_set_options (reader, NULL);
	g_assert_false (g_mime_parser_options_get_detect_openpgp (g_mime_reader_get_options (reader)));
	g_object_unref (reader);
	g_assert_cmpuint (input->closes, ==, 0);
	g_object_unref (input);
	g_mime_parser_options_unref (options);
}

static void
test_openpgp_option (void)
{
	static const struct {
		const char *armor;
		GMimeOpenPGPData type;
	} cases[] = {
		{ "-----BEGIN PGP MESSAGE-----\nabc\n-----END PGP MESSAGE-----\n", GMIME_OPENPGP_DATA_ENCRYPTED },
		{ "-----BEGIN PGP SIGNED MESSAGE-----\nabc\n-----BEGIN PGP SIGNATURE-----\nabc\n-----END PGP SIGNATURE-----\n", GMIME_OPENPGP_DATA_SIGNED },
		{ "-----BEGIN PGP PUBLIC KEY BLOCK-----\nabc\n-----END PGP PUBLIC KEY BLOCK-----\n", GMIME_OPENPGP_DATA_PUBLIC_KEY },
		{ "-----BEGIN PGP PRIVATE KEY BLOCK-----\nabc\n-----END PGP PRIVATE KEY BLOCK-----\n", GMIME_OPENPGP_DATA_PRIVATE_KEY },
		{ "-----BEGIN PGP MESSAGE-----\nabc\n", GMIME_OPENPGP_DATA_NONE },
		{ "-----END PGP MESSAGE-----\n", GMIME_OPENPGP_DATA_NONE },
		{ "prefix -----BEGIN PGP MESSAGE-----\nabc\n-----END PGP MESSAGE-----\n", GMIME_OPENPGP_DATA_NONE },
		{ "ordinary content\n", GMIME_OPENPGP_DATA_NONE }
	};
	GMimeParserOptions *options = g_mime_parser_options_new ();
	GMimeParserOptions *clone;
	guint i, enabled, encoded, construct;

	g_assert_false (g_mime_parser_options_get_detect_openpgp (NULL));
	g_assert_false (g_mime_parser_options_get_detect_openpgp (options));
	g_mime_parser_options_set_detect_openpgp (options, TRUE);
	clone = g_mime_parser_options_clone (options);
	g_mime_parser_options_set_detect_openpgp (options, FALSE);
	g_assert_true (g_mime_parser_options_get_detect_openpgp (clone));
	g_mime_parser_options_unref (clone);

	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		for (enabled = 0; enabled < 2; enabled++) {
			for (encoded = 0; encoded < 2; encoded++) {
				for (construct = 0; construct < 4; construct++) {
					GMimePartPrivate *priv;
					char *body = encoded ? g_base64_encode ((const guint8 *) cases[i].armor, strlen (cases[i].armor)) : g_strdup (cases[i].armor);
					char *wire = g_strdup_printf ("%sContent-Type: text/plain\nContent-Transfer-Encoding: %s\n\n%s%s",
								      construct == 2 ? "From sender Sat Jan  1 00:00:00 2000\n" :
								      construct == 3 ? "\1\1\1\1\n" : "",
								      encoded ? "base64" : "7bit", body,
								      construct == 3 ? "\n\1\1\1\1\n" : "");
					GMimeStream *source = g_mime_stream_mem_new_with_buffer (wire, strlen (wire), NULL);
					GMimeStream *onebyte = test_stream_onebyte_new (source);
					GMimeParser *parser = g_mime_parser_new_with_stream (onebyte);
					GMimeEntity *entity;
					GMimePart *part;
					GError *error = NULL;

					g_mime_parser_options_set_detect_openpgp (options, enabled);
					if (construct == 2)
						g_mime_parser_set_format (parser, GMIME_FORMAT_MBOX);
					else if (construct == 3)
						g_mime_parser_set_format (parser, GMIME_FORMAT_MMDF);
					if (construct == 0)
						entity = g_mime_parser_construct_part (parser, options, NULL, &error);
					else
						entity = GMIME_ENTITY (g_mime_parser_construct_message (parser, options, NULL, &error));
					g_assert_no_error (error);
					g_assert_nonnull (entity);
					part = construct == 0 ? GMIME_PART (entity) : GMIME_PART (g_mime_message_get_mime_part (GMIME_MESSAGE (entity)));
					priv = _g_mime_part_get_private (part);

					if (!enabled || encoded)
						g_assert_cmpint (priv->openpgp, ==, (GMimeOpenPGPData) -1);
					else
						g_assert_cmpint (priv->openpgp, ==, cases[i].type);
					g_assert_cmpint (g_mime_part_get_openpgp_data (part), ==, cases[i].type);
					g_object_unref (entity);
					g_object_unref (parser);
					g_object_unref (onebyte);
					g_object_unref (source);
					g_free (wire);
					g_free (body);
				}
			}
		}
	}
	g_mime_parser_options_unref (options);
}

static void
test_openpgp_reuse (void)
{
	const char *armor = "-----BEGIN PGP MESSAGE-----\nabc\n-----END PGP MESSAGE-----\n";
	GString *wire = g_string_new (NULL);
	GMimeParserOptions *options = g_mime_parser_options_new ();
	GMimeStream *stream;
	GMimeParser *parser;
	guint i;

	for (i = 0; i < 5; i++)
		g_string_append_printf (wire, "From sender Sat Jan  1 00:00:00 2000\nContent-Type: text/plain\n\n%s", armor);
	stream = g_mime_stream_mem_new_with_buffer (wire->str, wire->len, NULL);
	parser = g_mime_parser_new_with_stream (stream);
	g_mime_parser_set_format (parser, GMIME_FORMAT_MBOX);
	for (i = 0; i < 5; i++) {
		GMimePartPrivate *part_priv;
		GError *error = NULL;
		GMimeMessage *message;
		GMimePart *part;
		gboolean enabled = i == 0 || i == 3;

		g_mime_parser_options_set_detect_openpgp (options, enabled);
		message = g_mime_parser_construct_message (parser, i == 2 ? NULL : options, NULL, &error);
		g_assert_no_error (error);
		g_assert_nonnull (message);
		part = GMIME_PART (g_mime_message_get_mime_part (message));
		part_priv = _g_mime_part_get_private (part);

		g_assert_cmpint (part_priv->openpgp, ==, (enabled ? GMIME_OPENPGP_DATA_ENCRYPTED : (GMimeOpenPGPData) -1));
		g_object_unref (message);
	}
	g_object_unref (parser);
	g_object_unref (stream);
	g_string_free (wire, TRUE);

	for (i = 0; i < 2; i++) {
		GMimePartPrivate *first_priv;
		GMimePartPrivate *second_priv;
		GError *error = NULL;
		GMimeEntity *entity;
		GMimeMultipart *multipart;
		GMimePart *first, *second;

		wire = g_string_new ("Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: text/plain\n\n");
		g_string_append (wire, armor);
		g_string_append (wire, "--b\nContent-Type: text/plain\n\nordinary\n--b--\n");
		stream = g_mime_stream_mem_new_with_buffer (wire->str, wire->len, NULL);
		parser = g_mime_parser_new_with_stream (stream);
		g_mime_parser_options_set_detect_openpgp (options, i != 0);
		entity = g_mime_parser_construct_part (parser, options, NULL, &error);
		g_assert_no_error (error);
		g_assert_true (GMIME_IS_MULTIPART (entity));
		multipart = GMIME_MULTIPART (entity);
		g_assert_cmpint (g_mime_multipart_get_count (multipart), ==, 2);
		first = GMIME_PART (g_mime_multipart_get_part (multipart, 0));
		second = GMIME_PART (g_mime_multipart_get_part (multipart, 1));
		first_priv = _g_mime_part_get_private (first);

		g_assert_cmpint (first_priv->openpgp, ==, (i ? GMIME_OPENPGP_DATA_ENCRYPTED : (GMimeOpenPGPData) -1));
		second_priv = _g_mime_part_get_private (second);

		g_assert_cmpint (second_priv->openpgp, ==, (i ? GMIME_OPENPGP_DATA_NONE : (GMimeOpenPGPData) -1));
		g_object_unref (entity);
		g_object_unref (parser);
		g_object_unref (stream);
		g_string_free (wire, TRUE);
	}
	g_mime_parser_options_unref (options);
}

static void
test_entity_traversal (void)
{
	static const char *fixtures[] = {
		"\nhello\n",
		"Content-Type: multipart/mixed; boundary=b\r\n\r\npre\r\n--b \t\r\nX: y\r\n\r\n"
		"abc\r\n--not-b\r\n--b\r\nContent-Type: multipart/alternative; boundary=c\r\n\r\n"
		"--c\r\n\r\nnested\r\n--c--\r\nepi\r\n--b-- \t\r\nouter\r\n",
		"Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: multipart/mixed; boundary=c\n\n"
		"--c\nX: y\n\ntruncated\n--b\nX: z\n\nlast\n--b--",
		"Content-Type: multipart/mixed; boundary=b\n\n--b\nX: y\n--b\n\nsecond\n--b--\n",
		"Content-Type: multipart/mixed\n\nall preamble\n",
		"Content-Type: multipart/mixed; boundary=b\n\n--b--\r\n",
		"Content-Type: multipart/digest; boundary=b\n\n--b\n\nSubject: embedded\n\ntext\n--b--\n",
		"Content-Type: message/rfc822\n\nSubject: embedded\nContent-Type: multipart/mixed; boundary=c\n\n"
		"--c\n\ntext\n--c--\n",
		"Content-Type: message/rfc822\nContent-Transfer-Encoding: base64\n\nYWJjCg==\n",
		"Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: message/rfc822\n\n--b--\n",
		"Content-Type: multipart/mixed; boundary=\"b--\"\n\n--b--\n\none\n--b----\n",
		"Content-Type: multipart/mixed; boundary=b\n\n--b\nBad header\n\nbody\n--b--\n",
		"Content-Type: message/rfc822\n\n",
		"Content-Type: multipart/mixed; boundary=b; broken\n\n--b\n\nbody\n--b--\n",
		"Content-Type: multipart/mixed junk; boundary=b\n\n--b\n\nbody\n--b--\n",
		"Content-Type: multipart/mixed; boundary=\"\"\r\n\r\n--\r\n"
		"Content-Type: message/rfc822\r\n\r\n----\r\n",
		"Content-Type: multipart/digest; boundary=b0\n\n--b0\nX: y\r\n\r\n\r\n"
		"--b0\nX: y\r\n\r\nbody\n--b0\n"
		"Content-Type: multipart/alternative; boundary=shared\n\n--shared\nX: y\n\n\n\n--shared--\nepi\n\n"
	};
	static const gsize chunks[] = { 1, 2, 3, 7, 127, 128, 129, 4095, 4096, 4097, G_MAXSIZE };
	guint i, j;

	for (i = 0; i < G_N_ELEMENTS (fixtures); i++) {
		char *expected = NULL;

		for (j = 0; j < G_N_ELEMENTS (chunks); j++) {
			ReaderInput *input = new_input (fixtures[i], strlen (fixtures[i]), chunks[j]);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpuint (reader->entities, ==, 0);
			g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, strlen (fixtures[i]));
			g_assert_cmpuint (input->resets, ==, 0);
			g_assert_cmpuint (input->closes, ==, 0);
			if (!expected)
				expected = g_strdup (reader->trace->str);
			g_assert_cmpstr (reader->trace->str, ==, expected);
			if (i == 0)
				g_assert_nonnull (strstr (expected, "D:0:1:2:7:1:aGVsbG8K;O:0:0:1:1:7:1;"));
			if (i == 1) {
				g_assert_nonnull (strstr (expected, ":YWJjDQotLW5vdC1i;"));
				g_assert_nonnull (strstr (expected, ":bmVzdGVk;"));
				g_assert_nonnull (strstr (expected, ":DQplcGk=;"));
			}
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (expected);
	}

	for (i = 0; i < 8; i++) {
		const char *newline = (i & 1) ? "\r\n" : "\n";
		char *boundary = g_strnfill ((i & 2) ? 140 : 1, 'b');
		GString *wire = g_string_new (NULL);
		gsize begin, end;
		char *event, *expected = NULL;

		g_string_append_printf (wire, "Content-Type: multipart/mixed; boundary=%s%s%s--%s%s",
					boundary, newline, newline, boundary, newline);
		begin = wire->len;
		g_string_append_printf (wire, "Content-Type: message/rfc822%s%s", newline, newline);
		end = wire->len - strlen (newline);
		g_string_append_printf (wire, "--%s%s%s", boundary, (i & 4) ? "--" : "", newline);
		if (!(i & 4))
			g_string_append_printf (wire, "%ssibling%s--%s--%s", newline, newline, boundary, newline);
		event = g_strdup_printf ("O:%d:%" G_GSIZE_FORMAT ":4:%" G_GSIZE_FORMAT
					 ":%" G_GSIZE_FORMAT ":0;", GMIME_READER_ENTITY_MESSAGE_PART, begin, end, end);

		for (j = 0; j < G_N_ELEMENTS (chunks); j++) {
			ReaderInput *input = new_input (wire->str, wire->len, chunks[j]);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpuint (reader->max_entities, ==, 2);
			g_assert_nonnull (strstr (reader->trace->str, event));
			g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, wire->len);
			if (!expected)
				expected = g_strdup (reader->trace->str);
			g_assert_cmpstr (reader->trace->str, ==, expected);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (expected);
		g_free (event);
		g_string_free (wire, TRUE);
		g_free (boundary);
	}
}

static void
test_binary_transfer_encoding (void)
{
	static const struct {
		const char *value;
		gsize length;
		gboolean encoded;
	} cases[] = {
		{ "base64\0x", sizeof ("base64\0x") - 1, FALSE },
		{ "\0base64", sizeof ("\0base64") - 1, FALSE },
		{ "base64 \0x", sizeof ("base64 \0x") - 1, TRUE },
		{ "base64;\0x", sizeof ("base64;\0x") - 1, TRUE },
		{ "\tbase64", sizeof ("\tbase64") - 1, TRUE },
		{ "base64\tx", sizeof ("base64\tx") - 1, TRUE },
		{ "\vbase64", sizeof ("\vbase64") - 1, FALSE },
		{ "base64\f", sizeof ("base64\f") - 1, FALSE },
		{ "\302\240base64", sizeof ("\302\240base64") - 1, FALSE },
		{ "base64\343\200\200x", sizeof ("base64\343\200\200x") - 1, FALSE },
		{ "base64\302", sizeof ("base64\302") - 1, FALSE },
		{ "base64;\377", sizeof ("base64;\377") - 1, TRUE },
	};
	guint i, j;

	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		GString *wire = g_string_new ("Content-Type: message/rfc822\nContent-Transfer-Encoding: ");
		char *event = g_strdup_printf ("I:%d:message/rfc822:0:1;",
					      cases[i].encoded ? GMIME_READER_ENTITY_PART : GMIME_READER_ENTITY_MESSAGE_PART);

		g_string_append_len (wire, cases[i].value, cases[i].length);
		g_string_append (wire, "\n\nSubject: embedded\n\nbody\n");
		for (j = 0; j < 2; j++) {
			ReaderInput *input = new_input (wire->str, wire->len, j ? 4096 : 1);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_nonnull (strstr (reader->trace->str, event));
			g_assert_cmpuint (reader->max_entities, ==, cases[i].encoded ? 1 : 2);
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, wire->len);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (event);
		g_string_free (wire, TRUE);
	}
}

static void
test_entity_oversized_delimiter (void)
{
	static const gsize chunks[] = { 4095, 4096, 4097, G_MAXSIZE };
	char *boundary = g_strnfill (1001, 'b');
	guint i, newline;

	for (newline = 0; newline < 2; newline++) {
		char *wire = g_strdup_printf ("Content-Type: multipart/mixed; boundary=\"%s\"\n\n"
					     "pre\n--%s\nX: y\n\nbody\n--%s--%s",
					     boundary, boundary, boundary, newline ? "\n" : "");
		char *body = g_strdup_printf ("body\n--%s--", boundary);

		for (i = 0; i < G_N_ELEMENTS (chunks); i++) {
			ReaderInput *input = new_input (wire, strlen (wire), chunks[i]);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, strlen (wire));
			if (newline) {
				g_assert_nonnull (strstr (reader->trace->str, "J:1:"));
				g_assert_cmpmem (reader->content->data, reader->content->len, "\n", 1);
			} else {
				/* MimeReader consumes an incomplete oversized line as
				 * content before its next refill can establish EOF. */
				g_assert_null (strstr (reader->trace->str, "J:1:"));
				g_assert_cmpmem (reader->content->data, reader->content->len, body, strlen (body));
			}
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (body);
		g_free (wire);
	}
	g_free (boundary);
}

static void
test_message_reading (void)
{
	static const gsize chunks[] = { 1, 2, 3, 7, 127, 128, 129, 4096, G_MAXSIZE };
	static const char wire[] = "\xef\xbb\xbfSubject: test\r\n\r\na\r\nb\n";
	char *header = g_base64_encode ((const guint8 *) "Subject: test\r\n", 15);
	char *body = g_base64_encode ((const guint8 *) "a\r\nb\n", 5);
	guint i, mode;

	for (mode = 0; mode < 3; mode++) {
		gint64 origin = mode == 1 ? 100 : 0;
		char *expected = g_strdup_printf (
			"B:%" G_GINT64_FORMAT ":1;H:%" G_GINT64_FORMAT ":1:7:7:0:%s;"
			"S:%" G_GINT64_FORMAT ":2:%" G_GINT64_FORMAT ";E:%" G_GINT64_FORMAT ":1:%" G_GINT64_FORMAT ":3;"
			"M:%" G_GINT64_FORMAT ":1;I:0:text/plain:%" G_GINT64_FORMAT ":1;"
			"C:0:%" G_GINT64_FORMAT ":3;D:0:%" G_GINT64_FORMAT ":3:%" G_GINT64_FORMAT ":2:%s;"
			"O:0:%" G_GINT64_FORMAT ":1:%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT ":2;"
			"N:%" G_GINT64_FORMAT ":1:%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT ":2;",
			origin + 3, origin + 3, header, origin + 18, origin + 20, origin + 3, origin + 20,
			origin + 3, origin + 3, origin + 20, origin + 20, origin + 25, body,
			origin + 3, origin + 20, origin + 25, origin + 3, origin + 20, origin + 25);

		for (i = 0; i < G_N_ELEMENTS (chunks); i++) {
			ReaderInput *input = new_input (wire, sizeof (wire) - 1, chunks[i]);
			TestReader *reader;
			GError *error = NULL;
			guint stages, reads;

			input->origin = 100;
			input->nonseekable = mode == 2;
			if (mode == 0)
				input->origin = 0;
			reader = new_reader (input, NULL);
			g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpstr (reader->trace->str, ==, expected);
			g_assert_cmpint (reader->newline_format, ==, GMIME_READER_NEWLINE_MIXED);
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, origin + sizeof (wire) - 1);
			g_assert_true (g_mime_reader_eos ((GMimeReader *) reader));
			stages = reader->stage;
			reads = input->reads;
			g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
			g_clear_error (&error);
			g_assert_cmpuint (reader->stage, ==, stages);
			g_assert_cmpuint (input->reads, ==, reads);
			g_assert_cmpuint (input->resets, ==, 0);
			g_assert_cmpuint (input->closes, ==, 0);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (expected);
	}
	g_free (header);
	g_free (body);
}

static void
test_message_bom_and_state (void)
{
	static const struct {
		const char *wire;
		gsize length;
		const char *trace;
	} cases[] = {
		{ "", 0, "" },
		{ "\xef", 1, "" },
		{ "\xef\xbb", 2, "" },
		{ "\xef!", 2, "" },
		{ "\xef\xbb!", 3, "" },
		{ "\xef\xbb\xbf", 3, "B:3:1;" },
		{ "\xef\xbb\xbf\xef\xbb\xbf", 6, "B:3:1;" },
		{ "\xff\xfe", 2, "B:0:1;" },
	};
	guint i, chunk;

	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		for (chunk = 1; chunk <= 7; chunk++) {
			ReaderInput *input = new_input (cases[i].wire, cases[i].length, chunk);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;
			guint reads;

			g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
			g_clear_error (&error);
			g_assert_cmpstr (reader->trace->str, ==, cases[i].trace);
			g_assert_false (g_mime_reader_eos ((GMimeReader *) reader));
			reads = input->reads;
			g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
			g_clear_error (&error);
			g_assert_cmpuint (input->reads, ==, reads);
			g_object_unref (input);
			input = new_input ("\xef\xbb\xbf\nbody", 8, chunk);
			g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) input);
			g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, 8);
			g_object_unref (reader);
			g_object_unref (input);
		}
		for (chunk = 1; chunk <= 129; chunk++) {
			const char *wire = ">From sender\nFrom other\nSubject: test\n\nFrom body\n";
			ReaderInput *input = new_input (wire, strlen (wire), chunk);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_nonnull (strstr (reader->trace->str, "H:0:1:13:13:1:"));
			g_assert_nonnull (strstr (reader->trace->str, "H:13:2:11:11:1:"));
			g_assert_nonnull (strstr (reader->trace->str, "M:0:1;"));
			g_assert_cmpmem (reader->content->data, reader->content->len, "From body\n", 10);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	{
		const char *wire = "\n\xef\xbb\xbfSubject: test\n\nbody";
		ReaderInput *input = new_input (wire, strlen (wire), 1);
		TestReader *reader = new_reader (input, NULL);
		GError *error = NULL;

		/* BOM handling belongs to stream initialization, not every public
		 * operation. A preceding header read must not re-enable it. */
		g_assert_true (g_mime_reader_read_headers ((GMimeReader *) reader, NULL, &error));
		g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
		g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
		g_clear_error (&error);
		g_assert_null (strstr (reader->trace->str, "M:"));
		g_object_unref (reader);
		g_object_unref (input);
	}
}

static void
test_message_errors (void)
{
	const char *wire = "\xef\xbb\xbf" "Content-Type: message/rfc822\n\nSubject: inner\n\nbody\r\n";
	ReaderInput *input = new_input (wire, strlen (wire), 1);
	TestReader *reader = new_reader (input, NULL);
	GError *error = NULL;
	guint stages, stage, mode;

	g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	stages = reader->stage;
	g_object_unref (reader);
	g_object_unref (input);
	for (mode = 0; mode < 3; mode++) {
		for (stage = 1; stage <= stages; stage++) {
			guint reads;

			input = new_input (wire, strlen (wire), 1);
			reader = new_reader (input, NULL);
			reader->fail_stage = stage;
			reader->no_error = mode == 1;
			reader->error_on_success = mode == 2;
			g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, (mode == 1 ? GMIME_ERROR_GENERAL : GMIME_ERROR_NOT_SUPPORTED));
			g_clear_error (&error);
			reads = input->reads;
			g_assert_cmpuint (reader->stage, ==, stage);
			g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_nonnull (error);
			g_clear_error (&error);
			g_assert_cmpuint (reader->stage, ==, stage);
			g_assert_cmpuint (input->reads, ==, reads);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	for (stage = 0; stage <= strlen (wire); stage++) {
		input = new_input (wire, strlen (wire), 1);
		input->fail_after = stage;
		reader = new_reader (input, NULL);
		g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);
		g_object_unref (reader);
		g_object_unref (input);
	}
	for (stage = 0; stage < 2; stage++) {
		GMimeReader *weak;

		input = new_input ("\nbody", 5, G_MAXSIZE);
		reader = new_reader (input, NULL);
		weak = (GMimeReader *) reader;
		g_object_add_weak_pointer (G_OBJECT (reader), (gpointer *) &weak);
		/* The outer envelope's end callback is the final notification. */
		reader->release_stage = 10;
		reader->fail_stage = stage ? 10 : 0;
		g_assert_cmpint (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error), ==, !stage);
		if (stage) {
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED);
			g_clear_error (&error);
		} else {
			g_assert_no_error (error);
		}
		g_assert_null (weak);
		g_object_unref (input);
	}
}

static void
test_content_newlines (void)
{
	static const struct {
		const char *body;
		GMimeReaderNewLineFormat format;
	} cases[] = {
		{ "", GMIME_READER_NEWLINE_UNKNOWN },
		{ "body\r", GMIME_READER_NEWLINE_UNKNOWN },
		{ "body\n", GMIME_READER_NEWLINE_UNIX },
		{ "body\r\n", GMIME_READER_NEWLINE_DOS },
		{ "\r\n\n", GMIME_READER_NEWLINE_MIXED },
		{ "\n\r\n", GMIME_READER_NEWLINE_MIXED },
		{ "a\rb\r\n", GMIME_READER_NEWLINE_DOS },
	};
	guint i, chunk;

	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		char *wire = g_strconcat ("\n", cases[i].body, NULL);

		for (chunk = 1; chunk <= 129; chunk++) {
			ReaderInput *input = new_input (wire, strlen (wire), chunk);
			TestReader *reader = new_reader (input, NULL);
			GError *error = NULL;

			g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpint (reader->newline_format, ==, cases[i].format);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (wire);
	}
	for (chunk = 1; chunk <= 129; chunk++) {
		const char *wire = "Content-Type: multipart/mixed; boundary=b\n\npreamble\n--b\r\n"
			"Content-Transfer-Encoding: base64\n\nYQ==\r\n--b--\nepilogue\n";
		ReaderInput *input = new_input (wire, strlen (wire), chunk);
		TestReader *reader = new_reader (input, NULL);
		GError *error = NULL;

		g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
		g_assert_no_error (error);
		/* Header, delimiter and epilogue line endings do not affect the
		 * leaf's format, but its boundary-owned trailing CRLF does. */
		g_assert_cmpint (reader->newline_format, ==, GMIME_READER_NEWLINE_DOS);
		g_object_unref (reader);
		g_object_unref (input);
	}
}

static void
test_entity_limits_and_errors (void)
{
	const char *wire = "Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: message/rfc822\n\n"
		"Subject: embedded\n\nbody\n--b--\nepilogue\n";
	GMimeParserOptions *options = g_mime_parser_options_new ();
	ReaderInput *input = new_input (wire, strlen (wire), 1);
	TestReader *reader = new_reader (input, options);
	GError *error = NULL;
	guint stages, stage, mode;

	g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	stages = reader->stage;
	g_object_unref (reader);
	g_object_unref (input);
	for (mode = 0; mode < 3; mode++) {
		for (stage = 1; stage <= stages; stage++) {
			guint reads;

			input = new_input (wire, strlen (wire), 1);
			reader = new_reader (input, options);
			reader->fail_stage = stage;
			reader->no_error = mode == 1;
			reader->error_on_success = mode == 2;
			g_assert_false (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
			g_assert_error (error, GMIME_ERROR, (mode == 1 ? GMIME_ERROR_GENERAL : GMIME_ERROR_NOT_SUPPORTED));
			g_clear_error (&error);
			g_assert_cmpuint (reader->stage, ==, stage);
			reads = input->reads;
			g_assert_false (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
			g_assert_nonnull (error);
			g_clear_error (&error);
			g_assert_cmpuint (input->reads, ==, reads);
			g_assert_cmpuint (reader->stage, ==, stage);
			g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) input);
			reader->fail_stage = 0;
			if (mode == 0) {
				ReaderInput *replacement = new_input ("\nrecovered", 10, 1);

				g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) replacement);
				reader->entities = 0;
				g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
				g_assert_no_error (error);
				g_assert_cmpuint (reader->entities, ==, 0);
				g_assert_cmpuint (replacement->resets, ==, 0);
				g_assert_cmpuint (replacement->closes, ==, 0);
				g_object_unref (replacement);
			}
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	for (stage = 0; stage <= strlen (wire); stage++) {
		input = new_input (wire, strlen (wire), 1);
		input->fail_after = stage;
		reader = new_reader (input, NULL);
		g_assert_false (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);
		g_object_unref (reader);
		g_object_unref (input);
	}
	for (stage = 0; stage < 3; stage++) {
		g_mime_parser_options_set_max_mime_depth (options, stage);
		input = new_input (wire, strlen (wire), 1);
		reader = new_reader (input, options);
		g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpuint (reader->max_entities, ==, stage + 1);
		g_object_unref (reader);
		g_object_unref (input);
	}
	for (mode = 0; mode < 2; mode++) {
		GMimeReader *weak;

		input = new_input ("\nbody", 5, G_MAXSIZE);
		reader = new_reader (input, NULL);
		weak = (GMimeReader *) reader;
		g_object_add_weak_pointer (G_OBJECT (reader), (gpointer *) &weak);
		reader->release_stage = 6; /* Release the caller's reference from content_read(). */
		reader->fail_stage = mode ? 6 : 0;
		g_assert_cmpint (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error), ==, !mode);
		if (mode) {
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED);
			g_clear_error (&error);
		} else {
			g_assert_no_error (error);
		}
		g_assert_null (weak);
		g_assert_cmpuint (input->closes, ==, 0);
		g_object_unref (input);
	}
	g_mime_parser_options_unref (options);
}

static void
test_boundary_index_failure_recovery (void)
{
	GString *wire = g_string_new (NULL);
	ReaderInput *input;
	TestReader *reader;
	GError *error = NULL;
	char *expected;
	guint i, stages, stage;

	for (i = 0; i < 7; i++)
		g_string_append_printf (wire, "Content-Type: multipart/mixed; boundary=b%u\n\n--b%u\n", i, i);
	g_string_append (wire, "\nleaf\n--b0--\n");
	input = new_input (wire->str, wire->len, 1);
	reader = new_reader (input, NULL);
	g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	stages = reader->stage;
	expected = g_strdup (reader->trace->str);
	g_object_unref (reader);
	g_object_unref (input);

	/* Abort at every callback, including while ancestors are being unwound. */
	for (stage = 1; stage <= stages; stage++) {
		ReaderInput *replacement = new_input (wire->str, wire->len, 1);

		input = new_input (wire->str, wire->len, 1);
		reader = new_reader (input, NULL);
		reader->fail_stage = stage;
		g_assert_false (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
		g_assert_error (error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED);
		g_clear_error (&error);
		g_mime_reader_set_stream ((GMimeReader *) reader, (GMimeStream *) replacement);
		reader->stage = reader->fail_stage = reader->entities = 0;
		g_string_truncate (reader->trace, 0);
		g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpstr (reader->trace->str, ==, expected);
		g_assert_cmpuint (reader->entities, ==, 0);
		g_object_unref (reader);
		g_object_unref (input);
		g_object_unref (replacement);
	}
	g_free (expected);
	g_string_free (wire, TRUE);
}

static void
test_entity_streaming_and_depth (void)
{
	GString *wire = g_string_new ("Content-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\n\r\n");
	GMimeParserOptions *options = g_mime_parser_options_new ();
	ReaderInput *input;
	TestReader *reader;
	GMimeReader *plain;
	GError *error = NULL;
	guint i;

	/* Binary data, a very long line and split CRLFs must stream without
	 * mistaking a midline '--b' for a delimiter or buffering the body. */
	for (i = 0; i < 20000; i++)
		g_string_append_len (wire, "\0\r--b", 5);
	g_string_append (wire, "\r\n--b--\r\n");
	input = new_input (wire->str, wire->len, 7);
	input->nonseekable = TRUE;
	reader = new_reader (input, NULL);
	g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_cmpuint (reader->max_chunk, <=, 4226);
	g_assert_cmpuint (reader->content_chunks, >, 10);
	g_assert_cmpuint (reader->max_entities, ==, 2);
	g_assert_nonnull (strstr (reader->trace->str, "D:0:52:5:100052:1:"));
	g_object_unref (reader);
	g_object_unref (input);
	g_string_set_size (wire, 0);
	for (i = 0; i < 2048; i++)
		g_string_append (wire, "Content-Type: message/rfc822\n\n");
	g_string_append (wire, "\nleaf\n");
	g_mime_parser_options_set_max_mime_depth (options, 4096);
	input = new_input (wire->str, wire->len, G_MAXSIZE);
	reader = new_reader (input, options);
	g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_cmpuint (reader->max_entities, ==, 2049);
	g_assert_cmpuint (reader->entities, ==, 0);
	g_object_unref (reader);
	g_object_unref (input);
	g_string_set_size (wire, 0);
	for (i = 0; i < 512; i++)
		g_string_append_printf (wire, "Content-Type: multipart/mixed; boundary=b%u\n\n--b%u\n", i, i);
	g_string_append (wire, "\nleaf\n--b0--\n");
	input = new_input (wire->str, wire->len, 3);
	reader = new_reader (input, options);
	g_assert_true (g_mime_reader_read_entity ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	g_assert_cmpuint (reader->max_entities, ==, 513);
	g_assert_cmpuint (reader->entities, ==, 0);
	g_assert_nonnull (strstr (reader->trace->str, ":bGVhZg==;"));
	g_object_unref (reader);
	g_object_unref (input);

	input = new_input ("\nbody", 5, 1);
	plain = g_mime_reader_new (NULL, (GMimeStream *) input);
	g_assert_true (g_mime_reader_read_entity (plain, NULL, &error));
	g_assert_no_error (error);
	g_mime_reader_set_stream (plain, (GMimeStream *) input);
	g_assert_false (g_mime_reader_read_entity (plain, NULL, &error));
	g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
	g_clear_error (&error);
	g_object_unref (plain);
	g_object_unref (input);
	g_mime_parser_options_unref (options);
	g_string_free (wire, TRUE);
}

static void
test_mailboxes (void)
{
	static const char mbox[] = "\xef\xbb\xbf" "junk\r\nFrom one\r\nX: a\r\n\r\nbody\r\nFrom two\nX: b\n\nlast\n";
	static const char mmdf[] = "\1\1\1\1\nX: a\n\nbody\n\1\1\1\1\n\1\1\1\1\nX: b\n\nlast\n\1\1\1\1\n";
	static const char protected[] = "body\nFrom fake\nnot a header\nend\n";
	static const char padded[] = "From one\r\nX: a\r\n\r\nbody\r\nFrom  \t\r\nFrom \v\f\t\r\nX: b\n\nlast\n";
	GMimeParserOptions *options = g_mime_parser_options_new ();
	char *length_wire = g_strdup_printf ("From one\nX: a\nContent-Length: %" G_GSIZE_FORMAT
					    "\n\n%sFrom two\nX: b\n\nlast\n", strlen (protected), protected);
	const char *wires[] = { mbox, mmdf, length_wire, padded };
	guint kind, chunk;

	g_mime_parser_options_set_respect_content_length (options, TRUE);
	{
		ReaderInput *input = new_input ("From one\nX: a\n\nbody", 19, 1);
		TestReader *reader = new_reader (input, options);
		GMimeReader *base = (GMimeReader *) reader;
		GError *error = NULL;

		g_mime_reader_set_stream_with_format (base, (GMimeStream *) input, GMIME_FORMAT_MBOX);
		/* Entity reads do not skip mailbox markers. An immediate marker
		 * delimits empty content, whose line count must not underflow. */
		g_assert_true (g_mime_reader_read_entity (base, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpint (g_mime_reader_tell (base), ==, 0);
		g_assert_cmpuint (reader->content->len, ==, 0);
		g_assert_nonnull (strstr (reader->trace->str, "D:0:0:1:0:0:;"));
		g_assert_nonnull (strstr (reader->trace->str, "O:0:0:1:0:0:0;"));
		g_object_unref (reader);
		g_object_unref (input);
	}
	for (kind = 0; kind < G_N_ELEMENTS (wires); kind++) {
		char *expected = NULL;

		for (chunk = 1; chunk <= 129; chunk++) {
			ReaderInput *input = new_input (wires[kind], strlen (wires[kind]), chunk);
			TestReader *reader = new_reader (input, options);
			GMimeReader *base = (GMimeReader *) reader;
			GMimeFormat format = kind == 1 ? GMIME_FORMAT_MMDF : GMIME_FORMAT_MBOX;
			GError *error = NULL;

			g_mime_reader_set_stream_with_format (base, (GMimeStream *) input, format);
			g_assert_cmpint (g_mime_reader_get_format (base), ==, format);
			g_assert_true (g_mime_reader_read_message (base, NULL, &error));
			g_assert_no_error (error);
			g_assert_false (g_mime_reader_eos (base));
			if (kind == 2)
				g_assert_cmpmem (reader->content->data, reader->content->len, protected, strlen (protected) - 1);
			else if (kind == 3)
				g_assert_cmpmem (reader->content->data, reader->content->len, "body\r\nFrom  \t", sizeof ("body\r\nFrom  \t") - 1);
			else
				g_assert_cmpmem (reader->content->data, reader->content->len, "body", 4);
			g_assert_true (g_mime_reader_read_message (base, NULL, &error));
			g_assert_no_error (error);
			g_assert_true (g_mime_reader_eos (base));
			g_assert_cmpmem (reader->content->data, reader->content->len, kind == 1 ? "last" : "last\n", kind == 1 ? 4 : 5);
			if (!expected)
				expected = g_strdup (reader->trace->str);
			g_assert_cmpstr (reader->trace->str, ==, expected);
			g_assert_false (g_mime_reader_read_message (base, NULL, &error));
			g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
			g_clear_error (&error);
			g_assert_cmpuint (input->resets, ==, 0);
			g_assert_cmpuint (input->closes, ==, 0);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (expected);
	}
	g_mime_parser_options_unref (options);
	g_free (length_wire);
}

static void
test_long_mailbox_marker (void)
{
	GString *wire = g_string_new ("From ");
	gsize second;
	guint i, chunk;

	for (i = 0; i < 20000; i++)
		g_string_append_c (wire, 'a');
	g_string_append (wire, "\r\nX: a\r\n\r\nbody\r\n");
	second = wire->len;
	g_string_append (wire, "From ");
	for (i = 0; i < 20000; i++)
		g_string_append_c (wire, i < 1078 ? ' ' : 'b');
	g_string_append (wire, "\nX: b\n\nlast\n");
	for (chunk = 1; chunk <= 4096; chunk *= 8) {
		ReaderInput *input = new_input (wire->str, wire->len, chunk);
		TestReader *reader = new_reader (input, NULL);
		GMimeReader *base = (GMimeReader *) reader;
		GError *error = NULL;

		g_mime_reader_set_stream_with_format (base, (GMimeStream *) input, GMIME_FORMAT_MBOX);
		g_assert_true (g_mime_reader_read_message (base, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpuint (reader->max_chunk, <=, 4226);
		g_assert_cmpuint (reader->boundary->len, ==, 20005);
		g_assert_cmpmem (reader->boundary->data, reader->boundary->len, wire->str, 20005);
		g_assert_cmpmem (reader->content->data, reader->content->len, "body", 4);
		g_assert_true (g_mime_reader_read_message (base, NULL, &error));
		g_assert_no_error (error);
		g_assert_true (g_mime_reader_eos (base));
		g_assert_cmpmem (reader->boundary->data, reader->boundary->len, wire->str + second, 20005);
		g_assert_cmpmem (reader->content->data, reader->content->len, "last\n", 5);
		g_object_unref (reader);
		g_object_unref (input);
	}
	g_string_free (wire, TRUE);
}

static void
test_mailbox_failures (void)
{
	static const char *wires[] = {
		"From one\r\nX: a\r\n\r\nbody\r\nFrom two\nX: b\n\nlast",
		"\1\1\1\1\nX: a\n\nbody\n\1\1\1\1\n"
	};
	static const char *truncated[] = { "", "F", "From ", "From one", "From one\r", "junk\nFrom one" };
	guint kind, mode, stage, i;
	GError *error = NULL;

	for (kind = 0; kind < G_N_ELEMENTS (wires); kind++) {
		GMimeFormat format = kind ? GMIME_FORMAT_MMDF : GMIME_FORMAT_MBOX;
		ReaderInput *input = new_input (wires[kind], strlen (wires[kind]), 1);
		TestReader *reader = new_reader (input, NULL);
		guint stages;

		g_mime_reader_set_stream_with_format ((GMimeReader *) reader, (GMimeStream *) input, format);
		g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
		g_assert_no_error (error);
		stages = reader->stage;
		g_object_unref (reader);
		g_object_unref (input);
		for (mode = 0; mode < 3; mode++) {
			for (stage = 1; stage <= stages; stage++) {
				guint reads;

				input = new_input (wires[kind], strlen (wires[kind]), 1);
				reader = new_reader (input, NULL);
				g_mime_reader_set_stream_with_format ((GMimeReader *) reader, (GMimeStream *) input, format);
				reader->fail_stage = stage;
				reader->no_error = mode == 1;
				reader->error_on_success = mode == 2;
				g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
				g_assert_error (error, GMIME_ERROR, (mode == 1 ? GMIME_ERROR_GENERAL : GMIME_ERROR_NOT_SUPPORTED));
				g_clear_error (&error);
				g_assert_cmpuint (reader->stage, ==, stage);
				reads = input->reads;
				g_assert_false (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
				g_assert_nonnull (error);
				g_clear_error (&error);
				g_assert_cmpuint (input->reads, ==, reads);
				g_assert_cmpuint (reader->stage, ==, stage);
				g_object_unref (reader);
				g_object_unref (input);
			}
		}
		for (stage = 0; stage < strlen (wires[kind]); stage++) {
			guint messages = 0;

			input = new_input (wires[kind], strlen (wires[kind]), 1);
			input->fail_after = stage;
			reader = new_reader (input, NULL);
			g_mime_reader_set_stream_with_format ((GMimeReader *) reader, (GMimeStream *) input, format);
			/* A failure beyond the first marker belongs to the next message. */
			while (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error)) {
				g_assert_no_error (error);
				g_assert_cmpuint (++messages, <=, 2);
			}
			g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
			g_clear_error (&error);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	for (i = 0; i < G_N_ELEMENTS (truncated); i++) {
		ReaderInput *input = new_input (truncated[i], strlen (truncated[i]), 1);
		GMimeReader *reader = g_mime_reader_new_with_format (NULL, (GMimeStream *) input, GMIME_FORMAT_MBOX);

		g_assert_false (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
		g_clear_error (&error);
		g_assert_cmpuint (input->resets, ==, 0);
		g_assert_cmpuint (input->closes, ==, 0);
		g_object_unref (reader);
		g_object_unref (input);
	}
}

static void
test_status_reader_helpers (void)
{
	static const char *wires[] = { "", "\n", "\r\n\n", "\r", "\rX", "\n\r\nX: a\n\nbody" };
	guint i, chunk;

	for (i = 0; i < G_N_ELEMENTS (wires); i++) {
		for (chunk = 1; chunk <= 129; chunk++) {
			ReaderInput *input = new_input (wires[i], strlen (wires[i]), chunk);
			TestReader *reader = new_reader (input, NULL);
			GMimeReader *base = (GMimeReader *) reader;
			GMimeStream *remainder;
			GError *error = NULL;
			char bytes[32];
			gsize skip = 0, length = strlen (wires[i]);
			ssize_t count;

			while (skip < length) {
				if (wires[i][skip] == '\n')
					skip++;
				else if (skip + 1 < length && wires[i][skip] == '\r' && wires[i][skip + 1] == '\n')
					skip += 2;
				else
					break;
			}
			input->nonseekable = TRUE;
			g_assert_cmpint (_g_mime_reader_skip_blank_lines (base, NULL, &error), ==, skip < length);
			g_assert_no_error (error);
			g_assert_cmpint (g_mime_reader_tell (base), ==, skip);
			remainder = _g_mime_reader_read_to_eos (base, NULL, &error);
			g_assert_no_error (error);
			g_assert_nonnull (remainder);
			g_assert_cmpint (g_mime_stream_tell (remainder, NULL), ==, 0);
			count = g_mime_stream_read (remainder, bytes, sizeof bytes, NULL, NULL);
			g_assert_cmpint (count, ==, length - skip);
			g_assert_cmpmem (bytes, count, wires[i] + skip, length - skip);
			g_assert_true (g_mime_reader_eos (base));
			g_assert_cmpint (g_mime_reader_tell (base), ==, length);
			g_assert_cmpuint (reader->stage, ==, 0);
			g_assert_cmpuint (input->resets, ==, 0);
			g_assert_cmpuint (input->closes, ==, 0);
			g_object_unref (remainder);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	for (i = 0; i < 12; i++) {
		ReaderInput *input = new_input ("\n\r\nX: a\n\nb\0y", 12, 1);
		GMimeReader *reader = g_mime_reader_new (NULL, (GMimeStream *) input);
		GMimeStream *content;
		GError *error = NULL;
		gboolean more;
		guint reads;

		input->fail_after = i;
		more = _g_mime_reader_skip_blank_lines (reader, NULL, &error);
		if (!error) {
			g_assert_true (more);
			content = _g_mime_reader_read_to_eos (reader, NULL, &error);
			g_assert_null (content);
		}
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);
		reads = input->reads;
		content = _g_mime_reader_read_to_eos (reader, NULL, &error);
		g_assert_null (content);
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);
		g_assert_cmpuint (input->reads, ==, reads);
		g_object_unref (reader);
		g_object_unref (input);
	}
}

static void
test_content_length_range (void)
{
	static const struct {
		const char *length;
		guint messages;
	} cases[] = {
		{ "0", 2 }, { "-1", 2 }, { "2147483647", 1 }, { "2147483648", 2 },
		{ "2147483648\r\nContent-Length: 2147483647", 1 },
		{ "0\r\nContent-Length: 2147483647", 2 }
	};
	const char *marker = "From sender@example.com Mon Jan 1 00:00:00 2024\r\n";
	GMimeParserOptions *options = g_mime_parser_options_new ();
	guint i, chunked, wide;

	g_mime_parser_options_set_respect_content_length (options, TRUE);
	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		char *wire = g_strdup_printf ("%sSubject: first\r\nContent-Length: %s\r\n\r\nbody\r\n"
			"%sSubject: second\r\n\r\nbody\r\n", marker, cases[i].length, marker);

		for (chunked = 0; chunked < 2; chunked++) {
			for (wide = 0; wide < 2; wide++) {
				ReaderInput *input = new_input (wire, strlen (wire), chunked ? 1 : G_MAXSIZE);
				TestReader *reader;
				GMimeReader *base;
				GError *error = NULL;
				gint64 end = -1;
				guint n = 0;
				char **events;

				input->origin = wide ? G_GINT64_CONSTANT (7000000000) : 0;
				reader = new_reader (input, options);
				base = GMIME_READER (reader);
				g_mime_reader_set_stream_with_format (base, GMIME_STREAM (input), GMIME_FORMAT_MBOX);
				for (guint j = 0; j < cases[i].messages; j++) {
					g_assert_false (g_mime_reader_eos (base));
					g_assert_true (g_mime_reader_read_message (base, NULL, &error));
					g_assert_no_error (error);
				}
				g_assert_true (g_mime_reader_eos (base));
				g_assert_cmpint (g_mime_reader_tell (base), ==, input->origin + strlen (wire));
				events = g_strsplit (reader->trace->str, ";", -1);
				for (guint j = 0; events[j]; j++) {
					if (g_str_has_prefix (events[j], "N:")) {
						char **fields = g_strsplit (events[j], ":", -1);

						end = g_ascii_strtoll (fields[4], NULL, 10);
						n++;
						g_strfreev (fields);
					}
				}
				g_assert_cmpuint (n, ==, cases[i].messages);
				g_assert_cmpint (end, ==, input->origin + strlen (wire));
				g_strfreev (events);
				g_object_unref (reader);
				g_object_unref (input);
			}
		}
		g_free (wire);
	}
	{
		const char wire[] = "From sender\r\nContent-Length: 2147483647\r\n\r\nbody\r\n";
		ReaderInput *input = new_input (wire, sizeof (wire) - 1, 1);
		GMimeReader *reader;
		GError *error = NULL;

		input->origin = G_MAXINT64 - sizeof (wire) - 1024;
		reader = g_mime_reader_new (options, GMIME_STREAM (input));
		g_mime_reader_set_stream_with_format (reader, GMIME_STREAM (input), GMIME_FORMAT_MBOX);
		g_assert_false (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
		g_assert_cmpstr (error->message, ==, "Content-Length exceeds the stream offset range.");
		g_clear_error (&error);
		g_object_unref (reader);
		g_object_unref (input);
	}
	g_mime_parser_options_unref (options);
}

static void
collect_compliance (const GMimeComplianceIssue *issue, gpointer user_data)
{
	g_array_append_val ((GArray *) user_data, *issue);
}

static void
test_eof_before_body_separator (void)
{
	static const char headers[] = "From: a@example.org\r\nMessage-Id: <a@example.org>\r\n"
		"Date: Tue, 12 Nov 2013 09:12:42 -0500\r\nMIME-Version: 1.0\r\n";
	static const char multipart[] = "Content-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\n";
	static const struct {
		gboolean child;
		const char *tail;
		GMimeComplianceViolation expected[3];
		guint line, column;
	} cases[] = {
		{ FALSE, "", { GMIME_COMPLIANCE_EOF_BEFORE_BODY_SEPARATOR }, 5, 1 },
		{ FALSE, "\r\n", { GMIME_COMPLIANCE_NONE }, 0, 0 },
		{ TRUE, "", { GMIME_COMPLIANCE_EOF_BEFORE_BODY_SEPARATOR, GMIME_COMPLIANCE_MESSAGE_TRUNCATED }, 8, 1 },
		{ TRUE, "X: a\r\n", { GMIME_COMPLIANCE_EOF_BEFORE_BODY_SEPARATOR, GMIME_COMPLIANCE_MESSAGE_TRUNCATED }, 9, 1 },
		{ TRUE, "X-Test", { GMIME_COMPLIANCE_INVALID_HEADER, GMIME_COMPLIANCE_INCOMPLETE_HEADER,
				    GMIME_COMPLIANCE_MESSAGE_TRUNCATED }, 8, 7 },
		{ TRUE, "X: a", { GMIME_COMPLIANCE_INCOMPLETE_HEADER, GMIME_COMPLIANCE_MESSAGE_TRUNCATED }, 8, 5 },
		{ TRUE, "X: a\r\n--b--\r\n", { GMIME_COMPLIANCE_MISSING_BODY_SEPARATOR }, 9, 1 }
	};
	static const guint chunks[] = { 1, 4096 };

	testsuite_check ("Header diagnostics distinguish EOF between fields, incomplete fields, and enclosing boundaries");
	for (guint i = 0; i < G_N_ELEMENTS (cases); i++) {
		char *wire = g_strconcat (headers, cases[i].child ? multipart : "", cases[i].tail, NULL);
		const char *boundary = strstr (wire, "--b--");
		gsize length = strlen (wire);
		guint count = 0;

		while (count < G_N_ELEMENTS (cases[i].expected) && cases[i].expected[count] != GMIME_COMPLIANCE_NONE)
			count++;

		for (guint j = 0; j < G_N_ELEMENTS (chunks); j++) {
			ReaderInput *input = new_input (wire, length, chunks[j]);
			GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
			GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
			GError *error = NULL;

			g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
			g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpuint (issues->len, ==, count);
			for (guint k = 0; k < issues->len; k++) {
				const GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, k);

				g_assert_cmpint (issue->violation, ==, cases[i].expected[k]);
				if (issue->violation == GMIME_COMPLIANCE_INVALID_HEADER) {
					g_assert_cmpint (issue->stream_offset, ==, length - strlen (cases[i].tail));
					g_assert_cmpuint (issue->line_number, ==, cases[i].line);
					g_assert_cmpuint (issue->column_number, ==, 1);
					g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_ELEMENT_START);
					continue;
				}
				g_assert_cmpint (issue->stream_offset, ==, boundary ? (gsize) (boundary - wire) : length);
				g_assert_cmpuint (issue->line_number, ==, cases[i].line);
				g_assert_cmpuint (issue->column_number, ==, cases[i].column);
				g_assert_cmpint (issue->position_kind, ==, boundary ? GMIME_COMPLIANCE_POSITION_ELEMENT_START :
						 GMIME_COMPLIANCE_POSITION_EXACT);
			}
			g_array_unref (issues);
			g_object_unref (reader);
			g_object_unref (input);
		}
		g_free (wire);
	}
	testsuite_check_passed ();
}

static void
test_multipart_end_diagnostics (void)
{
	static const char wire[] =
		"From: unit-tests@mimekit.net\r\nMessage-Id: <test@example.org>\r\n"
		"Date: Tue, 12 Nov 2013 09:12:42 -0500\r\nMIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=outer\r\n\r\n--outer\r\n"
		"Content-Type: multipart/alternative; boundary=inner\r\n\r\n--inner\r\n\r\n"
		"Plain text\r\n--outer--\r\n";
	static const guint chunks[] = { 1, 4096 };
	gsize boundary = strstr (wire, "--outer--") - wire;
	guint eof, chunk, i;

	testsuite_check ("Unclosed multiparts distinguish an enclosing delimiter from end of stream");
	for (eof = 0; eof < 2; eof++) {
		for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
			ReaderInput *input = new_input (wire, eof ? boundary : sizeof (wire) - 1, chunks[chunk]);
			GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
			GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
			GError *error = NULL;

			g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
			g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpuint (issues->len, ==, eof ? 2 : 1);
			for (i = 0; i < issues->len; i++) {
				const GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);

				g_assert_cmpint (issue->violation, ==, eof ? GMIME_COMPLIANCE_MESSAGE_TRUNCATED :
						 GMIME_COMPLIANCE_MISSING_MULTIPART_BOUNDARY);
				g_assert_cmpint (issue->stream_offset, ==, boundary);
				g_assert_cmpuint (issue->line_number, ==, 13);
				g_assert_cmpuint (issue->column_number, ==, 1);
				g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_EXACT);
			}
			g_array_unref (issues);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	testsuite_check_passed ();
}

static void
collect_repeated_headers (const GMimeComplianceIssue *issue, gpointer user_data)
{
	if (issue->violation >= GMIME_COMPLIANCE_REPEATED_DATE &&
	    issue->violation <= GMIME_COMPLIANCE_REPEATED_RESENT_MESSAGE_ID)
		collect_compliance (issue, user_data);
}

static void
check_repeated_headers (const char *name, const char *text, GMimeComplianceViolation violation,
			guint first_line, guint second_line)
{
	static const guint chunks[] = { 1, 2, 7, 4096 };
	guint dos, chunk, i, count = (first_line != 0) + (second_line != 0);
	char **lines = g_strsplit (text, "\r\n", -1);

	for (dos = 0; dos < 2; dos++) {
		char *wire = g_strjoinv (dos ? "\r\n" : "\n", lines);

		for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
			ReaderInput *input = new_input (wire, strlen (wire), chunks[chunk]);
			GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
			GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
			GError *error = NULL;

			testsuite_check ("Repeated headers: %s (%s, chunk %u)", name, dos ? "CRLF" : "LF", chunks[chunk]);
			g_mime_reader_set_compliance_logger (reader, collect_repeated_headers, issues, NULL);
			g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpuint (issues->len, ==, count);
			for (i = 0; i < count; i++) {
				const GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);
				guint line, expected_line = i ? second_line : first_line;
				const char *start = wire;

				for (line = 1; line < expected_line; line++) {
					start = strchr (start, '\n');
					g_assert_nonnull (start);
					start++;
				}
				g_assert_cmpint (issue->violation, ==, violation);
				g_assert_cmpint (issue->stream_offset, ==, start - wire);
				g_assert_cmpuint (issue->line_number, ==, expected_line);
				g_assert_cmpuint (issue->column_number, ==, 1);
				g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_ELEMENT_START);
			}
			g_array_unref (issues);
			g_object_unref (reader);
			g_object_unref (input);
			testsuite_check_passed ();
		}
		g_free (wire);
	}
	g_strfreev (lines);
}

/* Ported from MimeKit's committed MimeComplianceRepeatedHeaderTests.
 * The upstream MIT license is in data/roundtrip/LICENSE. */
static void
test_repeated_headers (void)
{
	static const struct {
		const char *name, *text;
		GMimeComplianceViolation violation;
		guint first_line, second_line;
	} cases[] = {
		{ "From position", "From: one@example.com\r\nTo: two@example.com\r\nFrom: three@example.com\r\n\r\nbody\r\n",
		  GMIME_COMPLIANCE_REPEATED_FROM, 3, 0 },
		{ "every repetition", "From: one@example.com\r\nFrom: two@example.com\r\nFrom: three@example.com\r\n\r\nbody\r\n",
		  GMIME_COMPLIANCE_REPEATED_FROM, 2, 3 },
		{ "repeatable fields", "Received: by a\r\nReceived: by b\r\nComments: x\r\nComments: y\r\n"
		  "Keywords: a\r\nKeywords: b\r\nFrom: one@example.com\r\n\r\nbody\r\n", GMIME_COMPLIANCE_NONE, 0, 0 },
		{ "resent block", "From: one@example.com\r\nResent-From: a@example.com\r\n"
		  "Resent-Date: Mon, 1 Jan 2024 00:00:00 +0000\r\nResent-From: b@example.com\r\n\r\nbody\r\n",
		  GMIME_COMPLIANCE_REPEATED_RESENT_FROM, 4, 0 },
		{ "separated resent blocks", "Resent-From: b@example.com\r\nResent-To: y@example.com\r\n"
		  "Received: by relay\r\nResent-From: a@example.com\r\nResent-To: x@example.com\r\n"
		  "From: one@example.com\r\n\r\nbody\r\n", GMIME_COMPLIANCE_NONE, 0, 0 },
		{ "adjacent resent blocks", "Resent-From: b@example.com\r\nResent-From: a@example.com\r\n"
		  "From: one@example.com\r\n\r\nbody\r\n", GMIME_COMPLIANCE_REPEATED_RESENT_FROM, 2, 0 },
		{ "message counts survive resent block", "From: one@example.com\r\nResent-From: a@example.com\r\n"
		  "From: two@example.com\r\n\r\nbody\r\n", GMIME_COMPLIANCE_REPEATED_FROM, 3, 0 },
		{ "truncated header", "From: a@example.com\r\nFrom: b@example.com",
		  GMIME_COMPLIANCE_REPEATED_FROM, 2, 0 },
		{ "truncated message", "From: a@example.com\r\nFrom: b@example.com\r\n",
		  GMIME_COMPLIANCE_REPEATED_FROM, 2, 0 },
		{ "entity fields", "From: one@example.com\r\nContent-Type: multipart/mixed; boundary=\"b\"\r\n\r\n"
		  "--b\r\nTo: x@example.com\r\nTo: y@example.com\r\nSubject: a\r\nSubject: b\r\n\r\ncontent\r\n--b--\r\n",
		  GMIME_COMPLIANCE_NONE, 0, 0 },
		{ "embedded message fields", "From: one@example.com\r\nContent-Type: message/rfc822\r\n\r\n"
		  "From: a@example.com\r\nFrom: b@example.com\r\n\r\nbody\r\n", GMIME_COMPLIANCE_REPEATED_FROM, 5, 0 },
		{ "independent embedded message counts", "From: one@example.com\r\nContent-Type: message/rfc822\r\n\r\n"
		  "From: a@example.com\r\nSubject: inner\r\n\r\nbody\r\n", GMIME_COMPLIANCE_NONE, 0, 0 }
	};
	static const struct {
		const char *field;
		GMimeComplianceViolation violation;
	} fields[] = {
		{ "Date", GMIME_COMPLIANCE_REPEATED_DATE },
		{ "Sender", GMIME_COMPLIANCE_REPEATED_SENDER },
		{ "Reply-To", GMIME_COMPLIANCE_REPEATED_REPLY_TO },
		{ "To", GMIME_COMPLIANCE_REPEATED_TO },
		{ "Cc", GMIME_COMPLIANCE_REPEATED_CC },
		{ "Bcc", GMIME_COMPLIANCE_REPEATED_BCC },
		{ "Message-Id", GMIME_COMPLIANCE_REPEATED_MESSAGE_ID },
		{ "In-Reply-To", GMIME_COMPLIANCE_REPEATED_IN_REPLY_TO },
		{ "References", GMIME_COMPLIANCE_REPEATED_REFERENCES },
		{ "Subject", GMIME_COMPLIANCE_REPEATED_SUBJECT },
		{ "Return-Path", GMIME_COMPLIANCE_REPEATED_RETURN_PATH },
		{ "Resent-Date", GMIME_COMPLIANCE_REPEATED_RESENT_DATE },
		{ "Resent-From", GMIME_COMPLIANCE_REPEATED_RESENT_FROM },
		{ "Resent-Sender", GMIME_COMPLIANCE_REPEATED_RESENT_SENDER },
		{ "Resent-To", GMIME_COMPLIANCE_REPEATED_RESENT_TO },
		{ "Resent-Cc", GMIME_COMPLIANCE_REPEATED_RESENT_CC },
		{ "Resent-Bcc", GMIME_COMPLIANCE_REPEATED_RESENT_BCC },
		{ "Resent-Message-Id", GMIME_COMPLIANCE_REPEATED_RESENT_MESSAGE_ID }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS (cases); i++)
		check_repeated_headers (cases[i].name, cases[i].text, cases[i].violation,
					cases[i].first_line, cases[i].second_line);
	for (i = 0; i < G_N_ELEMENTS (fields); i++) {
		char *wire = g_strdup_printf ("From: one@example.com\r\n%s: x\r\n%s: y\r\n\r\nbody\r\n",
					     fields[i].field, fields[i].field);

		check_repeated_headers (fields[i].field, wire, fields[i].violation, 3, 0);
		g_free (wire);

		if (g_str_has_prefix (fields[i].field, "Resent-")) {
			wire = g_strdup_printf (
				"Date: Mon, 1 Jan 2024 00:00:00 +0000\r\nMessage-Id: <test@example.com>\r\n"
				"From: one@example.com\r\nReturn-Path: <one@example.com>\r\n"
				"%s: x\r\n%s: y\r\nReceived: by relay\r\n%s: z\r\n"
				"Subject: separator\r\n%s: a\r\n%s: b\r\n"
				"From: two@example.com\r\nReturn-Path: <two@example.com>\r\n\r\nbody\r\n",
				fields[i].field, fields[i].field, fields[i].field, fields[i].field, fields[i].field);
			for (guint chunked = 0; chunked < 2; chunked++) {
				ReaderInput *input = new_input (wire, strlen (wire), chunked ? 1 : G_MAXSIZE);
				GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
				GMimeComplianceOptions *options = g_mime_compliance_options_new ();
				GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
				GError *error = NULL;
				const guint lines[] = { 6, 11, 12, 13 };

				g_mime_compliance_options_set_enabled_validators (options, GMIME_COMPLIANCE_VALIDATOR_NONE);
				g_mime_reader_set_compliance_options (reader, options);
				g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
				g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
				g_assert_no_error (error);
				g_assert_cmpuint (issues->len, ==, 4);
				for (guint j = 0; j < 4; j++) {
					GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, j);

					g_assert_cmpint (issue->violation, ==, j < 2 ? fields[i].violation :
						j == 2 ? GMIME_COMPLIANCE_REPEATED_FROM : GMIME_COMPLIANCE_REPEATED_RETURN_PATH);
					g_assert_cmpuint (issue->line_number, ==, lines[j]);
				}
				g_array_unref (issues);
				g_mime_compliance_options_unref (options);
				g_object_unref (reader);
				g_object_unref (input);
			}
			g_free (wire);
		}
	}
}

static void
assert_content_ids (const char *wire, GArray *issues, const guint *lines, guint count)
{
	guint found = 0;

	for (guint i = 0; i < issues->len; i++) {
		GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);
		const char *start = wire;

		if (issue->violation != GMIME_COMPLIANCE_REPEATED_CONTENT_ID)
			continue;
		g_assert_cmpuint (found, <, count);
		for (guint line = 1; line < lines[found]; line++) {
			start = strchr (start, '\n');
			g_assert_nonnull (start);
			start++;
		}
		g_assert_cmpint (issue->stream_offset, ==, start - wire);
		g_assert_cmpuint (issue->line_number, ==, lines[found++]);
		g_assert_cmpuint (issue->column_number, ==, 1);
		g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_ELEMENT_START);
	}
	g_assert_cmpuint (found, ==, count);
}

static void
test_repeated_content_ids (void)
{
	static const struct {
		const char *wire;
		guint count, lines[3];
	} cases[] = {
		{ "Content-Id: <same@example.com>\r\nContent-Id: <same@example.com>\r\n\r\nbody\r\n", 1, { 2 } },
		{ "X-Prefix: \303\251\r\nContent-ID:\r\n <first@example.com>\r\ncOnTeNt-Id: <second@example.com>\r\n"
		  "Content-Id: <third@example.com>\r\n\r\nbody\r\n", 2, { 4, 5 } },
		{ "Content-Id:\r\nContent-Id: <second@example.com>\r\n\r\nbody\r\n", 1, { 2 } },
		{ "Content-Id: invalid\r\nContent-Id: <second@example.com>\r\n\r\nbody\r\n", 1, { 2 } },
		{ "Content-Id: <first@example.com>\r\nContent-Id: invalid", 1, { 2 } },
		{ "Content-Id: <first@example.com>\r\nContent-Id:\r\n", 1, { 2 } },
		{ "Content-Id: <first@example.com>\r\nContent-Id", 0, { 0 } },
		{ "Content-Id: <first@example.com>\r\n\tContent-Id: <second@example.com>\r\n\r\nbody\r\n", 0, { 0 } },
		{ "Content-Id: <first@example.com>\r\n\r\nbody\r\n", 0, { 0 } },
		{ "Content-Type: multipart/mixed; boundary=b\r\n"
		  "Content-Id: <same@example.com>\r\nContent-Id: <outer@example.com>\r\n\r\n"
		  "--b\r\nContent-Id: <same@example.com>\r\n\r\none\r\n"
		  "--b\r\nContent-Type: multipart/alternative; boundary=c\r\nContent-Id: <same@example.com>\r\n\r\n"
		  "--c\r\nContent-Id: <same@example.com>\r\nContent-Id: <child@example.com>\r\n\r\ntwo\r\n--c--\r\n"
		  "--b\r\nContent-Type: message/rfc822\r\nContent-Id: <same@example.com>\r\n\r\n"
		  "Content-Id: <same@example.com>\r\nContent-Id: <inner@example.com>\r\n\r\nthree\r\n"
		  "--b\r\nContent-Id: <same@example.com>\r\n\r\nfour\r\n--b--\r\n", 3, { 3, 15, 24 } }
	};
	const char *limited = "Content-Id: <first@example.com>\r\nContent-Id: <second@example.com>\r\n"
		"Content-Id: <third@example.com>\r\nContent-Id: <fourth@example.com>\r\n"
		"Content-Disposition: inline\r\nContent-Disposition: attachment\r\n\r\nbody\r\n";
	const char *mbox_message = "From sender@example.com Mon Jan 1 00:00:00 2024\r\n"
		"Content-Id: <same@example.com>\r\n\r\nbody\r\n";
	GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
	guint i, chunked, entity;

	g_assert_cmpuint (GMIME_COMPLIANCE_REPEATED_CONTENT_ID, ==, 14);
	g_assert_cmpstr (g_mime_compliance_violation_get_name (GMIME_COMPLIANCE_REPEATED_CONTENT_ID), ==, "RepeatedContentId");
	g_assert_cmpstr (g_mime_compliance_violation_get_description (GMIME_COMPLIANCE_REPEATED_CONTENT_ID), ==,
		"A MIME part contained multiple Content-Id headers.");
	g_assert_cmpstr (g_mime_compliance_violation_get_remarks (GMIME_COMPLIANCE_REPEATED_CONTENT_ID), ==,
		"Repeated Content-Id headers can cause MIME parsers to disagree about a part's identifier and which content a reference to that identifier selects. Each header after the first is reported, even when its value is identical or invalid. The check is per MIME part, not a comparison of identifiers across different parts.");
	g_assert_cmpuint (g_mime_compliance_violation_get_categories (GMIME_COMPLIANCE_REPEATED_CONTENT_ID), ==,
		GMIME_COMPLIANCE_CATEGORY_INTEROPERABILITY | GMIME_COMPLIANCE_CATEGORY_SECURITY);
	for (i = GMIME_COMPLIANCE_CONTEXT_TRANSPORT; i <= GMIME_COMPLIANCE_CONTEXT_STORAGE; i++)
		g_assert_cmpint (g_mime_compliance_violation_get_severity (GMIME_COMPLIANCE_REPEATED_CONTENT_ID, i), ==,
			GMIME_COMPLIANCE_SEVERITY_MAJOR);

	testsuite_check ("Repeated Content-Id is per entity, independent of values, folding and nested messages");
	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		for (chunked = 0; chunked < 2; chunked++) {
			for (entity = 0; entity < 2; entity++) {
				ReaderInput *input = new_input (cases[i].wire, strlen (cases[i].wire), chunked ? 1 : G_MAXSIZE);
				GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
				GError *error = NULL;

				g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
				g_assert_true (entity ? g_mime_reader_read_entity (reader, NULL, &error) : g_mime_reader_read_message (reader, NULL, &error));
				g_assert_no_error (error);
				assert_content_ids (cases[i].wire, issues, cases[i].lines, cases[i].count);
				g_array_set_size (issues, 0);
				g_object_unref (reader);
				g_object_unref (input);
			}
		}
	}
	testsuite_check_passed ();

	testsuite_check ("Content-Id state resets across mailbox messages and replacement streams");
	for (chunked = 0; chunked < 2; chunked++) {
		char *wire = g_strdup_printf ("%s%sFrom sender\r\nContent-Id: <same@example.com>\r\n"
			"Content-Id: <other@example.com>\r\n\r\nbody\r\n", mbox_message, mbox_message);
		ReaderInput *input = new_input (wire, strlen (wire), chunked ? 1 : G_MAXSIZE);
		GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
		GError *error = NULL;
		const guint lines[] = { 11 };
		ReaderInput *replacement;

		g_mime_reader_set_stream_with_format (reader, GMIME_STREAM (input), GMIME_FORMAT_MBOX);
		g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
		for (i = 0; i < 3; i++) {
			g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
			g_assert_no_error (error);
		}
		g_assert_true (g_mime_reader_eos (reader));
		assert_content_ids (wire, issues, lines, 1);
		g_array_set_size (issues, 0);
		replacement = new_input (cases[8].wire, strlen (cases[8].wire), chunked ? 1 : G_MAXSIZE);
		g_mime_reader_set_stream_with_format (reader, GMIME_STREAM (replacement), GMIME_FORMAT_MESSAGE);
		g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_no_error (error);
		assert_content_ids (cases[8].wire, issues, NULL, 0);
		g_array_set_size (issues, 0);
		g_object_unref (replacement);
		g_object_unref (reader);
		g_object_unref (input);
		g_free (wire);
	}
	testsuite_check_passed ();

	testsuite_check ("Content-Id header-only reporting, independent limits and validator gating");
	for (chunked = 0; chunked < 2; chunked++) {
		for (guint budget = 0; budget < 2; budget++) {
			ReaderInput *input = new_input (limited, strlen (limited), chunked ? 1 : G_MAXSIZE);
			GMimeReader *reader = g_mime_reader_new (NULL, GMIME_STREAM (input));
			GMimeComplianceOptions *options = g_mime_compliance_options_new ();
			GError *error = NULL;
			const guint lines[] = { 2, 3, 4 };
			guint truncated = 0, dispositions = 0;

			g_mime_compliance_options_set_enabled_validators (options, GMIME_COMPLIANCE_VALIDATOR_NONE);
			g_mime_compliance_options_set_context (options, GMIME_COMPLIANCE_CONTEXT_STORAGE);
			g_mime_compliance_options_set_max_issues_per_violation (options, budget);
			g_mime_reader_set_compliance_options (reader, options);
			g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
			g_assert_true (budget ? g_mime_reader_read_message (reader, NULL, &error) : g_mime_reader_read_headers (reader, NULL, &error));
			g_assert_no_error (error);
			assert_content_ids (limited, issues, lines, budget ? 1 : 3);
			for (i = 0; i < issues->len; i++) {
				GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);

				g_assert_cmpint (issue->context, ==, GMIME_COMPLIANCE_CONTEXT_STORAGE);
				if (issue->violation == GMIME_COMPLIANCE_TOO_MANY_COMPLIANCE_ISSUES) {
					truncated++;
					g_assert_cmpint (issue->stream_offset, ==, strstr (limited, "Content-Id: <third") - limited);
				} else if (issue->violation == GMIME_COMPLIANCE_REPEATED_CONTENT_DISPOSITION) {
					dispositions++;
				}
			}
			g_assert_cmpuint (dispositions, ==, 1);
			g_assert_cmpuint (truncated, ==, budget);
			g_array_set_size (issues, 0);
			g_mime_compliance_options_unref (options);
			g_object_unref (reader);
			g_object_unref (input);
		}
	}
	g_array_unref (issues);
	testsuite_check_passed ();
}

static void
test_content_id_model_preservation (void)
{
	const char wire[] = "Content-Type: text/plain\r\nContent-Id: <first@example.com>\r\n"
		"Content-Id: <second@example.com>\r\n\r\nbody\r\n";
	const guint lines[] = { 3 };
	GByteArray *baseline = NULL;
	guint chunked, enabled, logging;

	testsuite_check ("Content-Id diagnostics leave identifier selection, retained headers and serialization unchanged");
	for (chunked = 0; chunked < 2; chunked++) {
		for (enabled = 0; enabled < 2; enabled++) {
			for (logging = 0; logging < 2; logging++) {
				ReaderInput *input = new_input (wire, sizeof (wire) - 1, chunked ? 1 : G_MAXSIZE);
				GMimeParser *parser;
				GMimeComplianceOptions *options = g_mime_compliance_options_new ();
				GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
				GMimeStream *output = g_mime_stream_mem_new ();
				GMimeMessage *message;
				GMimeEntity *part;
				GMimeHeaderList *headers;
				GByteArray *bytes;
				GError *error = NULL;
				guint ids = 0;

				parser = g_mime_parser_new_with_stream_and_storage (GMIME_STREAM (input),
					GMIME_FORMAT_MESSAGE, GMIME_CONTENT_STORAGE_MEMORY, NULL, &error);
				g_assert_no_error (error);
				g_assert_nonnull (parser);
				g_mime_compliance_options_set_enabled_validators (options,
					enabled ? GMIME_COMPLIANCE_VALIDATOR_ALL : GMIME_COMPLIANCE_VALIDATOR_NONE);
				g_mime_parser_set_compliance_options (parser, options);
				if (logging)
					g_mime_parser_set_compliance_logger (parser, collect_compliance, issues, NULL);
				message = g_mime_parser_construct_message (parser, NULL, NULL, &error);
				g_assert_no_error (error);
				g_assert_nonnull (message);
				part = g_mime_message_get_mime_part (message);
				g_assert_cmpstr (g_mime_entity_get_content_id (part), ==, "first@example.com");
				headers = g_mime_entity_get_header_list (part);
				for (int i = 0; i < g_mime_header_list_get_count (headers); i++) {
					GMimeHeader *header = g_mime_header_list_get_header_at (headers, i);

					if (!g_ascii_strcasecmp (g_mime_header_get_name (header), "Content-Id"))
						ids++;
				}
				g_assert_cmpuint (ids, ==, 2);
				g_assert_cmpint (g_mime_entity_write_to_stream (GMIME_ENTITY (message), NULL, output, NULL, NULL), >, 0);
				bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (output));
				if (!baseline) {
					baseline = g_byte_array_new ();
					g_byte_array_append (baseline, bytes->data, bytes->len);
				}
				g_assert_cmpmem (bytes->data, bytes->len, baseline->data, baseline->len);
				assert_content_ids (wire, issues, lines, logging);
				g_object_unref (message);
				g_object_unref (output);
				g_array_unref (issues);
				g_mime_compliance_options_unref (options);
				g_object_unref (parser);
				g_object_unref (input);
			}
		}
	}
	g_byte_array_unref (baseline);
	testsuite_check_passed ();
}

static void
test_compliance_options_and_issues (void)
{
	GMimeComplianceOptions *defaults = g_mime_compliance_options_get_default ();
	GMimeComplianceOptions *saved = g_mime_compliance_options_clone (defaults);
	GMimeComplianceOptions *options, *copy;
	GMimeComplianceIssue *issue, *duplicate;
	GMimeReader *reader;
	ReaderInput *input;
	char *text;
	guint i;

	options = g_mime_compliance_options_new ();
	g_assert_cmpint (g_mime_compliance_options_get_context (options), ==, GMIME_COMPLIANCE_CONTEXT_TRANSPORT);
	g_assert_cmpint (g_mime_compliance_options_get_enabled_validators (options), ==, GMIME_COMPLIANCE_VALIDATOR_ALL);
	g_assert_cmpuint (g_mime_compliance_options_get_max_issues_per_violation (options), ==, 0);
	g_mime_compliance_options_set_context (defaults, GMIME_COMPLIANCE_CONTEXT_STORAGE);
	g_mime_compliance_options_set_max_issues_per_violation (defaults, 7);
	g_mime_compliance_options_set_enabled_validators (defaults, GMIME_COMPLIANCE_VALIDATOR_ADDRESS);
	input = new_input ("\n", 1, 1);
	reader = g_mime_reader_new (NULL, (GMimeStream *) input);
	copy = g_mime_reader_get_compliance_options (reader);
	g_assert_true (copy != defaults);
	g_assert_cmpint (g_mime_compliance_options_get_context (copy), ==, GMIME_COMPLIANCE_CONTEXT_STORAGE);
	g_assert_cmpint (g_mime_compliance_options_get_enabled_validators (copy), ==, GMIME_COMPLIANCE_VALIDATOR_ADDRESS);
	g_assert_cmpuint (g_mime_compliance_options_get_max_issues_per_violation (copy), ==, 7);
	g_mime_reader_set_compliance_options (reader, options);
	g_mime_compliance_options_set_context (options, GMIME_COMPLIANCE_CONTEXT_STORAGE);
	g_assert_cmpint (g_mime_compliance_options_get_context (g_mime_reader_get_compliance_options (reader)),
			 ==, GMIME_COMPLIANCE_CONTEXT_TRANSPORT);
	g_mime_reader_set_compliance_options (reader, NULL);
	g_assert_cmpint (g_mime_compliance_options_get_context (g_mime_reader_get_compliance_options (reader)),
			 ==, GMIME_COMPLIANCE_CONTEXT_STORAGE);
	g_mime_compliance_options_set_context (defaults, g_mime_compliance_options_get_context (saved));
	g_mime_compliance_options_set_enabled_validators (defaults, g_mime_compliance_options_get_enabled_validators (saved));
	g_mime_compliance_options_set_max_issues_per_violation (defaults, g_mime_compliance_options_get_max_issues_per_violation (saved));
	g_mime_compliance_options_unref (options);
	g_mime_compliance_options_unref (saved);
	g_object_unref (reader);
	g_object_unref (input);

	for (i = 1; i <= GMIME_COMPLIANCE_AMBIGUOUS_MULTIPART_BOUNDARY + 1; i++) {
		GMimeComplianceViolation violation = i > GMIME_COMPLIANCE_AMBIGUOUS_MULTIPART_BOUNDARY ?
			GMIME_COMPLIANCE_TOO_MANY_COMPLIANCE_ISSUES : i;

		issue = g_mime_compliance_issue_new (GMIME_COMPLIANCE_CONTEXT_STORAGE, violation, G_MAXINT64,
						   (guint64) G_MAXUINT + 1, (guint64) G_MAXUINT + 2,
						   GMIME_COMPLIANCE_POSITION_LINE_START);
		duplicate = g_boxed_copy (GMIME_TYPE_COMPLIANCE_ISSUE, issue);
		g_assert_true (g_mime_compliance_issue_equal (issue, duplicate));
		duplicate->column_number++;
		g_assert_false (g_mime_compliance_issue_equal (issue, duplicate));
		g_assert_nonnull (g_mime_compliance_violation_get_description (violation));
		g_assert_nonnull (g_mime_compliance_violation_get_remarks (violation));
		g_assert_cmpint (g_mime_compliance_violation_get_severity (violation, issue->context),
				 <=, GMIME_COMPLIANCE_SEVERITY_CRITICAL);
		g_assert_cmpint (g_mime_compliance_violation_get_categories (violation), <=, 7);
		text = g_mime_compliance_issue_to_string (issue);
		g_assert_nonnull (strstr (text, "line 4294967296, column 4294967297 (offset 9223372036854775807)"));
		g_free (text);
		issue->column_number = 0;
		text = g_mime_compliance_issue_to_string (issue);
		g_assert_null (strstr (text, "column"));
		g_free (text);
		g_boxed_free (GMIME_TYPE_COMPLIANCE_ISSUE, duplicate);
		g_mime_compliance_issue_free (issue);
	}
}

typedef struct {
	GMimeReader *reader;
	GArray *issues;
	guint destroyed;
	gboolean replace;
} ChangingLogger;

static void
logger_destroyed (gpointer user_data)
{
	((ChangingLogger *) user_data)->destroyed++;
}

static void
changing_logger (const GMimeComplianceIssue *issue, gpointer user_data)
{
	ChangingLogger *logger = user_data;

	g_assert_cmpuint (logger->destroyed, ==, 0);
	collect_compliance (issue, logger->issues);
	if (logger->replace) {
		GMimeComplianceOptions *options = g_mime_compliance_options_new ();

		logger->replace = FALSE;
		g_mime_compliance_options_set_context (options, GMIME_COMPLIANCE_CONTEXT_STORAGE);
		g_mime_compliance_options_set_enabled_validators (options, GMIME_COMPLIANCE_VALIDATOR_NONE);
		g_mime_compliance_options_set_max_issues_per_violation (options, 1);
		g_mime_reader_set_compliance_options (logger->reader, options);
		g_mime_compliance_options_unref (options);
		g_mime_reader_set_compliance_logger (logger->reader, collect_compliance, logger->issues, NULL);
	}
}

static void
test_compliance_logging (void)
{
	static const char wire[] = "X: a\nX: b\n\nprefix\xff" "middle\0body\nmore\nlast\n";
	static const char encoded[] = "Content-Transfer-Encoding: base64\n\n!!!!\n";
	static const char mailbox[] = "From a\nX: a\nX: b\n\nbody\nmore\n"
		"From b\nX: a\nX: b\n\nbody\nmore\n";
	GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
	GMimeComplianceOptions *options = g_mime_compliance_options_new ();
	GError *error = NULL;
	guint chunk, i;

	for (chunk = 1; chunk <= 129; chunk++) {
		ReaderInput *input = new_input (wire, sizeof (wire) - 1, chunk);
		TestReader *reader = new_reader (input, NULL);
		GMimeReader *base = (GMimeReader *) reader;
		guint counts[GMIME_COMPLIANCE_AMBIGUOUS_MULTIPART_BOUNDARY + 1] = { 0 }, truncated = 0;

		g_array_set_size (issues, 0);
		g_mime_compliance_options_set_max_issues_per_violation (options, 1);
		g_mime_reader_set_compliance_options (base, options);
		g_mime_reader_set_compliance_logger (base, collect_compliance, issues, NULL);
		g_assert_true (g_mime_reader_read_message (base, NULL, &error));
		g_assert_no_error (error);
		for (i = 0; i < issues->len; i++) {
			const GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);

			g_assert_cmpint (issue->context, ==, GMIME_COMPLIANCE_CONTEXT_TRANSPORT);
			if (issue->violation == GMIME_COMPLIANCE_TOO_MANY_COMPLIANCE_ISSUES) {
				truncated++;
				g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_EXACT);
			} else {
				g_assert_cmpuint (++counts[issue->violation], ==, 1);
				if (issue->violation == GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_BODY ||
				    issue->violation == GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_BODY) {
					gboolean eightbit = issue->violation == GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_BODY;

					g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_EXACT);
					g_assert_cmpint (issue->stream_offset, ==, eightbit ? 17 : 24);
					g_assert_cmpuint (issue->line_number, ==, 4);
					g_assert_cmpuint (issue->column_number, ==, eightbit ? 7 : 14);
				}
			}
		}
		g_assert_cmpuint (truncated, ==, 1);
		g_assert_cmpuint (counts[GMIME_COMPLIANCE_MISSING_DATE], ==, 1);
		g_assert_cmpuint (counts[GMIME_COMPLIANCE_MISSING_FROM], ==, 1);
		g_assert_cmpuint (counts[GMIME_COMPLIANCE_MISSING_MESSAGE_ID], ==, 1);
		g_assert_cmpuint (counts[GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_BODY], ==, 1);
		g_assert_cmpuint (counts[GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_BODY], ==, 1);
		g_assert_cmpuint (counts[GMIME_COMPLIANCE_BARE_LINEFEED_IN_BODY], ==, 1);
		g_assert_cmpuint (issues->len, ==, 8);
		g_assert_cmpmem (reader->content->data, reader->content->len, wire + 11, sizeof (wire) - 12);
		g_object_unref (reader);
		g_object_unref (input);
	}
	{
		ReaderInput *input = new_input (encoded, sizeof (encoded) - 1, 1);
		GMimeReader *reader = g_mime_reader_new (NULL, (GMimeStream *) input);
		ChangingLogger logger = { reader, issues, 0, TRUE };
		gboolean have_encoding_issue = FALSE;

		g_array_set_size (issues, 0);
		g_mime_reader_set_compliance_logger (reader, changing_logger, &logger, logger_destroyed);
		g_assert_true (g_mime_reader_read_entity (reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpuint (logger.destroyed, ==, 1);
		for (i = 0; i < issues->len; i++) {
			GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);

			g_assert_cmpint (issue->context, ==, GMIME_COMPLIANCE_CONTEXT_TRANSPORT);
			have_encoding_issue |= issue->violation == GMIME_COMPLIANCE_INVALID_BASE64_CHARACTER;
		}
		g_assert_true (have_encoding_issue);
		g_object_unref (input);
		input = new_input (encoded, sizeof (encoded) - 1, 1);
		g_mime_reader_set_stream (reader, (GMimeStream *) input);
		g_array_set_size (issues, 0);
		g_assert_true (g_mime_reader_read_entity (reader, NULL, &error));
		g_assert_no_error (error);
		for (i = 0; i < issues->len; i++) {
			GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);

			g_assert_cmpint (issue->context, ==, GMIME_COMPLIANCE_CONTEXT_STORAGE);
			g_assert_cmpint (issue->violation, !=, GMIME_COMPLIANCE_INVALID_BASE64_CHARACTER);
		}
		g_mime_reader_set_compliance_logger (reader, NULL, NULL, NULL);
		g_array_set_size (issues, 0);
		g_object_unref (input);
		input = new_input (encoded, sizeof (encoded) - 1, 1);
		g_mime_reader_set_stream (reader, (GMimeStream *) input);
		g_assert_true (g_mime_reader_read_entity (reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpuint (issues->len, ==, 0);
		g_object_unref (reader);
		g_object_unref (input);
	}
	{
		ReaderInput *input = new_input (mailbox, sizeof (mailbox) - 1, 1);
		GMimeReader *reader = g_mime_reader_new_with_format (NULL, (GMimeStream *) input, GMIME_FORMAT_MBOX);
		guint first_count;

		g_array_set_size (issues, 0);
		g_mime_reader_set_compliance_options (reader, options);
		g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
		g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_no_error (error);
		first_count = issues->len;
		g_assert_cmpuint (first_count, ==, 6);
		g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_cmpuint (issues->len, ==, 2 * first_count);
		for (i = 0; i < first_count; i++)
			g_assert_cmpint (g_array_index (issues, GMimeComplianceIssue, i).violation, ==,
					 g_array_index (issues, GMimeComplianceIssue, first_count + i).violation);
		g_object_unref (reader);
		g_object_unref (input);
	}
	g_mime_compliance_options_unref (options);
	g_array_unref (issues);
}

typedef struct {
	GMimeComplianceViolation violation;
	gsize offset;
} ByteIssue;

static void
check_byte_issues (const char *wire, gsize length, const ByteIssue *expected, guint count,
		   gboolean ordered, gsize body_offset)
{
	static const guint chunks[] = { 1, 2, 3, 7, 15, 16, 31, 32, 33, 64, 127, 128, 129, 4096, G_MAXUINT };
	guint chunk;

	for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
		ReaderInput *input = new_input (wire, length, chunks[chunk]);
		TestReader *reader = new_reader (input, NULL);
		GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
		GError *error = NULL;
		guint i, found = 0;
		gboolean *seen = g_new0 (gboolean, count);

		g_mime_reader_set_compliance_logger ((GMimeReader *) reader, collect_compliance, issues, NULL);
		g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
		g_assert_no_error (error);
		for (i = 0; i < issues->len; i++) {
			const GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);
			guint j;
			guint64 line = 1, column = 1;
			gsize offset;

			if (issue->violation != GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_HEADER &&
			    issue->violation != GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_HEADER &&
			    issue->violation != GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_BODY &&
			    issue->violation != GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_BODY)
				continue;
			for (j = 0; j < count; j++) {
				if (expected[j].violation == issue->violation && expected[j].offset == (guint64) issue->stream_offset)
					break;
			}
			g_assert_cmpuint (j, <, count);
			g_assert_false (seen[j]);
			seen[j] = TRUE;
			if (ordered || chunks[chunk] == G_MAXUINT)
				g_assert_cmpuint (j, ==, found);
			found++;
			for (offset = 0; offset < expected[j].offset; offset++) {
				if (wire[offset] == '\n') {
					line++;
					column = 1;
				} else {
					column++;
				}
			}
			g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_EXACT);
			g_assert_cmpuint (issue->line_number, ==, line);
			g_assert_cmpuint (issue->column_number, ==, column);
		}
		g_assert_cmpuint (found, ==, count);
		if (body_offset != G_MAXSIZE)
			g_assert_cmpmem (reader->content->data, reader->content->len, wire + body_offset, length - body_offset);
		g_free (seen);
		g_array_unref (issues);
		g_object_unref (reader);
		g_object_unref (input);
	}
}

static void
test_header_byte_positions (void)
{
	static const guint padding[] = { 0, 15, 31, 63, 127, 4090 };
	static const char *newlines[] = { "\n", "\r\n" };
	static const struct {
		const char *wire;
		gsize length;
		gssize null1, bad1, null2, bad2;
	} cases[] = {
#define HEADER_CASE(wire, n1, b1, n2, b2) { wire, sizeof (wire) - 1, n1, b1, n2, b2 }
		HEADER_CASE ("Subject: \0\xff", 9, 10, -1, -1),
		HEADER_CASE ("\xef\xbb\xbfSubject: \0\xff\r\n\r\n", 12, 13, -1, -1),
		HEADER_CASE ("\xef\xbb\xbfSubject: caf\xc3\xa9\r\n \xff\r\n\r\n", -1, 20, -1, -1),
		HEADER_CASE ("A: x\0\xff\0\xfe\r\nB: y\0\xfe\0\xff\r\n\r\n", 4, 5, 14, 15),
		HEADER_CASE ("A: ok\r\nBad\0\xff: value\r\n\r\n", 10, 11, -1, -1),
		HEADER_CASE ("Subject: \xc3\xa9\0\xf0\x9f\x98\x80\r\n\r\n", 11, -1, -1, -1),
		HEADER_CASE ("Subject: \xc3\xa9\r\n \xff\r\n\r\n", -1, 14, -1, -1),
		HEADER_CASE ("Subject: \xc3\xa9 \xf0\x9f\x80\r\n\r\n", -1, 12, -1, -1),
		HEADER_CASE ("Subject: \xc3\xa9 \xed\xa0\x80\r\n\r\n", -1, 12, -1, -1),
		HEADER_CASE ("Subject: \xe2\r\n \x82\xac\r\n\r\n", -1, 9, -1, -1),
		HEADER_CASE ("From: a@\xff.example\r\n\r\n", -1, -1, -1, -1),
		HEADER_CASE ("From: a@\0\xff.example\r\n\r\n", 8, -1, -1, -1),
#undef HEADER_CASE
	};
	guint newline, folded, pad, i;

	for (newline = 0; newline < G_N_ELEMENTS (newlines); newline++) {
		for (folded = 0; folded < 2; folded++) {
			for (pad = 0; pad < G_N_ELEMENTS (padding); pad++) {
				GString *wire = g_string_new ("X-First: ascii");
				ByteIssue expected[2];
				gsize body_offset;

				g_string_append_printf (wire, "%sSubject: ", newlines[newline]);
				for (i = 0; i < padding[pad]; i++)
					g_string_append_c (wire, 'a');
				if (folded)
					g_string_append_printf (wire, "%s\t", newlines[newline]);
				expected[0] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_HEADER, wire->len };
				expected[1] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_HEADER, wire->len + 6 };
				g_string_append_len (wire, "\0hello\xffworld\0\xfe", 14);
				g_string_append_printf (wire, "%sX-Last: ascii%s%s", newlines[newline], newlines[newline], newlines[newline]);
				body_offset = wire->len;
				g_string_append (wire, "body");
				check_byte_issues (wire->str, wire->len, expected, 2, TRUE, body_offset);
				g_string_free (wire, TRUE);
			}
		}
	}
	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		ByteIssue expected[4];
		guint count = 0;

		if (cases[i].null1 >= 0)
			expected[count++] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_HEADER, cases[i].null1 };
		if (cases[i].bad1 >= 0)
			expected[count++] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_HEADER, cases[i].bad1 };
		if (cases[i].null2 >= 0)
			expected[count++] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_HEADER, cases[i].null2 };
		if (cases[i].bad2 >= 0)
			expected[count++] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_HEADER, cases[i].bad2 };
		check_byte_issues (cases[i].wire, cases[i].length, expected, count, TRUE, G_MAXSIZE);
	}
}

static void
test_body_byte_scanning (void)
{
	static const guint padding[] = { 0, 15, 16, 31, 32, 63, 64, 997, 4095 };
	static const char *encodings[] = { "7bit", "8bit", "binary" };
	guint encoding, pad, reverse, i, line;

	for (encoding = 0; encoding < G_N_ELEMENTS (encodings); encoding++) {
		for (pad = 0; pad < G_N_ELEMENTS (padding); pad++) {
			for (reverse = 0; reverse < 2; reverse++) {
				GString *wire = g_string_new ("Content-Transfer-Encoding: ");
				ByteIssue expected[2];
				gsize body_offset;
				guint count = 0;

				g_string_append_printf (wire, "%s\r\n\r\n", encodings[encoding]);
				body_offset = wire->len;
				for (line = 0; line < 3; line++) {
					for (i = 0; i < padding[pad]; i++)
						g_string_append_c (wire, 'a');
					if (line) {
						gboolean eightbit = (line == 1) != reverse;

						if (eightbit && encoding == 0)
							expected[count++] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_BODY, wire->len };
						if (!eightbit && encoding < 2)
							expected[count++] = (ByteIssue) { GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_BODY, wire->len };
						g_string_append_c (wire, eightbit ? '\xff' : 0);
					}
					g_string_append (wire, "\r\n");
				}
				g_string_append_len (wire, "repeat\0\xff\0\xfe", 10);
				check_byte_issues (wire->str, wire->len, expected, count, TRUE, body_offset);
				g_string_free (wire, TRUE);
			}
		}
	}
	{
		static const char wire[] = "X: a\r\n\r\n\0\xff\0\xfe";
		const ByteIssue expected[] = {
			{ GMIME_COMPLIANCE_UNEXPECTED_8BIT_BYTES_IN_BODY, 9 },
			{ GMIME_COMPLIANCE_UNEXPECTED_NULL_BYTES_IN_BODY, 8 }
		};
		/* The two issues are ordered by scan, not by their byte offsets. */
		check_byte_issues (wire, sizeof (wire) - 1, expected, 2, FALSE, 8);
	}
}

static void
test_compliance_failures (void)
{
	static const char wire[] = "From: bad address\nContent-Transfer-Encoding: base64\n\n!!!!\n";
	GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
	guint stage, stages, offset;
	ReaderInput *input = new_input (wire, sizeof (wire) - 1, 1);
	TestReader *reader = new_reader (input, NULL);
	GError *error = NULL;

	g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
	g_assert_no_error (error);
	stages = reader->stage;
	g_object_unref (reader);
	g_object_unref (input);
	for (stage = 0; stage <= stages; stage++) {
		for (offset = 0; offset < (stage ? 1 : sizeof (wire) - 1); offset++) {
			ChangingLogger logger;
			guint count, reads;

			input = new_input (wire, sizeof (wire) - 1, 1);
			reader = new_reader (input, NULL);
			reader->fail_stage = stage;
			if (!stage)
				input->fail_after = offset;
			logger = (ChangingLogger) { (GMimeReader *) reader, issues, 0, FALSE };
			g_array_set_size (issues, 0);
			g_mime_reader_set_compliance_logger (logger.reader, changing_logger, &logger, logger_destroyed);
			g_assert_false (g_mime_reader_read_message (logger.reader, NULL, &error));
			if (stage)
				g_assert_error (error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED);
			else
				g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
			g_clear_error (&error);
			count = issues->len;
			reads = input->reads;
			g_assert_false (g_mime_reader_read_message (logger.reader, NULL, &error));
			g_assert_nonnull (error);
			g_clear_error (&error);
			g_assert_cmpuint (issues->len, ==, count);
			g_assert_cmpuint (input->reads, ==, reads);
			g_assert_cmpuint (logger.destroyed, ==, 0);
			g_object_unref (reader);
			g_assert_cmpuint (logger.destroyed, ==, 1);
			g_object_unref (input);
		}
	}
	g_array_unref (issues);
}

static void
test_mimekit_reference (const char *datadir)
{
	char *path = g_build_filename (datadir, "mimekit.txt", NULL), *data;
	GError *error = NULL;
	char **lines;
	guint i, count = 0, empty_failures = 0;

	g_assert_true (g_file_get_contents (path, &data, NULL, &error));
	g_assert_no_error (error);
	lines = g_strsplit (data, "\n", -1);
	for (i = 0; lines[i]; i++) {
		GMimeParserOptions *options;
		ReaderInput *input;
		TestReader *reader;
		char **fields, *actual;
		guint8 *bytes;
		gsize length;
		gboolean success;

		if (!lines[i][0] || lines[i][0] == '#')
			continue;
		fields = g_strsplit (lines[i], "|", -1);
		g_assert_cmpuint (g_strv_length (fields), ==, 8);
		bytes = g_base64_decode (fields[0], &length);
		input = new_input ((const char *) bytes, length, g_ascii_strtoull (fields[1], NULL, 10));
		input->origin = g_ascii_strtoll (fields[2], NULL, 10);
		input->nonseekable = !strcmp (fields[3], "1");
		options = g_mime_parser_options_new ();
		g_mime_parser_options_set_max_mime_depth (options, 512);
		reader = new_reader (input, options);
		reader->trace_newlines = TRUE;
		success = g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error);
		if (success)
			g_assert_no_error (error);
		else
			g_assert_nonnull (error);
		actual = g_strdup_printf ("%d|%" G_GINT64_FORMAT "|%d|%s", success,
					  g_mime_reader_tell ((GMimeReader *) reader),
					  g_mime_reader_eos ((GMimeReader *) reader), reader->trace->str);
		{
			gboolean expected_eos = !strcmp (fields[6], "1");
			char *expected;

			/* Native EOS denotes successful completion, not a failed empty read. */
			if (length == 0) {
				g_assert_false (success);
				g_assert_true (expected_eos);
				expected_eos = FALSE;
				empty_failures++;
			}
			expected = g_strdup_printf ("%s|%s|%d|%s", fields[4], fields[5], expected_eos, fields[7]);

			g_assert_cmpstr (actual, ==, expected);
			g_free (expected);
		}
		g_clear_error (&error);
		g_free (actual);
		g_object_unref (reader);
		g_object_unref (input);
		g_mime_parser_options_unref (options);
		g_free (bytes);
		g_strfreev (fields);
		count++;
	}
	g_assert_cmpuint (count, ==, 90);
	g_assert_cmpuint (empty_failures, ==, 6);
	g_strfreev (lines);
	g_free (data);
	g_free (path);
}

static void
ignore_compliance (const GMimeComplianceIssue *issue, gpointer user_data)
{
}

typedef struct {
	GMimeReader *reader;
	const char *wire;
	gsize length;
	guint oversized;
} ConsumedLineState;

static void
check_consumed_line_issue (const GMimeComplianceIssue *issue, gpointer user_data)
{
	ConsumedLineState *state = user_data;
	const char *lf;
	guint64 line = 1;
	gsize i;

	if (issue->violation != GMIME_COMPLIANCE_OVERSIZED_LINE)
		return;

	g_assert_cmpint (issue->stream_offset, >=, 0);
	g_assert_cmpuint (issue->stream_offset, <, state->length);
	for (i = 0; i < (gsize) issue->stream_offset; i++)
		line += state->wire[i] == '\n';
	g_assert_true (i == 0 || state->wire[i - 1] == '\n');
	lf = memchr (state->wire + i, '\n', state->length - i);
	g_assert_nonnull (lf);
	g_assert_cmpuint (lf - state->wire + 1 - i, >, 1000);
	g_assert_cmpuint (issue->line_number, ==, line);
	g_assert_cmpuint (issue->column_number, ==, 1);
	g_assert_cmpint (issue->position_kind, ==, GMIME_COMPLIANCE_POSITION_LINE_START);
	g_assert_cmpint (g_mime_reader_tell (state->reader), ==, lf - state->wire + 1);
	state->oversized++;
}

static void
test_consumed_line_state (void)
{
	static const guint widths[] = { 999, 1000, 1001, 4095, 4096, 4097 };
	static const guint chunks[] = { 1, 2, 127, 128, 129, 4096, G_MAXUINT };
	GString *wire = g_string_new (NULL);
	guint dos, width, chunk, logging, i, line;

	testsuite_check ("Consumed spans preserve oversized-line thresholds, callback positions and raw content");
	for (dos = 0; dos < 2; dos++) {
		const char *newline = dos ? "\r\n" : "\n";
		gsize newline_length = strlen (newline);

		for (width = 0; width < G_N_ELEMENTS (widths); width++) {
			gsize body_offset;

			g_string_assign (wire, "Subject: ");
			for (i = wire->len; i < widths[width] - newline_length; i++)
				g_string_append_c (wire, 'h');
			g_string_append (wire, newline);
			g_string_append_c (wire, '\t');
			for (i = 1; i < widths[width] - newline_length; i++)
				g_string_append_c (wire, 'h');
			g_string_append (wire, newline);
			g_string_append (wire, "Content-Transfer-Encoding: binary");
			g_string_append (wire, newline);
			g_string_append (wire, newline);
			body_offset = wire->len;
			for (line = 0; line < 2; line++) {
				for (i = 0; i < widths[width] - newline_length; i++)
					g_string_append_c (wire, i % 127 ? 'b' : '\0');
				g_string_append (wire, newline);
			}
			g_string_append (wire, "tail\r");

			for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
				for (logging = 0; logging < 2; logging++) {
					ReaderInput *input = new_input (wire->str, wire->len, chunks[chunk]);
					TestReader *reader = new_reader (input, NULL);
					ConsumedLineState state = { (GMimeReader *) reader, wire->str, wire->len, 0 };
					GError *error = NULL;

					if (logging) {
						GMimeComplianceOptions *options = g_mime_compliance_options_new ();

						g_mime_compliance_options_set_max_issues_per_violation (options, 0);
						g_mime_reader_set_compliance_options ((GMimeReader *) reader, options);
						g_mime_compliance_options_unref (options);
						g_mime_reader_set_compliance_logger ((GMimeReader *) reader,
										    check_consumed_line_issue, &state, NULL);
					}
					g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
					g_assert_no_error (error);
					g_assert_cmpint (g_mime_reader_tell ((GMimeReader *) reader), ==, wire->len);
					g_assert_cmpuint (state.oversized, ==, logging && widths[width] > 1000 ? 4 : 0);
					g_assert_cmpmem (reader->content->data, reader->content->len,
							wire->str + body_offset, wire->len - body_offset);
					g_object_unref (reader);
					g_object_unref (input);
				}
			}
		}
	}
	g_string_free (wire, TRUE);
	testsuite_check_passed ();
}

static void
test_mailbox_marker_body_linefeed (void)
{
	static const char wire[] = "From one\r\nContent-Type: message/rfc822\r\n\r\n"
		"From two " "01234567890123456789012345678901234567890123456789"
		"01234567890123456789012345678901234567890123456789"
		"01234567890123456789012345678901234567890123456789\n"
		"Subject: two\r\n\r\nbody\n";
	static const guint chunks[] = { 1, 4096 };
	guint chunk;

	testsuite_check ("Mailbox envelope after an empty embedded message is not a body line");
	for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
		ReaderInput *input = new_input (wire, sizeof (wire) - 1, chunks[chunk]);
		GMimeReader *reader = g_mime_reader_new_with_format (NULL, (GMimeStream *) input, GMIME_FORMAT_MBOX);
		GArray *issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
		GError *error = NULL;
		guint i, found = 0;

		g_mime_reader_set_compliance_logger (reader, collect_compliance, issues, NULL);
		g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_no_error (error);
		g_assert_true (g_mime_reader_read_message (reader, NULL, &error));
		g_assert_no_error (error);
		for (i = 0; i < issues->len; i++) {
			const GMimeComplianceIssue *issue = &g_array_index (issues, GMimeComplianceIssue, i);

			if (issue->violation == GMIME_COMPLIANCE_BARE_LINEFEED_IN_BODY) {
				g_assert_cmpint (issue->stream_offset, ==, sizeof (wire) - 2);
				g_assert_cmpuint (issue->line_number, ==, 7);
				g_assert_cmpuint (issue->column_number, ==, 5);
				found++;
			}
		}
		g_assert_cmpuint (found, ==, 1);
		g_array_unref (issues);
		g_object_unref (reader);
		g_object_unref (input);
	}
	testsuite_check_passed ();
}

static void
test_mailbox_pretext_line_state (void)
{
	static const guint widths[] = { 999, 1000, 1001, 1025 };
	static const guint chunks[] = { 1, 2, 3, 7, 31, 4096 };
	GString *wire = g_string_new (NULL);
	GMimeFormat format;
	guint width, chunk, dos;

	testsuite_check ("Mailbox pretext retains final line diagnostics across short reads");
	for (dos = 0; dos < 2; dos++) {
		for (width = 0; width < G_N_ELEMENTS (widths); width++) {
			g_string_set_size (wire, widths[width]);
			memset (wire->str, 'X', wire->len);
			wire->str[wire->len - 1] = '\n';
			if (dos)
				wire->str[wire->len - 2] = '\r';

			for (format = GMIME_FORMAT_MBOX; format <= GMIME_FORMAT_MMDF; format++) {
				for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
					ReaderInput *input = new_input (wire->str, wire->len, chunks[chunk]);
					GMimeReader *reader = g_mime_reader_new_with_format (NULL, (GMimeStream *) input, format);
					ConsumedLineState state = { reader, wire->str, wire->len, 0 };
					GError *error = NULL;

					g_mime_reader_set_compliance_logger (reader, check_consumed_line_issue, &state, NULL);
					g_assert_false (g_mime_reader_read_message (reader, NULL, &error));
					g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
					g_assert_cmpuint (state.oversized, ==, widths[width] > 1000 ? 1 : 0);
					g_clear_error (&error);
					g_object_unref (reader);
					g_object_unref (input);
				}
			}
		}
	}
	g_string_free (wire, TRUE);
	testsuite_check_passed ();
}

static char *
record_scan_trace (const char *data, gsize length, GMimeFormat format, gsize chunk, gboolean fast,
		   gint backend, guint budget, GArray *issues)
{
	GMimeParserOptions *options = g_mime_parser_options_new ();
	ReaderInput *input = new_input (data, length, chunk);
	TestReader *test;
	GMimeReader *reader;
	GError *error = NULL;
	gboolean success;
	char *trace;

	g_mime_parser_options_set_max_header_length (options, 16 * 1024 * 1024);
	test = new_reader (input, options);
	reader = (GMimeReader *) test;
	test->trace_newlines = test->trace_reads = TRUE;
	g_mime_reader_set_stream_with_format (reader, (GMimeStream *) input, format);
	if ((!fast || backend >= 0) && !_g_mime_reader_set_content_scan_backend (reader,
			fast ? (GMimeReaderScanBackend) backend : GMIME_READER_SCAN_SCALAR)) {
		g_object_unref (reader);
		g_object_unref (input);
		g_mime_parser_options_unref (options);
		return NULL;
	}
	if (!fast || issues) {
		GMimeComplianceOptions *compliance = g_mime_compliance_options_new ();

		g_mime_compliance_options_set_enabled_validators (compliance, GMIME_COMPLIANCE_VALIDATOR_ALL);
		g_mime_compliance_options_set_max_issues_per_violation (compliance, budget);
		g_mime_reader_set_compliance_options (reader, compliance);
		g_mime_compliance_options_unref (compliance);
		g_mime_reader_set_compliance_logger (reader, issues ? collect_compliance : ignore_compliance, issues, NULL);
	}
	do {
		gint64 before = g_mime_reader_tell (reader);

		success = g_mime_reader_read_message (reader, NULL, &error);
		g_string_append_printf (test->trace, "RESULT:%d:%" G_GINT64_FORMAT ":%d;",
					success, g_mime_reader_tell (reader), g_mime_reader_eos (reader));
		if (!success) {
			g_assert_nonnull (error);
			g_string_append_printf (test->trace, "ERROR:%s:%d:%s;",
						g_quark_to_string (error->domain), error->code, error->message);
			g_clear_error (&error);
			break;
		}
		g_assert_no_error (error);
		g_assert_cmpint (g_mime_reader_tell (reader), >, before);
	} while ((format == GMIME_FORMAT_MBOX || format == GMIME_FORMAT_MMDF) && !g_mime_reader_eos (reader));
	trace = g_strdup (test->trace->str);
	g_object_unref (reader);
	g_object_unref (input);
	g_mime_parser_options_unref (options);
	return trace;
}

static void
check_scan_equivalence (const char *name, const char *data, gsize length, GMimeFormat format, gsize chunk)
{
	char *expected, *actual;
	gsize offset;

	testsuite_check ("Fast/per-line scan: %s (%" G_GSIZE_FORMAT " bytes, format %d, chunk %" G_GSIZE_FORMAT ")",
			 name, length, format, chunk);
	expected = record_scan_trace (data, length, format, chunk, FALSE, -1, 0, NULL);
	actual = record_scan_trace (data, length, format, chunk, TRUE, -1, 0, NULL);
	for (offset = 0; expected[offset] && expected[offset] == actual[offset]; offset++)
		;
	if (expected[offset] != actual[offset]) {
		g_printerr ("%s (%" G_GSIZE_FORMAT " bytes, format %d, chunk %" G_GSIZE_FORMAT
			    "): trace differs at byte %" G_GSIZE_FORMAT "\nper-line: %.160s\nfast:     %.160s\n",
			    name, length, format, chunk, offset, expected + offset, actual + offset);
		testsuite_check_failed ("Fast and per-line reader traces differ");
	} else {
		testsuite_check_passed ();
	}
	g_free (actual);
	g_free (expected);
}

static void
check_validated_scan (const char *data, gsize length, GMimeFormat format, gsize chunk, guint budget)
{
	GArray *expected_issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
	GArray *actual_issues = g_array_new (FALSE, FALSE, sizeof (GMimeComplianceIssue));
	char *expected = record_scan_trace (data, length, format, chunk, FALSE, -1, budget, expected_issues);
	gint backend;
	guint i;

	for (backend = -1; backend <= GMIME_READER_SCAN_NEON; backend++) {
		char *actual;

		if (backend == GMIME_READER_SCAN_SCALAR)
			continue;
		g_array_set_size (actual_issues, 0);
		actual = record_scan_trace (data, length, format, chunk, TRUE, backend, budget, actual_issues);
		if (!actual)
			continue;
		if (strcmp (actual, expected) || actual_issues->len != expected_issues->len)
			g_printerr ("Fused scan mismatch: backend %d, chunk %" G_GSIZE_FORMAT ", budget %u, input length %"
				    G_GSIZE_FORMAT "\n", backend, chunk, budget, length);
		g_assert_cmpstr (actual, ==, expected);
		g_assert_cmpuint (actual_issues->len, ==, expected_issues->len);
		for (i = 0; i < actual_issues->len; i++)
			g_assert_true (g_mime_compliance_issue_equal (&g_array_index (actual_issues, GMimeComplianceIssue, i),
								    &g_array_index (expected_issues, GMimeComplianceIssue, i)));
		g_free (actual);
	}
	g_free (expected);
	g_array_unref (actual_issues);
	g_array_unref (expected_issues);
}

/* Adapted from MimeKit's committed MimeReaderScanContentTests.
 * The upstream MIT license is in data/roundtrip/LICENSE. */
static void
test_scan_corpus (const char *datadir)
{
	static const char *directories[][2] = {
		{ "roundtrip", "messages" }, { "roundtrip", "compliance" },
		{ "roundtrip", "partial" }, { "roundtrip", "openpgp" },
		{ "roundtrip", "dkim" }, { "roundtrip", "smime" }, { "mbox", "input" }
	};
	static const gsize chunks[] = { 1021, 4096 };
	guint i, j, count = 0, mailboxes = 0;

	for (i = 0; i < G_N_ELEMENTS (directories); i++) {
		char *directory = g_build_filename (datadir, "..", directories[i][0], directories[i][1], NULL);
		GError *error = NULL;
		GDir *dir = g_dir_open (directory, 0, &error);
		GList *files = NULL, *node;
		const char *name;

		g_assert_no_error (error);
		g_assert_nonnull (dir);
		while ((name = g_dir_read_name (dir)))
			files = g_list_insert_sorted (files, g_strdup (name), (GCompareFunc) strcmp);
		g_dir_close (dir);
		for (node = files; node; node = node->next) {
			char *path = g_build_filename (directory, node->data, NULL);
			char *label = g_build_filename (directories[i][0], directories[i][1], node->data, NULL);
			GMimeFormat format;
			char *data;
			gsize length, bom;

			g_assert_true (g_file_get_contents (path, &data, &length, &error));
			g_assert_no_error (error);
			bom = length >= 3 && !memcmp (data, "\357\273\277", 3) ? 3 : 0;
			format = !strcmp (directories[i][0], "mbox") ||
				(length >= bom + 5 && !memcmp (data + bom, "From ", 5)) ?
				GMIME_FORMAT_MBOX : GMIME_FORMAT_MESSAGE;
			if (format == GMIME_FORMAT_MBOX)
				mailboxes++;
			for (j = 0; j < G_N_ELEMENTS (chunks); j++) {
				check_scan_equivalence (label, data, length, format, chunks[j]);
				check_validated_scan (data, length, format, chunks[j], j);
			}
			g_free (data);
			g_free (label);
			g_free (path);
			count++;
		}
		g_list_free_full (files, g_free);
		g_free (directory);
	}
	g_assert_cmpuint (count, ==, 71);
	g_assert_cmpuint (mailboxes, >=, 2);
}

static const char *
scan_newline (GRand *random)
{
	return g_rand_int_range (random, 0, 8) ? "\r\n" : "\n";
}

static void
append_scan_body (GString *wire, GRand *random)
{
	static const char *lines[] = {
		"", "a", "-", "--", "---", "-x", "--x", "--b", "--b--", "--b ", "--b--  ",
		"--bb", "--inner", "--inner--", "From ", "From someone@example.com", ">From escaped",
		"Fr", "F", "From",
		"YWJjZGVmZ2hpamtsbW5vcHFyc3R1dnd4eXphYmNkZWZnaGlqa2xtbm9wcXJzdHV2d3h5emFiY2RlZmdoaWprbG1u",
		"short line of text", "trailing\r", "\r"
	};
	static const guint lengths[] = { 31, 32, 63, 997, 1100 };
	static const char fills[] = { 'x', 'y', 'z', 'w', 'v' };
	guint i, count = g_rand_int_range (random, 0, 40);

	for (i = 0; i < count; i++) {
		if (!g_rand_int_range (random, 0, 3)) {
			guint index = g_rand_int_range (random, 0, G_N_ELEMENTS (lines) + G_N_ELEMENTS (lengths));

			if (index < G_N_ELEMENTS (lines)) {
				g_string_append (wire, lines[index]);
			} else {
				char *line;

				index -= G_N_ELEMENTS (lines);
				line = g_strnfill (lengths[index], fills[index]);
				g_string_append (wire, line);
				g_free (line);
			}
		} else {
			g_string_append_len (wire, lines[20], g_rand_int_range (random, 0, strlen (lines[20])));
		}
		g_string_append (wire, scan_newline (random));
	}
}

static void
append_scan_message (GString *wire, GRand *random, guint depth, gboolean message)
{
	const char *newline = scan_newline (random);

	if (message)
		g_string_append_printf (wire, "From: mimekit@example.org%s", newline);
	if (depth < 2 && g_rand_int_range (random, 0, 3)) {
		const char *boundary = depth ? "inner" : "b";
		guint i, parts;

		g_string_append_printf (wire, "Content-Type: multipart/mixed; boundary=\"%s\"%s%s",
					boundary, newline, newline);
		append_scan_body (wire, random);
		parts = g_rand_int_range (random, 0, 4);
		for (i = 0; i < parts; i++) {
			const char *spaces = g_rand_int_range (random, 0, 4) ? "" : "  ";
			const char *marker_newline = scan_newline (random);

			g_string_append_printf (wire, "--%s%s%s", boundary, spaces, marker_newline);
			if (!g_rand_int_range (random, 0, 4)) {
				g_string_append_printf (wire, "Content-Type: message/rfc822%s%s", newline, newline);
				append_scan_message (wire, random, depth + 1, TRUE);
			} else if (!g_rand_int_range (random, 0, 3)) {
				append_scan_message (wire, random, depth + 1, FALSE);
			} else {
				g_string_append_printf (wire, "Content-Type: text/plain%s%s", newline, newline);
				append_scan_body (wire, random);
			}
		}
		if (g_rand_int_range (random, 0, 4)) {
			g_string_append_printf (wire, "--%s--%s", boundary, scan_newline (random));
			append_scan_body (wire, random);
		}
	} else {
		g_string_append_printf (wire, "Content-Type: text/plain%s%s", newline, newline);
		append_scan_body (wire, random);
	}
}

static void
test_generated_scans (void)
{
	static const gsize chunks[] = { 1, 2, 3, 7, 31, 33, 64, 4096 };
	static const GMimeFormat formats[] = { GMIME_FORMAT_MESSAGE, GMIME_FORMAT_MBOX };
	guint format, i;

	for (format = 0; format < G_N_ELEMENTS (formats); format++) {
		guint seed = formats[format] == GMIME_FORMAT_MBOX ? 4242 : 2424;
		GRand *random = g_rand_new_with_seed (seed);
		guint truncated = 0;

		for (i = 0; i < 300; i++) {
			GString *wire = g_string_new (NULL);
			guint message, count = format ? g_rand_int_range (random, 1, 4) : 1;
			char *name;

			for (message = 0; message < count; message++) {
				if (format)
					g_string_append_printf (wire, "From mimekit@example.org Fri Jan  1 00:00:00 2026%s",
								scan_newline (random));
				append_scan_message (wire, random, 0, TRUE);
			}
			if (!g_rand_int_range (random, 0, 4)) {
				gsize length = g_rand_int_range (random, 0, wire->len + 1);

				truncated += length < wire->len;
				g_string_truncate (wire, length);
			}
			name = g_strdup_printf ("generated seed %u case %u", seed, i);
			check_scan_equivalence (name, wire->str, wire->len, formats[format], chunks[i % G_N_ELEMENTS (chunks)]);
			check_validated_scan (wire->str, wire->len, formats[format], chunks[i % G_N_ELEMENTS (chunks)], i % 2);
			g_free (name);
			g_string_free (wire, TRUE);
		}
		g_assert_cmpuint (truncated, >, 0);
		g_rand_free (random);
	}
}

typedef struct {
	TestReader *reader;
	gsize length;
	guint flush_issues;
} ContentFlushCheck;

static void
check_content_flush (const GMimeComplianceIssue *issue, gpointer user_data)
{
	ContentFlushCheck *check = user_data;

	if (issue->violation == GMIME_COMPLIANCE_INVALID_QUOTED_PRINTABLE_SOFT_BREAK) {
		/* A lone CR at EOF is content, delivered before validator Flush(). */
		g_assert_cmpuint (check->reader->content->len, ==, check->length);
		check->flush_issues++;
	}
}

static void
test_content_input_slices (void)
{
	static const guint chunks[] = { 1, 2, 7, 127, 128, 129, 1021, 4095, 4096 };
	static const char *tails[] = { "", "\r", "\n", "\r\n", "=\r" };
	GString *body = g_string_new (NULL), *wire = g_string_new (NULL);
	guint encoding, tail, chunk, i;

	testsuite_check ("Input-buffer content slices preserve refill lookbehind and EOF delivery order");
	for (encoding = 0; encoding < 2; encoding++) {
		for (tail = 0; tail < G_N_ELEMENTS (tails); tail++) {
			g_string_truncate (body, 0);
			for (i = 0; i < 150; i++) {
				g_string_append (body, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789\r\n");
				if (!encoding)
					g_string_append_len (body, "\0\xff\r\n", 4);
			}
			g_string_append (body, tails[tail]);
			g_string_printf (wire, "Content-Transfer-Encoding: %s\r\n\r\n", encoding ? "quoted-printable" : "binary");
			g_string_append_len (wire, body->str, body->len);
			for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
				ReaderInput *input = new_input (wire->str, wire->len, chunks[chunk]);
				TestReader *reader = new_reader (input, NULL);
				ContentFlushCheck check = { reader, body->len, 0 };
				GError *error = NULL;

				reader->input_slices = chunks[chunk] >= 1021;
				g_mime_reader_set_compliance_logger ((GMimeReader *) reader, check_content_flush, &check, NULL);
				g_assert_true (g_mime_reader_read_message ((GMimeReader *) reader, NULL, &error));
				g_assert_no_error (error);
				g_assert_cmpmem (reader->content->data, reader->content->len, body->str, body->len);
				g_assert_cmpuint (check.flush_issues, ==, encoding && tail == 4 ? 1 : 0);
				g_object_unref (reader);
				g_object_unref (input);
			}
		}
	}
	g_string_free (body, TRUE);
	g_string_free (wire, TRUE);
	testsuite_check_passed ();
}

static void
test_fused_content_scanning (void)
{
	static const char *encodings[] = { "7bit", "8bit", "binary", "base64", "quoted-printable", "x-uuencode" };
	static const guint widths[] = { 0, 1, 14, 15, 16, 30, 31, 32, 76, 997, 998, 999, 1000, 4095 };
	static const guint chunks[] = { 1, 33, 64, 1021, 4096 };
	static const char *tails[] = { "", "\r", "\n", "\r\n--b--\r\n", "AB==\r\n", "AAB=\r\n",
		"AA==\r\nAAAA\r\n", "* comment *\r\n", "=0G\r\n", "=\rX\r\n", "=", "=A",
		"---=20value\r\n", "---=\n", "Fromage=20value\r\n" };
	static const char faults[] = "\0\xff\r\n=0G\r\n---\r\n=\rX\r\n";
	GString *wire = g_string_new (NULL);
	guint encoding, width, tail, chunk, i, value;

	testsuite_check ("Fused content scans preserve callbacks and ordered diagnostics across encodings and read splits");
	for (encoding = 0; encoding < G_N_ELEMENTS (encodings); encoding++) {
		for (width = 0; width < G_N_ELEMENTS (widths); width++) {
			for (tail = 0; tail < G_N_ELEMENTS (tails); tail++) {
				g_string_printf (wire, "Content-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\n"
					"Content-Type: text/plain\r\nContent-Transfer-Encoding: %s\r\n\r\n", encodings[encoding]);
				if (encoding == 5)
					g_string_append (wire, "begin 644 file.bin\r\n");
				for (i = 0; i < 80; i++)
					g_string_append (wire, encoding == 5 ?
						"M!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\r\n" :
						encoding == 4 ? "literal=20text=3Dvalue=c3=a9=\r\n" :
						"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/\r\n");
				for (i = 0; i < widths[width]; i++)
					g_string_append_c (wire, 'A');
				g_string_append (wire, tails[tail]);
				g_string_append_len (wire, faults, sizeof (faults) - 1);
				g_string_append (wire, encoding == 5 ? "`\r\nend\r\n--b--\r\n" : "--b--\r\n");
				for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++) {
					/* Byte-at-a-time input is covered once per tail, not at every width. */
					if (chunk == 0 && width != 0)
						continue;
					check_validated_scan (wire->str, wire->len, GMIME_FORMAT_MESSAGE, chunks[chunk], tail % 2);
				}
			}
		}
	}

	/* Exercise every QP escape byte and every UU payload byte at vector edges. */
	for (encoding = 4; encoding <= 5; encoding++) {
		for (value = 0; value < 256; value++) {
			g_string_printf (wire, "Content-Transfer-Encoding: %s\r\n\r\n", encodings[encoding]);
			if (encoding == 5)
				g_string_append (wire, "begin 644 file.bin\r\n");
			for (i = 0; i < 128; i++) {
				guint pad, position = i % 60;

				if (encoding == 5)
					g_string_append_c (wire, 'M');
				for (pad = 0; pad < position; pad++)
					g_string_append_c (wire, 'A');
				if (encoding == 4)
					g_string_append_c (wire, '=');
				g_string_append_c (wire, value);
				for (pad = position + 1; pad < 60; pad++)
					g_string_append_c (wire, 'A');
				g_string_append (wire, "\r\n");
			}
			g_string_append (wire, encoding == 5 ? "`\r\nend\r\n" : "=A");
			check_validated_scan (wire->str, wire->len, GMIME_FORMAT_MESSAGE, 4096, value % 2);
		}
	}

	for (encoding = 3; encoding <= 5; encoding++) {
		for (width = 0; width < 32; width++) {
			g_string_truncate (wire, 0);
			for (i = 0; i < 2; i++) {
				guint line, pad;

				g_string_append (wire, "From sender@example.com Fri Jan  1 00:00:00 2026\r\n");
				g_string_append_printf (wire, "Content-Transfer-Encoding: %s\r\n\r\n", encodings[encoding]);
				if (encoding == 5)
					g_string_append (wire, "begin 644 file.bin\r\n");
				for (line = 0; line < 120; line++)
					g_string_append (wire, encoding == 5 ?
						"M!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\r\n" :
						encoding == 4 ? "---=20value=\r\nFromage=20value\r\n" : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdef\r\n");
				for (pad = 0; pad < width; pad++)
					g_string_append_c (wire, 'A');
				g_string_append (wire, encoding == 5 ? "\r\n`\r\nend\r\n" : "\r\n");
			}
			check_validated_scan (wire->str, wire->len, GMIME_FORMAT_MBOX, 1021, width % 2);
			check_validated_scan (wire->str, wire->len, GMIME_FORMAT_MBOX, 4096, width % 2);
		}
	}
	for (width = 0; width < 32; width++) {
		g_string_assign (wire, "\1\1\1\1\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n");
		for (i = 0; i < 120; i++)
			g_string_append (wire, "literal=20text=\r\n\1\1X=20value\r\n---=20value\r\n");
		for (i = 0; i < width; i++)
			g_string_append_c (wire, 'A');
		g_string_append (wire, "\r\n\1\1\1\1\r\n\1\1\1\1\r\n\r\nlast\r\n\1\1\1\1\r\n");
		for (chunk = 0; chunk < G_N_ELEMENTS (chunks); chunk++)
			check_validated_scan (wire->str, wire->len, GMIME_FORMAT_MMDF, chunks[chunk], width % 2);
	}
	g_string_free (wire, TRUE);
	testsuite_check_passed ();
}

int
main (int argc, char **argv)
{
	int errors;
	const char *datadir = "data" G_DIR_SEPARATOR_S "reader";
	int i;

	g_mime_init ();
	testsuite_init (argc, argv);
	testsuite_start ("GMimeReader headers, entities and parser OpenPGP option");

	for (i = 1; i < argc; i++) {
		if (argv[i][0] != '-') {
			datadir = argv[i];
			break;
		}
	}
	testsuite_check ("Frozen actual-MimeKit message and newline differential cases");
	test_mimekit_reference (datadir);
	testsuite_check_passed ();

	testsuite_check ("Raw header callbacks and chunk boundaries");
	test_headers ();
	test_reader_edge_cases ();
	test_reader_cancellation ();
	testsuite_check_passed ();
	testsuite_check ("Explicit-stack entity, multipart and embedded-message traversal");
	test_entity_traversal ();
	test_binary_transfer_encoding ();
	test_entity_oversized_delimiter ();
	testsuite_check_passed ();
	testsuite_check ("Entity callback aborts, sticky failures, I/O errors and depth flattening");
	test_entity_limits_and_errors ();
	test_boundary_index_failure_recovery ();
	testsuite_check_passed ();
	testsuite_check ("Bounded content streaming and deep nonrecursive entity traversal");
	test_entity_streaming_and_depth ();
	testsuite_check_passed ();
	testsuite_check ("Top-level message envelopes, BOM handling and stream state");
	test_message_reading ();
	test_message_bom_and_state ();
	testsuite_check_passed ();
	testsuite_check ("Message callback failures, input errors and callback lifetime");
	test_message_errors ();
	testsuite_check_passed ();
	testsuite_check ("Raw leaf newline detection across short reads");
	test_content_newlines ();
	testsuite_check_passed ();
	testsuite_check ("Mailbox markers, repeated messages and Content-Length framing");
	test_mailboxes ();
	test_content_length_range ();
	test_mailbox_failures ();
	test_status_reader_helpers ();
	testsuite_check_passed ();
	testsuite_check ("Compliance defaults, boxed diagnostics, logger snapshots and per-violation budgets");
	test_compliance_options_and_issues ();
	test_compliance_logging ();
	test_header_byte_positions ();
	test_body_byte_scanning ();
	test_compliance_failures ();
	test_long_mailbox_marker ();
	testsuite_check_passed ();
	test_multipart_end_diagnostics ();
	test_eof_before_body_separator ();
	test_repeated_headers ();
	test_repeated_content_ids ();
	test_content_id_model_preservation ();
	test_consumed_line_state ();
	test_mailbox_pretext_line_state ();
	test_mailbox_marker_body_linefeed ();
	test_scan_corpus (datadir);
	test_generated_scans ();
	test_content_input_slices ();
	test_fused_content_scanning ();
	testsuite_check ("Header limits, callback failures and input errors");
	test_reader_limits_and_errors ();
	testsuite_check_passed ();
	testsuite_check ("Reader positions, state, ownership and reinitialization");
	test_reader_state ();
	test_reader_default_callbacks ();
	testsuite_check_passed ();
	testsuite_check ("Opt-in OpenPGP parsing and explicit lazy detection");
	test_openpgp_option ();
	test_openpgp_reuse ();
	testsuite_check_passed ();

	testsuite_end ();
	errors = testsuite_total_errors ();
	g_mime_shutdown ();
	return errors;
}
