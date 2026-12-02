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
#include <gmime/gmime-object-private.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <zlib.h>

#include <gmime/gmime.h>

#include "testsuite.h"

extern int verbose;

#define d(x) 
#define v(x) if (verbose > 3) x;


static GByteArray *
read_all_bytes (const char *path, gboolean is_text)
{
	GMimeStream *filtered, *stream, *mem;
	GMimeFilter *filter;
	GByteArray *buffer;
	
	buffer = g_byte_array_new ();
	stream = g_mime_stream_fs_open (path, O_RDONLY, 0644, NULL);
	mem = g_mime_stream_mem_new_with_byte_array (buffer);
	g_mime_stream_mem_set_owner ((GMimeStreamMem *) mem, FALSE);
	
	if (is_text) {
		filtered = GMIME_STREAM (g_mime_stream_filter_new (mem));
		filter = g_mime_filter_dos2unix_new (FALSE);
		g_mime_stream_filter_add ((GMimeStreamFilter *) filtered, filter);
		g_object_unref (filter);
		g_object_unref (mem);
	} else {
		filtered = mem;
	}
	
	g_mime_stream_write_to_stream (stream, filtered, NULL, NULL);
	g_mime_stream_flush (filtered, NULL, NULL);
	g_object_unref (filtered);
	g_object_unref (stream);
	
	return buffer;
}

static void
pump_data_through_filter (GMimeFilter *filter, const char *path, GMimeStream *ostream, gboolean is_text, gboolean inc)
{
	GMimeStreamFilter *filtered;
	GMimeStream *onebyte, *stream;
	GMimeFilter *dos2unix;
	
	filtered = g_mime_stream_filter_new (ostream);
	
	if (is_text) {
		/* canonicalize text input */
		dos2unix = g_mime_filter_dos2unix_new (FALSE);
		g_mime_stream_filter_add (filtered, dos2unix);
		g_object_unref (dos2unix);
	}
	
	g_mime_stream_filter_add (filtered, filter);
	
	if (inc) {
		onebyte = test_stream_onebyte_new (GMIME_STREAM (filtered));
		g_object_unref (filtered);
	} else {
		onebyte = GMIME_STREAM (filtered);
	}
	
	stream = g_mime_stream_fs_open (path, O_RDONLY, 0644, NULL);
	g_mime_stream_write_to_stream (stream, onebyte, NULL, NULL);
	g_mime_stream_flush (onebyte, NULL, NULL);
	g_object_unref (onebyte);
	g_object_unref (stream);
}

static void
test_charset_conversion (const char *datadir, const char *base, const char *from, const char *to)
{
	const char *what = "GMimeFilterCharset";
	GByteArray *actual, *expected;
	GMimeStream *stream;
	GMimeFilter *filter;
	char *path, *name;
	
	testsuite_check ("%s (%s %s -> %s)", what, base, from, to);
	
	if (!(filter = g_mime_filter_charset_new (from, to))) {
		testsuite_check_failed ("%s failed: system does not support conversion from %s to %s", what, from, to);
		return;
	}
	
	actual = g_byte_array_new ();
	stream = g_mime_stream_mem_new_with_byte_array (actual);
	g_mime_stream_mem_set_owner ((GMimeStreamMem *) stream, FALSE);
	
	name = g_strdup_printf ("%s.%s.txt", base, from);
	path = g_build_filename (datadir, name, NULL);
	pump_data_through_filter (filter, path, stream, TRUE, TRUE);
	g_mime_filter_reset (filter);
	g_object_unref (stream);
	g_object_unref (filter);
	g_free (path);
	g_free (name);
	
	name = g_strdup_printf ("%s.%s.txt", base, to);
	path = g_build_filename (datadir, name, NULL);
	expected = read_all_bytes (path, TRUE);
	g_free (path);
	g_free (name);
	
	if (actual->len != expected->len) {
		testsuite_check_failed ("%s failed: stream lengths do not match: expected=%u; actual=%u",
					what, expected->len, actual->len);
		goto error;
	}
	
	if (memcmp (actual->data, expected->data, actual->len) != 0) {
		testsuite_check_failed ("%s failed: stream contents do not match", what);
		goto error;
	}
	
	testsuite_check_passed ();
	
error:
	
	g_byte_array_free (expected, TRUE);
	g_byte_array_free (actual, TRUE);
}

static void
test_enriched (const char *datadir, const char *input, const char *output)
{
	const char *what = "GMimeFilterEnriched";
	GByteArray *actual, *expected;
	GMimeStream *stream;
	GMimeFilter *filter;
	char *path;
	
	testsuite_check ("%s (%s)", what, input);
	
	actual = g_byte_array_new ();
	stream = g_mime_stream_mem_new_with_byte_array (actual);
	g_mime_stream_mem_set_owner ((GMimeStreamMem *) stream, FALSE);
	
	filter = g_mime_filter_enriched_new (0);
	
	path = g_build_filename (datadir, input, NULL);
	pump_data_through_filter (filter, path, stream, TRUE, TRUE);
	g_mime_filter_reset (filter);
	g_object_unref (stream);
	g_object_unref (filter);
	g_free (path);
	
	path = g_build_filename (datadir, output, NULL);
	expected = read_all_bytes (path, TRUE);
	g_free (path);
	
	if (actual->len != expected->len) {
		testsuite_check_failed ("%s failed: stream lengths do not match: expected=%u; actual=%u",
					what, expected->len, actual->len);
		printf ("enriched: -->%.*s<--\n", (int) actual->len, (char *) actual->data);
		goto error;
	}
	
	if (memcmp (actual->data, expected->data, actual->len) != 0) {
		testsuite_check_failed ("%s failed: stream contents do not match", what);
		goto error;
	}
	
	testsuite_check_passed ();
	
error:
	
	g_byte_array_free (expected, TRUE);
	g_byte_array_free (actual, TRUE);
}

static void
assert_enriched_output (const char *input, size_t length, const char *expected, guint32 flags)
{
	GMimeFilter *filter;
	char *bounded = g_memdup2 (input, length), *out;
	size_t split, outlen, prespace, i, count = length > 512 ? 3 : length + 1;
	GString *actual = g_string_new (NULL);

	for (i = 0; i < count; i++) {
		split = length > 512 ? (i == 2 ? length : i * (length / 2)) : i;
		filter = g_mime_filter_enriched_new (flags);
		g_string_truncate (actual, 0);
		g_mime_filter_filter (filter, bounded, split, 0, &out, &outlen, &prespace);
		if (outlen)
			g_string_append_len (actual, out, outlen);
		g_mime_filter_complete (filter, bounded + split, length - split, 0, &out, &outlen, &prespace);
		if (outlen)
			g_string_append_len (actual, out, outlen);

		testsuite_check ("Enriched tag conversion (%zu bytes, split %zu)", length, split);
		if (actual->len == strlen (expected) && !memcmp (actual->str, expected, actual->len))
			testsuite_check_passed ();
		else
			testsuite_check_failed ("expected=\"%.300s\", actual=\"%.300s\"", expected, actual->str);
		g_object_unref (filter);
	}

	if (length <= 512) {
		filter = g_mime_filter_enriched_new (flags);
		g_string_truncate (actual, 0);
		for (i = 0; i < length; i++) {
			g_mime_filter_filter (filter, bounded + i, 1, 0, &out, &outlen, &prespace);
			if (outlen)
				g_string_append_len (actual, out, outlen);
		}
		g_mime_filter_complete (filter, bounded, 0, 0, &out, &outlen, &prespace);
		if (outlen)
			g_string_append_len (actual, out, outlen);
		testsuite_check ("Enriched one-byte conversion (%zu bytes)", length);
		if (!strcmp (actual->str, expected))
			testsuite_check_passed ();
		else
			testsuite_check_failed ("expected=\"%.300s\", actual=\"%.300s\"", expected, actual->str);
		g_object_unref (filter);
	}

	g_string_free (actual, TRUE);
	g_free (bounded);
}

static void
test_enriched_tags (void)
{
	static const char nul_tag[] = "a<bold\0ignored>x</bold\0ignored>b<bold>c</bold>";
	static const char richtext[] = "a<lt>b<nl>c\nd";
	static const struct {
		const char *input, *expected;
	} cases[] = {
		{ "a<BoLd>b</bOlD>", "a<b>b</b>" },
		{ "<boldly>x</boldly><unknown>y</unknown>", "xy" },
		{ "<COLOR><param>red</param>x</COLOR>", "<font color=\"red\">x</font>" },
		{ "<fontfamily><param>serif</param>x</fontfamily>", "<font face=\"serif\">x</font>" },
		{ "<lang><param>en</param>x</lang>", "<span lang=\"en\">x</span>" },
		{ "<paraindent><param>left,in</param>x</paraindent>",
		  "<p style=\"margin-left:4em; margin:4em\">x</p>" },
		{ "<paraindent><param>RIGHT,out</param>x</paraindent>",
		  "<p style=\"margin-right:4em; margin:-4em\">x</p>" },
		{ "<paraindent><param>left,right,in,out,unknown</param>x</paraindent>",
		  "<p style=\"margin-left:4em; margin-right:4em\">x</p>" },
		{ "<color><param>ffff,8000,0000</param>x</color>", "<font color=\"#FF8000\">x</font>" },
		{ "<color><param>not-a-color</param>x</color>", "<font color=\"not-a-color\">x</font>" },
		{ "<fontfamily><param>serif\"ignored</param>x</fontfamily>", "<font face=\"serif\">x</font>" },
		{ "<lang><param>en\"ignored</param>x</lang>", "<span lang=\"en\">x</span>" },
		{ "a  b\nc\n\nd", "a&nbsp; b c<br>d" },
		{ "<nofill>a\n<nofill>b\n</nofill>c\n</nofill>d\ne", "a<br>b<br>c<br>d e" },
		{ "<<&>", "&lt;&amp;&gt;" },
		{ "trailing&", "trailing&amp;" },
		{ "trailing ", "trailing " },
		{ "trailing\n", "trailing" },
		{ "<nofill>trailing\n", "trailing<br>" },
		{ "unfinished<bold", "unfinished" },
		{ "<color><bold>hello</bold>", "<b>hello</b>" },
		{ "<color><param>red</wrong>tail", "tail" },
		{ "<color><param>red", "" }
	}, growth[] = {
		{ "<bold>x</bold>", "<b>x</b>" },
		{ "<nofill>\nx</nofill>", "<br>x" },
		{ "\n\nx", "<br>x" },
		{ "<<x", "&lt;x" },
		{ "<paraindent><param>left,right,in</param>x</paraindent>",
		  "<p style=\"margin-left:4em; margin-right:4em; margin:4em\">x</p>" }
	};
	GString *input = g_string_new ("<");
	GString *expected;
	char *tag = g_strnfill (16 * 1024 * 1024, 'x');
	guint i, j, k;

	for (i = 0; i < G_N_ELEMENTS (cases); i++)
		assert_enriched_output (cases[i].input, strlen (cases[i].input), cases[i].expected, 0);
	assert_enriched_output (nul_tag, sizeof (nul_tag) - 1, "axb<b>c</b>", 0);
	assert_enriched_output (richtext, sizeof (richtext) - 1, "a&lt;b<br>c d", GMIME_FILTER_ENRICHED_IS_RICHTEXT);
	assert_enriched_output ("text<l", 6, "text", GMIME_FILTER_ENRICHED_IS_RICHTEXT);

	g_string_append (input, tag);
	g_string_append (input, "><bold>x</bold>");
	assert_enriched_output (input->str, input->len, "<b>x</b>", 0);
	g_free (tag);

	g_string_truncate (input, 0);
	for (i = 0; i < 600000; i++)
		g_string_append (input, "<unknown>");
	assert_enriched_output (input->str, input->len, "", 0);
	g_string_truncate (input, 0);
	expected = g_string_new (NULL);
	for (i = 0; i < 2048; i++) {
		g_string_append (input, ">&<<x");
		g_string_append (expected, "&gt;&amp;&lt;x");
	}
	assert_enriched_output (input->str, input->len, expected->str, 0);
	for (i = 0; i < G_N_ELEMENTS (growth); i++) {
		for (j = 16; j < 48; j++) {
			g_string_truncate (input, 0);
			g_string_truncate (expected, 0);
			for (k = 0; k < j; k++) {
				g_string_append_c (input, '&');
				g_string_append (expected, "&amp;");
			}
			g_string_append (input, growth[i].input);
			g_string_append (expected, growth[i].expected);
			assert_enriched_output (input->str, input->len, expected->str, 0);
		}
	}
	g_string_free (expected, TRUE);
	g_string_free (input, TRUE);
}

static void assert_gzip_payload (GByteArray *encoded, const guint8 *input, size_t length);

static void
test_gzip (const char *datadir, const char *filename)
{
	char *path = g_build_filename (datadir, filename, NULL);
	const char *what = "GMimeFilterGzip::zip";
	GByteArray *actual, *expected;
	GMimeStream *stream;
	GMimeFilter *filter;
	
	testsuite_check ("%s", what);
	
	actual = g_byte_array_new ();
	stream = g_mime_stream_mem_new_with_byte_array (actual);
	g_mime_stream_mem_set_owner ((GMimeStreamMem *) stream, FALSE);
	
	filter = g_mime_filter_gzip_new (GMIME_FILTER_GZIP_MODE_ZIP, 9);
	g_mime_filter_gzip_set_filename ((GMimeFilterGZip *) filter, filename);
	g_mime_filter_gzip_set_comment ((GMimeFilterGZip *) filter, "This is a comment.");
	
	pump_data_through_filter (filter, path, stream, TRUE, TRUE);
	g_mime_filter_reset (filter);
	g_object_unref (stream);
	g_object_unref (filter);
	expected = read_all_bytes (path, TRUE);
	g_free (path);
	
	assert_gzip_payload (actual, expected->data, expected->len);
	testsuite_check_passed ();
	
	g_byte_array_free (expected, TRUE);
	g_byte_array_free (actual, TRUE);
}

static void
test_gunzip (const char *datadir, const char *filename)
{
	char *name = g_strdup_printf ("%s.gz", filename);
	char *path = g_build_filename (datadir, name, NULL);
	const char *what = "GMimeFilterGzip::unzip";
	GByteArray *actual, *expected;
	GMimeStream *stream;
	GMimeFilter *filter;
	const char *value;
	
	testsuite_check ("%s", what);
	
	actual = g_byte_array_new ();
	stream = g_mime_stream_mem_new_with_byte_array (actual);
	g_mime_stream_mem_set_owner ((GMimeStreamMem *) stream, FALSE);
	
	filter = g_mime_filter_gzip_new (GMIME_FILTER_GZIP_MODE_UNZIP, 9);
	
	pump_data_through_filter (filter, path, stream, FALSE, TRUE);
	g_object_unref (stream);
	g_free (path);
	g_free (name);
	
	path = g_build_filename (datadir, filename, NULL);
	expected = read_all_bytes (path, TRUE);
	g_free (path);
	
	if (actual->len != expected->len) {
		testsuite_check_failed ("%s failed: stream lengths do not match: expected=%u; actual=%u",
					what, expected->len, actual->len);
		goto error;
	}
	
	if (memcmp (actual->data, expected->data, actual->len) != 0) {
		testsuite_check_failed ("%s failed: stream contents do not match", what);
		goto error;
	}
	
	value = g_mime_filter_gzip_get_filename ((GMimeFilterGZip *) filter);
	if (!value || strcmp (value, filename) != 0) {
		testsuite_check_failed ("%s failed: filename does not match: %s", what, value);
		goto error;
	}
	
	value = g_mime_filter_gzip_get_comment ((GMimeFilterGZip *) filter);
	if (!value || strcmp (value, "This is a comment.") != 0) {
		testsuite_check_failed ("%s failed: comment does not match: %s", what, value);
		goto error;
	}
	
	testsuite_check_passed ();
	
error:
	
	g_byte_array_free (expected, TRUE);
	g_byte_array_free (actual, TRUE);
	
	g_mime_filter_reset (filter);
	g_object_unref (filter);
}

static void
collect_filter_output (GMimeFilter *filter, const guint8 *input, size_t length,
		       gboolean complete, GByteArray *result)
{
	size_t outlen, prespace;
	char *buffer = g_malloc (MAX (length, 1)), *out;

	if (length)
		memcpy (buffer, input, length);
	if (complete)
		g_mime_filter_complete (filter, buffer, length, 0, &out, &outlen, &prespace);
	else
		g_mime_filter_filter (filter, buffer, length, 0, &out, &outlen, &prespace);
	if (outlen)
		g_byte_array_append (result, (const guint8 *) out, outlen);
	g_free (buffer);
}

static void
test_enriched_lifecycle (void)
{
	static const guint8 pending[] = "<nofill>pending<bo", input[] = "a\nb<lt>c<nl>d";
	GByteArray *actual = g_byte_array_new ();
	GMimeFilter *filter, *copy;
	guint flags;

	testsuite_check ("Enriched reset and copy discard pending tags and nofill state");
	for (flags = 0; flags <= GMIME_FILTER_ENRICHED_IS_RICHTEXT; flags++) {
		const char *expected = flags ? "a b&lt;c<br>d" : "a bcd";

		filter = g_mime_filter_enriched_new (flags);
		g_byte_array_set_size (actual, 0);
		collect_filter_output (filter, pending, sizeof (pending) - 1, FALSE, actual);
		g_assert_cmpmem (actual->data, actual->len, "pending", 7);
		copy = g_mime_filter_copy (filter);
		g_byte_array_set_size (actual, 0);
		collect_filter_output (copy, input, sizeof (input) - 1, TRUE, actual);
		g_assert_cmpmem (actual->data, actual->len, expected, strlen (expected));
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		collect_filter_output (filter, input, sizeof (input) - 1, TRUE, actual);
		g_assert_cmpmem (actual->data, actual->len, expected, strlen (expected));
		g_object_unref (copy);
		g_object_unref (filter);
	}
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
assert_gzip_payload (GByteArray *encoded, const guint8 *input, size_t length)
{
	guint8 *decoded = g_malloc (length + 1);
	z_stream stream = { 0 };
	int status;

	g_assert_cmpint (inflateInit2 (&stream, MAX_WBITS + 16), ==, Z_OK);
	stream.next_in = encoded->data;
	stream.avail_in = encoded->len;
	stream.next_out = decoded;
	stream.avail_out = length + 1;
	status = inflate (&stream, Z_FINISH);
	if (status != Z_STREAM_END)
		g_test_message ("Gzip decoding: input=%zu, encoded=%u, consumed=%lu, decoded=%lu, error=%s",
				length, encoded->len, stream.total_in, stream.total_out, stream.msg ? stream.msg : "none");
	g_assert_cmpint (status, ==, Z_STREAM_END);
	g_assert_cmpuint (stream.total_in, ==, encoded->len);
	g_assert_cmpuint (stream.total_out, ==, length);
	g_assert_cmpmem (decoded, length, input, length);
	g_assert_cmpint (inflateEnd (&stream), ==, Z_OK);
	g_free (decoded);
}

static GByteArray *
gzip_with_optional_headers (const guint8 *input, size_t length)
{
	unsigned char extra[] = { 'G', 'M', 4, 0, 1, 2, 3, 4 };
	unsigned char filename[] = "streamed.txt", comment[] = "Split gzip header fields";
	GByteArray *encoded = g_byte_array_new ();
	gz_header header = { 0 };
	z_stream stream = { 0 };

	g_assert_cmpint (deflateInit2 (&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
				     MAX_WBITS + 16, MAX_MEM_LEVEL, Z_DEFAULT_STRATEGY), ==, Z_OK);
	header.extra = extra;
	header.extra_len = sizeof (extra);
	header.name = filename;
	header.comment = comment;
	header.hcrc = 1;
	g_assert_cmpint (deflateSetHeader (&stream, &header), ==, Z_OK);
	g_byte_array_set_size (encoded, compressBound (length) + 256);
	stream.next_in = (Bytef *) input;
	stream.avail_in = length;
	stream.next_out = encoded->data;
	stream.avail_out = encoded->len;
	g_assert_cmpint (deflate (&stream, Z_FINISH), ==, Z_STREAM_END);
	g_byte_array_set_size (encoded, stream.total_out);
	g_assert_cmpint (deflateEnd (&stream), ==, Z_OK);

	return encoded;
}

static void
test_gzip_streaming (void)
{
	static const int levels[] = { Z_NO_COMPRESSION, Z_BEST_SPEED, Z_BEST_COMPRESSION };
	static const size_t lengths[] = { 0, 1, 1012, 65536 };
	static const size_t chunks[] = { 1, 257, 65536 };
	GByteArray *encoded = g_byte_array_new (), *actual = g_byte_array_new (), *reference;
	GRand *random = g_rand_new_with_seed (42);
	guint8 *input = g_malloc (65536);
	GMimeFilter *filter, *copy;
	size_t offset, n;
	guint i, j, k, final;

	for (i = 0; i < 65536; i++)
		input[i] = i < 32768 ? g_rand_int_range (random, 0, 256) : 'A';
	g_rand_free (random);

	testsuite_check ("Gzip finalization, reset, and independent zlib decoding");
	for (i = 0; i < G_N_ELEMENTS (levels); i++) {
		filter = g_mime_filter_gzip_new (GMIME_FILTER_GZIP_MODE_ZIP, levels[i]);
		g_assert_nonnull (filter);
		for (j = 0; j < G_N_ELEMENTS (lengths); j++) {
			for (k = 0; k < G_N_ELEMENTS (chunks); k++) {
				for (final = 0; final < 2; final++) {
					g_mime_filter_reset (filter);
					g_byte_array_set_size (encoded, 0);
					for (offset = 0; offset < lengths[j]; offset += n) {
						n = MIN (chunks[k], lengths[j] - offset);
						collect_filter_output (filter, input + offset, n,
								       final && offset + n == lengths[j], encoded);
					}
					collect_filter_output (filter, input, 0, TRUE, encoded);
					assert_gzip_payload (encoded, input, lengths[j]);
					n = encoded->len;
					collect_filter_output (filter, input, 0, TRUE, encoded);
					collect_filter_output (filter, input, 1, FALSE, encoded);
					g_assert_cmpuint (encoded->len, ==, n);
				}
			}
		}
		copy = g_mime_filter_copy (filter);
		g_byte_array_set_size (encoded, 0);
		collect_filter_output (copy, input, 65536, TRUE, encoded);
		assert_gzip_payload (encoded, input, 65536);
		g_object_unref (copy);
		g_object_unref (filter);
	}
	g_assert_null (g_mime_filter_gzip_new (GMIME_FILTER_GZIP_MODE_ZIP, 10));
	testsuite_check_passed ();

	testsuite_check ("Gunzip optional headers, streaming, and reset");
	reference = gzip_with_optional_headers (input, 65536);
	filter = g_mime_filter_gzip_new (GMIME_FILTER_GZIP_MODE_UNZIP, 0);
	for (k = 0; k < G_N_ELEMENTS (chunks); k++) {
		for (final = 0; final < 2; final++) {
			g_mime_filter_reset (filter);
			g_assert_null (g_mime_filter_gzip_get_filename (GMIME_FILTER_GZIP (filter)));
			g_assert_null (g_mime_filter_gzip_get_comment (GMIME_FILTER_GZIP (filter)));
			g_byte_array_set_size (actual, 0);
			for (offset = 0; offset < reference->len; offset += n) {
				n = MIN (chunks[k], reference->len - offset);
				collect_filter_output (filter, reference->data + offset, n,
						       final && offset + n == reference->len, actual);
			}
			collect_filter_output (filter, input, 0, TRUE, actual);
			g_assert_cmpmem (actual->data, actual->len, input, 65536);
			g_assert_cmpstr (g_mime_filter_gzip_get_filename (GMIME_FILTER_GZIP (filter)), ==, "streamed.txt");
			g_assert_cmpstr (g_mime_filter_gzip_get_comment (GMIME_FILTER_GZIP (filter)), ==, "Split gzip header fields");
		}
	}
	copy = g_mime_filter_copy (filter);
	g_byte_array_set_size (actual, 0);
	collect_filter_output (copy, reference->data, reference->len, TRUE, actual);
	g_assert_cmpmem (actual->data, actual->len, input, 65536);
	g_object_unref (copy);
	for (i = 0; i < 3; i++) {
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		reference->data[i] ^= 0xff;
		collect_filter_output (filter, reference->data, 9, FALSE, actual);
		collect_filter_output (filter, reference->data + 9, reference->len - 9, TRUE, actual);
		g_assert_cmpuint (actual->len, ==, 0);
		reference->data[i] ^= 0xff;
		g_mime_filter_reset (filter);
		collect_filter_output (filter, reference->data, reference->len, TRUE, actual);
		g_assert_cmpmem (actual->data, actual->len, input, 65536);
	}
	g_object_unref (filter);
	g_byte_array_unref (reference);
	g_byte_array_unref (encoded);
	g_byte_array_unref (actual);
	g_free (input);
	testsuite_check_passed ();
}

static void
test_smtp_data (const char *datadir, const char *input, const char *output)
{
	const char *what = "GMimeFilterSmtpData";
	GByteArray *expected, *actual;
	GMimeStream *stream;
	GMimeFilter *filter;
	char *path;
	
	testsuite_check ("%s", what);
	
	actual = g_byte_array_new ();
	stream = g_mime_stream_mem_new_with_byte_array (actual);
	g_mime_stream_mem_set_owner ((GMimeStreamMem *) stream, FALSE);
	
	filter = g_mime_filter_smtp_data_new ();
	
	path = g_build_filename (datadir, input, NULL);
	pump_data_through_filter (filter, path, stream, TRUE, TRUE);
	g_mime_filter_reset (filter);
	g_object_unref (stream);
	g_object_unref (filter);
	g_free (path);
	
	path = g_build_filename (datadir, output, NULL);
	expected = read_all_bytes (path, TRUE);
	g_free (path);
	
	if (actual->len != expected->len) {
		testsuite_check_failed ("%s failed: stream lengths do not match: expected=%u; actual=%u",
					what, expected->len, actual->len);
		goto error;
	}
	
	if (memcmp (actual->data, expected->data, actual->len) != 0) {
		testsuite_check_failed ("%s failed: stream contents do not match", what);
		goto error;
	}
	
	testsuite_check_passed ();
	
error:
	
	g_byte_array_free (expected, TRUE);
	g_byte_array_free (actual, TRUE);
}

static void
test_windows (const char *datadir, const char *filename, const char *claimed, const char *expected)
{
	const char *what = "GMimeFilterWindows";
	GMimeStream *stream;
	GMimeFilter *filter;
	const char *actual;
	char *path;
	
	testsuite_check ("%s", what);
	
	filter = g_mime_filter_windows_new (claimed);
	
	stream = g_mime_stream_null_new ();
	path = g_build_filename (datadir, filename, NULL);
	pump_data_through_filter (filter, path, stream, TRUE, TRUE);
	g_object_unref (stream);
	g_free (path);
	
	actual = g_mime_filter_windows_real_charset ((GMimeFilterWindows *) filter);
	
	if (strcmp (expected, actual) != 0) {
		testsuite_check_failed ("%s failed: charsets do not match: expected=%s; actual=%s",
					what, expected, actual);
		goto error;
	}
	
	if (!g_mime_filter_windows_is_windows_charset ((GMimeFilterWindows *) filter)) {
		testsuite_check_failed ("%s failed: is_windows_charset returned FALSE", what);
		goto error;
	}
	
	testsuite_check_passed ();
	
error:
	
	g_mime_filter_reset (filter);
	g_object_unref (filter);
}

static gboolean
filter_chunk (GMimeFilter *filter, const guint8 *input, size_t length, gboolean complete, GByteArray *result)
{
	size_t outlen, outprespace;
	char *buffer, *output;
	guint8 preload[16];
	gboolean passthrough;
	GMimeFilterPrivate *priv = _g_mime_filter_get_private (filter);
	size_t backedup = priv->backlen;
	size_t i;

	g_assert_cmpuint (backedup, <=, sizeof (preload));
	if (backedup)
		memcpy (preload, priv->backbuf, backedup);
	buffer = g_malloc (length + 32);
	memset (buffer, 'Z', length + 32);
	if (length)
		memcpy (buffer + 16, input, length);
	if (complete)
		g_mime_filter_complete (filter, buffer + 16, length, 16, &output, &outlen, &outprespace);
	else
		g_mime_filter_filter (filter, buffer + 16, length, 16, &output, &outlen, &outprespace);
	if (outlen)
		g_byte_array_append (result, (const guint8 *) output, outlen);
	if (length)
		g_assert_cmpint (memcmp (buffer + 16, input, length), ==, 0);
	passthrough = output == buffer + 16 - backedup;
	if (passthrough) {
		g_assert_cmpuint (outlen, <=, length + backedup);
		g_assert_cmpuint (outprespace, ==, 16 - backedup);
	} else {
		g_assert_true (output == priv->outbuf);
		g_assert_cmpuint (outprespace, ==, priv->outpre);
	}
	for (i = 0; i < 16; i++) {
		if (i < 16 - backedup)
			g_assert_cmpint (buffer[i], ==, 'Z');
		g_assert_cmpint (buffer[length + 16 + i], ==, 'Z');
	}
	/* The filter framework may preload saved input into the caller's prespace. */
	if (backedup)
		g_assert_cmpint (memcmp (buffer + 16 - backedup, preload, backedup), ==, 0);
	g_free (buffer);
	return passthrough;
}

static void
strip_chunk (GMimeFilter *filter, const guint8 *input, size_t length, gboolean complete, GByteArray *result)
{
	gboolean passthrough = filter_chunk (filter, input, length, complete, result);

	g_assert_cmpint (passthrough, ==, length == 0);
}

static GByteArray *
strip_expected (const guint8 *input, size_t length)
{
	GByteArray *expected = g_byte_array_new ();
	size_t i = 0, start;

	while (i < length) {
		start = i;
		if (input[i] == ' ' || input[i] == '\t') {
			do {
				i++;
			} while (i < length && (input[i] == ' ' || input[i] == '\t'));
			if (i < length && input[i] != '\r' && input[i] != '\n')
				g_byte_array_append (expected, input + start, i - start);
		} else {
			g_byte_array_append (expected, input + i++, 1);
		}
	}
	return expected;
}

static void
check_filter_result (GByteArray *actual, GByteArray *expected)
{
	g_assert_cmpuint (actual->len, ==, expected->len);
	if (expected->len)
		g_assert_cmpint (memcmp (actual->data, expected->data, expected->len), ==, 0);
}

static void
check_strip_splits (const guint8 *input, size_t length)
{
	GByteArray *expected = strip_expected (input, length);
	GByteArray *actual = g_byte_array_new ();
	GMimeFilter *filter = g_mime_filter_strip_new ();
	size_t split;
	guint mode;

	for (split = 0; split <= length; split++) {
		for (mode = 0; mode < 2; mode++) {
			g_mime_filter_reset (filter);
			g_byte_array_set_size (actual, 0);
			strip_chunk (filter, input, split, FALSE, actual);
			strip_chunk (filter, input, 0, FALSE, actual);
			strip_chunk (filter, input + split, length - split, mode == 0, actual);
			if (mode)
				strip_chunk (filter, input, 0, TRUE, actual);
			check_filter_result (actual, expected);
		}
	}
	g_object_unref (filter);
	g_byte_array_unref (expected);
	g_byte_array_unref (actual);
}

static void
test_strip_streaming (void)
{
	static const guint8 alphabet[] = { ' ', '\t', '\r', '\n', 'a', 0, 255 };
	static const guint8 special[] = " \t\v\f\302\240\342\200\203 \tb \r\n\t \377 \t";
	guint8 input[256];
	guint count = 1, code, value, i, length;

	testsuite_check ("GMimeFilterStrip streaming, final buffers and byte classification");
	for (length = 0; length <= 4; length++) {
		for (code = 0; code < count; code++) {
			value = code;
			for (i = 0; i < length; i++) {
				input[i] = alphabet[value % G_N_ELEMENTS (alphabet)];
				value /= G_N_ELEMENTS (alphabet);
			}
			check_strip_splits (input, length);
		}
		count *= G_N_ELEMENTS (alphabet);
	}
	for (i = 0; i < sizeof (input); i++)
		input[i] = i;
	check_strip_splits (input, sizeof (input));
	check_strip_splits (special, sizeof (special) - 1);
	testsuite_check_passed ();
}

static void
test_strip_long_runs (void)
{
	static const size_t sizes[] = { 1, 2, 3, 63, 64, 65, 254, 255, 256, 257, 4095, 4096 };
	GByteArray *input = g_byte_array_new ();
	GByteArray *actual = g_byte_array_new ();
	GByteArray *expected;
	GMimeFilter *filter = g_mime_filter_strip_new ();
	guint8 c;
	size_t i, j, n, offset;

	testsuite_check ("GMimeFilterStrip packed whitespace runs and output expansion");
	for (i = 0; i < 66000; i++) {
		c = ' ';
		g_byte_array_append (input, &c, 1);
	}
	for (i = 0; i < 66000; i++) {
		c = '\t';
		g_byte_array_append (input, &c, 1);
	}
	for (i = 0; i < 8193; i++) {
		c = i % 2 ? ' ' : '\t';
		g_byte_array_append (input, &c, 1);
	}
	g_byte_array_append (input, (const guint8 *) "text \t\r \t\nlast \t", 16);
	expected = strip_expected (input->data, input->len);
	for (i = 0; i < G_N_ELEMENTS (sizes); i++) {
		for (j = 0; j < 2; j++) {
			g_mime_filter_reset (filter);
			g_byte_array_set_size (actual, 0);
			offset = 0;
			while (offset < input->len) {
				n = MIN (sizes[i], input->len - offset);
				strip_chunk (filter, input->data + offset, n, j == 0 && offset + n == input->len, actual);
				offset += n;
			}
			if (j)
				strip_chunk (filter, input->data, 0, TRUE, actual);
			check_filter_result (actual, expected);
		}
	}
	g_object_unref (filter);
	g_byte_array_unref (expected);
	g_byte_array_unref (actual);
	g_byte_array_unref (input);
	testsuite_check_passed ();
}

static void
test_strip_lifecycle (void)
{
	GMimeFilter *filter = g_mime_filter_strip_new ();
	GMimeFilter *copy;
	GByteArray *actual = g_byte_array_new ();

	testsuite_check ("GMimeFilterStrip reset, copy and completion state");
	strip_chunk (filter, (const guint8 *) "a \t", 3, FALSE, actual);
	g_assert_cmpuint (actual->len, ==, 1);
	copy = g_mime_filter_copy (filter);
	g_assert_true (GMIME_IS_FILTER_STRIP (copy));
	g_byte_array_set_size (actual, 0);
	strip_chunk (copy, (const guint8 *) "b", 1, TRUE, actual);
	g_assert_cmpuint (actual->len, ==, 1);
	g_assert_cmpint (actual->data[0], ==, 'b');
	g_byte_array_set_size (actual, 0);
	strip_chunk (filter, (const guint8 *) "b \t", 3, TRUE, actual);
	g_assert_cmpuint (actual->len, ==, 3);
	g_assert_cmpint (memcmp (actual->data, " \tb", 3), ==, 0);
	g_byte_array_set_size (actual, 0);
	strip_chunk (filter, (const guint8 *) "c", 1, TRUE, actual);
	g_assert_cmpuint (actual->len, ==, 1);
	g_assert_cmpint (actual->data[0], ==, 'c');
	g_byte_array_set_size (actual, 0);
	strip_chunk (filter, (const guint8 *) " \t", 2, FALSE, actual);
	g_mime_filter_reset (filter);
	strip_chunk (filter, (const guint8 *) "d", 1, TRUE, actual);
	g_assert_cmpuint (actual->len, ==, 1);
	g_assert_cmpint (actual->data[0], ==, 'd');
	g_byte_array_set_size (actual, 0);
	strip_chunk (filter, (const guint8 *) " \t", 2, FALSE, actual);
	strip_chunk (filter, (const guint8 *) "", 0, TRUE, actual);
	strip_chunk (filter, (const guint8 *) "e", 1, TRUE, actual);
	g_assert_cmpuint (actual->len, ==, 1);
	g_assert_cmpint (actual->data[0], ==, 'e');
	g_byte_array_unref (actual);
	g_object_unref (copy);
	g_object_unref (filter);
	testsuite_check_passed ();
}

static void
test_strip_streams (void)
{
	static const char input[] = "foo \tbar\t\r\nbaz \t";
	static const char expected[] = "foo \tbar\r\nbaz";
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *actual;
	char buffer[3];
	ssize_t n;
	size_t offset;

	testsuite_check ("GMimeFilterStrip filtered stream reads and writes");
	memory = g_mime_stream_mem_new ();
	filtered = g_mime_stream_filter_new (memory);
	filter = g_mime_filter_strip_new ();
	g_mime_stream_filter_add (filtered, filter);
	g_object_unref (filter);
	for (offset = 0; offset < sizeof (input) - 1; offset++)
		g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input + offset, 1, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
	actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
	g_assert_cmpuint (actual->len, ==, sizeof (expected) - 1);
	g_assert_cmpint (memcmp (actual->data, expected, actual->len), ==, 0);
	g_object_unref (filtered);
	g_object_unref (memory);
	memory = g_mime_stream_mem_new_with_buffer (input, sizeof (input) - 1, NULL);
	filtered = g_mime_stream_filter_new (memory);
	filter = g_mime_filter_strip_new ();
	g_mime_stream_filter_add (filtered, filter);
	g_object_unref (filter);
	actual = g_byte_array_new ();
	while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
		g_byte_array_append (actual, (const guint8 *) buffer, n);
	g_assert_cmpint (n, ==, 0);
	g_assert_cmpuint (actual->len, ==, sizeof (expected) - 1);
	g_assert_cmpint (memcmp (actual->data, expected, actual->len), ==, 0);
	g_byte_array_unref (actual);
	g_object_unref (filtered);
	g_object_unref (memory);
	testsuite_check_passed ();
}

static GMimeFilter *
newline_filter_new (gboolean to_dos, gboolean ensure_newline)
{
	return to_dos ? g_mime_filter_unix2dos_new (ensure_newline) : g_mime_filter_dos2unix_new (ensure_newline);
}

static GByteArray *
newline_expected (const guint8 *input, size_t length, gboolean to_dos, gboolean ensure_newline)
{
	GByteArray *expected = g_byte_array_new ();
	guint8 c, cr = '\r', lf = '\n';
	size_t i;

	/* Whole-buffer lookahead is independent of the filters' streaming state. */
	for (i = 0; i < length; i++) {
		c = input[i];
		if (to_dos) {
			if (c == '\n' && (i == 0 || input[i - 1] != '\r'))
				g_byte_array_append (expected, &cr, 1);
		} else if (c == '\r') {
			if (i + 1 < length && input[i + 1] == '\n')
				continue;
			if (ensure_newline && i + 1 == length)
				c = '\n';
		}
		g_byte_array_append (expected, &c, 1);
	}
	if (ensure_newline && (!expected->len || expected->data[expected->len - 1] != '\n')) {
		if (to_dos && (!expected->len || expected->data[expected->len - 1] != '\r'))
			g_byte_array_append (expected, &cr, 1);
		g_byte_array_append (expected, &lf, 1);
	}
	return expected;
}

static void
check_newline_splits (const guint8 *input, size_t length)
{
	GByteArray *expected, *actual = g_byte_array_new ();
	GMimeFilter *filter;
	size_t split;
	guint to_dos, ensure, mode;

	for (to_dos = 0; to_dos < 2; to_dos++) {
		for (ensure = 0; ensure < 2; ensure++) {
			filter = newline_filter_new (to_dos, ensure);
			expected = newline_expected (input, length, to_dos, ensure);
			for (split = 0; split <= length; split++) {
				for (mode = 0; mode < 2; mode++) {
					g_mime_filter_reset (filter);
					g_byte_array_set_size (actual, 0);
					filter_chunk (filter, input, split, FALSE, actual);
					filter_chunk (filter, input, 0, FALSE, actual);
					filter_chunk (filter, input + split, length - split, mode == 0, actual);
					if (mode)
						filter_chunk (filter, input, 0, TRUE, actual);
					check_filter_result (actual, expected);
					filter_chunk (filter, input, 0, TRUE, actual);
					filter_chunk (filter, input, 0, TRUE, actual);
					check_filter_result (actual, expected);
				}
			}
			g_byte_array_unref (expected);
			g_object_unref (filter);
		}
	}
	g_byte_array_unref (actual);
}

static void
test_newline_streaming (void)
{
	static const guint8 alphabet[] = { '\r', '\n', 'a', 0, 255 };
	guint8 input[256];
	guint count = 1, code, value, length, i;

	testsuite_check ("Newline filters split CRLF, trailing CR and repeated completion");
	for (length = 0; length <= 4; length++) {
		for (code = 0; code < count; code++) {
			value = code;
			for (i = 0; i < length; i++) {
				input[i] = alphabet[value % G_N_ELEMENTS (alphabet)];
				value /= G_N_ELEMENTS (alphabet);
			}
			check_newline_splits (input, length);
		}
		count *= G_N_ELEMENTS (alphabet);
	}
	for (i = 0; i < sizeof (input); i++)
		input[i] = i;
	check_newline_splits (input, sizeof (input));
	testsuite_check_passed ();
}

static void
test_newline_long_runs (void)
{
	static const size_t sizes[] = { 1, 2, 3, 63, 64, 255, 256, 4095, 4096, 4097 };
	guint8 input[16385];
	GByteArray *actual = g_byte_array_new (), *expected;
	GMimeFilter *filter;
	size_t i, offset, n;
	guint to_dos, ensure, mode;

	testsuite_check ("Newline filters long CR/LF runs and output expansion");
	memset (input, '\n', 8193);
	memset (input + 8193, '\r', sizeof (input) - 8193);
	for (to_dos = 0; to_dos < 2; to_dos++) {
		for (ensure = 0; ensure < 2; ensure++) {
			filter = newline_filter_new (to_dos, ensure);
			expected = newline_expected (input, sizeof (input), to_dos, ensure);
			for (i = 0; i < G_N_ELEMENTS (sizes); i++) {
				for (mode = 0; mode < 2; mode++) {
					g_mime_filter_reset (filter);
					g_byte_array_set_size (actual, 0);
					for (offset = 0; offset < sizeof (input); offset += n) {
						n = MIN (sizes[i], sizeof (input) - offset);
						filter_chunk (filter, input + offset, n,
							      mode == 0 && offset + n == sizeof (input), actual);
					}
					if (mode)
						filter_chunk (filter, input, 0, TRUE, actual);
					filter_chunk (filter, input, 0, TRUE, actual);
					check_filter_result (actual, expected);
				}
			}
			g_byte_array_unref (expected);
			g_object_unref (filter);
		}
	}
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_newline_lifecycle (void)
{
	GByteArray *actual = g_byte_array_new (), *expected;
	GMimeFilter *filter, *copy;
	guint to_dos, ensure;

	testsuite_check ("Newline filters fresh copies, reset and reuse after completion");
	for (to_dos = 0; to_dos < 2; to_dos++) {
		for (ensure = 0; ensure < 2; ensure++) {
			filter = newline_filter_new (to_dos, ensure);
			g_byte_array_set_size (actual, 0);
			filter_chunk (filter, (const guint8 *) "\r", 1, FALSE, actual);
			copy = g_mime_filter_copy (filter);
			g_assert_true (G_OBJECT_TYPE (copy) == G_OBJECT_TYPE (filter));
			g_byte_array_set_size (actual, 0);
			filter_chunk (copy, (const guint8 *) "\n", 1, TRUE, actual);
			expected = newline_expected ((const guint8 *) "\n", 1, to_dos, ensure);
			check_filter_result (actual, expected);
			g_byte_array_unref (expected);
			g_byte_array_set_size (actual, 0);
			filter_chunk (copy, (const guint8 *) "q", 1, TRUE, actual);
			expected = newline_expected ((const guint8 *) "q", 1, to_dos, ensure);
			check_filter_result (actual, expected);
			g_byte_array_unref (expected);
			g_object_unref (copy);
			g_byte_array_set_size (actual, 0);
			filter_chunk (filter, (const guint8 *) "\n", 1, TRUE, actual);
			g_assert_cmpuint (actual->len, ==, 1);
			g_assert_cmpint (actual->data[0], ==, '\n');
			filter_chunk (filter, (const guint8 *) "\r", 1, FALSE, actual);
			g_mime_filter_reset (filter);
			g_byte_array_set_size (actual, 0);
			filter_chunk (filter, (const guint8 *) "\n", 1, TRUE, actual);
			expected = newline_expected ((const guint8 *) "\n", 1, to_dos, ensure);
			check_filter_result (actual, expected);
			g_byte_array_unref (expected);
			g_mime_filter_reset (filter);
			g_byte_array_set_size (actual, 0);
			filter_chunk (filter, (const guint8 *) "\r", 1, TRUE, actual);
			expected = newline_expected ((const guint8 *) "\r", 1, to_dos, ensure);
			check_filter_result (actual, expected);
			g_byte_array_unref (expected);
			g_byte_array_set_size (actual, 0);
			filter_chunk (filter, (const guint8 *) "q", 1, TRUE, actual);
			expected = newline_expected ((const guint8 *) "q", 1, to_dos, ensure);
			check_filter_result (actual, expected);
			g_byte_array_unref (expected);
			g_object_unref (filter);
		}
	}
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_newline_streams (void)
{
	static const char input[] = "a\r\nb\rc\n\r\r\n\0\377last\r";
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *actual, *expected;
	char buffer[3];
	ssize_t n;
	size_t offset;
	guint to_dos, ensure;

	testsuite_check ("Newline filters binary stream reads, writes and repeated flush");
	for (to_dos = 0; to_dos < 2; to_dos++) {
		for (ensure = 0; ensure < 2; ensure++) {
			expected = newline_expected ((const guint8 *) input, sizeof (input) - 1, to_dos, ensure);
			memory = g_mime_stream_mem_new ();
			filtered = g_mime_stream_filter_new (memory);
			filter = newline_filter_new (to_dos, ensure);
			g_mime_stream_filter_add (filtered, filter);
			g_object_unref (filter);
			for (offset = 0; offset < sizeof (input) - 1; offset++)
				g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input + offset, 1, NULL, NULL), ==, 1);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
			check_filter_result (actual, expected);
			g_object_unref (filtered);
			g_object_unref (memory);
			memory = g_mime_stream_mem_new_with_buffer (input, sizeof (input) - 1, NULL);
			filtered = g_mime_stream_filter_new (memory);
			filter = newline_filter_new (to_dos, ensure);
			g_mime_stream_filter_add (filtered, filter);
			g_object_unref (filter);
			actual = g_byte_array_new ();
			while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
				g_byte_array_append (actual, (const guint8 *) buffer, n);
			g_assert_cmpint (n, ==, 0);
			check_filter_result (actual, expected);
			g_assert_cmpint (g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL), ==, 0);
			g_byte_array_unref (actual);
			g_byte_array_unref (expected);
			g_object_unref (filtered);
			g_object_unref (memory);
		}
	}
	testsuite_check_passed ();
}

static GByteArray *
from_expected (const guint8 *input, size_t length, GMimeFilterFromMode mode)
{
	GByteArray *expected = g_byte_array_new ();
	size_t i;

	for (i = 0; i < length; i++) {
		if ((i == 0 || input[i - 1] == '\n') && length - i >= 5 &&
		    memcmp (input + i, "From ", 5) == 0) {
			if (mode == GMIME_FILTER_FROM_MODE_ARMOR) {
				g_byte_array_append (expected, (const guint8 *) "=46", 3);
				continue;
			}
			g_byte_array_append (expected, (const guint8 *) ">", 1);
		}
		g_byte_array_append (expected, input + i, 1);
	}
	return expected;
}

static void
check_from_splits (const guint8 *input, size_t length)
{
	GByteArray *actual = g_byte_array_new (), *expected;
	GMimeFilter *filter;
	size_t split;
	guint mode, final;

	for (mode = 0; mode < 2; mode++) {
		filter = g_mime_filter_from_new (mode);
		expected = from_expected (input, length, mode);
		for (split = 0; split <= length; split++) {
			for (final = 0; final < 2; final++) {
				GMimeFilterPrivate *priv;

				g_mime_filter_reset (filter);
				g_byte_array_set_size (actual, 0);
				filter_chunk (filter, input, split, FALSE, actual);
				filter_chunk (filter, input, 0, FALSE, actual);
				filter_chunk (filter, input + split, length - split, final, actual);
				if (!final)
					filter_chunk (filter, input, 0, TRUE, actual);
				check_filter_result (actual, expected);
				filter_chunk (filter, input, 0, TRUE, actual);
				check_filter_result (actual, expected);
				priv = _g_mime_filter_get_private (filter);

				g_assert_cmpuint (priv->backlen, ==, 0);
			}
		}
		g_byte_array_unref (expected);
		g_object_unref (filter);
	}
	g_byte_array_unref (actual);
}

static void
test_from_streaming (void)
{
	static const guint8 alphabet[] = { 'F', 'r', 'o', 'm', ' ', '\n', 'x' };
	static const char *cases[] = {
		"From ", "From\n", "From\t", "From\r", "From \nFro",
		"From From \nFrom \nFr", "xFrom \nFrom ", "\rFrom \nFrom ",
		">From \n>>From ", "from \nfRom \nFROM ", "From \rFrom \r\nFrom "
	};
	static const guint8 binary[] = "From \0From \nF\0\nFrom \377\nFro";
	guint8 input[256];
	guint count = 1, code, value, length, i;

	testsuite_check ("From filters partial prefixes, final buffers and byte classification");
	for (length = 0; length <= 4; length++) {
		for (code = 0; code < count; code++) {
			value = code;
			for (i = 0; i < length; i++) {
				input[i] = alphabet[value % G_N_ELEMENTS (alphabet)];
				value /= G_N_ELEMENTS (alphabet);
			}
			check_from_splits (input, length);
		}
		count *= G_N_ELEMENTS (alphabet);
	}
	for (i = 0; i < G_N_ELEMENTS (cases); i++)
		check_from_splits ((const guint8 *) cases[i], strlen (cases[i]));
	for (i = 0; i < sizeof (input); i++)
		input[i] = i;
	check_from_splits (input, sizeof (input));
	check_from_splits (binary, sizeof (binary) - 1);
	testsuite_check_passed ();
}

static void
test_from_lifecycle (void)
{
	GMimeFilterFrom *from;
	GByteArray *actual = g_byte_array_new (), *expected;
	GMimeFilter *filter, *copy;
	guint mode;

	testsuite_check ("From filters immediate mismatches, fresh copies, reset and reuse");
	for (mode = 0; mode < 2; mode++) {
		GMimeFilterPrivate *filter_priv;

		filter = g_mime_filter_from_new (mode);
		g_byte_array_set_size (actual, 0);
		g_assert_true (filter_chunk (filter, (const guint8 *) "Fx", 2, FALSE, actual));
		g_assert_cmpuint (actual->len, ==, 2);
		g_assert_cmpint (memcmp (actual->data, "Fx", 2), ==, 0);
		filter_priv = _g_mime_filter_get_private (filter);

		g_assert_cmpuint (filter_priv->backlen, ==, 0);
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		filter_chunk (filter, (const guint8 *) "Fr", 2, FALSE, actual);
		g_assert_cmpuint (actual->len, ==, 0);
		g_assert_cmpuint (filter_priv->backlen, ==, 2);
		copy = g_mime_filter_copy (filter);
		g_assert_true (GMIME_IS_FILTER_FROM (copy));
		filter_chunk (copy, (const guint8 *) "From ", 5, TRUE, actual);
		expected = from_expected ((const guint8 *) "From ", 5, mode);
		check_filter_result (actual, expected);
		g_byte_array_set_size (actual, 0);
		filter_chunk (filter, (const guint8 *) "om ", 3, TRUE, actual);
		check_filter_result (actual, expected);
		g_byte_array_unref (expected);
		g_object_unref (copy);
		g_byte_array_set_size (actual, 0);
		filter_chunk (filter, (const guint8 *) "From ", 5, TRUE, actual);
		g_assert_cmpuint (actual->len, ==, 5);
		g_assert_cmpint (memcmp (actual->data, "From ", 5), ==, 0);
		copy = g_mime_filter_copy (filter);
		g_byte_array_set_size (actual, 0);
		filter_chunk (copy, (const guint8 *) "From ", 5, TRUE, actual);
		expected = from_expected ((const guint8 *) "From ", 5, mode);
		check_filter_result (actual, expected);
		g_byte_array_unref (expected);
		g_object_unref (copy);
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		filter_chunk (filter, (const guint8 *) "Fr", 2, FALSE, actual);
		g_mime_filter_reset (filter);
		filter_chunk (filter, (const guint8 *) "om ", 3, TRUE, actual);
		g_assert_cmpuint (actual->len, ==, 3);
		g_assert_cmpint (memcmp (actual->data, "om ", 3), ==, 0);
		g_object_unref (filter);
	}
	filter = g_mime_filter_from_new ((GMimeFilterFromMode) -1);
	from = GMIME_FILTER_FROM (filter);

	g_assert_cmpint (from->mode, ==, GMIME_FILTER_FROM_MODE_ESCAPE);
	g_byte_array_set_size (actual, 0);
	filter_chunk (filter, (const guint8 *) "From ", 5, TRUE, actual);
	expected = from_expected ((const guint8 *) "From ", 5, GMIME_FILTER_FROM_MODE_ESCAPE);
	check_filter_result (actual, expected);
	g_byte_array_unref (expected);
	g_object_unref (filter);
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_from_prespace (void)
{
	static const char *suffixes[] = { "om ", "x", "" };
	GByteArray *actual = g_byte_array_new (), *expected;
	GMimeFilter *filter;
	size_t i, length, outlen, outprespace;
	char buffer[32], *output, combined[8];
	guint mode, suffix;

	testsuite_check ("From filters backed-up input without caller prespace");
	for (mode = 0; mode < 2; mode++) {
		filter = g_mime_filter_from_new (mode);
		for (suffix = 0; suffix < G_N_ELEMENTS (suffixes); suffix++) {
			g_mime_filter_reset (filter);
			g_byte_array_set_size (actual, 0);
			filter_chunk (filter, (const guint8 *) "Fr", 2, FALSE, actual);
			length = strlen (suffixes[suffix]);
			memset (buffer, 'Z', sizeof (buffer));
			memcpy (buffer + 4, suffixes[suffix], length);
			g_mime_filter_complete (filter, buffer + 4, length, 0, &output, &outlen, &outprespace);
			g_assert_true (output != buffer + 4);
			if (outlen)
				g_byte_array_append (actual, (const guint8 *) output, outlen);
			memcpy (combined, "Fr", 2);
			memcpy (combined + 2, suffixes[suffix], length);
			expected = from_expected ((const guint8 *) combined, length + 2, mode);
			check_filter_result (actual, expected);
			for (i = 0; i < sizeof (buffer); i++) {
				if (i < 4 || i >= length + 4)
					g_assert_cmpint (buffer[i], ==, 'Z');
			}
			if (length)
				g_assert_cmpint (memcmp (buffer + 4, suffixes[suffix], length), ==, 0);
			g_byte_array_unref (expected);
		}
		g_object_unref (filter);
	}
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_from_many_lines (void)
{
	const guint count = 1024 * 1024;
	guint8 *input = g_malloc ((size_t) count * 6 + 3);
	GByteArray *actual = g_byte_array_new (), *expected;
	GMimeFilter *filter;
	const char *escaped;
	guint i, mode;
	size_t width;

	testsuite_check ("From filters a million markers and a buffered final prefix");
	for (i = 0; i < count; i++)
		memcpy (input + (size_t) i * 6, "From \n", 6);
	memcpy (input + (size_t) count * 6, "Fro", 3);
	for (mode = 0; mode < 2; mode++) {
		GMimeFilterPrivate *priv;

		escaped = mode == GMIME_FILTER_FROM_MODE_ARMOR ? "=46rom \n" : ">From \n";
		width = strlen (escaped);
		expected = g_byte_array_sized_new (count * width + 3);
		for (i = 0; i < count; i++)
			g_byte_array_append (expected, (const guint8 *) escaped, width);
		filter = g_mime_filter_from_new (mode);
		g_byte_array_set_size (actual, 0);
		filter_chunk (filter, input, (size_t) count * 6 + 3, FALSE, actual);
		check_filter_result (actual, expected);
		priv = _g_mime_filter_get_private (filter);

		g_assert_cmpuint (priv->backlen, ==, 3);
		filter_chunk (filter, input, 0, TRUE, actual);
		g_byte_array_append (expected, (const guint8 *) "Fro", 3);
		check_filter_result (actual, expected);
		g_byte_array_unref (expected);
		g_object_unref (filter);
	}
	g_byte_array_unref (actual);
	g_free (input);
	testsuite_check_passed ();
}

static void
test_from_quoted_printable (void)
{
	static const char input[] = "From alpha\nFrom =beta\001\377\nFrom final";
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *encoded, *actual, *expected;

	testsuite_check ("From armor after quoted-printable encoding decodes without double encoding");
	memory = g_mime_stream_mem_new ();
	filtered = g_mime_stream_filter_new (memory);
	filter = g_mime_filter_basic_new (GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE, TRUE);
	g_mime_stream_filter_add (filtered, filter);
	g_object_unref (filter);
	filter = g_mime_filter_from_new (GMIME_FILTER_FROM_MODE_ARMOR);
	g_mime_stream_filter_add (filtered, filter);
	g_object_unref (filter);
	g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input, sizeof (input) - 1, NULL, NULL), ==, sizeof (input) - 1);
	g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
	encoded = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
	g_assert_cmpuint (encoded->len, >=, 8);
	g_assert_cmpint (memcmp (encoded->data, "=46rom ", 7), ==, 0);
	actual = g_byte_array_new ();
	filter = g_mime_filter_basic_new (GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE, FALSE);
	filter_chunk (filter, encoded->data, encoded->len, TRUE, actual);
	expected = g_byte_array_new ();
	g_byte_array_append (expected, (const guint8 *) input, sizeof (input) - 1);
	check_filter_result (actual, expected);
	g_byte_array_unref (expected);
	g_byte_array_unref (actual);
	g_object_unref (filter);
	g_object_unref (filtered);
	g_object_unref (memory);
	testsuite_check_passed ();
}

static void
test_from_streams (void)
{
	static const char input[] = "From a\nFrom b\r\nxFrom \rFrom \n>From \n\0From \nFro";
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *actual, *expected;
	char buffer[3];
	size_t offset;
	ssize_t n;
	guint mode;

	testsuite_check ("From filters binary stream reads, writes and final partial markers");
	for (mode = 0; mode < 2; mode++) {
		expected = from_expected ((const guint8 *) input, sizeof (input) - 1, mode);
		memory = g_mime_stream_mem_new ();
		filtered = g_mime_stream_filter_new (memory);
		filter = g_mime_filter_from_new (mode);
		g_mime_stream_filter_add (filtered, filter);
		g_object_unref (filter);
		for (offset = 0; offset < sizeof (input) - 1; offset++)
			g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input + offset, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
		actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
		check_filter_result (actual, expected);
		g_object_unref (filtered);
		g_object_unref (memory);
		memory = g_mime_stream_mem_new_with_buffer (input, sizeof (input) - 1, NULL);
		filtered = g_mime_stream_filter_new (memory);
		filter = g_mime_filter_from_new (mode);
		g_mime_stream_filter_add (filtered, filter);
		g_object_unref (filter);
		actual = g_byte_array_new ();
		while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
			g_byte_array_append (actual, (const guint8 *) buffer, n);
		g_assert_cmpint (n, ==, 0);
		check_filter_result (actual, expected);
		g_byte_array_unref (actual);
		g_byte_array_unref (expected);
		g_object_unref (filtered);
		g_object_unref (memory);
	}
	testsuite_check_passed ();
}

static void
test_charset_incremental (void)
{
	static const guint8 utf8[] = "A\302\243\342\202\254\360\237\230\200\0Z\r\n";
	static const guint8 utf16[] = {
		0x41, 0, 0xa3, 0, 0xac, 0x20, 0x3d, 0xd8, 0, 0xde, 0, 0, 0x5a, 0, 13, 0, 10, 0
	};
	static const guint8 utf32[] = {
		0, 0, 0, 0x41, 0, 0, 0, 0xa3, 0, 0, 0x20, 0xac, 0, 1, 0xf6, 0,
		0, 0, 0, 0, 0, 0, 0, 0x5a, 0, 0, 0, 13, 0, 0, 0, 10
	};
	static const guint8 latin1[] = "A\243\351\0\r\n";
	static const guint8 latin_utf8[] = "A\302\243\303\251\0\r\n";
	static const struct {
		const char *from, *to;
		const guint8 *input, *output;
		size_t inlen, outlen;
	} cases[] = {
		{ "UTF-8", "UTF-16LE", utf8, utf16, sizeof (utf8) - 1, sizeof (utf16) },
		{ "UTF-16LE", "UTF-8", utf16, utf8, sizeof (utf16), sizeof (utf8) - 1 },
		{ "UTF-8", "UTF-32BE", utf8, utf32, sizeof (utf8) - 1, sizeof (utf32) },
		{ "UTF-32BE", "UTF-8", utf32, utf8, sizeof (utf32), sizeof (utf8) - 1 },
		{ "ISO-8859-1", "UTF-8", latin1, latin_utf8, sizeof (latin1) - 1, sizeof (latin_utf8) - 1 },
		{ "UTF-8", "ISO-8859-1", latin_utf8, latin1, sizeof (latin_utf8) - 1, sizeof (latin1) - 1 }
	};
	GByteArray *actual = g_byte_array_new ();
	GMimeFilter *filter;
	size_t i, split;
	guint final;

	testsuite_check ("Charset filter multibyte splits, empty input and completion");
	for (i = 0; i < G_N_ELEMENTS (cases); i++) {
		filter = g_mime_filter_charset_new (cases[i].from, cases[i].to);
		g_assert_nonnull (filter);
		for (split = 0; split <= cases[i].inlen; split++) {
			for (final = 0; final < 2; final++) {
				GMimeFilterPrivate *priv;

				g_mime_filter_reset (filter);
				g_byte_array_set_size (actual, 0);
				g_assert_false (filter_chunk (filter, cases[i].input, split, FALSE, actual));
				priv = _g_mime_filter_get_private (filter);

				g_assert_cmpuint (priv->backlen, <=, 3);
				g_assert_false (filter_chunk (filter, cases[i].input, 0, FALSE, actual));
				g_assert_false (filter_chunk (filter, cases[i].input + split,
							     cases[i].inlen - split, final, actual));
				g_assert_cmpmem (actual->data, actual->len, cases[i].output, cases[i].outlen);
				g_assert_cmpuint (priv->backlen, ==, 0);
				g_assert_false (filter_chunk (filter, cases[i].input, 0, TRUE, actual));
				g_assert_false (filter_chunk (filter, cases[i].input, 0, TRUE, actual));
				g_assert_cmpmem (actual->data, actual->len, cases[i].output, cases[i].outlen);
			}
		}
		g_object_unref (filter);
	}
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_charset_growth (void)
{
	GByteArray *actual = g_byte_array_new (), *expected = g_byte_array_sized_new (65537 * 4);
	GMimeFilter *filter;
	guint8 *input = g_malloc (65537);
	size_t i;
	guint final;

	testsuite_check ("Charset filter immediately drains expanding output and preserves its prefix");
	g_byte_array_set_size (expected, 65537 * 4);
	memset (expected->data, 0, expected->len);
	for (i = 0; i < 65537; i++) {
		input[i] = i % 128;
		expected->data[i * 4] = input[i];
	}
	for (final = 0; final < 2; final++) {
		GMimeFilterPrivate *priv;

		filter = g_mime_filter_charset_new ("UTF-8", "UTF-32LE");
		g_assert_nonnull (filter);
		g_byte_array_set_size (actual, 0);
		g_assert_false (filter_chunk (filter, input, 65537, final, actual));
		check_filter_result (actual, expected);
		priv = _g_mime_filter_get_private (filter);

		g_assert_cmpuint (priv->backlen, ==, 0);
		g_assert_cmpuint (priv->outsize, >=, expected->len);
		g_assert_false (filter_chunk (filter, input, 0, FALSE, actual));
		g_assert_false (filter_chunk (filter, input, 0, TRUE, actual));
		check_filter_result (actual, expected);
		g_object_unref (filter);
	}
	g_free (input);
	g_byte_array_unref (actual);
	g_byte_array_unref (expected);
	testsuite_check_passed ();
}

static void
test_charset_lifecycle (void)
{
	GMimeFilterPrivate *filter_priv;
	GMimeFilterPrivate *filter_priv2;
	GMimeFilterPrivate *filter_priv3;
	GMimeFilterCharset *original_charset;
	GMimeFilterPrivate *copy_priv;
	GMimeFilterCharset *charset_copy;
	static const guint8 japanese[] = "\343\201\202\343\201\204";
	static const guint8 shifted[] = { 0x1b, '$', 'B', '$', '"', '$', '$', 0x1b, '(', 'B' };
	static const guint8 incomplete[] = { 0xe2, 0x82 };
	static const guint8 malformed[] = { 'A', 0xff, 'B', 0xe2, 0x82 };
	GByteArray *actual = g_byte_array_new ();
	GMimeFilter *filter, *copy;
	char *from = g_strdup ("uTf-8"), *to = g_strdup ("UTF-16LE");

	testsuite_check ("Charset filter names, fresh copies, stateful completion, reset and native recovery");
	filter = g_mime_filter_charset_new (from, to);
	g_assert_nonnull (filter);
	g_free (from);
	g_free (to);
	g_assert_cmpstr (g_mime_filter_charset_get_from_charset (GMIME_FILTER_CHARSET (filter)), ==, "uTf-8");
	g_assert_cmpstr (g_mime_filter_charset_get_to_charset (GMIME_FILTER_CHARSET (filter)), ==, "UTF-16LE");
	g_assert_false (filter_chunk (filter, incomplete, sizeof (incomplete), FALSE, actual));
	g_assert_cmpuint (actual->len, ==, 0);
	filter_priv = _g_mime_filter_get_private (filter);

	g_assert_cmpuint (filter_priv->backlen, ==, sizeof (incomplete));
	copy = g_mime_filter_copy (filter);
	g_assert_true (GMIME_IS_FILTER_CHARSET (copy));
	copy_priv = _g_mime_filter_get_private (copy);

	g_assert_cmpuint (copy_priv->backlen, ==, 0);
	charset_copy = GMIME_FILTER_CHARSET (copy);

	original_charset = GMIME_FILTER_CHARSET (filter);

	g_assert_true (charset_copy->cd != original_charset->cd);
	g_assert_cmpstr (g_mime_filter_charset_get_from_charset (GMIME_FILTER_CHARSET (copy)), ==, "uTf-8");
	g_assert_cmpstr (g_mime_filter_charset_get_to_charset (GMIME_FILTER_CHARSET (copy)), ==, "UTF-16LE");
	g_object_unref (filter);
	g_assert_false (filter_chunk (copy, (const guint8 *) "A", 1, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, "A\0", 2);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (copy, incomplete, sizeof (incomplete), FALSE, actual));
	g_mime_filter_reset (copy);
	g_assert_cmpuint (copy_priv->backlen, ==, 0);
	g_assert_false (filter_chunk (copy, (const guint8 *) "B", 1, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, "B\0", 2);
	g_object_unref (copy);

	filter = g_mime_filter_charset_new ("UTF-8", "ISO-2022-JP");
	g_assert_nonnull (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (filter, japanese, sizeof (japanese) - 1, FALSE, actual));
	g_assert_cmpmem (actual->data, actual->len, shifted, sizeof (shifted) - 3);
	g_assert_false (filter_chunk (filter, japanese, 0, FALSE, actual));
	g_assert_cmpuint (actual->len, ==, sizeof (shifted) - 3);
	g_assert_false (filter_chunk (filter, japanese, 0, TRUE, actual));
	g_assert_false (filter_chunk (filter, japanese, 0, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, shifted, sizeof (shifted));
	g_mime_filter_reset (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (filter, japanese, sizeof (japanese) - 1, FALSE, actual));
	g_mime_filter_reset (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (filter, (const guint8 *) "A", 1, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, "A", 1);
	g_object_unref (filter);

	filter = g_mime_filter_charset_new ("ISO-2022-JP", "UTF-8");
	g_assert_nonnull (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (filter, shifted, 3, FALSE, actual));
	g_assert_cmpuint (actual->len, ==, 0);
	g_mime_filter_reset (filter);
	g_assert_false (filter_chunk (filter, (const guint8 *) "A", 1, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, "A", 1);
	g_object_unref (filter);

	filter = g_mime_filter_charset_new ("UTF-8", "US-ASCII");
	g_assert_nonnull (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (filter, malformed, sizeof (malformed), FALSE, actual));
	g_assert_cmpmem (actual->data, actual->len, "AB", 2);
	filter_priv2 = _g_mime_filter_get_private (filter);

	g_assert_cmpuint (filter_priv2->backlen, ==, 2);
	g_assert_false (filter_chunk (filter, malformed, 0, TRUE, actual));
	filter_priv3 = _g_mime_filter_get_private (filter);

	g_assert_cmpuint (filter_priv3->backlen, ==, 0);
	g_assert_cmpmem (actual->data, actual->len, "AB", 2);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (filter, (const guint8 *) "A\302\243B", 4, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, "AB", 2);
	g_object_unref (filter);
	g_byte_array_unref (actual);
	errno = 0;
	g_assert_null (g_mime_filter_charset_new ("x-gmime-unsupported-charset", "UTF-8"));
	g_assert_cmpint (errno, ==, EINVAL);
	testsuite_check_passed ();
}

static void
test_charset_streams (void)
{
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *actual, *expected = g_byte_array_sized_new (8193 * 4);
	guint8 *input = g_malloc (8193);
	char buffer[3];
	size_t i;
	ssize_t n;
	guint mode, pass;

	testsuite_check ("Charset filter streamed bytewise writes, short reads, reset and flush");
	g_byte_array_set_size (expected, 8193 * 4);
	memset (expected->data, 0, expected->len);
	for (i = 0; i < 8193; i++) {
		input[i] = i % 128;
		expected->data[i * 4] = input[i];
	}
	for (mode = 0; mode < 2; mode++) {
		memory = mode ? g_mime_stream_mem_new_with_buffer ((const char *) input, 8193, NULL) :
			g_mime_stream_mem_new ();
		filtered = g_mime_stream_filter_new (memory);
		filter = g_mime_filter_charset_new ("UTF-8", "UTF-32LE");
		g_assert_nonnull (filter);
		g_mime_stream_filter_add (filtered, filter);
		g_object_unref (filter);
		if (mode == 0) {
			for (i = 0; i < 8193; i++)
				g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), (const char *) input + i, 1, NULL, NULL), ==, 1);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
			check_filter_result (actual, expected);
		} else {
			for (pass = 0; pass < 2; pass++) {
				if (pass)
					g_assert_cmpint (g_mime_stream_reset (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
				actual = g_byte_array_new ();
				while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
					g_byte_array_append (actual, (const guint8 *) buffer, n);
				g_assert_cmpint (n, ==, 0);
				check_filter_result (actual, expected);
				g_byte_array_unref (actual);
			}
		}
		g_object_unref (filtered);
		g_object_unref (memory);
	}
	g_free (input);
	g_byte_array_unref (expected);
	testsuite_check_passed ();
}

static GByteArray *
anonymize_expected (const guint8 *input, size_t length)
{
	GByteArray *expected = g_byte_array_sized_new (length);
	guint8 c;
	size_t i;

	for (i = 0; i < length; i++) {
		c = input[i];
		if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
			c = 'x';
		g_byte_array_append (expected, &c, 1);
	}

	return expected;
}

static void
test_anonymize_bytes (void)
{
	GMimeFilterPrivate *filter_priv;
	static const size_t prespaces[] = { 0, 1, 16 };
	GMimeFilter *filter;
	GByteArray *expected;
	char input[288], saved[288], *output;
	size_t offset, length, outlen, outprespace, i;
	guint complete, p;

	testsuite_check ("Anonymization filter byte classification, ranges and independent output");
	g_assert_cmpuint (g_type_from_name ("GMimeFilterAnonymize"), ==, GMIME_TYPE_FILTER_ANONYMIZE);
	filter = g_mime_filter_anonymize_new ();
	g_assert_true (GMIME_IS_FILTER_ANONYMIZE (filter));
	g_assert_true (g_type_is_a (G_OBJECT_TYPE (filter), GMIME_TYPE_FILTER));
	memset (input, 'Z', sizeof (input));
	for (i = 0; i < 256; i++)
		input[16 + i] = (guint8) i;
	memcpy (saved, input, sizeof (input));
	expected = anonymize_expected ((const guint8 *) input + 16, 256);

	for (complete = 0; complete < 2; complete++) {
		for (p = 0; p < G_N_ELEMENTS (prespaces); p++) {
			for (offset = 0; offset <= 256; offset++) {
				for (length = 0; length <= 256 - offset; length++) {
					GMimeFilterPrivate *priv;

					output = NULL;
					outlen = outprespace = G_MAXSIZE;
					if (complete)
						g_mime_filter_complete (filter, input + 16 + offset, length, prespaces[p],
									&output, &outlen, &outprespace);
					else
						g_mime_filter_filter (filter, input + 16 + offset, length, prespaces[p],
								      &output, &outlen, &outprespace);
					priv = _g_mime_filter_get_private (filter);

					g_assert_true (output == priv->outbuf);
					g_assert_nonnull (output);
					g_assert_cmpuint (outlen, ==, length);
					g_assert_cmpuint (outprespace, ==, priv->outpre);
					g_assert_cmpmem (output, outlen, expected->data + offset, length);
				}
			}
		}
	}
	g_assert_cmpmem (input, sizeof (input), saved, sizeof (saved));
	filter_priv = _g_mime_filter_get_private (filter);

	g_assert_null (filter_priv->backbuf);
	g_assert_cmpuint (filter_priv->backlen, ==, 0);
	g_byte_array_unref (expected);
	g_object_unref (filter);
	testsuite_check_passed ();
}

static void
test_anonymize_lifecycle (void)
{
	GMimeFilterPrivate *copy_priv;
	GMimeFilterPrivate *filter_priv;
	static const guint8 whitespace[] = " \t\r\n";
	GMimeFilter *filter = g_mime_filter_anonymize_new (), *copy;
	GByteArray *actual = g_byte_array_new (), *expected;
	guint8 input[256], *large;
	size_t i, split;

	testsuite_check ("Anonymization filter binary splits, completion, copy, reset and output growth");
	for (i = 0; i < sizeof (input); i++)
		input[i] = i;
	expected = anonymize_expected (input, sizeof (input));
	for (split = 0; split <= sizeof (input); split++) {
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		g_assert_false (filter_chunk (filter, input, split, FALSE, actual));
		g_assert_cmpuint (actual->len, ==, split);
		g_assert_false (filter_chunk (filter, input, 0, FALSE, actual));
		g_assert_false (filter_chunk (filter, input + split, sizeof (input) - split, TRUE, actual));
		check_filter_result (actual, expected);
		g_assert_false (filter_chunk (filter, input, 0, TRUE, actual));
		g_assert_false (filter_chunk (filter, input, 0, TRUE, actual));
		check_filter_result (actual, expected);
	}
	copy = g_mime_filter_copy (filter);
	g_assert_true (GMIME_IS_FILTER_ANONYMIZE (copy));
	g_assert_true (copy != filter);
	copy_priv = _g_mime_filter_get_private (copy);

	g_assert_null (copy_priv->outbuf);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (copy, whitespace, sizeof (whitespace) - 1, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, whitespace, sizeof (whitespace) - 1);
	filter_priv = _g_mime_filter_get_private (filter);

	g_assert_true (copy_priv->outbuf != filter_priv->outbuf);
	g_object_unref (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (copy, input, sizeof (input), FALSE, actual));
	check_filter_result (actual, expected);
	g_mime_filter_reset (copy);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (copy, input, sizeof (input), TRUE, actual));
	check_filter_result (actual, expected);
	g_byte_array_unref (expected);
	large = g_malloc (65537);
	for (i = 0; i < 65537; i++)
		large[i] = (guint8) i;
	expected = anonymize_expected (large, 65537);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (copy, large, 65537, FALSE, actual));
	check_filter_result (actual, expected);
	g_free (large);
	g_byte_array_unref (expected);
	g_byte_array_set_size (actual, 0);
	g_assert_false (filter_chunk (copy, whitespace, sizeof (whitespace) - 1, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, whitespace, sizeof (whitespace) - 1);
	g_object_unref (copy);
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_anonymize_streams (void)
{
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *actual, *expected;
	char input[256], buffer[5];
	size_t offset;
	ssize_t n;
	guint mode, pass;

	testsuite_check ("Anonymization filter streamed bytewise writes and split reads");
	for (offset = 0; offset < sizeof (input); offset++)
		input[offset] = (guint8) offset;
	expected = anonymize_expected ((const guint8 *) input, sizeof (input));
	for (mode = 0; mode < 2; mode++) {
		memory = mode ? g_mime_stream_mem_new_with_buffer (input, sizeof (input), NULL) :
			g_mime_stream_mem_new ();
		filtered = g_mime_stream_filter_new (memory);
		filter = g_mime_filter_anonymize_new ();
		g_mime_stream_filter_add (filtered, filter);
		g_object_unref (filter);
		filter = g_mime_filter_pass_through_new ();
		g_mime_stream_filter_add (filtered, filter);
		g_object_unref (filter);
		if (mode == 0) {
			for (offset = 0; offset < sizeof (input); offset++)
				g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input + offset, 1, NULL, NULL), ==, 1);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
			check_filter_result (actual, expected);
		} else {
			for (pass = 0; pass < 2; pass++) {
				if (pass)
					g_assert_cmpint (g_mime_stream_reset (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
				actual = g_byte_array_new ();
				memset (buffer, 'Z', sizeof (buffer));
				while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer + 1, 3, NULL, NULL)) > 0) {
					g_assert_cmpint (buffer[0], ==, 'Z');
					g_assert_cmpint (buffer[4], ==, 'Z');
					g_byte_array_append (actual, (const guint8 *) buffer + 1, n);
				}
				g_assert_cmpint (n, ==, 0);
				check_filter_result (actual, expected);
				g_byte_array_unref (actual);
			}
		}
		g_object_unref (filtered);
		g_object_unref (memory);
	}
	g_byte_array_unref (expected);
	testsuite_check_passed ();
}

static void
test_pass_through_identity (void)
{
	GMimeFilterPrivate *priv;
	static const size_t prespaces[] = { 0, 1, 16 };
	GMimeFilter *filter;
	char input[288], saved[288], *output;
	size_t offset, length, outlen, outprespace, i;
	guint complete, p;

	testsuite_check ("Pass-through filter input pointer, length and prespace identity");
	g_assert_cmpuint (g_type_from_name ("GMimeFilterPassThrough"), ==, GMIME_TYPE_FILTER_PASS_THROUGH);
	filter = g_mime_filter_pass_through_new ();
	g_assert_true (GMIME_IS_FILTER_PASS_THROUGH (filter));
	g_assert_true (g_type_is_a (G_OBJECT_TYPE (filter), GMIME_TYPE_FILTER));
	memset (input, 'Z', sizeof (input));
	for (i = 0; i < 256; i++)
		input[16 + i] = (guint8) i;
	memcpy (saved, input, sizeof (input));

	for (complete = 0; complete < 2; complete++) {
		for (p = 0; p < G_N_ELEMENTS (prespaces); p++) {
			for (offset = 0; offset <= 256; offset++) {
				for (length = 0; length <= 256 - offset; length++) {
					output = NULL;
					outlen = outprespace = G_MAXSIZE;
					if (complete)
						g_mime_filter_complete (filter, input + 16 + offset, length, prespaces[p],
									&output, &outlen, &outprespace);
					else
						g_mime_filter_filter (filter, input + 16 + offset, length, prespaces[p],
								      &output, &outlen, &outprespace);
					g_assert_true (output == input + 16 + offset);
					g_assert_cmpuint (outlen, ==, length);
					g_assert_cmpuint (outprespace, ==, prespaces[p]);
				}
			}
		}
	}
	g_assert_cmpint (memcmp (input, saved, sizeof (input)), ==, 0);
	priv = _g_mime_filter_get_private (filter);

	g_assert_null (priv->outbuf);
	g_assert_null (priv->outreal);
	g_assert_cmpuint (priv->outsize, ==, 0);
	g_assert_null (priv->backbuf);
	g_assert_cmpuint (priv->backlen, ==, 0);
	g_object_unref (filter);
	testsuite_check_passed ();
}

static void
test_pass_through_lifecycle (void)
{
	GMimeFilterPrivate *priv;
	GMimeFilter *filter = g_mime_filter_pass_through_new (), *copy;
	GByteArray *actual = g_byte_array_new (), *expected = g_byte_array_new ();
	guint8 input[256];
	size_t i, split;

	testsuite_check ("Pass-through filter binary splits, completion, reset and independent copies");
	for (i = 0; i < sizeof (input); i++)
		input[i] = i;
	g_byte_array_append (expected, input, sizeof (input));
	for (split = 0; split <= sizeof (input); split++) {
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		g_assert_true (filter_chunk (filter, input, split, FALSE, actual));
		g_assert_cmpuint (actual->len, ==, split);
		g_assert_true (filter_chunk (filter, input, 0, FALSE, actual));
		g_assert_true (filter_chunk (filter, input + split, sizeof (input) - split, TRUE, actual));
		check_filter_result (actual, expected);
		g_assert_true (filter_chunk (filter, input, 0, TRUE, actual));
		g_assert_true (filter_chunk (filter, input, 0, TRUE, actual));
		check_filter_result (actual, expected);
	}
	copy = g_mime_filter_copy (filter);
	g_assert_true (GMIME_IS_FILTER_PASS_THROUGH (copy));
	g_assert_true (copy != filter);
	g_object_unref (filter);
	g_mime_filter_reset (copy);
	g_byte_array_set_size (actual, 0);
	g_assert_true (filter_chunk (copy, input, sizeof (input), TRUE, actual));
	check_filter_result (actual, expected);
	g_byte_array_set_size (actual, 0);
	g_assert_true (filter_chunk (copy, input, sizeof (input), FALSE, actual));
	check_filter_result (actual, expected);
	priv = _g_mime_filter_get_private (copy);

	g_assert_null (priv->outbuf);
	g_assert_null (priv->backbuf);
	g_object_unref (copy);
	g_byte_array_unref (expected);
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
add_pass_through_chain (GMimeStreamFilter *stream, gboolean transform)
{
	GMimeFilter *filter;
	guint i;

	for (i = 0; i < 3; i++) {
		filter = g_mime_filter_pass_through_new ();
		g_mime_stream_filter_add (stream, filter);
		g_object_unref (filter);
		if (transform && i < 2) {
			filter = i == 0 ? g_mime_filter_from_new (GMIME_FILTER_FROM_MODE_ESCAPE) :
				g_mime_filter_strip_new ();
			g_mime_stream_filter_add (stream, filter);
			g_object_unref (filter);
		}
	}
}

static void
test_pass_through_streams (void)
{
	static const char input[] = "From a \t\n\0\377From \rFrom \nFrom \t\r\nFro";
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GByteArray *actual, *expected, *escaped;
	char buffer[3];
	size_t offset;
	ssize_t n;
	guint transform, pass;

	testsuite_check ("Pass-through filter stream reads, writes, reset and buffering filter chains");
	for (transform = 0; transform < 2; transform++) {
		if (transform) {
			escaped = from_expected ((const guint8 *) input, sizeof (input) - 1, GMIME_FILTER_FROM_MODE_ESCAPE);
			expected = strip_expected (escaped->data, escaped->len);
			g_byte_array_unref (escaped);
		} else {
			expected = g_byte_array_new ();
			g_byte_array_append (expected, (const guint8 *) input, sizeof (input) - 1);
		}
		memory = g_mime_stream_mem_new ();
		filtered = g_mime_stream_filter_new (memory);
		add_pass_through_chain (filtered, transform);
		for (offset = 0; offset < sizeof (input) - 1; offset++)
			g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input + offset, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
		actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
		check_filter_result (actual, expected);
		g_object_unref (filtered);
		g_object_unref (memory);

		memory = g_mime_stream_mem_new_with_buffer (input, sizeof (input) - 1, NULL);
		filtered = g_mime_stream_filter_new (memory);
		add_pass_through_chain (filtered, transform);
		for (pass = 0; pass < 2; pass++) {
			if (pass)
				g_assert_cmpint (g_mime_stream_reset (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			actual = g_byte_array_new ();
			while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
				g_byte_array_append (actual, (const guint8 *) buffer, n);
			g_assert_cmpint (n, ==, 0);
			check_filter_result (actual, expected);
			g_byte_array_unref (actual);
		}
		g_byte_array_unref (expected);
		g_object_unref (filtered);
		g_object_unref (memory);
	}
	testsuite_check_passed ();
}

static GMimeFilter *
new_configured_encoding_filter (guint kind, GMimeNewLineFormat newline_format, guint max_line_length)
{
	GMimeEncoder *encoder;
	GMimeFilter *filter;

	switch (kind) {
	case 0: encoder = GMIME_ENCODER (g_mime_base64_encoder_new_with_newline_format (newline_format, max_line_length)); break;
	case 1: encoder = GMIME_ENCODER (g_mime_quoted_printable_encoder_new_with_newline_format (newline_format, max_line_length)); break;
	case 2: encoder = GMIME_ENCODER (g_mime_uu_encoder_new_with_newline_format (newline_format)); break;
	default: g_assert_not_reached ();
	}
	filter = g_mime_filter_basic_new_with_encoder (encoder);
	g_object_unref (encoder);
	return filter;
}

static void
test_encoding_newline_lifecycle (void)
{
	guint8 input[129];
	GMimeFilter *filter, *copy;
	GByteArray *expected = g_byte_array_new (), *actual = g_byte_array_new ();
	GByteArray *copied = g_byte_array_new ();
	guint kind, format, i;
	size_t split;

	testsuite_check ("Configured encoder filters preserve newlines and line limits through copy, reset and flush");
	for (i = 0; i < sizeof (input); i++)
		input[i] = i * 31;
	for (kind = 0; kind < 3; kind++) {
		for (format = 0; format < 2; format++) {
			filter = new_configured_encoding_filter (kind, format, 60);
			g_byte_array_set_size (expected, 0);
			filter_chunk (filter, input, sizeof (input), TRUE, expected);
			for (split = 0; split <= sizeof (input); split++) {
				GMimeFilterBasic *basic_copy;
				GMimeFilterBasic *basic;

				g_byte_array_set_size (actual, 0);
				g_byte_array_set_size (copied, 0);
				filter_chunk (filter, input, split, FALSE, actual);
				copy = g_mime_filter_copy (filter);
				basic_copy = GMIME_FILTER_BASIC (copy);

				basic = GMIME_FILTER_BASIC (filter);

				g_assert_true (basic_copy->encoder != basic->encoder);
				filter_chunk (filter, input + split, sizeof (input) - split, TRUE, actual);
				check_filter_result (actual, expected);
				filter_chunk (copy, input, sizeof (input), TRUE, copied);
				check_filter_result (copied, expected);
				g_object_unref (copy);

				g_byte_array_set_size (actual, 0);
				filter_chunk (filter, input, split, FALSE, actual);
				g_mime_filter_reset (filter);
				g_byte_array_set_size (actual, 0);
				filter_chunk (filter, input, sizeof (input), TRUE, actual);
				check_filter_result (actual, expected);
			}
			g_object_unref (filter);
		}
	}
	g_byte_array_unref (copied);
	g_byte_array_unref (actual);
	g_byte_array_unref (expected);
	testsuite_check_passed ();
}

static void
test_encoding_newline_streams (void)
{
	static const GMimeContentEncoding encodings[] = {
		GMIME_CONTENT_ENCODING_BASE64, GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE, GMIME_CONTENT_ENCODING_UUENCODE
	};
	guint8 input[1025];
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *expected = g_byte_array_new (), *actual;
	char buffer[3];
	guint kind, format, i, pass;
	ssize_t n;

	testsuite_check ("Factory-created encoder filter stream reads, writes and reset preserve LF/CRLF output");
	for (i = 0; i < sizeof (input); i++)
		input[i] = i * 31;
	for (kind = 0; kind < 3; kind++) {
		for (format = 0; format < 2; format++) {
			filter = g_mime_filter_basic_create_encoder_with_newline_format (encodings[kind], format, 60);
			g_byte_array_set_size (expected, 0);
			filter_chunk (filter, input, sizeof (input), TRUE, expected);
			memory = g_mime_stream_mem_new ();
			filtered = g_mime_stream_filter_new (memory);
			g_mime_stream_filter_add (filtered, filter);
			for (i = 0; i < sizeof (input); i++)
				g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), (const char *) input + i, 1, NULL, NULL), ==, 1);
			g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			actual = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory));
			check_filter_result (actual, expected);
			g_object_unref (filtered);
			g_object_unref (memory);

			memory = g_mime_stream_mem_new_with_buffer ((const char *) input, sizeof (input), NULL);
			filtered = g_mime_stream_filter_new (memory);
			g_mime_filter_reset (filter);
			g_mime_stream_filter_add (filtered, filter);
			g_object_unref (filter);
			for (pass = 0; pass < 2; pass++) {
				if (pass)
					g_assert_cmpint (g_mime_stream_reset (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
				actual = g_byte_array_new ();
				while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
					g_byte_array_append (actual, (const guint8 *) buffer, n);
				g_assert_cmpint (n, ==, 0);
				check_filter_result (actual, expected);
				g_byte_array_unref (actual);
			}
			g_object_unref (filtered);
			g_object_unref (memory);
		}
	}
	g_byte_array_unref (expected);
	testsuite_check_passed ();
}

static void
check_factory_selection (GMimeFilter *filter, GMimeContentEncoding encoding, gboolean encode)
{
	GMimeFilterBasic *basic;

	g_assert_nonnull (filter);
	if (encoding < GMIME_CONTENT_ENCODING_BASE64 || encoding > GMIME_CONTENT_ENCODING_UUENCODE) {
		GMimeFilterPrivate *filter_priv;

		g_assert_true (GMIME_IS_FILTER_PASS_THROUGH (filter));
		filter_priv = _g_mime_filter_get_private (filter);

		g_assert_null (filter_priv->outbuf);
		return;
	}
	g_assert_true (GMIME_IS_FILTER_BASIC (filter));
	basic = GMIME_FILTER_BASIC (filter);

	if (encode) {
		g_assert_nonnull (basic->encoder);
		g_assert_null (basic->decoder);
		g_assert_cmpint (g_mime_encoder_get_encoding (basic->encoder), ==, encoding);
	} else {
		g_assert_nonnull (basic->decoder);
		g_assert_null (basic->encoder);
		g_assert_cmpint (g_mime_decoder_get_encoding (basic->decoder), ==, encoding);
	}
}

static void
check_factory_vector (GMimeFilter *filter, GMimeContentEncoding encoding, gboolean encode)
{
	const char *input = "Man", *text = "Man";
	GByteArray *expected = g_byte_array_new (), *actual = g_byte_array_new ();
	GByteArray *copied = g_byte_array_new ();
	GMimeFilter *copy;
	gboolean identity = encoding < GMIME_CONTENT_ENCODING_BASE64 || encoding > GMIME_CONTENT_ENCODING_UUENCODE;
	size_t split, length;

	check_factory_selection (filter, encoding, encode);
	switch (encoding) {
	case GMIME_CONTENT_ENCODING_BASE64: text = "TWFu\r\n"; break;
	case GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE: text = "Man=\r\n"; break;
	case GMIME_CONTENT_ENCODING_UUENCODE: text = "#36%N\r\n`\r\n"; break;
	default: break;
	}
	if (!encode) {
		input = encoding == GMIME_CONTENT_ENCODING_UUENCODE ? "begin 644 x\r\n#36%N\r\n`\r\nend\r\n" : text;
		text = "Man";
	}
	length = strlen (input);
	g_byte_array_append (expected, (const guint8 *) text, strlen (text));
	for (split = 0; split <= length; split++) {
		g_mime_filter_reset (filter);
		g_byte_array_set_size (actual, 0);
		g_byte_array_set_size (copied, 0);
		g_assert_cmpint (filter_chunk (filter, (const guint8 *) input, split, FALSE, actual), ==, identity);
		copy = g_mime_filter_copy (filter);
		check_factory_selection (copy, encoding, encode);
		g_assert_cmpint (filter_chunk (filter, (const guint8 *) input + split, length - split, TRUE, actual), ==, identity);
		check_filter_result (actual, expected);
		filter_chunk (copy, (const guint8 *) input, length, TRUE, copied);
		check_filter_result (copied, expected);
		g_object_unref (copy);
	}
	g_byte_array_unref (copied);
	g_byte_array_unref (actual);
	g_byte_array_unref (expected);
	g_object_unref (filter);
}

static void
test_factory_selection (void)
{
	static const GMimeContentEncoding encodings[] = {
		(GMimeContentEncoding) -1, GMIME_CONTENT_ENCODING_UNSPECIFIED,
		GMIME_CONTENT_ENCODING_7BIT, GMIME_CONTENT_ENCODING_8BIT, GMIME_CONTENT_ENCODING_BINARY,
		GMIME_CONTENT_ENCODING_BASE64, GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE,
		GMIME_CONTENT_ENCODING_UUENCODE, (GMimeContentEncoding) 7, (GMimeContentEncoding) G_MAXINT
	};
	static const struct {
		const char *name;
		GMimeContentEncoding encoding;
	} names[] = {
		{ "base64", GMIME_CONTENT_ENCODING_BASE64 },
		{ "\tBaSe64;ignored", GMIME_CONTENT_ENCODING_BASE64 },
		{ "base64 junk", GMIME_CONTENT_ENCODING_BASE64 },
		{ "quoted-printable", GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE },
		{ " QUOTED-PRINTABLE;\t", GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE },
		{ "x-uuencode", GMIME_CONTENT_ENCODING_UUENCODE },
		{ "UuEnCoDe;foo", GMIME_CONTENT_ENCODING_UUENCODE },
		{ "X-UUE ", GMIME_CONTENT_ENCODING_UUENCODE },
		{ "", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ " \t\r\n", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ ";base64", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ "base64extra", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ "base64(comment)", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ "(comment) base64", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ "x-invalid", GMIME_CONTENT_ENCODING_UNSPECIFIED },
		{ "7bit", GMIME_CONTENT_ENCODING_7BIT },
		{ "8bit", GMIME_CONTENT_ENCODING_8BIT },
		{ "binary", GMIME_CONTENT_ENCODING_BINARY }
	};
	guint i;

	testsuite_check ("Encoding filter factories select codecs, aliases, fresh copies and zero-copy identities");
	for (i = 0; i < G_N_ELEMENTS (encodings); i++) {
		check_factory_vector (g_mime_filter_basic_create_encoder (encodings[i]), encodings[i], TRUE);
		check_factory_vector (g_mime_filter_basic_create_decoder (encodings[i]), encodings[i], FALSE);
	}
	for (i = 0; i < G_N_ELEMENTS (names); i++) {
		check_factory_vector (g_mime_filter_basic_create_encoder_by_name (names[i].name), names[i].encoding, TRUE);
		check_factory_vector (g_mime_filter_basic_create_decoder_by_name (names[i].name), names[i].encoding, FALSE);
	}
	testsuite_check_passed ();
}

static void
test_factory_names (void)
{
	static const gunichar whitespace[] = {
		9, 10, 11, 12, 13, 32, 0x85, 0xa0, 0x1680,
		0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006,
		0x2007, 0x2008, 0x2009, 0x200a, 0x2028, 0x2029, 0x202f, 0x205f, 0x3000
	};
	char space[7], *name;
	guint i;

	testsuite_check ("Encoding name factories recognize only linear whitespace and semicolon delimiters");
	for (i = 0; i < G_N_ELEMENTS (whitespace); i++) {
		GMimeContentEncoding encoding = whitespace[i] == ' ' || whitespace[i] == '\t' ||
			whitespace[i] == '\r' || whitespace[i] == '\n' ?
			GMIME_CONTENT_ENCODING_BASE64 : GMIME_CONTENT_ENCODING_UNSPECIFIED;

		space[g_unichar_to_utf8 (whitespace[i], space)] = '\0';
		name = g_strdup_printf ("%sBaSe64%signored", space, space);
		check_factory_vector (g_mime_filter_basic_create_encoder_by_name (name), encoding, TRUE);
		check_factory_vector (g_mime_filter_basic_create_decoder_by_name (name), encoding, FALSE);
		g_free (name);
	}
	testsuite_check_passed ();
}

static void
test_factory_newlines (void)
{
	static const GMimeContentEncoding encodings[] = {
		GMIME_CONTENT_ENCODING_BASE64, GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE, GMIME_CONTENT_ENCODING_UUENCODE
	};
	static const char *names[] = { "base64;", "quoted-printable ", "x-uue;" };
	static const guint limits[] = { 60, 61, 63, 75, 76, 78, 998 };
	guint8 input[1025];
	GMimeFilter *direct, *filter;
	GByteArray *expected = g_byte_array_new (), *actual = g_byte_array_new ();
	guint kind, format, i, j, by_name;

	testsuite_check ("Encoding factories preserve requested line endings and limits without changing legacy constructors");
	for (i = 0; i < sizeof (input); i++)
		input[i] = i * 31;
	for (kind = 0; kind < 3; kind++) {
		for (format = 0; format < 2; format++) {
			for (i = 0; i < G_N_ELEMENTS (limits); i++) {
				direct = new_configured_encoding_filter (kind, format, limits[i]);
				g_byte_array_set_size (expected, 0);
				filter_chunk (direct, input, sizeof (input), TRUE, expected);
				g_object_unref (direct);
				for (by_name = 0; by_name < 2; by_name++) {
					filter = by_name ?
						g_mime_filter_basic_create_encoder_by_name_with_newline_format (names[kind], format, limits[i]) :
						g_mime_filter_basic_create_encoder_with_newline_format (encodings[kind], format, limits[i]);
					g_byte_array_set_size (actual, 0);
					for (j = 0; j < sizeof (input); j++)
						filter_chunk (filter, input + j, 1, FALSE, actual);
					filter_chunk (filter, input, 0, TRUE, actual);
					check_filter_result (actual, expected);
					g_object_unref (filter);
				}
			}
		}
		direct = new_configured_encoding_filter (kind, GMIME_NEWLINE_FORMAT_UNIX, 76);
		g_byte_array_set_size (expected, 0);
		filter_chunk (direct, input, sizeof (input), TRUE, expected);
		g_object_unref (direct);
		filter = g_mime_filter_basic_new (encodings[kind], TRUE);
		g_byte_array_set_size (actual, 0);
		filter_chunk (filter, input, sizeof (input), TRUE, actual);
		check_filter_result (actual, expected);
		g_object_unref (filter);
	}
	for (i = GMIME_CONTENT_ENCODING_UNSPECIFIED; i <= GMIME_CONTENT_ENCODING_BINARY; i++) {
		for (j = 0; j < 2; j++) {
			filter = g_mime_filter_basic_new (i, j);
			g_assert_true (GMIME_IS_FILTER_BASIC (filter));
			g_byte_array_set_size (actual, 0);
			g_assert_false (filter_chunk (filter, input, sizeof (input), TRUE, actual));
			g_assert_cmpmem (actual->data, actual->len, input, sizeof (input));
			g_object_unref (filter);
		}
	}
	g_byte_array_unref (actual);
	g_byte_array_unref (expected);
	testsuite_check_passed ();
}

static void
test_checksum_lifecycle (void)
{
	static const guint8 digest[] = {
		0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
		0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
		0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
		0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
	};
	GMimeFilter *filter = g_mime_filter_checksum_new (G_CHECKSUM_SHA256), *copy;
	GByteArray *actual = g_byte_array_new ();
	guint8 bytes[64];
	char *text;
	size_t length;

	testsuite_check ("Checksum filters preserve input, copy accumulated state and reset finalized digests");
	g_assert_true (filter_chunk (filter, (const guint8 *) "a", 1, FALSE, actual));
	copy = g_mime_filter_copy (filter);
	g_assert_true (filter_chunk (filter, (const guint8 *) "bc", 2, TRUE, actual));
	g_assert_cmpmem (actual->data, actual->len, "abc", 3);
	length = g_mime_filter_checksum_get_digest (GMIME_FILTER_CHECKSUM (filter), bytes, sizeof (bytes));
	g_assert_cmpmem (bytes, length, digest, sizeof (digest));
	text = g_mime_filter_checksum_get_string (GMIME_FILTER_CHECKSUM (filter));
	g_assert_cmpstr (text, ==, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	g_free (text);

	g_mime_filter_reset (filter);
	g_byte_array_set_size (actual, 0);
	g_assert_true (filter_chunk (filter, (const guint8 *) "", 0, TRUE, actual));
	g_assert_cmpuint (actual->len, ==, 0);
	text = g_mime_filter_checksum_get_string (GMIME_FILTER_CHECKSUM (filter));
	g_assert_cmpstr (text, ==, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	g_free (text);
	g_object_unref (filter);

	g_assert_true (filter_chunk (copy, (const guint8 *) "", 0, TRUE, actual));
	text = g_mime_filter_checksum_get_string (GMIME_FILTER_CHECKSUM (copy));
	g_assert_cmpstr (text, ==, "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb");
	g_free (text);
	g_object_unref (copy);
	g_byte_array_unref (actual);
	testsuite_check_passed ();
}

static void
test_checksum_streams (void)
{
	static const char input[] = "a\0b\r\n\377\200c";
	GMimeStreamFilter *filtered;
	GMimeStream *memory;
	GMimeFilter *filter;
	GByteArray *actual;
	char buffer[3], *expected, *text;
	guint mode, pass;
	ssize_t n;

	testsuite_check ("Checksum filters hash binary stream reads and writes without changing their content");
	expected = g_compute_checksum_for_data (G_CHECKSUM_SHA512, (const guint8 *) input, sizeof (input) - 1);
	for (mode = 0; mode < 2; mode++) {
		memory = mode ? g_mime_stream_mem_new_with_buffer (input, sizeof (input) - 1, NULL) :
			g_mime_stream_mem_new ();
		filtered = g_mime_stream_filter_new (memory);
		filter = g_mime_filter_checksum_new (G_CHECKSUM_SHA512);
		g_mime_stream_filter_add (filtered, filter);
		for (pass = 0; pass < 2; pass++) {
			if (pass)
				g_assert_cmpint (g_mime_stream_reset (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
			if (mode) {
				actual = g_byte_array_new ();
				while ((n = g_mime_stream_read (GMIME_STREAM (filtered), buffer, sizeof (buffer), NULL, NULL)) > 0)
					g_byte_array_append (actual, (const guint8 *) buffer, n);
				g_assert_cmpint (n, ==, 0);
			} else {
				g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input, 2, NULL, NULL), ==, 2);
				g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input + 2, sizeof (input) - 3, NULL, NULL), ==, sizeof (input) - 3);
				g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
				actual = g_byte_array_ref (g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (memory)));
			}
			g_assert_cmpmem (actual->data, actual->len, input, sizeof (input) - 1);
			g_byte_array_unref (actual);
			text = g_mime_filter_checksum_get_string (GMIME_FILTER_CHECKSUM (filter));
			g_assert_cmpstr (text, ==, expected);
			g_free (text);
		}
		g_object_unref (filter);
		g_object_unref (filtered);
		g_object_unref (memory);
	}
	g_free (expected);
	testsuite_check_passed ();
}

static void
test_factory_preconditions (void)
{
	static const guint lengths[] = { 0, 59, 999, G_MAXUINT };
	static const char *names[] = { "base64;", "quoted-printable " };
	static const GMimeContentEncoding encodings[] = {
		GMIME_CONTENT_ENCODING_BASE64, GMIME_CONTENT_ENCODING_QUOTEDPRINTABLE
	};
	GMimeFilter *filter;
	guint kind, i, format;

	testsuite_check ("Filter factory argument validation follows the selected codec and preserves pass-through semantics");
	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*name != NULL*");
	g_assert_null (g_mime_filter_basic_create_encoder_by_name (NULL));
	g_test_assert_expected_messages ();
	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*name != NULL*");
	g_assert_null (g_mime_filter_basic_create_decoder_by_name (NULL));
	g_test_assert_expected_messages ();
	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*g_utf8_validate*");
	g_assert_null (g_mime_filter_basic_create_encoder_by_name ("\xff"));
	g_test_assert_expected_messages ();
	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*g_utf8_validate*");
	g_assert_null (g_mime_filter_basic_create_decoder_by_name ("\xff"));
	g_test_assert_expected_messages ();
	for (kind = 0; kind < 2; kind++) {
		for (format = 0; format < 2; format++) {
			for (i = 0; i < G_N_ELEMENTS (lengths); i++) {
				g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*max_line_length >= 60*");
				g_assert_null (g_mime_filter_basic_create_encoder_with_newline_format (encodings[kind], format, lengths[i]));
				g_test_assert_expected_messages ();
				g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*max_line_length >= 60*");
				g_assert_null (g_mime_filter_basic_create_encoder_by_name_with_newline_format (names[kind], format, lengths[i]));
				g_test_assert_expected_messages ();
			}
		}
	}
	for (i = 0; i < G_N_ELEMENTS (lengths); i++) {
		filter = g_mime_filter_basic_create_encoder_with_newline_format (GMIME_CONTENT_ENCODING_UUENCODE, GMIME_NEWLINE_FORMAT_DOS, lengths[i]);
		check_factory_vector (filter, GMIME_CONTENT_ENCODING_UUENCODE, TRUE);
		filter = g_mime_filter_basic_create_encoder_by_name_with_newline_format ("unknown", GMIME_NEWLINE_FORMAT_DOS, lengths[i]);
		check_factory_vector (filter, GMIME_CONTENT_ENCODING_UNSPECIFIED, TRUE);
	}
	for (kind = 0; kind <= GMIME_CONTENT_ENCODING_UUENCODE; kind++) {
		g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*newline_format ==*");
		g_assert_null (g_mime_filter_basic_create_encoder_with_newline_format (kind, (GMimeNewLineFormat) -1, 0));
		g_test_assert_expected_messages ();
	}
	g_test_expect_message ("gmime", G_LOG_LEVEL_CRITICAL, "*newline_format ==*");
	g_assert_null (g_mime_filter_basic_create_encoder_by_name_with_newline_format ("unknown", (GMimeNewLineFormat) 2, 0));
	g_test_assert_expected_messages ();
	testsuite_check_passed ();
}

static void
test_openpgp_offsets (void)
{
	const char preamble[] = "first line\nsecond line\n";
	char message[] = "first line\nsecond line\n-----BEGIN PGP MESSAGE-----\nbody\n-----END PGP MESSAGE-----\n";
	size_t length = sizeof message - 1;

	for (size_t split = 1; split < length; split++) {
		GMimeFilter *filter = g_mime_filter_openpgp_new ();
		size_t outlen, prespace;
		char *out;

		g_mime_filter_filter (filter, message, split, 0, &out, &outlen, &prespace);
		g_mime_filter_complete (filter, message + split, length - split, 0, &out, &outlen, &prespace);
		g_assert_cmpint (g_mime_filter_openpgp_get_begin_offset (GMIME_FILTER_OPENPGP (filter)), ==, sizeof preamble - 1);
		g_assert_cmpint (g_mime_filter_openpgp_get_end_offset (GMIME_FILTER_OPENPGP (filter)), ==, length);
		g_object_unref (filter);
	}
}

int main (int argc, char **argv)
{
	const char *datadir = "data/filters";
	struct stat st;
	int i;
	
	g_mime_init ();
	
	testsuite_init (argc, argv);
	
	//verbose = 4;
	
	for (i = 1; i < argc; i++) {
		if (argv[i][0] != '-') {
			datadir = argv[i];
			break;
		}
	}
	
	if (i < argc && (stat (datadir, &st) == -1 || !S_ISDIR (st.st_mode)))
		return 0;
	
	testsuite_start ("GMimeFilter");
	test_openpgp_offsets ();

	test_strip_streaming ();
	test_strip_long_runs ();
	test_strip_lifecycle ();
	test_strip_streams ();
	test_newline_streaming ();
	test_newline_long_runs ();
	test_newline_lifecycle ();
	test_newline_streams ();
	test_from_streaming ();
	test_from_lifecycle ();
	test_from_prespace ();
	test_from_many_lines ();
	test_from_quoted_printable ();
	test_from_streams ();
	test_pass_through_identity ();
	test_anonymize_bytes ();
	test_anonymize_lifecycle ();
	test_anonymize_streams ();
	test_charset_incremental ();
	test_charset_growth ();
	test_charset_lifecycle ();
	test_charset_streams ();
	test_pass_through_lifecycle ();
	test_pass_through_streams ();
	test_encoding_newline_lifecycle ();
	test_encoding_newline_streams ();
	test_factory_selection ();
	test_factory_names ();
	test_factory_newlines ();
	test_factory_preconditions ();
	test_checksum_lifecycle ();
	test_checksum_streams ();
	
	//test_charset_conversion (datadir, "chinese", "utf-8", "big5"); // Note: utf-8 -> big5 drops characters
	test_charset_conversion (datadir, "cyrillic", "utf-8", "cp1251");
	test_charset_conversion (datadir, "cyrillic", "cp1251", "utf-8");
	test_charset_conversion (datadir, "cyrillic", "utf-8", "iso-8859-5");
	test_charset_conversion (datadir, "cyrillic", "iso-8859-5", "utf-8");
	test_charset_conversion (datadir, "cyrillic", "utf-8", "koi8-r");
	test_charset_conversion (datadir, "cyrillic", "koi8-r", "utf-8");
	test_charset_conversion (datadir, "japanese", "utf-8", "iso-2022-jp");
	test_charset_conversion (datadir, "japanese", "iso-2022-jp", "utf-8");
	test_charset_conversion (datadir, "japanese", "utf-8", "shift-jis");
	test_charset_conversion (datadir, "japanese", "shift-jis", "utf-8");
	
	test_enriched (datadir, "enriched.txt", "enriched.html");
	test_enriched_tags ();
	test_enriched_lifecycle ();
	
	test_gzip_streaming ();
	test_gzip (datadir, "lorem-ipsum.txt");
	test_gunzip (datadir, "lorem-ipsum.txt");
	
	test_smtp_data (datadir, "smtp-input.txt", "smtp-output.txt");
	
	test_windows (datadir, "french-fable.cp1252.txt", "iso-8859-1", "windows-cp1252");
	
	testsuite_end ();
	
	g_mime_shutdown ();
	
	return testsuite_exit ();
}
