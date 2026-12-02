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

#include <glib.h>
#include <glib/gstdio.h>

#ifdef G_OS_WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <errno.h>

#include "gmime-stream-file.h"
#include "gmime-common.h"
#include "gmime-error.h"
#include "gmime-object-private.h"

/**
 * SECTION: gmime-stream-file
 * @title: GMimeStreamFile
 * @short_description: A Standard-C FILE-based stream
 * @see_also: #GMimeStream
 *
 * A simple #GMimeStream implementation that sits on top of the
 * Standard C FILE pointer based I/O layer. Unlike #GMimeStreamFs, a
 * #GMimeStreamFile will typically buffer read and write operations at
 * the FILE level and so it may be wasteful to wrap one in a
 * #GMimeStreamBuffer stream.
 * Cancellation is checked between stdio calls; it cannot interrupt libc
 * while a call is blocked. Polling a descriptor for input would miss bytes
 * already buffered in the FILE.
 *
 * Substreams share the FILE pointer, not their logical positions or EOF
 * state. Reads stop at finite bounds and retry the underlying file after
 * observed EOF, so another writer can extend it. Native absolute SEEK_SET
 * coordinates, partial writes and seek-without-growth behavior remain.
 *
 * Views borrow the FILE pointer. Finish using them before explicitly
 * closing an owning parent, even though they retain the parent object.
 **/


static void g_mime_stream_file_class_init (GMimeStreamFileClass *klass);
static void g_mime_stream_file_init (GMimeStreamFile *stream);
static void g_mime_stream_file_finalize (GObject *object);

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

G_DEFINE_TYPE_WITH_PRIVATE (GMimeStreamFile, g_mime_stream_file, GMIME_TYPE_STREAM)

GMimeStreamFilePrivate *
_g_mime_stream_file_get_private (GMimeStreamFile *object)
{
	return g_mime_stream_file_get_instance_private (object);
}


static void
g_mime_stream_file_class_init (GMimeStreamFileClass *klass)
{
	GMimeStreamClass *stream_class = GMIME_STREAM_CLASS (klass);
	GObjectClass *object_class = G_OBJECT_CLASS (klass);
	
	parent_class = g_type_class_ref (GMIME_TYPE_STREAM);
	
	object_class->finalize = g_mime_stream_file_finalize;
	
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
g_mime_stream_file_init (GMimeStreamFile *stream)
{
	GMimeStreamFilePrivate *priv = _g_mime_stream_file_get_private (stream);

	priv->owner = TRUE;
	priv->fp = NULL;
	priv->cached_eos = FALSE;
}

static void
g_mime_stream_file_finalize (GObject *object)
{
	GMimeStream *stream = (GMimeStream *) object;
	
	stream_close (stream, NULL, NULL);
	
	G_OBJECT_CLASS (parent_class)->finalize (object);
}


static gboolean
check_open (GMimeStream *stream, GError **error)
{
	GMimeStreamFilePrivate *priv = _g_mime_stream_file_get_private (GMIME_STREAM_FILE (stream));
	GMimeStreamPrivate *stream_priv;

	if (priv->fp == NULL) {
		_g_mime_io_error (error, EBADF);
		return FALSE;
	}

	stream_priv = _g_mime_stream_get_private (stream);

	if (stream_priv->bound_start < 0 || stream_priv->bound_end < -1 ||
	    (stream_priv->bound_end != -1 && stream_priv->bound_end < stream_priv->bound_start) ||
	    stream_priv->position < stream_priv->bound_start ||
	    (stream_priv->bound_end != -1 && stream_priv->position > stream_priv->bound_end)) {
		_g_mime_io_error (error, EINVAL);
		return FALSE;
	}

	return TRUE;
}

static int
stdio_error (GError **error)
{
	/* ISO C reports failures through return values and ferror(), but does
	 * not require every stdio implementation to supply an errno value. */
	_g_mime_io_error (error, errno ? errno : EIO);

	return -1;
}

static int
seek_file (GMimeStreamFile *fstream, gint64 offset, int whence, GError **error)
{
	GMimeStreamFilePrivate *priv;

	/* fseek takes long, which may be narrower than our logical position. */
	if ((gint64) (long) offset != offset) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	priv = _g_mime_stream_file_get_private (fstream);

	/* Any nonzero fseek result is a failure, not just -1. */
	errno = 0;
	if (fseek (priv->fp, (long) offset, whence) != 0)
		return stdio_error (error);

	return 0;
}

static ssize_t
stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamPrivate *stream_priv;
	GMimeStreamFilePrivate *priv;
	size_t nread = 0, n, chunk;
	
	if (!check_open (stream, error))
		return -1;

	if (len > G_MAXSSIZE) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}
	
	/* A finite end is EOF without moving the FILE pointer for a sibling. */
	stream_priv = _g_mime_stream_get_private (stream);
	priv = _g_mime_stream_file_get_private (file);

	if (stream_priv->bound_end != -1 && stream_priv->position == stream_priv->bound_end) {
		priv->cached_eos = TRUE;
		return 0;
	}
	
	if (stream_priv->bound_end != -1)
		len = (size_t) MIN (stream_priv->bound_end - stream_priv->position, (gint64) len);
	
	if (len > (guint64) (G_MAXINT64 - stream_priv->position)) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	/* Do not short-circuit local EOF: the file may have grown since then. */
	if (seek_file (file, stream_priv->position, SEEK_SET, error) == -1)
		return -1;
	
	/* The shared FILE's indicators belong to its previous operation, which
	 * may have been performed by another view. Observe this attempt alone. */
	clearerr (priv->fp);
	errno = 0;

	do {
		if (cancellable && _g_mime_io_cancelled (cancellable, nread ? NULL : error))
			return nread ? (ssize_t) nread : -1;

		chunk = cancellable ? MIN (len - nread, 65536) : len;
		n = fread (buf + nread, 1, chunk, priv->fp);
		stream_priv->position += n;
		nread += n;
	} while (n == chunk && nread < len);

	if (ferror (priv->fp)) {
		stdio_error (nread ? NULL : error);
		if (nread == 0)
			return -1;
	} else if (nread == 0) {
		priv->cached_eos = TRUE;
	}
	
	return (ssize_t) nread;
}

static ssize_t
stream_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamPrivate *stream_priv;
	GMimeStreamFilePrivate *priv;
	size_t nwritten = 0, n, chunk;
	
	if (!check_open (stream, error))
		return -1;

	if (len > G_MAXSSIZE) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}
	
	stream_priv = _g_mime_stream_get_private (stream);

	if (stream_priv->bound_end != -1 && stream_priv->position >= stream_priv->bound_end) {
		_g_mime_io_error (error, EINVAL);
		return -1;
	}
	
	if (stream_priv->bound_end != -1)
		len = (size_t) MIN (stream_priv->bound_end - stream_priv->position, (gint64) len);
	
	/* Clip first so a fitting native partial write need not overflow. */
	if (len > (guint64) (G_MAXINT64 - stream_priv->position)) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	if (seek_file (file, stream_priv->position, SEEK_SET, error) == -1)
		return -1;

	priv = _g_mime_stream_file_get_private (file);

	clearerr (priv->fp);
	errno = 0;

	do {
		if (cancellable && _g_mime_io_cancelled (cancellable, nwritten ? NULL : error))
			return nwritten ? (ssize_t) nwritten : -1;

		chunk = cancellable ? MIN (len - nwritten, 65536) : len;
		n = fwrite (buf + nwritten, 1, chunk, priv->fp);
		stream_priv->position += n;
		nwritten += n;
	} while (n == chunk && nwritten < len);

	if (ferror (priv->fp)) {
		stdio_error (nwritten ? NULL : error);
		if (nwritten == 0)
			return -1;
	}
	
	return (ssize_t) nwritten;
}

static int
stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamFilePrivate *priv;
	
	if (!check_open (stream, error))
		return -1;
	
	errno = 0;
	priv = _g_mime_stream_file_get_private (file);

	return fflush (priv->fp) == 0 ? 0 : stdio_error (error);
}

static int
stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamFilePrivate *priv = _g_mime_stream_file_get_private (file);
	FILE *fp;

	if (priv->fp == NULL)
		return 0;
	
	/* fclose invalidates the FILE even on failure. Detach before calling
	 * it so a later close or finalizer cannot use the released pointer. */
	fp = priv->fp;
	priv->fp = NULL;

	if (!priv->owner)
		return 0;
	
	errno = 0;
	return fclose (fp) == 0 ? 0 : stdio_error (error);
}

static gboolean
stream_eos (GMimeStream *stream)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamFilePrivate *priv = _g_mime_stream_file_get_private (file);

	if (priv->fp == NULL)
		return TRUE;
	
	return priv->cached_eos;
}

static int
stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamPrivate *stream_priv;
	GMimeStreamFilePrivate *priv;
	
	if (!check_open (stream, error))
		return -1;
	
	stream_priv = _g_mime_stream_get_private (stream);

	if (stream_priv->position != stream_priv->bound_start &&
	    seek_file (file, stream_priv->bound_start, SEEK_SET, error) == -1)
		return -1;

	priv = _g_mime_stream_file_get_private (file);

	priv->cached_eos = FALSE;
	
	return 0;
}

static gint64
stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamPrivate *stream_priv;
	GMimeStreamFilePrivate *priv;
	gint64 origin, real;
	
	if (!check_open (stream, error))
		return -1;
	
	stream_priv = _g_mime_stream_get_private (stream);
	priv = _g_mime_stream_file_get_private (file);

	switch (whence) {
	case GMIME_STREAM_SEEK_SET:
		origin = 0;
		break;
	case GMIME_STREAM_SEEK_CUR:
		origin = stream_priv->position;
		break;
	case GMIME_STREAM_SEEK_END:
		if (offset > 0 || (stream_priv->bound_end == -1 && !priv->cached_eos)) {
			/* Query physical EOF before checked addition. Other views'
			 * stdio operations must not change our cached seek origin. */
			if (seek_file (file, 0, SEEK_END, error) == -1)
				return -1;

			errno = 0;

			if ((origin = ftell (priv->fp)) == -1)
				return stdio_error (error);
		} else if (stream_priv->bound_end == -1) {
			/* seeking backwards from eos (which happens
			 * to be our current position) */
			origin = stream_priv->position;
		} else {
			/* seeking backwards from a known position */
			origin = stream_priv->bound_end;
		}
		break;
	default:
		_g_mime_io_error (error, EINVAL);
		return -1;
	}

	if ((offset > 0 && origin > G_MAXINT64 - offset) ||
	    (offset < 0 && origin < G_MININT64 - offset)) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	real = origin + offset;
	
	/* sanity check the resultant offset */
	if (real < stream_priv->bound_start) {
		_g_mime_io_error (error, EINVAL);
		return -1;
	}

	/* Same-position seeks retain the view's observed EOF, like MimeKit. */
	if (real == stream_priv->position)
		return real;
	
	if (stream_priv->bound_end != -1 && real > stream_priv->bound_end) {
		_g_mime_io_error (error, EINVAL);
		return -1;
	}
	
	if (seek_file (file, real, SEEK_SET, error) == -1)
		return -1;

	if ((stream_priv->bound_end != -1 && real < stream_priv->bound_end) ||
	    (priv->cached_eos && real < stream_priv->position))
		priv->cached_eos = FALSE;
	
	stream_priv->position = real;
	
	return real;
}

static gint64
stream_tell (GMimeStream *stream, GError **error)
{
	GMimeStreamPrivate *priv;

	if (!check_open (stream, error))
		return -1;

	priv = _g_mime_stream_get_private (stream);

	return priv->position;
}

static gint64
stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file = (GMimeStreamFile *) stream;
	GMimeStreamPrivate *stream_priv;
	GMimeStreamFilePrivate *priv;
	gint64 bound_end;
	
	if (!check_open (stream, error))
		return -1;
	
	stream_priv = _g_mime_stream_get_private (stream);

	if (stream_priv->bound_end != -1)
		return stream_priv->bound_end - stream_priv->bound_start;
	
	if (seek_file (file, 0, SEEK_END, error) == -1)
		return -1;
	
	errno = 0;
	priv = _g_mime_stream_file_get_private (file);

	bound_end = ftell (priv->fp);
	if (bound_end == -1)
		return stdio_error (error);
	
	if (seek_file (file, stream_priv->position, SEEK_SET, error) == -1)
		return -1;
	
	return MAX (0, bound_end - stream_priv->bound_start);
}

static GMimeStream *
stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error)
{
	GMimeStreamFile *file;

	if (!check_open (stream, error))
		return NULL;
	
	file = g_object_new (GMIME_TYPE_STREAM_FILE, NULL);
	g_mime_stream_file_construct (file, g_mime_stream_file_get_file ((GMimeStreamFile *) stream),
				      start, end, FALSE);
	
	return (GMimeStream *) file;
}


/**
 * g_mime_stream_file_construct:
 * @stream: a newly allocated #GMimeStreamFile or subclass
 * @fp: an open FILE pointer
 * @start: absolute start boundary and initial logical position
 * @end: absolute end boundary, or -1 for no upper bound
 * @owner: whether @stream should close @fp
 *
 * Initializes @stream around @fp without seeking it. Use this after
 * g_object_new() in a subclass constructor or substream implementation.
 * It must not be used to replace an attached FILE. If @owner is %FALSE,
 * the caller must keep @fp open while @stream is in use.
 **/
void
g_mime_stream_file_construct (GMimeStreamFile *stream, FILE *fp, gint64 start, gint64 end, gboolean owner)
{
	GMimeStreamFilePrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM_FILE (stream));
	g_return_if_fail (fp != NULL);

	priv = _g_mime_stream_file_get_private (stream);
	g_return_if_fail (priv->fp == NULL);

#ifdef G_OS_WIN32
	_setmode (_fileno (fp), O_BINARY);
#endif

	g_mime_stream_construct ((GMimeStream *) stream, start, end);
	priv->fp = fp;
	priv->owner = owner;
	priv->cached_eos = FALSE;
}


/**
 * g_mime_stream_file_new:
 * @fp: a FILE pointer
 *
 * Creates a new #GMimeStreamFile object around @fp.
 *
 * Note: The created #GMimeStreamFile object will own the FILE pointer
 * passed in.
 *
 * Returns: a stream using @fp.
 **/
GMimeStream *
g_mime_stream_file_new (FILE *fp)
{
	gint64 start;
	
	g_return_val_if_fail (fp != NULL, NULL);
	
#ifdef G_OS_WIN32
	_setmode (_fileno (fp), O_BINARY);
#endif
	
	if ((start = ftell (fp)) == -1)
		start = 0;
	
	return g_mime_stream_file_new_with_bounds (fp, start, -1);
}


/**
 * g_mime_stream_file_new_with_bounds:
 * @fp: a FILE pointer
 * @start: start boundary
 * @end: end boundary
 *
 * Creates a new #GMimeStreamFile object around @fp with bounds @start
 * and @end.
 *
 * Note: The created #GMimeStreamFile object will own the FILE pointer
 * passed in.
 *
 * Returns: a stream using @fp with bounds @start and @end.
 **/
GMimeStream *
g_mime_stream_file_new_with_bounds (FILE *fp, gint64 start, gint64 end)
{
	GMimeStreamFile *file;
	
	g_return_val_if_fail (fp != NULL, NULL);
	
	file = g_object_new (GMIME_TYPE_STREAM_FILE, NULL);
	g_mime_stream_file_construct (file, fp, start, end, TRUE);
	
	return (GMimeStream *) file;
}


/**
 * g_mime_stream_file_open:
 * @path: the path to a file
 * @mode: as in fopen(3)
 * @err: return location for a #GError, or %NULL
 *
 * Creates a new #GMimeStreamFile object for the specified @path.
 *
 * Returns: (transfer full): a stream using for reading and/or writing to the
 * specified file path or %NULL on error.
 **/
GMimeStream *
g_mime_stream_file_open (const char *path, const char *mode, GError **err)
{
	FILE *fp;
	
	g_return_val_if_fail (path != NULL, NULL);
	g_return_val_if_fail (mode != NULL, NULL);
	
	if (!(fp = g_fopen (path, mode))) {
		g_set_error (err, GMIME_ERROR, errno, "Failed to open `%s': %s", path, g_strerror (errno));
		return NULL;
	}
	
	return g_mime_stream_file_new (fp);
}


/**
 * g_mime_stream_file_get_file:
 * @stream: a #GMimeStreamFile
 *
 * Gets the underlying FILE without flushing it. Do not close the borrowed
 * FILE or use it after its owner closes it. Direct I/O bypasses the
 * stream's bounds and position tracking.
 *
 * Returns: (transfer none) (nullable): the FILE pointer, or %NULL if closed.
 **/
FILE *
g_mime_stream_file_get_file (GMimeStreamFile *stream)
{
	g_return_val_if_fail (GMIME_IS_STREAM_FILE (stream), NULL);

	return _g_mime_stream_file_get_private (stream)->fp;
}


/**
 * g_mime_stream_file_get_owner:
 * @stream: a #GMimeStreamFile
 *
 * Gets whether or not @stream owns the backend FILE pointer.
 *
 * Returns: %TRUE if @stream owns the backend FILE pointer or %FALSE
 * otherwise.
 **/
gboolean
g_mime_stream_file_get_owner (GMimeStreamFile *stream)
{
	GMimeStreamFilePrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM_FILE (stream), FALSE);
	
	priv = _g_mime_stream_file_get_private (stream);

	return priv->owner;
}


/**
 * g_mime_stream_file_set_owner:
 * @stream: a #GMimeStreamFile
 * @owner: %TRUE if this stream should own the FILE pointer or %FALSE otherwise
 *
 * Sets whether or not @stream owns the backend FILE pointer.
 *
 * Note: @owner should be %TRUE if the stream should fclose() the
 * backend FILE pointer when destroyed or %FALSE otherwise.
 **/
void
g_mime_stream_file_set_owner (GMimeStreamFile *stream, gboolean owner)
{
	GMimeStreamFilePrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM_FILE (stream));
	
	priv = _g_mime_stream_file_get_private (stream);

	priv->owner = owner;
}
