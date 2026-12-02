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

#include <string.h>
#include <errno.h>

#include "gmime-stream.h"
#include "gmime-common.h"
#include "gmime-internal.h"
#include "gmime-object-private.h"

#define d(x)


/**
 * SECTION: gmime-stream
 * @title: GMimeStream
 * @short_description: Abstract stream class
 * @see_also:
 *
 * Streams are the fundamental method for reading and writing data
 * used by GMime. You'll probably notice that the basic API is similar
 * to that of the low-level Unix I/O layer (read(), write(), lseek(),
 * etc) with some additional nicities such as a printf-like function.
 **/


static void g_mime_stream_class_init (GMimeStreamClass *klass);
static void g_mime_stream_init (GMimeStream *stream);
static void g_mime_stream_finalize (GObject *object);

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


static GObjectClass *parent_class = NULL;



G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (GMimeStream, g_mime_stream, G_TYPE_OBJECT)

GMimeStreamPrivate *
_g_mime_stream_get_private (GMimeStream *object)
{
	return g_mime_stream_get_instance_private (object);
}


static void
g_mime_stream_class_init (GMimeStreamClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS (klass);
	
	parent_class = g_type_class_ref (G_TYPE_OBJECT);
	
	object_class->finalize = g_mime_stream_finalize;
	
	klass->read = stream_read;
	klass->write = stream_write;
	klass->flush = stream_flush;
	klass->close = stream_close;
	klass->eos = stream_eos;
	klass->reset = stream_reset;
	klass->seek = stream_seek;
	klass->tell = stream_tell;
	klass->length = stream_length;
	klass->substream = stream_substream;
}

static void
g_mime_stream_init (GMimeStream *stream)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	priv->super_stream = NULL;
	
	priv->position = 0;
	priv->bound_start = 0;
	priv->bound_end = 0;
}

static void
g_mime_stream_finalize (GObject *object)
{
	GMimeStream *stream = (GMimeStream *) object;
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	if (priv->super_stream)
		g_object_unref (priv->super_stream);
	
	G_OBJECT_CLASS (parent_class)->finalize (object);
}


/**
 * g_mime_stream_construct:
 * @stream: a #GMimeStream
 * @start: start boundary
 * @end: end boundary
 *
 * Initializes a new stream with bounds @start and @end.
 **/
void
g_mime_stream_construct (GMimeStream *stream, gint64 start, gint64 end)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	priv->position = start;
	priv->bound_start = start;
	priv->bound_end = end;
}


static ssize_t
stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	d(g_warning ("Invoked default stream_read implementation."));
	return 0;
}

static gint64
stream_result (gint64 result, GError **error)
{
	if (result < 0 && error && !*error) {
		int errsv = errno ? errno : EIO;
		g_set_error_literal (error, G_IO_ERROR, g_io_error_from_errno (errsv), g_strerror (errsv));
	}

	return result;
}

/**
 * g_mime_stream_read:
 * @stream: a #GMimeStream
 * @buf: (array length=len) (element-type guint8): buffer
 * @len: buffer length
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Attempts to read up to @len bytes from @stream into @buf.
 *
 * Returns: the number of bytes read or %-1 on fail.
 **/
ssize_t
g_mime_stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	g_return_val_if_fail (buf != NULL, -1);
	
	if (len == 0)
		return 0;
	
	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	errno = 0;

	return stream_result (GMIME_STREAM_GET_CLASS (stream)->read (stream, buf, len, cancellable, error), error);
}


static ssize_t
stream_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	d(g_warning ("Invoked default stream_write implementation."));
	return 0;
}


/**
 * g_mime_stream_write:
 * @stream: a #GMimeStream
 * @buf: (array length=len) (element-type guint8): buffer
 * @len: buffer length
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Attempts to write up to @len bytes of @buf to @stream.
 *
 * Returns: the number of bytes written or %-1 on fail.
 **/
ssize_t
g_mime_stream_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	g_return_val_if_fail (buf != NULL, -1);
	
	if (len == 0)
		return 0;
	
	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	errno = 0;

	return stream_result (GMIME_STREAM_GET_CLASS (stream)->write (stream, buf, len, cancellable, error), error);
}


ssize_t
_g_mime_stream_write_all (GMimeStream *stream, const char *buffer, size_t len, GCancellable *cancellable, GError **error)
{
	ssize_t total = 0, nwritten;

	if (len > G_MAXSSIZE) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	while (len > 0) {
		if ((nwritten = g_mime_stream_write (stream, buffer, len, cancellable, error)) == -1)
			return -1;

		if (nwritten == 0) {
			_g_mime_io_error (error, EIO);
			return -1;
		}

		buffer += nwritten;
		len -= nwritten;
		total += nwritten;
	}

	return total;
}

static int
stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	d(g_warning ("Invoked default stream_flush implementation."));
	return 0;
}


/**
 * g_mime_stream_flush:
 * @stream: a #GMimeStream
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Flushes output according to the backend's contract. This does not uniformly
 * imply durable storage or flushing every underlying stream. In particular,
 * #GMimeStreamFilter completes its filters without flushing its source.
 *
 * Returns: %0 on success or %-1 on fail.
 **/
int
g_mime_stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	
	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	errno = 0;

	return stream_result (GMIME_STREAM_GET_CLASS (stream)->flush (stream, cancellable, error), error);
}


static int
stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	d(g_warning ("Invoked default stream_close implementation."));
	return 0;
}


/**
 * g_mime_stream_close:
 * @stream: a #GMimeStream
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Closes the stream according to the backend's ownership policy. This does
 * not release the caller's object reference and is not equivalent to
 * g_object_unref(). Retaining an object reference does not protect a shared
 * resource from an explicit close.
 *
 * Flush buffered output explicitly and check errors before closing.
 * #GMimeStreamBuffer and #GMimeStreamCat release their source references
 * without explicitly closing them; #GMimeStreamBuffer discards any unflushed
 * output. #GMimeStreamFilter completes writes and closes its source only
 * when its owner flag is enabled. Finalization cannot report I/O failures.
 * A failed close may already have released the backend resource.
 *
 * Returns: %0 on success or %-1 on fail.
 **/
int
g_mime_stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	
	errno = 0;
	if (GMIME_STREAM_GET_CLASS (stream)->close (stream, cancellable, error) < 0)
		return stream_result (-1, error);

	return _g_mime_io_cancelled (cancellable, error) ? -1 : 0;
}


static gboolean
stream_eos (GMimeStream *stream)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	d(g_warning ("Invoked default stream_eos implementation."));

	return priv->position >= priv->bound_end;
}


/**
 * g_mime_stream_eos:
 * @stream: a #GMimeStream
 *
 * Tests the end-of-stream indicator for @stream.
 *
 * Returns: %TRUE on EOS or %FALSE otherwise.
 **/
gboolean
g_mime_stream_eos (GMimeStream *stream)
{
	GMimeStreamPrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM (stream), TRUE);
	
	priv = _g_mime_stream_get_private (stream);

	if (priv->bound_end != -1 && priv->position >= priv->bound_end)
		return TRUE;
	
	return GMIME_STREAM_GET_CLASS (stream)->eos (stream);
}


static int
stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	d(g_warning ("Invoked default stream_reset implementation."));
	return 0;
}


/**
 * g_mime_stream_reset:
 * @stream: a #GMimeStream
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Resets the stream.
 *
 * Returns: %0 on success or %-1 on fail.
 **/
int
g_mime_stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	int rv;
	
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	
	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	errno = 0;
	if ((rv = GMIME_STREAM_GET_CLASS (stream)->reset (stream, cancellable, error)) == 0) {
		GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

		priv->position = priv->bound_start;
	}
	
	return stream_result (rv, error);
}


static gint64
stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	d(g_warning ("Invoked default stream_seek implementation."));
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Stream does not support seeking");
	errno = ESPIPE;
	return -1;
}


/**
 * g_mime_stream_seek:
 * @stream: a #GMimeStream
 * @offset: positional offset
 * @whence: seek directive
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Repositions the offset of the stream @stream to
 * the argument @offset according to the
 * directive @whence as follows:
 *
 *     #GMIME_STREAM_SEEK_SET: Seek to @offset using the backend's
 *     coordinate convention. Memory, block and file-backed streams use
 *     absolute backend coordinates, not offsets from bound_start.
 *     GMimeStreamNull uses offsets relative to bound_start.
 *
 *     #GMIME_STREAM_SEEK_CUR: Seek @offset bytes relative to the
 *     current offset of the stream.
 *
 *     #GMIME_STREAM_SEEK_END: Seek @offset bytes relative to the
 *     end of the stream (bound_end if non-negative).
 *
 * Returns: the resultant position on success or %-1 on fail.
 **/
gint64
g_mime_stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	
	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	errno = 0;

	return stream_result (GMIME_STREAM_GET_CLASS (stream)->seek (stream, offset, whence, cancellable, error), error);
}


static gint64
stream_tell (GMimeStream *stream, GError **error)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	d(g_warning ("Invoked default stream_tell implementation."));

	return priv->position;
}


/**
 * g_mime_stream_tell:
 * @stream: a #GMimeStream
 * @error: return location for a #GError, or %NULL
 *
 * Gets the current offset within the stream.
 *
 * Returns: the current position within the stream or %-1 on fail.
 **/
gint64
g_mime_stream_tell (GMimeStream *stream, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	
	errno = 0;

	return stream_result (GMIME_STREAM_GET_CLASS (stream)->tell (stream, error), error);
}


static gint64
stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);
	gint64 position = priv->position;
	gint64 bound_end;
	
	if (priv->bound_end != -1)
		return priv->bound_end - priv->bound_start;
	
	bound_end = g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_END, cancellable, error);
	if (bound_end < 0 || g_mime_stream_seek (stream, position, GMIME_STREAM_SEEK_SET, NULL, error) < 0)
		return -1;
	
	if (bound_end < priv->bound_start)
		return -1;
	
	return bound_end - priv->bound_start;
}


/**
 * g_mime_stream_length:
 * @stream: a #GMimeStream
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Gets the length of the stream.
 *
 * Returns: the length, or %-1 if unknown or on error. An unknown
 * length alone does not set @error.
 **/
gint64
g_mime_stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	gint64 length;

	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);

	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	errno = 0;
	length = GMIME_STREAM_GET_CLASS (stream)->length (stream, cancellable, error);
	if (length < 0 && errno != 0)
		stream_result (-1, error);

	return length;
}


static GMimeStream *
stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error)
{
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Stream does not support substreams");
	errno = ESPIPE;
	return NULL;
}


/**
 * g_mime_stream_substream:
 * @stream: a #GMimeStream
 * @start: absolute start boundary within @stream's bounds
 * @end: absolute end boundary, or %-1 for the parent's end
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Creates a new view of @stream without moving its logical position.
 * Bounds use absolute backend coordinates, not offsets relative to the
 * parent's start. An unbounded end inherits a finite parent end, so a nested
 * view cannot escape its parent's range. Empty ranges are permitted.
 *
 * The view retains its parent. Backend-specific lifetime rules still apply;
 * retaining the parent is not in itself protection against explicitly
 * closing its backend.
 *
 * Returns: (transfer full) (nullable): a substream, or %NULL on failure.
 * Invalid ranges fail with %G_IO_ERROR_INVALID_ARGUMENT before invoking the backend.
 **/
GMimeStream *
g_mime_stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *priv;
	GMimeStream *sub;
	
	g_return_val_if_fail (GMIME_IS_STREAM (stream), NULL);

	if (_g_mime_io_cancelled (cancellable, error))
		return NULL;

	/* Validate the whole range before dispatching: no backend should see
	 * negative starts, reversed bounds or a request escaping its parent. */
	priv = _g_mime_stream_get_private (stream);

	if (priv->bound_start < 0 || priv->bound_end < -1 ||
	    (priv->bound_end != -1 && priv->bound_end < priv->bound_start) ||
	    start < priv->bound_start || end < -1 ||
	    (end != -1 && end < start) ||
	    (priv->bound_end != -1 &&
	     (start > priv->bound_end || (end != -1 && end > priv->bound_end)))) {
		_g_mime_io_error (error, EINVAL);
		return NULL;
	}

	/* An unbounded child must not reopen the tail of a finite parent. */
	if (end == -1)
		end = priv->bound_end;

	errno = 0;
	if ((sub = GMIME_STREAM_GET_CLASS (stream)->substream (stream, start, end, cancellable, error))) {
		GMimeStreamPrivate *sub_priv = _g_mime_stream_get_private (sub);

		sub_priv->super_stream = stream;
		g_object_ref (stream);
	} else {
		stream_result (-1, error);
	}
	
	return sub;
}


/**
 * g_mime_stream_set_bounds:
 * @stream: a #GMimeStream
 * @start: start boundary
 * @end: end boundary
 *
 * Set the bounds on a stream.
 **/
void
g_mime_stream_set_bounds (GMimeStream *stream, gint64 start, gint64 end)
{
	GMimeStreamPrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM (stream));
	
	priv = _g_mime_stream_get_private (stream);

	priv->bound_start = start;
	priv->bound_end = end;
	
	if (priv->position < start)
		priv->position = start;
	else if (priv->position > end && end != -1)
		priv->position = end;
}

/**
 * g_mime_stream_get_bounds:
 * @stream: a #GMimeStream
 * @start: (out) (optional): absolute start boundary
 * @end: (out) (optional): absolute end boundary, or %-1 if unbounded
 *
 * Gets the stream's bounds without invoking any virtual methods.
 **/
void
g_mime_stream_get_bounds (GMimeStream *stream, gint64 *start, gint64 *end)
{
	GMimeStreamPrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM (stream));

	priv = _g_mime_stream_get_private (stream);
	
	if (start)
		*start = priv->bound_start;
	
	if (end)
		*end = priv->bound_end;
}

/**
 * g_mime_stream_get_position:
 * @stream: a #GMimeStream
 *
 * Gets the base class's logical position without calling the tell virtual
 * method. Intended for stream implementations; applications should normally
 * use g_mime_stream_tell().
 *
 * Returns: the stored absolute position.
 **/
gint64
g_mime_stream_get_position (GMimeStream *stream)
{
	GMimeStreamPrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);

	priv = _g_mime_stream_get_private (stream);

	return priv->position;
}

/**
 * g_mime_stream_set_position:
 * @stream: a #GMimeStream
 * @position: nonnegative absolute position
 *
 * Updates the base class's logical position after a subclass performs I/O.
 * This does not seek the backend, change bounds, or call any virtual methods.
 * Applications should use g_mime_stream_seek() to reposition a stream.
 **/
void
g_mime_stream_set_position (GMimeStream *stream, gint64 position)
{
	GMimeStreamPrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM (stream));
	g_return_if_fail (position >= 0);

	priv = _g_mime_stream_get_private (stream);

	priv->position = position;
}


/**
 * g_mime_stream_write_string:
 * @stream: a #GMimeStream
 * @str: string to write
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Writes @string to @stream.
 *
 * Returns: the number of bytes written or %-1 on fail.
 **/
ssize_t
g_mime_stream_write_string (GMimeStream *stream, const char *str, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	g_return_val_if_fail (str != NULL, -1);
	
	return g_mime_stream_write (stream, str, strlen (str), cancellable, error);
}


/**
 * g_mime_stream_printf:
 * @stream: a #GMimeStream
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 * @fmt: format
 * @...: arguments
 *
 * Write formatted output to a stream.
 *
 * Returns: the number of bytes written or %-1 on fail.
 **/
ssize_t
g_mime_stream_printf (GMimeStream *stream, GCancellable *cancellable, GError **error, const char *fmt, ...)
{
	va_list args;
	char *string;
	ssize_t ret;
	
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	g_return_val_if_fail (fmt != NULL, -1);
	
	va_start (args, fmt);
	string = g_strdup_vprintf (fmt, args);
	va_end (args);
	
	if (!string) {
		_g_mime_io_error (error, ENOMEM);
		return -1;
	}
	
	ret = g_mime_stream_write (stream, string, strlen (string), cancellable, error);
	g_free (string);
	
	return ret;
}


/**
 * g_mime_stream_write_to_stream:
 * @src: source stream
 * @dest: destination stream
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Attempts to write the source stream to the destination stream.
 *
 * Returns: the number of bytes written or %-1 on fail.
 **/
gint64
g_mime_stream_write_to_stream (GMimeStream *src, GMimeStream *dest, GCancellable *cancellable, GError **error)
{
	ssize_t nread;
	gint64 total = 0;
	char buf[4096];
	
	g_return_val_if_fail (GMIME_IS_STREAM (src), -1);
	g_return_val_if_fail (GMIME_IS_STREAM (dest), -1);

	if (_g_mime_io_cancelled (cancellable, error))
		return -1;
	
	while (!g_mime_stream_eos (src)) {
		if ((nread = g_mime_stream_read (src, buf, sizeof (buf), cancellable, error)) < 0)
			return -1;
		
		if (nread == 0) {
			if (g_mime_stream_eos (src))
				break;
			_g_mime_io_error (error, EIO);
			return -1;
		}

		if (nread > G_MAXINT64 - total) {
			_g_mime_io_error (error, EOVERFLOW);
			return -1;
		}

		if (_g_mime_stream_write_all (dest, buf, nread, cancellable, error) < 0)
			return -1;

		total += nread;
	}
	
	return total;
}


/**
 * g_mime_stream_writev:
 * @stream: a #GMimeStream
 * @vector: (array length=count): a #GMimeStreamIOVector
 * @count: number of vector elements
 * @cancellable: (nullable): optional cancellation token
 * @error: return location for a #GError, or %NULL
 *
 * Writes at most @count blocks described by @vector to @stream.
 *
 * Returns: the number of bytes written or %-1 on fail.
 **/
gint64
g_mime_stream_writev (GMimeStream *stream, GMimeStreamIOVector *vector, size_t count, GCancellable *cancellable, GError **error)
{
	gint64 total = 0;
	size_t i;
	
	g_return_val_if_fail (GMIME_IS_STREAM (stream), -1);
	
	if (_g_mime_io_cancelled (cancellable, error))
		return -1;

	for (i = 0; i < count; i++) {
		if ((guint64) vector[i].len > (guint64) (G_MAXINT64 - total)) {
			_g_mime_io_error (error, EOVERFLOW);
			return -1;
		}

		if (_g_mime_stream_write_all (stream, vector[i].data, vector[i].len, cancellable, error) < 0)
			return -1;

		total += vector[i].len;
	}
	
	return total;
}
