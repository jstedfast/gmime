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
#ifdef HAVE_SYS_MMAN_H
#include <sys/mman.h>
#endif
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <gmime/gmime.h>
#include <glib/gstdio.h>

#include "testsuite.h"

extern int verbose;

#define d(x) 
#define v(x) if (verbose > 3) x;

typedef struct {
	GMimeStreamMem parent_instance;
	size_t read_limit, write_limit;
	guint reads, writes, fail_read, fail_write, zero_write;
	gboolean fail_seek, fail_reset, fail_flush;
} BufferSource;

typedef GMimeStreamMemClass BufferSourceClass;

G_DEFINE_TYPE (BufferSource, buffer_source, GMIME_TYPE_STREAM_MEM)

static ssize_t
buffer_source_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	BufferSource *source = (BufferSource *) stream;

	if (++source->reads == source->fail_read) {
		errno = EIO;
		return -1;
	}
	return GMIME_STREAM_CLASS (buffer_source_parent_class)->read (stream, buf, MIN (len, source->read_limit), cancellable, error);
}

static ssize_t
buffer_source_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	BufferSource *source = (BufferSource *) stream;

	if (++source->writes == source->fail_write) {
		errno = ENOSPC;
		return -1;
	}
	if (source->writes == source->zero_write)
		return 0;
	return GMIME_STREAM_CLASS (buffer_source_parent_class)->write (stream, buf, MIN (len, source->write_limit), cancellable, error);
}

static gint64
buffer_source_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	if (((BufferSource *) stream)->fail_seek) {
		errno = ESPIPE;
		return -1;
	}
	return GMIME_STREAM_CLASS (buffer_source_parent_class)->seek (stream, offset, whence, cancellable, error);
}

static int
buffer_source_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	if (((BufferSource *) stream)->fail_reset) {
		errno = EIO;
		return -1;
	}
	return GMIME_STREAM_CLASS (buffer_source_parent_class)->reset (stream, cancellable, error);
}

static int
buffer_source_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	if (((BufferSource *) stream)->fail_flush) {
		errno = ENOSPC;
		return -1;
	}
	return 0;
}

static void
buffer_source_class_init (BufferSourceClass *klass)
{
	GMimeStreamClass *stream_class = GMIME_STREAM_CLASS (klass);

	stream_class->read = buffer_source_read;
	stream_class->write = buffer_source_write;
	stream_class->seek = buffer_source_seek;
	stream_class->reset = buffer_source_reset;
	stream_class->flush = buffer_source_flush;
}

static void
buffer_source_init (BufferSource *source)
{
	g_mime_stream_mem_set_byte_array (GMIME_STREAM_MEM (source), g_byte_array_new ());
	g_mime_stream_mem_set_owner (GMIME_STREAM_MEM (source), TRUE);
	source->read_limit = G_MAXSIZE;
	source->write_limit = G_MAXSIZE;
}

static BufferSource *
buffer_source_new (const char *data, size_t length)
{
	BufferSource *source = g_object_new (buffer_source_get_type (), NULL);

	if (length)
		g_byte_array_append (g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (source)),
				     (const guint8 *) data, length);
	return source;
}


static float
randf (int randfd)
{
	unsigned int value = 0;
	size_t nread = 0;
	ssize_t n;
	
	do {
		if ((n = read (randfd, ((char *) &value) + nread, sizeof (value) - nread)) > 0) {
			if ((nread += n) == sizeof (value))
				break;
		}
	} while (n == -1 && errno == EINTR);
	
	return (value * 1.0) / UINT_MAX;
}

static gboolean
streams_match (GMimeStream **streams, const char *filename)
{
	GMimeStreamPrivate *streams_priv = _g_mime_stream_get_private (streams[0]);
	char buf[4096], dbuf[4096], errstr[1024];
	gint64 len, totalsize, totalread = 0;
	size_t nread, size;
	ssize_t n;
	
	v({
		GMimeStreamPrivate *other_priv = _g_mime_stream_get_private (streams[1]);

		fprintf (stdout, "Matching original stream (%" G_GINT64_FORMAT " -> %" G_GINT64_FORMAT ") with %s (%" G_GINT64_FORMAT ", %" G_GINT64_FORMAT ")... ",
			 streams_priv->position, streams_priv->bound_end, filename,
			 other_priv->position, other_priv->bound_end);
	});

	if (streams_priv->bound_end != -1) {
		totalsize = streams_priv->bound_end - streams_priv->position;
	} else if ((len = g_mime_stream_length (streams[0], NULL, NULL)) == -1) {
		sprintf (errstr, "Error: Unable to get length of original stream: %s\n", g_strerror (errno));
		goto fail;
	} else if (len < (streams_priv->position - streams_priv->bound_start)) {
		sprintf (errstr, "Error: Overflow on original stream?\n");
		goto fail;
	} else {
		totalsize = len - (streams_priv->position - streams_priv->bound_start);
	}
	
	while (totalread <= totalsize) {
		if ((n = g_mime_stream_read (streams[0], buf, sizeof (buf), NULL, NULL)) <= 0)
			break;
		
		size = n;
		nread = 0;
		totalread += n;
		
		d(fprintf (stderr, "read %" G_GSIZE_FORMAT " bytes from stream[0]\n", size));
		
		do {
			if ((n = g_mime_stream_read (streams[1], dbuf + nread, size - nread, NULL, NULL)) <= 0) {
				d(fprintf (stderr, "stream[1] read() returned %" G_GSSIZE_FORMAT ", EOF\n", n));
				break;
			}
			d(fprintf (stderr, "read %" G_GSSIZE_FORMAT " bytes from stream[1]\n", n));
			nread += n;
		} while (nread < size);
		
		if (nread < size) {
			sprintf (errstr, "Error: `%s' appears to be truncated, short %" G_GSIZE_FORMAT "+ bytes\n",
				 filename, size - nread);
			goto fail;
		}
		
		if (memcmp (buf, dbuf, size) != 0) {
			sprintf (errstr, "Error: `%s': content does not match\n", filename);
			goto fail;
		} else {
			d(fprintf (stderr, "%" G_GSIZE_FORMAT " bytes identical\n", size));
		}
	}
	
	if (totalread < totalsize) {
		sprintf (errstr, "Error: expected more data from stream[0]\n");
		goto fail;
	}
	
	if ((n = g_mime_stream_read (streams[1], buf, sizeof (buf), NULL, NULL)) > 0) {
		sprintf (errstr, "Error: `%s' appears to contain extra content\n", filename);
		goto fail;
	}
	
	v(fputs ("passed\n", stdout));
	
	return TRUE;
	
 fail:
	
	v(fputs ("failed\n", stdout));
	v(fputs (errstr, stderr));
	
	return FALSE;
}

static void
test_stream_gets (GMimeStream *stream, const char *filename)
{
	char sbuf[100], rbuf[100];
	FILE *fp;
	
	/* '0x1a' character is treated as EOF (Ctrl+Z) on Windows if file is opened in text mode,
	 *  thus it's opened in binary mode.
	 */
	if (!(fp = fopen (filename, "r+b")))
		throw (exception_new ("could not open `%s': %s", filename, g_strerror (errno)));
	
	while (!g_mime_stream_eos (stream)) {
		rbuf[0] = '\0';
		g_mime_stream_buffer_gets (stream, sbuf, sizeof (sbuf), NULL, NULL);
		if (!fgets (rbuf, sizeof (rbuf), fp))
			break;
		
		if (strcmp (sbuf, rbuf) != 0)
			break;
	}
	
	fclose (fp);
	
	if (strcmp (sbuf, rbuf) != 0) {
		v(fprintf (stderr, "\tstream: \"%s\" (%" G_GSIZE_FORMAT ")\n", sbuf, strlen (sbuf)));
		v(fprintf (stderr, "\treal:   \"%s\" (%" G_GSIZE_FORMAT ")\n", rbuf, strlen (rbuf)));
		throw (exception_new ("streams did not match"));
	}
}

static void
test_stream_buffer_gets (const char *filename)
{
	GMimeStream *stream, *buffered = NULL;
	int fd;
	
	if ((fd = open (filename, O_RDONLY, 0)) == -1) {
		v(fprintf (stderr, "failed to open %s", filename));
		return;
	}
	
	stream = g_mime_stream_fs_new (fd);
	
	testsuite_check ("GMimeStreamBuffer::gets()");
	try {
		g_mime_stream_reset (stream, NULL, NULL);
		buffered = g_mime_stream_buffer_new (stream, GMIME_STREAM_BUFFER_BLOCK_READ);
		test_stream_gets (buffered, filename);
		testsuite_check_passed ();
	} catch (ex) {
		testsuite_check_failed ("GMimeStreamBuffer::gets() failed: %s",
					ex->message);
	} finally {
		g_object_unref (buffered);
	}
	
	g_object_unref (stream);
}


#if 0
static void
test_stream_mem (const char *filename)
{
	/* Note: this also tests g_mime_stream_write_to_stream */
	GMimeStream *stream, *fstream;
	int fd;
	
	if ((fd = open (filename, O_RDONLY, 0)) == -1) {
		v(fprintf (stderr, "failed to open %s: %s\n", filename, g_strerror (errno)));
		return;
	}
	
	testsuite_start ("GMimeStreamMem");
	
	fstream = g_mime_stream_fs_new (fd);
	stream = g_mime_stream_mem_new ();
	
	testsuite_check ("GMimeStreamMem::read()");
	try {
		if (g_mime_stream_write_to_stream (fstream, stream, NULL, NULL) == -1)
			throw (exception_new ("g_mime_stream_write_to_stream() failed"));
		
		if (g_mime_stream_length (stream, NULL, NULL) != g_mime_stream_length (fstream, NULL, NULL))
			throw (exception_new ("stream lengths didn't match"));
		
		test_stream_read (stream, filename);
		
		testsuite_check_passed ();
	} catch (ex) {
		testsuite_check_failed ("GMimeStreamMem::read() failed: %s",
					ex->message);
	} finally;
	
	g_object_unref (fstream);
	g_object_unref (stream);
	
	testsuite_end ();
}
#endif


static gboolean
check_stream_fs (const char *input, const char *output, const char *filename, gint64 start, gint64 end)
{
	GMimeStream *streams[2], *stream;
	Exception *ex = NULL;
	int fd[2];
	
	if ((fd[0] = open (input, O_RDONLY, 0)) == -1)
		return FALSE;
	
	if ((fd[1] = open (output, O_RDONLY, 0)) == -1) {
		close (fd[0]);
		return FALSE;
	}
	
	stream = g_mime_stream_fs_new (fd[0]);
	if (!g_mime_stream_fs_get_owner ((GMimeStreamFs *) stream)) {
		ex = exception_new ("GMimeStreamFs is not the owner `%s'", filename);
		g_object_unref (stream);
		close (fd[1]);
		throw (ex);
	}
	
	streams[0] = g_mime_stream_substream (stream, start, end, NULL, NULL);
	g_object_unref (stream);
	if (g_mime_stream_fs_get_owner ((GMimeStreamFs *) streams[0])) {
		ex = exception_new ("GMimeStreamFs substream should not be the owner `%s'", filename);
		g_object_unref (stream);
		close (fd[1]);
		throw (ex);
	}
	
	streams[1] = g_mime_stream_pipe_new (fd[1]);
	
	if (!streams_match (streams, filename)) {
		ex = exception_new ("GMimeStreamFs streams did not match for `%s'", filename);
		goto cleanup;
	}
	
	if (!g_mime_stream_eos (streams[0])) {
		ex = exception_new ("GMimeStreamFs is not at the end-of-stream `%s'", filename);
		goto cleanup;
	}
	
	if (g_mime_stream_reset (streams[0], NULL, NULL) != 0 ||
	    g_mime_stream_tell (streams[0], NULL) != start ||
	    g_mime_stream_eos (streams[0]) != (start == end)) {
		ex = exception_new ("GMimeStreamFs did not properly reset `%s'", filename);
		goto cleanup;
	}
	
cleanup:
	
	g_object_unref (streams[0]);
	g_object_unref (streams[1]);
	
	if (ex != NULL)
		throw (ex);
	
	return TRUE;
}

static gboolean
check_stream_file (const char *input, const char *output, const char *filename, gint64 start, gint64 end)
{
	GMimeStream *streams[2], *stream;
	Exception *ex = NULL;
	FILE *fp[2];
	
	if (!(fp[0] = fopen (input, "r")))
		return FALSE;
	
	if (!(fp[1] = fopen (output, "r"))) {
		fclose (fp[0]);
		return FALSE;
	}
	
	stream = g_mime_stream_file_new (fp[0]);
	if (!g_mime_stream_file_get_owner ((GMimeStreamFile *) stream)) {
		ex = exception_new ("GMimeStreamFile is not the owner `%s'", filename);
		g_object_unref (stream);
		fclose (fp[1]);
		throw (ex);
	}
	
	streams[0] = g_mime_stream_substream (stream, start, end, NULL, NULL);
	g_object_unref (stream);
	if (g_mime_stream_file_get_owner ((GMimeStreamFile *) streams[0])) {
		ex = exception_new ("GMimeStreamFile substream should not be the owner `%s'", filename);
		g_object_unref (stream);
		fclose (fp[1]);
		throw (ex);
	}
	
	streams[1] = g_mime_stream_file_new (fp[1]);
	
	if (!streams_match (streams, filename)) {
		ex = exception_new ("GMimeStreamFile streams did not match for `%s'", filename);
		goto cleanup;
	}
	
	if (!g_mime_stream_eos (streams[0])) {
		ex = exception_new ("GMimeStreamFile is not at the end-of-stream `%s'", filename);
		goto cleanup;
	}
	
	if (g_mime_stream_reset (streams[0], NULL, NULL) != 0 ||
	    g_mime_stream_tell (streams[0], NULL) != start ||
	    g_mime_stream_eos (streams[0]) != (start == end)) {
		ex = exception_new ("GMimeStreamFile did not properly reset `%s'", filename);
		goto cleanup;
	}
	
cleanup:
	
	g_object_unref (streams[0]);
	g_object_unref (streams[1]);
	
	if (ex != NULL)
		throw (ex);
	
	return TRUE;
}

#ifdef HAVE_MMAP
static gboolean
check_stream_mmap (const char *input, const char *output, const char *filename, gint64 start, gint64 end)
{
	GMimeStream *streams[2], *stream;
	Exception *ex = NULL;
	int fd[2];
	
	if ((fd[0] = open (input, O_RDONLY, 0)) == -1)
		return FALSE;
	
	if ((fd[1] = open (output, O_RDONLY, 0)) == -1) {
		close (fd[0]);
		return FALSE;
	}
	
	stream = g_mime_stream_mmap_new (fd[0], PROT_READ, MAP_PRIVATE, NULL);
	if (!g_mime_stream_mmap_get_owner ((GMimeStreamMmap *) stream)) {
		ex = exception_new ("GMimeStreamMmap is not the owner `%s'", filename);
		g_object_unref (stream);
		close (fd[1]);
		throw (ex);
	}
	
	streams[0] = g_mime_stream_substream (stream, start, end, NULL, NULL);
	g_object_unref (stream);
	if (g_mime_stream_mmap_get_owner ((GMimeStreamMmap *) streams[0])) {
		ex = exception_new ("GMimeStreamMmap substream should not be the owner `%s'", filename);
		g_object_unref (stream);
		close (fd[1]);
		throw (ex);
	}
	
	/* The reference file may be empty, which cannot be mmap'd. */
	streams[1] = g_mime_stream_fs_new (fd[1]);
	
	if (!streams_match (streams, filename)) {
		ex = exception_new ("GMimeStreamMmap streams did not match for `%s'", filename);
		goto cleanup;
	}
	
	if (!g_mime_stream_eos (streams[0])) {
		ex = exception_new ("GMimeStreamMmap is not at the end-of-stream `%s'", filename);
		goto cleanup;
	}
	
	if (g_mime_stream_reset (streams[0], NULL, NULL) != 0 ||
	    g_mime_stream_tell (streams[0], NULL) != start ||
	    g_mime_stream_eos (streams[0]) != (start == end)) {
		ex = exception_new ("GMimeStreamMmap did not properly reset `%s'", filename);
		goto cleanup;
	}
	
cleanup:
	
	g_object_unref (streams[0]);
	g_object_unref (streams[1]);
	
	if (ex != NULL)
		throw (ex);
	
	return TRUE;
}
#endif /* HAVE_MMAP */

static gboolean
check_stream_buffer (const char *input, const char *output, const char *filename, gint64 start, gint64 end)
{
	GMimeStream *streams[2], *stream;
	Exception *ex = NULL;
	int fd[2];
	
	if ((fd[0] = open (input, O_RDONLY, 0)) == -1)
		return FALSE;
	
	if ((fd[1] = open (output, O_RDONLY, 0)) == -1) {
		close (fd[0]);
		return FALSE;
	}
	
	streams[0] = g_mime_stream_fs_new (fd[0]);
	stream = g_mime_stream_buffer_new (streams[0], GMIME_STREAM_BUFFER_BLOCK_READ);
	g_object_unref (streams[0]);
	streams[0] = g_mime_stream_substream (stream, start, end, NULL, NULL);
	g_object_unref (stream);
	
	streams[1] = g_mime_stream_fs_new (fd[1]);
	
	if (!streams_match (streams, filename))
		ex = exception_new ("GMimeStreamBuffer (Block Mode) streams did not match for `%s'", filename);
	else if (g_mime_stream_reset (streams[0], NULL, NULL) != 0 ||
		 g_mime_stream_tell (streams[0], NULL) != start ||
		 g_mime_stream_eos (streams[0]) != (start == end))
		ex = exception_new ("GMimeStreamBuffer (Block Mode) did not properly reset `%s'", filename);
	
	g_object_unref (streams[0]);
	g_object_unref (streams[1]);
	
	if (ex != NULL)
		throw (ex);
	
	return TRUE;
}

static gboolean
check_stream_gio (const char *input, const char *output, const char *filename, gint64 start, gint64 end)
{
	GMimeStream *streams[2];
	Exception *ex = NULL;
	GMimeStream *stream;
	GFile *file;
	int fd;
	
	if (!(file = g_file_new_for_path (input)))
		return FALSE;
	
	if ((fd = open (output, O_RDONLY, 0)) == -1) {
		g_object_unref (file);
		return FALSE;
	}
	
	stream = g_mime_stream_gio_new (file);
	if (!g_mime_stream_gio_get_owner ((GMimeStreamGIO *) stream)) {
		ex = exception_new ("GMimeStreamGIO is not the owner `%s'", filename);
		g_object_unref (stream);
		close (fd);
		throw (ex);
	}
	
	streams[0] = g_mime_stream_substream (stream, start, end, NULL, NULL);
	g_object_unref (stream);
	if (g_mime_stream_gio_get_owner ((GMimeStreamGIO *) streams[0])) {
		ex = exception_new ("GMimeStreamGIO substream should not be the owner `%s'", filename);
		g_object_unref (stream);
		close (fd);
		throw (ex);
	}
	
	streams[1] = g_mime_stream_fs_new (fd);
	
	if (!streams_match (streams, filename)) {
		ex = exception_new ("GMimeStreamGIO streams did not match for `%s'", filename);
		goto cleanup;
	}
	
	if (!g_mime_stream_eos (streams[0])) {
		ex = exception_new ("GMimeStreamGIO is not at the end-of-stream `%s'", filename);
		goto cleanup;
	}
	
	if (g_mime_stream_reset (streams[0], NULL, NULL) != 0 ||
	    g_mime_stream_tell (streams[0], NULL) != start ||
	    g_mime_stream_eos (streams[0]) != (start == end)) {
		ex = exception_new ("GMimeStreamGIO did not properly reset `%s'", filename);
		goto cleanup;
	}
	
cleanup:
	
	g_object_unref (streams[0]);
	g_object_unref (streams[1]);
	
	if (ex != NULL)
		throw (ex);
	
	return TRUE;
}


typedef gboolean (* checkFunc) (const char *, const char *, const char *, gint64, gint64);

static struct {
	const char *what;
	checkFunc check;
} checks[] = {
	{ "GMimeStreamFs",     check_stream_fs     },
	{ "GMimeStreamFile",   check_stream_file   },
#ifdef HAVE_MMAP
	{ "GMimeStreamMmap",   check_stream_mmap   },
#endif /* HAVE_MMAP */
	{ "GMimeStreamBuffer", check_stream_buffer },
	{ "GMimeStreamGIO",    check_stream_gio    },
};

static void
test_stream_reset_bounds (void)
{
	static const char data[] = "0123456789";
	static const struct {
		gint64 start, end;
	} bounds[] = {
		{ 0, 0 }, { 5, 5 }, { 10, 10 },
		{ 0, 1 }, { 4, 9 }, { 9, 10 },
		{ 0, -1 }, { 5, -1 }, { 10, -1 },
	};
	GError *error = NULL;
	char *directory, *input, *output;
	gint64 start, end, length;
	guint i, j;

	directory = g_dir_make_tmp ("gmime-stream-reset-XXXXXX", &error);
	g_assert_no_error (error);
	g_assert_nonnull (directory);
	input = g_build_filename (directory, "input", NULL);
	output = g_build_filename (directory, "output", NULL);
	g_assert_true (g_file_set_contents (input, data, sizeof (data) - 1, &error));
	g_assert_no_error (error);

	for (i = 0; i < G_N_ELEMENTS (bounds); i++) {
		start = bounds[i].start;
		end = bounds[i].end;
		length = (end == -1 ? (gint64) sizeof (data) - 1 : end) - start;
		g_assert_true (g_file_set_contents (output, data + start, length, &error));
		g_assert_no_error (error);

		for (j = 0; j < G_N_ELEMENTS (checks); j++) {
			testsuite_check ("%s reset with bounds %" G_GINT64_FORMAT ",%" G_GINT64_FORMAT,
					 checks[j].what, start, end);
			try {
				if (!checks[j].check (input, output, "reset bounds", start, end))
					throw (exception_new ("could not open stream fixtures"));
				testsuite_check_passed ();
			} catch (ex) {
				testsuite_check_failed ("%s", ex->message);
			} finally;
		}
	}

	g_assert_cmpint (g_unlink (input), ==, 0);
	g_assert_cmpint (g_unlink (output), ==, 0);
	g_assert_cmpint (g_rmdir (directory), ==, 0);
	g_free (input);
	g_free (output);
	g_free (directory);
}


static void
test_streams (GDir *dir, const char *datadir, const char *filename)
{
	char inpath[256], outpath[256], *p, *q, *o;
	const char *dent, *d;
	gint64 start, end;
	size_t n;
	guint i;
	
	p = g_stpcpy (inpath, datadir);
	*p++ = G_DIR_SEPARATOR;
	p = g_stpcpy (p, "input");
	*p++ = G_DIR_SEPARATOR;
	strcpy (p, filename);
	
	q = g_stpcpy (outpath, datadir);
	*q++ = G_DIR_SEPARATOR;
	q = g_stpcpy (q, "output");
	*q++ = G_DIR_SEPARATOR;
	*q = '\0';
	
	n = strlen (filename);
	
	while ((dent = g_dir_read_name (dir))) {
		if (strncmp (dent, filename, n) != 0 || dent[n] != '_')
			continue;
		
		d = dent + n + 1;
		if ((start = strtol (d, &o, 10)) < 0 || *o != ',')
			continue;
		
		d = o + 1;
		
		if ((((end = strtol (d, &o, 10)) < start) && end != -1) || *o != '\0')
			continue;
		
		strcpy (q, dent);
		
		for (i = 0; i < G_N_ELEMENTS (checks); i++) {
			testsuite_check ("%s on `%s'", checks[i].what, dent);
			try {
				if (!checks[i].check (inpath, outpath, dent, start, end)) {
					testsuite_check_warn ("%s could not open `%s'",
							      checks[i].what, dent);
				} else {
					testsuite_check_passed ();
				}
			} catch (ex) {
				testsuite_check_failed ("%s on `%s' failed: %s", checks[i].what,
							dent, ex->message);
			} finally;
		}
	}
	
	g_dir_rewind (dir);
}


static size_t
gen_random_stream (int randfd, GMimeStream *stream)
{
	size_t nwritten, buflen, total = 0, size;
	char buf[4096];
	ssize_t n;
	
	/* read between 4k and 14k bytes */
	size = 4096 + (size_t) (10240 * randf (randfd));
	v(fprintf (stdout, "Generating %" G_GSIZE_FORMAT " bytes of random data... ", size));
	v(fflush (stdout));
	
	while (total < size) {
		buflen = size - total > sizeof (buf) ? sizeof (buf) : size - total;
		
		nwritten = 0;
		do {
			if ((n = read (randfd, buf + nwritten, buflen - nwritten)) > 0)
				nwritten += n;
		} while (nwritten < buflen);
		
		nwritten = 0;
		do {
			if ((n = g_mime_stream_write (stream, buf + nwritten, buflen - nwritten, NULL, NULL)) <= 0)
				break;
			nwritten += n;
			total += n;
		} while (nwritten < buflen);
		
		if (nwritten < buflen)
			break;
	}
	
	g_mime_stream_flush (stream, NULL, NULL);
	g_mime_stream_reset (stream, NULL, NULL);
	
	v(fputs ("done\n", stdout));
	
	return size;
}

static int
gen_test_data (const char *datadir, char **stream_name)
{
	GMimeStream *istream, *ostream, *stream;
	char input[256], output[256], *name, *p;
	gint64 start, end, len, size;
	int randfd, fd, i;
	
	if ((randfd = open ("/dev/urandom", O_RDONLY)) == -1)
		return -1;
	
	name = g_stpcpy (input, datadir);
	*name++ = G_DIR_SEPARATOR;
	name = g_stpcpy (name, "input");
	
	p = g_stpcpy (output, datadir);
	*p++ = G_DIR_SEPARATOR;
	p = g_stpcpy (p, "output");
	
	g_mkdir_with_parents (input, 0755);
	g_mkdir_with_parents (output, 0755);
	
	*name++ = G_DIR_SEPARATOR;
	strcpy (name, "streamXXXXXX");
	
	if ((fd = g_mkstemp (input)) == -1) {
		close (randfd);
		return -1;
	}
	
	*stream_name = g_strdup (name);
	
	*p++ = G_DIR_SEPARATOR;
	p = g_stpcpy (p, name);
	*p++ = '_';
	
	istream = g_mime_stream_fs_new (fd);
	size = gen_random_stream (randfd, istream);
	
	for (i = 0; i < 64; i++) {
	retry:
		start = (gint64) (size * randf (randfd));
		len = (gint64) (size * randf (randfd));
		if (start + len > size) {
			end = -1;
		} else {
			end = start + len;
		}
		
		sprintf (p, "%" G_GINT64_FORMAT ",%" G_GINT64_FORMAT, start, end);
		
		if ((fd = open (output, O_CREAT | O_EXCL | O_TRUNC | O_WRONLY, 0666)) == -1)
			goto retry;
		
		ostream = g_mime_stream_fs_new (fd);
		stream = g_mime_stream_substream (istream, start, end, NULL, NULL);
		g_mime_stream_write_to_stream (stream, ostream, NULL, NULL);
		g_mime_stream_flush (ostream, NULL, NULL);
		g_object_unref (ostream);
		g_object_unref (stream);
	}
	
	g_object_unref (istream);
	close (randfd);
	
	return 0;
}

static void
test_null_measure_write (void)
{
	GMimeStreamNullPrivate *priv;
	GMimeStream *stream = g_mime_stream_null_new ();
	GMimeStreamNull *null = GMIME_STREAM_NULL (stream);
	char buf[4];

	testsuite_check ("Measuring writes retain a high-water length and cumulative statistics");
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 0);
	g_assert_false (g_mime_stream_null_get_count_newlines (null));
	g_mime_stream_null_set_count_newlines (null, TRUE);
	g_assert_cmpint (g_mime_stream_write (stream, "a\nbc", 4, NULL, NULL), ==, 4);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 4);
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_write (stream, "Z\n", 2, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 4);
	priv = _g_mime_stream_null_get_private (null);

	g_assert_cmpuint (priv->written, ==, 6);
	g_assert_cmpuint (priv->newlines, ==, 2);
	g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 4);
	g_assert_cmpint (g_mime_stream_write (stream, "\0X", 2, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 6);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 6);
	g_assert_cmpuint (priv->written, ==, 8);
	g_assert_cmpint (g_mime_stream_flush (stream, NULL, NULL), ==, 0);

	memset (buf, 0x5a, sizeof (buf));
	errno = 0;
	g_assert_cmpint (g_mime_stream_read (stream, buf, sizeof (buf), NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpmem (buf, sizeof (buf), "ZZZZ", 4);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 6);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 6);
	g_assert_cmpint (g_mime_stream_read (stream, buf, 0, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_write (stream, "", 0, NULL, NULL), ==, 0);
	g_mime_stream_null_set_count_newlines (null, FALSE);
	g_assert_cmpint (g_mime_stream_write (stream, "\n", 1, NULL, NULL), ==, 1);
	g_assert_cmpuint (priv->newlines, ==, 2);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 7);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_null_measure_seek (void)
{
	GMimeStreamNullPrivate *priv;
	GMimeStream *stream = g_mime_stream_null_new ();
	guint32 random = 1024;
	gint64 offset, position;
	guint i;

	testsuite_check ("Measuring seeks validate all origins without changing length or statistics");
	g_assert_cmpint (g_mime_stream_null_set_length (GMIME_STREAM_NULL (stream), 1024, NULL), ==, 0);
	for (i = 0; i < 128; i++) {
		random = random * 1664525 + 1013904223;
		position = random % 1025;
		g_assert_cmpint (g_mime_stream_seek (stream, position, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, position);
		offset = -(position / 2);
		position += offset;
		g_assert_cmpint (g_mime_stream_seek (stream, offset, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, position);
		offset = (1024 - position) / 2;
		position += offset;
		g_assert_cmpint (g_mime_stream_seek (stream, offset, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, position);
		g_assert_cmpint (g_mime_stream_seek (stream, position - 1024, GMIME_STREAM_SEEK_END, NULL, NULL), ==, position);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 1024);
	}
	position = g_mime_stream_tell (stream, NULL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, -1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, 1025, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, -1025, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, -1025, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, 0, (GMimeSeekWhence) 99, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, position);
	priv = _g_mime_stream_null_get_private (GMIME_STREAM_NULL (stream));

	g_assert_cmpuint (priv->written, ==, 0);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_null_measure_length (void)
{
	GError *error = NULL;
	GMimeStreamNullPrivate *priv;
	GMimeStream *stream = g_mime_stream_null_new ();
	GMimeStreamNull *null = GMIME_STREAM_NULL (stream);

	testsuite_check ("Setting measured length clamps position without recording output");
	g_mime_stream_null_set_count_newlines (null, TRUE);
	g_assert_cmpint (g_mime_stream_write (stream, "1234\n", 5, NULL, NULL), ==, 5);
	g_assert_cmpint (g_mime_stream_seek (stream, 2, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_null_set_length (null, 10, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 10);
	g_assert_cmpint (g_mime_stream_seek (stream, 9, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 9);
	g_assert_cmpint (g_mime_stream_null_set_length (null, 3, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 3);
	priv = _g_mime_stream_null_get_private (null);

	g_assert_cmpuint (priv->written, ==, 5);
	g_assert_cmpuint (priv->newlines, ==, 1);
	g_assert_cmpint (g_mime_stream_null_set_length (null, -1, &error), ==, -1);
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error (&error);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_null_set_length (null, 0, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 0);
	g_assert_cmpuint (priv->written, ==, 5);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 0);
	g_assert_cmpuint (priv->written, ==, 0);
	g_assert_cmpuint (priv->newlines, ==, 0);
	g_assert_true (g_mime_stream_null_get_count_newlines (null));
	/* Native close remains a no-op rather than managed disposal. */
	g_assert_cmpint (g_mime_stream_close (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_write (stream, "\n", 1, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 1);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_null_measure_bounds (void)
{
	GMimeStreamPrivate *stream_priv;
	GMimeStreamPrivate *stream_priv2;
	GMimeStreamNullPrivate *sub_priv;
	GMimeStreamNullPrivate *null_priv;
	GMimeStream *stream = g_mime_stream_null_new (), *sub;
	GMimeStreamNull *null = GMIME_STREAM_NULL (stream);

	testsuite_check ("Measuring streams retain native bounds and independent substream statistics");
	g_mime_stream_construct (stream, 10, 14);
	g_mime_stream_null_set_count_newlines (null, TRUE);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 4);
	sub = g_mime_stream_substream (stream, 11, -1, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_cmpint (g_mime_stream_length (sub, NULL, NULL), ==, 3);
	g_object_unref (sub);
	g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 10);
	g_assert_cmpint (g_mime_stream_write (stream, "a\nb\n\n", 5, NULL, NULL), ==, 4);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 14);
	null_priv = _g_mime_stream_null_get_private (null);

	g_assert_cmpuint (null_priv->written, ==, 4);
	g_assert_cmpuint (null_priv->newlines, ==, 2);
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (stream, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, -1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_assert_cmpint (g_mime_stream_null_set_length (null, 2, NULL), ==, 0);
	stream_priv = _g_mime_stream_get_private (stream);

	g_assert_cmpint (stream_priv->bound_end, ==, 12);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 12);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 10);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 2);
	g_assert_cmpuint (null_priv->written, ==, 0);
	g_assert_cmpint (g_mime_stream_null_set_length (null, 6, NULL), ==, 0);
	stream_priv2 = _g_mime_stream_get_private (stream);

	g_assert_cmpint (stream_priv2->bound_end, ==, 16);
	sub = g_mime_stream_substream (stream, 11, -1, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_cmpint (g_mime_stream_length (sub, NULL, NULL), ==, 5);
	g_assert_cmpint (g_mime_stream_write (sub, "abc", 3, NULL, NULL), ==, 3);
	sub_priv = _g_mime_stream_null_get_private (GMIME_STREAM_NULL (sub));

	g_assert_cmpuint (sub_priv->written, ==, 3);
	g_assert_cmpuint (null_priv->written, ==, 0);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 10);
	g_object_unref (sub);
	sub = g_mime_stream_substream (stream, 11, 13, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_cmpint (g_mime_stream_length (sub, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_write (sub, "abcd", 4, NULL, NULL), ==, 2);
	g_object_unref (sub);
	g_object_unref (stream);

	stream = g_mime_stream_null_new ();
	g_mime_stream_construct (stream, 10, -1);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 10);
	g_assert_cmpint (g_mime_stream_write (stream, "abcd", 4, NULL, NULL), ==, 4);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 4);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 10);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 0);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_null_measure_integration (void)
{
	GMimeStreamNullPrivate *outputs_priv;
	GMimeStreamNullPrivate *stream_null_priv;
	GMimeStreamNullPrivate *stream_null_priv2;
	GMimeStreamNullPrivate *priv;
	const char input[] = "a\nb\0cdefghijklmnopqrstuvwxyz0123456789";
	GMimeStreamFilter *filtered;
	GMimeStreamCat *cat;
	GMimeStream *outputs[2], *tail;
	GMimeFilter *filter;
	GByteArray *bytes;
	guint i, newlines = 0;
	char buf[4];

	testsuite_check ("Measuring sinks match encoded output and support chained write extents");
	outputs[0] = g_mime_stream_null_new ();
	outputs[1] = g_mime_stream_mem_new ();
	g_mime_stream_null_set_count_newlines (GMIME_STREAM_NULL (outputs[0]), TRUE);
	for (i = 0; i < G_N_ELEMENTS (outputs); i++) {
		filtered = g_mime_stream_filter_new (outputs[i]);
		filter = g_mime_filter_basic_new (GMIME_CONTENT_ENCODING_BASE64, TRUE);
		g_mime_stream_filter_add (filtered, filter);
		g_object_unref (filter);
		g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (filtered), input, sizeof (input) - 1, NULL, NULL), ==, sizeof (input) - 1);
		/* Include encoder completion output in the measured size. */
		g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (filtered), NULL, NULL), ==, 0);
		g_object_unref (filtered);
	}
	bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (outputs[1]));
	for (i = 0; i < bytes->len; i++)
		newlines += bytes->data[i] == '\n';
	g_assert_cmpint (g_mime_stream_length (outputs[0], NULL, NULL), ==, bytes->len);
	outputs_priv = _g_mime_stream_null_get_private (GMIME_STREAM_NULL (outputs[0]));

	g_assert_cmpuint (outputs_priv->written, ==, bytes->len);
	stream_null_priv = _g_mime_stream_null_get_private (GMIME_STREAM_NULL (outputs[0]));

	g_assert_cmpuint (stream_null_priv->newlines, ==, newlines);
	g_object_unref (outputs[1]);

	g_assert_cmpint (g_mime_stream_reset (outputs[0], NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_null_set_length (GMIME_STREAM_NULL (outputs[0]), 2, NULL), ==, 0);
	tail = g_mime_stream_null_new ();
	cat = g_mime_stream_cat_new ();
	g_mime_stream_cat_add_source (cat, outputs[0]);
	g_mime_stream_cat_add_source (cat, tail);
	g_assert_cmpint (g_mime_stream_write (GMIME_STREAM (cat), "abcde", 5, NULL, NULL), ==, 5);
	g_assert_cmpint (g_mime_stream_length (outputs[0], NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_length (tail, NULL, NULL), ==, 3);
	stream_null_priv2 = _g_mime_stream_null_get_private (GMIME_STREAM_NULL (outputs[0]));

	g_assert_cmpuint (stream_null_priv2->written, ==, 2);
	priv = _g_mime_stream_null_get_private (GMIME_STREAM_NULL (tail));

	g_assert_cmpuint (priv->written, ==, 3);
	g_assert_cmpint (g_mime_stream_flush (GMIME_STREAM (cat), NULL, NULL), ==, 0);
	errno = 0;
	g_assert_cmpint (g_mime_stream_read (GMIME_STREAM (cat), buf, sizeof (buf), NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_tell (GMIME_STREAM (cat), NULL), ==, 5);
	g_object_unref (cat);
	g_object_unref (tail);
	g_object_unref (outputs[0]);
	testsuite_check_passed ();
}

static void
test_null_measure_overflow (void)
{
	GMimeStreamNullPrivate *priv;
	GMimeStream *stream = g_mime_stream_null_new ();
	GMimeStreamNull *null = GMIME_STREAM_NULL (stream);

	testsuite_check ("Measuring position and counter overflow fail without changing state");
	g_assert_cmpint (g_mime_stream_null_set_length (null, G_MAXINT64, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_seek (stream, -1, GMIME_STREAM_SEEK_END, NULL, NULL), ==, G_MAXINT64 - 1);
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (stream, "xy", 2, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, G_MAXINT64 - 1);
	priv = _g_mime_stream_null_get_private (null);

	g_assert_cmpuint (priv->written, ==, 0);
	g_assert_cmpint (g_mime_stream_write (stream, "x", 1, NULL, NULL), ==, 1);
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (stream, "\n", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, G_MAXINT64);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, G_MAXINT64);
	g_assert_cmpuint (priv->written, ==, 1);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, G_MININT64, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	priv->written = G_MAXSIZE;
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (stream, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 0);
	g_assert_cmpuint (priv->written, ==, G_MAXSIZE);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (stream, "", (size_t) G_MAXSSIZE + 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 0);
	priv->newlines = G_MAXSIZE;
	g_mime_stream_null_set_count_newlines (null, TRUE);
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (stream, "\n", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_assert_cmpuint (priv->written, ==, 0);
	g_assert_cmpuint (priv->newlines, ==, G_MAXSIZE);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 0);
	g_mime_stream_construct (stream, G_MAXINT64 - 1, -1);
	g_assert_cmpint (g_mime_stream_null_set_length (null, 1, NULL), ==, 0);
	errno = 0;
	g_assert_cmpint (g_mime_stream_null_set_length (null, 2, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, G_MAXINT64);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (stream, 2, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EOVERFLOW);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_buffer_reads (void)
{
	char input[8193], output[8193];
	BufferSource *source;
	GMimeStream *buffered, *sub;
	guint i;

	testsuite_check ("Buffered reads preserve bytes and positions across cached seeks, direct reads and reset");
	for (i = 0; i < sizeof (input); i++)
		input[i] = '!' + i % 90;
	source = buffer_source_new (input, sizeof (input));
	buffered = g_mime_stream_buffer_new (GMIME_STREAM (source), GMIME_STREAM_BUFFER_BLOCK_READ);
	g_assert_cmpint (g_mime_stream_read (buffered, output, 3, NULL, NULL), ==, 3);
	g_assert_cmpmem (output, 3, input, 3);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_tell (GMIME_STREAM (source), NULL), ==, 4096);
	g_assert_false (g_mime_stream_eos (buffered));
	source->fail_seek = TRUE;
	g_assert_cmpint (g_mime_stream_seek (buffered, -2, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_seek (buffered, 1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_seek (buffered, 0, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_read (buffered, output, 5, NULL, NULL), ==, 5);
	g_assert_cmpmem (output, 5, input + 1, 5);
	g_assert_cmpint (g_mime_stream_seek (buffered, 100, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 100);
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (buffered, 5000, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ESPIPE);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 100);
	g_assert_cmpint (g_mime_stream_seek (buffered, -3, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	source->fail_seek = FALSE;
	g_assert_cmpint (g_mime_stream_seek (buffered, 5000, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 5000);
	g_assert_cmpint (g_mime_stream_read (buffered, output, 4096, NULL, NULL), ==, sizeof (input) - 5000);
	g_assert_cmpmem (output, sizeof (input) - 5000, input + 5000, sizeof (input) - 5000);
	g_assert_true (g_mime_stream_eos (buffered));
	g_assert_cmpint (g_mime_stream_seek (buffered, -3, GMIME_STREAM_SEEK_END, NULL, NULL), ==, sizeof (input) - 3);
	g_assert_cmpint (g_mime_stream_read (buffered, output, sizeof (output), NULL, NULL), ==, 3);
	g_assert_cmpmem (output, 3, input + sizeof (input) - 3, 3);
	g_assert_cmpint (g_mime_stream_reset (buffered, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_length (buffered, NULL, NULL), ==, sizeof (input));
	g_assert_cmpint (g_mime_stream_read (buffered, output, sizeof (output), NULL, NULL), ==, sizeof (input));
	g_assert_cmpmem (output, sizeof (output), input, sizeof (input));
	g_assert_cmpint (g_mime_stream_read (buffered, output, 1, NULL, NULL), ==, 0);
	sub = g_mime_stream_substream (buffered, 10, 20, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_cmpint (g_mime_stream_read (sub, output, sizeof (output), NULL, NULL), ==, 10);
	g_assert_cmpmem (output, 10, input + 10, 10);
	g_object_unref (sub);
	g_object_unref (buffered);
	g_object_unref (source);
	testsuite_check_passed ();
}

static void
test_buffer_bounds (void)
{
	GMimeStream *source = g_mime_stream_mem_new_with_buffer ("0123456789", 10, NULL), *buffered;
	char output[8];

	testsuite_check ("Buffered end-relative seeks honor nonzero bounds and reject invalid positions");
	g_mime_stream_construct (source, 2, 8);
	buffered = g_mime_stream_buffer_new (source, GMIME_STREAM_BUFFER_BLOCK_READ);
	g_assert_cmpint (g_mime_stream_read (buffered, output, 2, NULL, NULL), ==, 2);
	g_assert_cmpmem (output, 2, "23", 2);
	g_assert_false (g_mime_stream_eos (buffered));
	g_assert_cmpint (g_mime_stream_seek (buffered, -2, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 6);
	g_assert_cmpint (g_mime_stream_read (buffered, output, sizeof (output), NULL, NULL), ==, 2);
	g_assert_cmpmem (output, 2, "67", 2);
	g_assert_true (g_mime_stream_eos (buffered));
	errno = 0;
	g_assert_cmpint (g_mime_stream_seek (buffered, 1, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_assert_cmpint (g_mime_stream_seek (buffered, -1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_seek (buffered, 0, (GMimeSeekWhence) 99, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 8);
	g_assert_cmpint (g_mime_stream_reset (buffered, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_read (buffered, output, sizeof (output), NULL, NULL), ==, 6);
	g_assert_cmpmem (output, 6, "234567", 6);
	g_object_unref (buffered);
	g_object_unref (source);
	testsuite_check_passed ();
}

static void
test_buffer_read_errors (void)
{
	GError *error = NULL;
	char input[8193] = { 0 }, output[8193];
	BufferSource *source;
	GMimeStream *buffered;
	guint mode;

	testsuite_check ("Buffered reads propagate errors without losing cached bytes or advancing on failed reset");
	for (mode = 0; mode < 2; mode++) {
		source = buffer_source_new (input, sizeof (input));
		buffered = g_mime_stream_buffer_new (GMIME_STREAM (source), mode);
		source->fail_read = 1;
		g_assert_cmpint (g_mime_stream_read (buffered, output, 1, NULL, &error), ==, -1);
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);
		source->fail_read = 2;
		errno = 0;
		g_assert_cmpint (g_mime_stream_read (buffered, output, 4096, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EIO);
		g_assert_cmpint (g_mime_stream_read (buffered, output, 5, NULL, NULL), ==, 5);
		source->fail_reset = TRUE;
		g_assert_cmpint (g_mime_stream_reset (buffered, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 5);
		if (mode == GMIME_STREAM_BUFFER_BLOCK_READ) {
			source->fail_read = source->reads + 1;
			g_assert_cmpint (g_mime_stream_read (buffered, output, sizeof (output), NULL, &error), ==, 4091);
			g_assert_no_error (error);
			g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 4096);
		}
		g_assert_cmpint (g_mime_stream_close (buffered, NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_close (buffered, NULL, NULL), ==, 0);
		g_assert_true (g_mime_stream_eos (buffered));
		errno = 0;
		g_assert_cmpint (g_mime_stream_read (buffered, output, 1, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_write (buffered, "x", 1, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_seek (buffered, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_length (buffered, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_reset (buffered, NULL, NULL), ==, -1);
		g_object_unref (buffered);
		g_object_unref (source);
	}
	testsuite_check_passed ();
}

static void
test_buffer_lines (void)
{
	GString *input = g_string_sized_new (9010);
	GByteArray *actual;
	GMimeStream *source, *stream;
	char output[3];
	guint mode;

	testsuite_check ("Buffered line reads handle long lines, skipped lines, short buffers and unterminated EOF");
	g_string_append_printf (input, "%09000d\n\r\ntail", 0);
	for (mode = 0; mode < 3; mode++) {
		source = g_mime_stream_mem_new_with_buffer (input->str, input->len, NULL);
		stream = mode < 2 ? g_mime_stream_buffer_new (source, mode) : g_object_ref (source);
		actual = g_byte_array_new ();
		g_byte_array_append (actual, (const guint8 *) "prefix", 6);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, actual, NULL, NULL), ==, 9001);
		g_assert_cmpmem (actual->data, 6, "prefix", 6);
		g_assert_cmpmem (actual->data + 6, actual->len - 6, input->str, 9001);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, NULL, NULL, NULL), ==, 2);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 9003);
		g_assert_cmpint (g_mime_stream_buffer_gets (stream, output, 1, NULL, NULL), ==, 0);
		g_assert_cmpstr (output, ==, "");
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 9003);
		g_assert_cmpint (g_mime_stream_buffer_gets (stream, output, sizeof (output), NULL, NULL), ==, 2);
		g_assert_cmpstr (output, ==, "ta");
		g_byte_array_set_size (actual, 0);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, actual, NULL, NULL), ==, 2);
		g_assert_cmpmem (actual->data, actual->len, "il", 2);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, actual, NULL, NULL), ==, 0);
		g_assert_cmpuint (actual->len, ==, 2);
		g_assert_true (g_mime_stream_eos (stream));
		g_byte_array_unref (actual);
		g_object_unref (stream);
		g_object_unref (source);
	}
	g_string_free (input, TRUE);
	testsuite_check_passed ();
}

static void
test_buffer_line_errors (void)
{
	GCancellable *cancel = g_cancellable_new ();
	GError *error = NULL;
	guint mode;

	testsuite_check ("Line reads distinguish partial failures, stalled reads, cancellation and clean EOF");
	g_cancellable_cancel (cancel);
	for (mode = 0; mode < 3; mode++) {
		BufferSource *source = buffer_source_new ("ab\n", 3);
		GMimeStream *stream = mode < 2 ? g_mime_stream_buffer_new (GMIME_STREAM (source), mode) :
			GMIME_STREAM (g_object_ref (source));
		GByteArray *line = g_byte_array_new ();

		source->read_limit = 0;
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, line, NULL, &error), ==, -1);
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);

		source->read_limit = 1;
		source->fail_read = source->reads + 2;
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, line, NULL, &error), ==, -1);
		g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EIO));
		g_clear_error (&error);
		g_assert_cmpmem (line->data, line->len, "a", 1);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, line, NULL, &error), ==, 2);
		g_assert_cmpmem (line->data, line->len, "ab\n", 3);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, NULL, cancel, &error), ==, -1);
		g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
		g_clear_error (&error);
		g_assert_cmpint (g_mime_stream_buffer_readln (stream, line, NULL, &error), ==, 0);
		g_assert_no_error (error);
		g_byte_array_unref (line);
		g_object_unref (stream);
		g_object_unref (source);
	}
	g_object_unref (cancel);
	testsuite_check_passed ();
}

static void
test_buffer_writes (void)
{
	char input[10000];
	BufferSource *source;
	GMimeStream *buffered;
	GByteArray *bytes;
	guint chunk, split, i, flushes;

	testsuite_check ("Buffered writes preserve block boundaries, short writes and pending output across seeks");
	for (i = 0; i < sizeof (input); i++)
		input[i] = i % 251;
	for (chunk = 0; chunk < 2; chunk++) {
		for (split = 0; split < 2; split++) {
			source = buffer_source_new (NULL, 0);
			source->write_limit = chunk ? 7 : G_MAXSIZE;
			buffered = g_mime_stream_buffer_new (GMIME_STREAM (source), GMIME_STREAM_BUFFER_BLOCK_WRITE);
			if (split)
				g_assert_cmpint (g_mime_stream_write (buffered, input, 3, NULL, NULL), ==, 3);
			g_assert_cmpint (g_mime_stream_write (buffered, input + split * 3, sizeof (input) - split * 3, NULL, NULL),
					==, sizeof (input) - split * 3);
			g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, sizeof (input));
			flushes = 0;
			while (g_mime_stream_flush (buffered, NULL, NULL) == -1)
				g_assert_cmpuint (++flushes, <, sizeof (input));
			bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (source));
			g_assert_cmpmem (bytes->data, bytes->len, input, sizeof (input));
			g_assert_cmpint (g_mime_stream_length (buffered, NULL, NULL), ==, sizeof (input));
			g_assert_cmpint (g_mime_stream_seek (buffered, 5, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 5);
			g_assert_cmpint (g_mime_stream_write (buffered, "XYZ", 3, NULL, NULL), ==, 3);
			g_assert_cmpint (g_mime_stream_seek (buffered, 10, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 10);
			g_assert_cmpmem (bytes->data, 5, input, 5);
			g_assert_cmpmem (bytes->data + 5, 3, "XYZ", 3);
			g_assert_cmpmem (bytes->data + 8, bytes->len - 8, input + 8, sizeof (input) - 8);
			g_object_unref (buffered);
			g_object_unref (source);
		}
	}
	testsuite_check_passed ();
}

static void
test_buffer_write_errors (void)
{
	char input[8192] = { 0 };
	BufferSource *source;
	GMimeStream *buffered;
	GByteArray *bytes;

	testsuite_check ("Buffered writes retain pending bytes after errors and reject zero-progress sources");
	source = buffer_source_new (NULL, 0);
	buffered = g_mime_stream_buffer_new (GMIME_STREAM (source), GMIME_STREAM_BUFFER_BLOCK_WRITE);
	source->fail_write = 1;
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (buffered, input, sizeof (input), NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOSPC);
	source->fail_write = 3;
	g_assert_cmpint (g_mime_stream_write (buffered, input, sizeof (input), NULL, NULL), ==, 4096);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 4096);
	source->zero_write = 4;
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (buffered, input + 4096, 4096, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EIO);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 4096);
	g_assert_cmpint (g_mime_stream_write (buffered, input + 4096, 4096, NULL, NULL), ==, 4096);
	bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (source));
	g_assert_cmpmem (bytes->data, bytes->len, input, sizeof (input));
	g_object_unref (buffered);
	g_object_unref (source);

	source = buffer_source_new (NULL, 0);
	buffered = g_mime_stream_buffer_new (GMIME_STREAM (source), GMIME_STREAM_BUFFER_BLOCK_WRITE);
	source->fail_write = 1;
	g_assert_cmpint (g_mime_stream_write (buffered, input, 3, NULL, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_write (buffered, input + 3, 4093, NULL, NULL), ==, 4093);
	source->fail_write = 2;
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (buffered, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOSPC);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 4096);
	source->zero_write = 3;
	errno = 0;
	g_assert_cmpint (g_mime_stream_write (buffered, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EIO);
	g_assert_cmpint (g_mime_stream_flush (buffered, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_write (buffered, "x", 1, NULL, NULL), ==, 1);
	source->fail_write = source->writes + 1;
	g_assert_cmpint (g_mime_stream_seek (buffered, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 4097);
	g_assert_cmpint (g_mime_stream_flush (buffered, NULL, NULL), ==, 0);
	bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (source));
	g_assert_cmpuint (bytes->len, ==, 4097);
	g_assert_cmpmem (bytes->data, 4096, input, 4096);
	g_assert_cmpint (bytes->data[4096], ==, 'x');
	source->fail_flush = TRUE;
	g_assert_cmpint (g_mime_stream_flush (buffered, NULL, NULL), ==, -1);
	source->fail_flush = FALSE;
	source->fail_seek = TRUE;
	g_assert_cmpint (g_mime_stream_seek (buffered, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_tell (buffered, NULL), ==, 4097);
	g_object_unref (buffered);
	g_object_unref (source);

	source = buffer_source_new (NULL, 0);
	buffered = g_mime_stream_buffer_new (GMIME_STREAM (source), GMIME_STREAM_BUFFER_BLOCK_READ);
	source->fail_write = 1;
	g_assert_cmpint (g_mime_stream_write (buffered, "abc", 3, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_write (buffered, "abc", 3, NULL, NULL), ==, 3);
	bytes = g_mime_stream_mem_get_byte_array (GMIME_STREAM_MEM (source));
	g_assert_cmpmem (bytes->data, bytes->len, "abc", 3);
	g_object_unref (buffered);
	g_object_unref (source);
	testsuite_check_passed ();
}

static GFile *
create_gio_file (const char *contents)
{
	GFileIOStream *io;
	GError *error = NULL;
	GFile *file;

	file = g_file_new_tmp ("gmime-stream-gio-XXXXXX", &io, &error);
	g_assert_no_error (error);
	g_assert_nonnull (file);
	g_assert_true (g_output_stream_write_all (g_io_stream_get_output_stream (G_IO_STREAM (io)),
						 contents, strlen (contents), NULL, NULL, &error));
	g_assert_no_error (error);
	g_assert_true (g_io_stream_close (G_IO_STREAM (io), NULL, &error));
	g_assert_no_error (error);
	g_object_unref (io);
	return file;
}

static void
delete_gio_file (GFile *file)
{
	GError *error = NULL;

	g_assert_true (g_file_delete (file, NULL, &error));
	g_assert_no_error (error);
	g_object_unref (file);
}

static void
test_gio_reads (void)
{
	GFile *file = create_gio_file ("0123456789");
	GMimeStream *stream;
	char buf[16];
	guint opened;

	testsuite_check ("GIO end-relative seeks, EOF recovery and bounded reads");
	for (opened = 0; opened < 2; opened++) {
		stream = g_mime_stream_gio_new (g_object_ref (file));
		if (opened)
			g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (g_mime_stream_seek (stream, -2, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 8);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 10);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 8);
		g_assert_cmpint (g_mime_stream_read (stream, buf, sizeof (buf), NULL, NULL), ==, 2);
		g_assert_cmpmem (buf, 2, "89", 2);
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 0);
		g_assert_true (g_mime_stream_eos (stream));
		g_assert_cmpint (g_mime_stream_seek (stream, -3, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 7);
		g_assert_false (g_mime_stream_eos (stream));
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (buf[0], ==, '7');
		g_assert_cmpint (g_mime_stream_seek (stream, 2, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 12);
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_seek (stream, -3, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 7);
		g_assert_cmpint (g_mime_stream_seek (stream, -11, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 7);
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (buf[0], ==, '7');
		g_object_unref (stream);
	}

	stream = g_mime_stream_gio_new_with_bounds (g_object_ref (file), 2, -1);
	g_assert_cmpint (g_mime_stream_seek (stream, -2, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 8);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 8);
	g_assert_cmpint (g_mime_stream_read (stream, buf, sizeof (buf), NULL, NULL), ==, 2);
	g_assert_cmpmem (buf, 2, "89", 2);
	g_object_unref (stream);

	stream = g_mime_stream_gio_new_with_bounds (g_object_ref (file), 2, 7);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 5);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_seek (stream, 2, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_seek (stream, 8, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_seek (stream, -1, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 6);
	g_assert_cmpint (g_mime_stream_read (stream, buf, sizeof (buf), NULL, NULL), ==, 1);
	g_assert_cmpint (buf[0], ==, '6');
	g_assert_true (g_mime_stream_eos (stream));
	errno = 0;
	g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_read (stream, buf, 2, NULL, NULL), ==, 2);
	g_assert_cmpmem (buf, 2, "23", 2);
	g_assert_cmpint (g_mime_stream_seek (stream, -1, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_seek (stream, -6, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 3);
	g_object_unref (stream);
	delete_gio_file (file);
	testsuite_check_passed ();
}

static void
test_gio_writes (void)
{
	GMimeStream *stream;
	GFile *file;
	char buf[8];
	guint bounded;

	testsuite_check ("GIO output bounds, length, bidirectional seeks and closed streams");
	for (bounded = 0; bounded < 2; bounded++) {
		file = create_gio_file ("");
		stream = g_mime_stream_gio_new_with_bounds (g_object_ref (file), 0, bounded ? 5 : -1);
		g_assert_cmpint (g_mime_stream_flush (stream, NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_write (stream, "abcde!", bounded ? 6 : 5, NULL, NULL), ==, 5);
		g_assert_cmpint (g_mime_stream_flush (stream, NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, 5);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 5);
		if (bounded) {
			errno = 0;
			g_assert_cmpint (g_mime_stream_write (stream, "!", 1, NULL, NULL), ==, -1);
			g_assert_cmpint (errno, ==, EINVAL);
		}
		g_assert_cmpint (g_mime_stream_seek (stream, -2, GMIME_STREAM_SEEK_END, NULL, NULL), ==, 3);
		g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_read (stream, buf, sizeof (buf), NULL, NULL), ==, 5);
		g_assert_cmpmem (buf, 5, "abcde", 5);
		g_assert_cmpint (g_mime_stream_seek (stream, 2, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 2);
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (buf[0], ==, 'c');
		g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, 0);
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 1);
		g_assert_cmpint (buf[0], ==, 'a');
		g_assert_cmpint (g_mime_stream_close (stream, NULL, NULL), ==, 0);
		g_assert_true (g_mime_stream_eos (stream));
		g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_write (stream, "!", 1, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_flush (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EBADF);
		g_assert_cmpint (g_mime_stream_close (stream, NULL, NULL), ==, 0);
		g_object_unref (stream);
		delete_gio_file (file);
	}
	testsuite_check_passed ();
}

static void
test_gio_errors (void)
{
	GFile *file = create_gio_file ("abc"), *child;
	GMimeStreamGIOPrivate *priv;
	GError *error = NULL;
	GMimeStream *stream;
	char buf[8], output[3];
	guint writing, bounded;

	testsuite_check ("GIO backend failures, partial writes and failed length queries");
	for (writing = 0; writing < 2; writing++) {
		stream = g_mime_stream_gio_new (g_object_ref (file));
		priv = _g_mime_stream_gio_get_private (GMIME_STREAM_GIO (stream));
		if (writing) {
			g_assert_cmpint (g_mime_stream_write (stream, "x", 1, NULL, NULL), ==, 1);
			g_assert_true (g_output_stream_close (priv->ostream, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpint (g_mime_stream_write (stream, "x", 1, NULL, NULL), ==, -1);
			g_assert_cmpint (g_mime_stream_flush (stream, NULL, NULL), ==, -1);
		} else {
			g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, 1);
			g_assert_true (g_input_stream_close (priv->istream, NULL, &error));
			g_assert_no_error (error);
			g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, -1);
		}
		g_assert_cmpint (errno, ==, EIO);
		g_assert_cmpint (g_mime_stream_seek (stream, 1, GMIME_STREAM_SEEK_CUR, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 1);
		g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_reset (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, -1);
		g_object_unref (stream);
	}

	stream = g_mime_stream_gio_new (g_object_ref (file));
	priv = _g_mime_stream_gio_get_private (GMIME_STREAM_GIO (stream));
	priv->ostream = g_memory_output_stream_new (output, sizeof (output), NULL, NULL);
	g_assert_cmpint (g_mime_stream_write (stream, "abcdef", 6, NULL, &error), ==, 3);
	g_assert_no_error (error);
	g_assert_cmpmem (output, sizeof (output), "abc", 3);
	g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 3);
	g_assert_true (g_mime_stream_eos (stream));
	g_assert_cmpint (g_mime_stream_write (stream, "d", 1, NULL, &error), ==, -1);
	g_assert_cmpint (errno, ==, ENOSPC);
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
	g_clear_error (&error);
	g_object_unref (stream);

	stream = g_mime_stream_gio_new (g_object_ref (file));
	priv = _g_mime_stream_gio_get_private (GMIME_STREAM_GIO (stream));
	priv->istream = g_memory_input_stream_new_from_data ("abc", 3, NULL);
	g_assert_true (g_input_stream_close (priv->istream, NULL, &error));
	g_assert_no_error (error);
	g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EIO);
	g_object_unref (stream);

	for (bounded = 0; bounded < 2; bounded++) {
		stream = g_mime_stream_gio_new_with_bounds (g_object_ref (file), bounded ? 5 : 0, -1);
		g_assert_cmpint (g_mime_stream_seek (stream, 5, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, 5);
		priv = _g_mime_stream_gio_get_private (GMIME_STREAM_GIO (stream));
		priv->istream = g_memory_input_stream_new_from_data ("abc", 3, NULL);
		g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, -1);
		g_assert_cmpint (errno, ==, EINVAL);
		g_assert_cmpint (g_mime_stream_tell (stream, NULL), ==, 5);
		g_object_unref (stream);
	}

	child = g_file_get_child (file, "child");
	stream = g_mime_stream_gio_new (child);
	g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOTDIR);
	g_assert_cmpint (g_mime_stream_write (stream, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOTDIR);
	g_object_unref (stream);

	g_assert_true (g_file_delete (file, NULL, &error));
	g_assert_no_error (error);
	stream = g_mime_stream_gio_new (file);
	g_assert_cmpint (g_mime_stream_read (stream, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOENT);
	g_assert_cmpint (g_mime_stream_length (stream, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOENT);
	g_assert_cmpint (g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_END, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOENT);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_file_read_error (void)
{
	GMimeStream *stream;
	GError *error = NULL;
	char ch;

	testsuite_check ("The stdio read implementation reports a closed FILE directly");
	stream = g_object_new (GMIME_TYPE_STREAM_FILE, NULL);
	g_assert_cmpint (GMIME_STREAM_GET_CLASS (stream)->read (stream, &ch, 1, NULL, &error), ==, -1);
	g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (EBADF));
	g_clear_error (&error);
	g_object_unref (stream);
	testsuite_check_passed ();
}

static void
test_pipe_io (void)
{
	GMimeStream *input, *output;
	char buf[8];
	int fd[2];

	testsuite_check ("Pipe data transfer, EOF, unsupported seeks and closed operations");
	g_assert_cmpint (pipe (fd), ==, 0);
	input = g_mime_stream_pipe_new (fd[0]);
	output = g_mime_stream_pipe_new (fd[1]);
	g_assert_true (g_mime_stream_pipe_get_owner (GMIME_STREAM_PIPE (input)));
	g_assert_cmpint (g_mime_stream_write (output, "abcdef", 6, NULL, NULL), ==, 6);
	g_assert_cmpint (g_mime_stream_flush (output, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_read (input, buf, 2, NULL, NULL), ==, 2);
	g_assert_cmpmem (buf, 2, "ab", 2);
	g_assert_cmpint (g_mime_stream_reset (input, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_seek (input, 0, GMIME_STREAM_SEEK_SET, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ESPIPE);
	g_assert_cmpint (g_mime_stream_tell (input, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ESPIPE);
	g_assert_cmpint (g_mime_stream_length (input, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ESPIPE);
	g_assert_cmpint (g_mime_stream_close (output, NULL, NULL), ==, 0);
	g_assert_cmpint (g_mime_stream_read (input, buf, sizeof (buf), NULL, NULL), ==, 4);
	g_assert_cmpmem (buf, 4, "cdef", 4);
	g_assert_cmpint (g_mime_stream_read (input, buf, 1, NULL, NULL), ==, 0);
	g_assert_true (g_mime_stream_eos (input));
	g_assert_cmpint (g_mime_stream_close (input, NULL, NULL), ==, 0);
	g_assert_true (g_mime_stream_eos (input));
	g_assert_cmpint (g_mime_stream_read (input, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_write (output, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_flush (output, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_reset (input, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_close (input, NULL, NULL), ==, 0);
	g_object_unref (input);
	g_object_unref (output);
	testsuite_check_passed ();
}

static void
test_pipe_bounds (void)
{
	GMimeStream *stream, *sub;
	char buf[8];
	int fd[2];

	testsuite_check ("Pipe bounded views and borrowed descriptor lifetime");
	g_assert_cmpint (pipe (fd), ==, 0);
	g_assert_cmpint (write (fd[1], "abcdef", 6), ==, 6);
	g_assert_cmpint (close (fd[1]), ==, 0);
	stream = g_mime_stream_pipe_new (fd[0]);
	sub = g_mime_stream_substream (stream, 0, 3, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_false (g_mime_stream_pipe_get_owner (GMIME_STREAM_PIPE (sub)));
	g_assert_cmpint (g_mime_stream_read (sub, buf, sizeof (buf), NULL, NULL), ==, 3);
	g_assert_cmpmem (buf, 3, "abc", 3);
	g_assert_true (g_mime_stream_eos (sub));
	g_assert_cmpint (g_mime_stream_read (sub, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_assert_cmpint (g_mime_stream_close (sub, NULL, NULL), ==, 0);
	g_object_unref (sub);
	g_assert_cmpint (g_mime_stream_read (stream, buf, sizeof (buf), NULL, NULL), ==, 3);
	g_assert_cmpmem (buf, 3, "def", 3);
	g_object_unref (stream);

	g_assert_cmpint (pipe (fd), ==, 0);
	stream = g_mime_stream_pipe_new (fd[1]);
	g_mime_stream_pipe_set_owner (GMIME_STREAM_PIPE (stream), FALSE);
	sub = g_mime_stream_substream (stream, 0, 3, NULL, NULL);
	g_assert_nonnull (sub);
	g_assert_cmpint (g_mime_stream_write (sub, "abcde", 5, NULL, NULL), ==, 3);
	g_assert_cmpint (g_mime_stream_write (sub, "d", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EINVAL);
	g_object_unref (sub);
	g_assert_cmpint (g_mime_stream_write (stream, "de", 2, NULL, NULL), ==, 2);
	g_object_unref (stream);
	g_assert_cmpint (read (fd[0], buf, sizeof (buf)), ==, 5);
	g_assert_cmpmem (buf, 5, "abcde", 5);
	g_assert_cmpint (fcntl (fd[1], F_GETFD), !=, -1);
	g_assert_cmpint (close (fd[0]), ==, 0);
	g_assert_cmpint (close (fd[1]), ==, 0);
	testsuite_check_passed ();
}

static void
test_pipe_errors (void)
{
	GMimeStream *input, *output;
	int fd[2], flags;
	char buf[8];

	testsuite_check ("Pipe read/write errors and nonblocking read recovery");
	g_assert_cmpint (pipe (fd), ==, 0);
	input = g_mime_stream_pipe_new (fd[0]);
	output = g_mime_stream_pipe_new (fd[1]);
	flags = fcntl (fd[0], F_GETFL);
	g_assert_cmpint (flags, !=, -1);
	g_assert_cmpint (fcntl (fd[0], F_SETFL, flags | O_NONBLOCK), ==, 0);
	g_assert_cmpint (g_mime_stream_read (input, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EAGAIN);
	g_assert_false (g_mime_stream_eos (input));
	g_assert_cmpint (g_mime_stream_write (input, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_read (output, buf, 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (g_mime_stream_write (output, "x", 1, NULL, NULL), ==, 1);
	g_assert_cmpint (g_mime_stream_read (input, buf, 1, NULL, NULL), ==, 1);
	g_assert_cmpint (buf[0], ==, 'x');
	g_object_unref (output);
	g_object_unref (input);

#ifdef __linux__
	fd[0] = open ("/dev/full", O_WRONLY);
	g_assert_cmpint (fd[0], !=, -1);
	output = g_mime_stream_pipe_new (fd[0]);
	g_assert_cmpint (g_mime_stream_write (output, "x", 1, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, ENOSPC);
	g_assert_true (g_mime_stream_eos (output));
	g_object_unref (output);
#endif
	testsuite_check_passed ();

	testsuite_check ("A failed pipe close does not close a reused descriptor");
	g_assert_cmpint (pipe (fd), ==, 0);
	input = g_mime_stream_pipe_new (fd[0]);
	g_assert_cmpint (close (fd[0]), ==, 0);
	g_assert_cmpint (g_mime_stream_close (input, NULL, NULL), ==, -1);
	g_assert_cmpint (errno, ==, EBADF);
	g_assert_cmpint (dup2 (fd[1], fd[0]), ==, fd[0]);
	g_assert_cmpint (g_mime_stream_close (input, NULL, NULL), ==, 0);
	g_object_unref (input);
	g_assert_cmpint (fcntl (fd[0], F_GETFD), !=, -1);
	g_assert_cmpint (close (fd[0]), ==, 0);
	g_assert_cmpint (close (fd[1]), ==, 0);
	testsuite_check_passed ();
}

#ifdef G_OS_UNIX
typedef struct {
	GCancellable *token;
	int fd;
	gboolean reading;
} CancelPipe;

static gpointer
cancel_pipe (gpointer data)
{
	CancelPipe *ctx = data;
	char buf[8192];

	if (ctx->reading) {
		g_usleep (50000);
		g_cancellable_cancel (ctx->token);
		/* Even a non-cancellable read can now terminate the test. */
		g_usleep (50000);
		g_assert_cmpint (write (ctx->fd, "x", 1), ==, 1);
	} else {
		/* Cancel only after positive write progress is observable. */
		g_assert_cmpint (read (ctx->fd, buf, 1), ==, 1);
		g_cancellable_cancel (ctx->token);
		while (read (ctx->fd, buf, sizeof (buf)) > 0)
			;
	}
	return NULL;
}

static void
test_pipe_cancellation (void)
{
	GCancellable *token = g_cancellable_new ();
	GMimeStream *stream;
	GError *error = NULL;
	CancelPipe ctx;
	GThread *thread;
	char *buf, ch;
	ssize_t n;
	int fd[2];

	testsuite_check ("Cancel a blocked pipe read and preserve nonblocking semantics");
	g_assert_cmpint (pipe (fd), ==, 0);
	stream = g_mime_stream_pipe_new (fd[0]);
	g_assert_cmpint (fcntl (fd[0], F_SETFL, O_NONBLOCK), ==, 0);
	g_assert_cmpint (g_mime_stream_read (stream, &ch, 1, token, &error), ==, -1);
	g_assert_cmpint (errno, ==, EAGAIN);
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
	g_clear_error (&error);
	g_assert_cmpint (fcntl (fd[0], F_SETFL, 0), ==, 0);
	ctx.token = token;
	ctx.fd = fd[1];
	ctx.reading = TRUE;
	thread = g_thread_new ("cancel-read", cancel_pipe, &ctx);
	g_assert_cmpint (g_mime_stream_read (stream, &ch, 1, token, &error), ==, -1);
#ifdef ECANCELED
	g_assert_cmpint (errno, ==, ECANCELED);
#endif
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	g_clear_error (&error);
	g_thread_join (thread);
	g_assert_false (g_mime_stream_eos (stream));
	g_assert_cmpint (g_mime_stream_read (stream, &ch, 1, NULL, NULL), ==, 1);
	g_object_unref (stream);
	close (fd[1]);
	testsuite_check_passed ();

	testsuite_check ("Cancel a pipe write after partial progress");
	g_cancellable_reset (token);
	g_assert_cmpint (pipe (fd), ==, 0);
	stream = g_mime_stream_pipe_new (fd[1]);
	ctx.fd = fd[0];
	ctx.reading = FALSE;
	thread = g_thread_new ("cancel-write", cancel_pipe, &ctx);
	buf = g_malloc0 (8 * 1024 * 1024);
	n = g_mime_stream_write (stream, buf, 8 * 1024 * 1024, token, &error);
	g_assert_cmpint (n, >, 0);
	g_assert_cmpint (n, <, 8 * 1024 * 1024);
	g_assert_no_error (error);
	g_free (buf);
	g_object_unref (stream);
	g_thread_join (thread);
	close (fd[0]);
	g_object_unref (token);
	testsuite_check_passed ();
}
#endif

int main (int argc, char **argv)
{
	const char *datadir = "data/streams";
	gboolean gen_data = TRUE;
	char *stream_name = NULL;
	char path[256], *p;
	GDir *dir, *outdir;
	const char *dent;
	int i;
	
	g_mime_init ();
	
	testsuite_init (argc, argv);

	testsuite_start ("Buffered streams");
	test_buffer_reads ();
	test_buffer_bounds ();
	test_buffer_read_errors ();
	test_buffer_lines ();
	test_buffer_line_errors ();
	test_buffer_writes ();
	test_buffer_write_errors ();
	testsuite_end ();

	testsuite_start ("GIO and pipe streams");
	test_gio_reads ();
	test_gio_writes ();
	test_gio_errors ();
	test_file_read_error ();
	test_pipe_io ();
	test_pipe_bounds ();
	test_pipe_errors ();
#ifdef G_OS_UNIX
	test_pipe_cancellation ();
#endif
	testsuite_end ();

	testsuite_start ("MeasuringStream port");
	test_null_measure_write ();
	test_null_measure_seek ();
	test_null_measure_length ();
	test_null_measure_bounds ();
	test_null_measure_integration ();
	test_null_measure_overflow ();
	testsuite_end ();
	
	for (i = 1; i < argc; i++) {
		if (argv[i][0] != '-') {
			datadir = argv[i];
			break;
		}
	}
	
	testsuite_start ("Stream tests");
	test_stream_reset_bounds ();
	
	p = g_stpcpy (path, datadir);
	*p++ = G_DIR_SEPARATOR;
	strcpy (p, "output");
	
	if (!(outdir = g_dir_open (path, 0, NULL))) {
		if (gen_test_data (datadir, &stream_name) == -1 ||
		    !(outdir = g_dir_open (path, 0, NULL)))
			goto exit;
		
		gen_data = FALSE;
	}
	
	p = g_stpcpy (p, "input");
	
	if (!(dir = g_dir_open (path, 0, NULL))) {
		if (!gen_data || gen_test_data (datadir, &stream_name) == -1 ||
		    !(dir = g_dir_open (path, 0, NULL))) {
			g_dir_close (outdir);
			goto exit;
		}
		
		gen_data = FALSE;
	}
	
	if (gen_data) {
		while ((dent = g_dir_read_name (dir))) {
			if (dent[0] == '.' || !strcmp (dent, "README"))
				continue;
			
			gen_data = FALSE;
			break;
		}
		
		g_dir_rewind (dir);
		
		if (gen_data && gen_test_data (datadir, &stream_name) == -1)
			goto exit;
	}
	
	*p++ = G_DIR_SEPARATOR;
	*p = '\0';
	
	while ((dent = g_dir_read_name (dir))) {
		if (dent[0] == '.' || !strcmp (dent, "README"))
			continue;
		
		test_streams (outdir, datadir, dent);
		
		strcpy (p, dent);
		test_stream_buffer_gets (path);
	}
	
	if (gen_data && stream_name && testsuite_total_errors () == 0) {
		/* since all tests were successful, unlink the generated test data */
		strcpy (p, stream_name);
		unlink (path);
		
		p = g_stpcpy (path, datadir);
		*p++ = G_DIR_SEPARATOR;
		p = g_stpcpy (p, "output");
		*p++ = G_DIR_SEPARATOR;
		
		g_dir_rewind (outdir);
		while ((dent = g_dir_read_name (outdir))) {
			if (!strncmp (dent, stream_name, strlen (stream_name))) {
				strcpy (p, dent);
				unlink (path);
			}
		}
		
	}
	
	g_dir_close (outdir);
	g_dir_close (dir);
	
exit:
	g_free (stream_name);
	
	testsuite_end ();
	
	g_mime_shutdown ();
	
	return testsuite_exit ();
}
