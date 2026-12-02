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
#include <string.h>

#include "gmime-common.h"
#include "gmime-stream-block.h"
#include "gmime-error.h"

#include "gmime-object-private.h"

/**
 * SECTION: gmime-stream-block
 * @title: GMimeStreamBlock
 * @short_description: Non-contiguous memory streams
 * @see_also: #GMimeStreamMem
 *
 * Ports MimeKit's MemoryBlockStream using 2048-byte blocks. Growing the
 * stream does not copy previously stored bytes. Seeking cannot extend the
 * stream; use g_mime_stream_block_set_length() to grow it before seeking.
 * New blocks are zero-initialized rather than rented from a managed pool.
 *
 * Native bounds and substreams use absolute coordinates, including SEEK_SET.
 * Substreams share storage and length but have independent positions and
 * bounds. Closing one view does not close another. Reset rewinds without
 * discarding content. Nonempty I/O, position, length, reset and flush fail
 * with EBADF after close; native zero-length I/O remains a no-op.
 *
 * The backing length is limited to G_MAXINT * 2048 bytes. As in MimeKit,
 * writes ending at that limit are rejected, although setting length accepts
 * it. Allocation follows GLib's normal allocation policy. The optional
 * contiguous copy is limited to G_MAXUINT bytes.
 **/

#define BLOCK_SIZE 2048
#define MAX_CAPACITY ((gint64) G_MAXINT * BLOCK_SIZE)

typedef struct _GMimeStreamBlockStorage {
	grefcount refs;
	GPtrArray *blocks;
	gint64 length;
} GMimeStreamBlockStorage;

static void stream_finalize (GObject *object);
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


G_DEFINE_TYPE_WITH_PRIVATE (GMimeStreamBlock, g_mime_stream_block, GMIME_TYPE_STREAM)

GMimeStreamBlockPrivate *
_g_mime_stream_block_get_private (GMimeStreamBlock *object)
{
	return g_mime_stream_block_get_instance_private (object);
}

static void
g_mime_stream_block_class_init (GMimeStreamBlockClass *klass)
{
	GMimeStreamClass *stream_class = GMIME_STREAM_CLASS (klass);

	G_OBJECT_CLASS (klass)->finalize = stream_finalize;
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
g_mime_stream_block_init (GMimeStreamBlock *stream)
{
	GMimeStreamBlockPrivate *stream_priv = _g_mime_stream_block_get_private (stream);
	GMimeStreamBlockStorage *storage = g_new0 (GMimeStreamBlockStorage, 1);

	g_ref_count_init (&storage->refs);
	storage->blocks = g_ptr_array_new_with_free_func (g_free);
	stream_priv->storage = storage;

	g_mime_stream_construct ((GMimeStream *) stream, 0, -1);
}

static gboolean
check_open (GMimeStream *stream, GError **error)
{
	GMimeStreamBlockPrivate *priv = _g_mime_stream_block_get_private (GMIME_STREAM_BLOCK (stream));
	GMimeStreamPrivate *stream_priv;

	if (!priv->storage) {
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

static gint64
get_end (GMimeStream *stream)
{
	GMimeStreamBlockPrivate *priv = _g_mime_stream_block_get_private (GMIME_STREAM_BLOCK (stream));
	GMimeStreamPrivate *stream_priv = _g_mime_stream_get_private (stream);
	gint64 end = priv->storage->length;

	return stream_priv->bound_end == -1 ? end : MIN (end, stream_priv->bound_end);
}

static void
ensure_capacity (GMimeStreamBlockStorage *storage, gint64 length)
{
	while ((gint64) storage->blocks->len * BLOCK_SIZE < length)
		g_ptr_array_add (storage->blocks, g_malloc0 (BLOCK_SIZE));
}

static void
copy_bytes (GMimeStreamBlockStorage *storage, gint64 position, char *buf, size_t len)
{
	guint block = (guint) (position / BLOCK_SIZE);
	guint offset = (guint) (position % BLOCK_SIZE);
	size_t n;

	while (len > 0) {
		n = MIN (BLOCK_SIZE - offset, len);
		memcpy (buf, (char *) storage->blocks->pdata[block++] + offset, n);
		offset = 0;
		buf += n;
		len -= n;
	}
}

static void
stream_finalize (GObject *object)
{
	stream_close (GMIME_STREAM (object), NULL, NULL);
	G_OBJECT_CLASS (g_mime_stream_block_parent_class)->finalize (object);
}

static ssize_t
stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *stream_priv;
	GMimeStreamBlockPrivate *stream_block_priv;
	gint64 end;
	size_t n;

	if (!check_open (stream, error))
		return -1;

	end = get_end (stream);
	stream_priv = _g_mime_stream_get_private (stream);

	if (stream_priv->position >= end)
		return 0;

	n = (size_t) MIN ((gint64) MIN (len, (size_t) G_MAXSSIZE), end - stream_priv->position);
	stream_block_priv = _g_mime_stream_block_get_private (GMIME_STREAM_BLOCK (stream));

	copy_bytes (stream_block_priv->storage, stream_priv->position, buf, n);
	stream_priv->position += n;

	return (ssize_t) n;
}

static ssize_t
stream_write (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	GMimeStreamBlockPrivate *priv = _g_mime_stream_block_get_private (GMIME_STREAM_BLOCK (stream));
	GMimeStreamBlockStorage *storage = priv->storage;
	GMimeStreamPrivate *stream_priv;
	guint block, offset;
	size_t n, written = 0;

	if (!check_open (stream, error))
		return -1;

	/* Validate before allocating or changing content, including the source's
	 * exclusive write limit even though SetLength accepts MaxCapacity. */
	stream_priv = _g_mime_stream_get_private (stream);

	if (len > G_MAXSSIZE || stream_priv->position >= MAX_CAPACITY ||
	    len >= (guint64) (MAX_CAPACITY - stream_priv->position)) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	if (stream_priv->bound_end != -1) {
		if (stream_priv->position >= stream_priv->bound_end) {
			_g_mime_io_error (error, EINVAL);
			return -1;
		}

		len = (size_t) MIN ((gint64) len, stream_priv->bound_end - stream_priv->position);
	}

	ensure_capacity (storage, stream_priv->position + len);
	block = (guint) (stream_priv->position / BLOCK_SIZE);
	offset = (guint) (stream_priv->position % BLOCK_SIZE);

	while (written < len) {
		n = MIN (BLOCK_SIZE - offset, len - written);
		memcpy ((char *) storage->blocks->pdata[block++] + offset, buf + written, n);
		offset = 0;
		written += n;
	}

	stream_priv->position += written;
	storage->length = MAX (storage->length, stream_priv->position);

	return (ssize_t) written;
}

static int
stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	/* Memory blocks have no buffered output to flush. */
	return check_open (stream, error) ? 0 : -1;
}

static int
stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamBlock *block = GMIME_STREAM_BLOCK (stream);
	GMimeStreamBlockPrivate *priv = _g_mime_stream_block_get_private (block);
	GMimeStreamBlockStorage *storage = priv->storage;

	if (storage) {
		if (g_ref_count_dec (&storage->refs)) {
			g_ptr_array_unref (storage->blocks);
			g_free (storage);
		}

		priv->storage = NULL;
	}

	return 0;
}

static gboolean
stream_eos (GMimeStream *stream)
{
	GMimeStreamBlockPrivate *priv = _g_mime_stream_block_get_private (GMIME_STREAM_BLOCK (stream));
	GMimeStreamPrivate *stream_priv = _g_mime_stream_get_private (stream);

	return !priv->storage || stream_priv->position >= get_end (stream);
}

static int
stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	return check_open (stream, error) ? 0 : -1;
}

static gint64
stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *priv;
	gint64 origin, real;

	if (!check_open (stream, error))
		return -1;

	priv = _g_mime_stream_get_private (stream);

	switch (whence) {
	case GMIME_STREAM_SEEK_SET: origin = 0; break;
	case GMIME_STREAM_SEEK_CUR: origin = priv->position; break;
	case GMIME_STREAM_SEEK_END: origin = MAX (priv->bound_start, get_end (stream)); break;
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
	if (real < priv->bound_start || real > MAX_CAPACITY) {
		_g_mime_io_error (error, EINVAL);
		return -1;
	}

	/* Short-cut seeking to the current position before checking the extent:
	 * another view may have shortened the shared backing store. */
	if (real == priv->position)
		return real;

	if (real > MAX (priv->bound_start, get_end (stream))) {
		_g_mime_io_error (error, EINVAL);
		return -1;
	}

	priv->position = real;

	return real;
}

static gint64
stream_tell (GMimeStream *stream, GError **error)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	return check_open (stream, error) ? priv->position : -1;
}

static gint64
stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	return check_open (stream, error) ? MAX (0, get_end (stream) - priv->bound_start) : -1;
}

static GMimeStream *
stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *stream_priv;
	GMimeStreamBlockPrivate *sub_priv;
	GMimeStreamBlockPrivate *priv;
	GMimeStreamBlock *sub;

	if (!check_open (stream, error))
		return NULL;

	stream_priv = _g_mime_stream_get_private (stream);

	if (start < stream_priv->bound_start || start > MAX_CAPACITY || end < -1 ||
	    (end != -1 && (end < start || end > MAX_CAPACITY)) ||
	    (stream_priv->bound_end != -1 &&
	     (start > stream_priv->bound_end || (end != -1 && end > stream_priv->bound_end)))) {
		_g_mime_io_error (error, EINVAL);
		return NULL;
	}

	sub = (GMimeStreamBlock *) g_mime_stream_block_new ();
	stream_close ((GMimeStream *) sub, cancellable, error);
	sub_priv = _g_mime_stream_block_get_private (sub);

	priv = _g_mime_stream_block_get_private (GMIME_STREAM_BLOCK (stream));

	sub_priv->storage = priv->storage;
	g_ref_count_inc (&sub_priv->storage->refs);

	if (end == -1 && stream_priv->bound_end != -1)
		end = stream_priv->bound_end;

	g_mime_stream_construct ((GMimeStream *) sub, start, end);

	return (GMimeStream *) sub;
}

/**
 * g_mime_stream_block_new:
 *
 * Creates an empty memory stream backed by 2048-byte blocks.
 *
 * Returns: (transfer full): a new #GMimeStreamBlock.
 **/
GMimeStream *
g_mime_stream_block_new (void)
{
	return g_object_new (GMIME_TYPE_STREAM_BLOCK, NULL);
}

/**
 * g_mime_stream_block_set_length:
 * @stream: a #GMimeStreamBlock
 * @length: new length, relative to the stream's start bound
 * @error: return location for a #GError, or %NULL
 *
 * Resizes the shared backing store to the start bound plus @length.
 * Growing exposes zero-initialized bytes. Shrinking releases unneeded blocks
 * and clears the truncated tail before it can be exposed again. The caller's
 * position is clamped to the new end; other views retain their positions.
 * A finite end bound is updated to the new end.
 *
 * Returns: %0 on success or %-1 with @error set for a closed stream,
 * negative length, or excessive extent.
 **/
int
g_mime_stream_block_set_length (GMimeStreamBlock *stream, gint64 length, GError **error)
{
	GMimeStreamBlockStorage *storage;
	GMimeStreamPrivate *base_priv;
	GMimeStreamBlockPrivate *priv;
	guint block, offset, count;
	gint64 end, capacity;
	GMimeStream *base;

	g_return_val_if_fail (GMIME_IS_STREAM_BLOCK (stream), -1);

	base = (GMimeStream *) stream;
	if (!check_open (base, error))
		return -1;

	if (length < 0) {
		_g_mime_io_error (error, EINVAL);
		return -1;
	}

	base_priv = _g_mime_stream_get_private (base);

	if (base_priv->bound_start > MAX_CAPACITY || length > MAX_CAPACITY - base_priv->bound_start) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	priv = _g_mime_stream_block_get_private (stream);

	storage = priv->storage;
	end = base_priv->bound_start + length;
	capacity = (gint64) storage->blocks->len * BLOCK_SIZE;

	if (end > capacity) {
		ensure_capacity (storage, end);
	} else if (end < storage->length) {
		/* Shed unused blocks, retaining the boundary block so its discarded
		 * bytes can be cleared before a later extension reuses them. */
		while (capacity - end > BLOCK_SIZE) {
			g_ptr_array_remove_index (storage->blocks, storage->blocks->len - 1);
			capacity -= BLOCK_SIZE;
		}

		count = (guint) (MIN (storage->length, capacity) - end);
		block = (guint) (end / BLOCK_SIZE);
		offset = (guint) (end % BLOCK_SIZE);
		memset ((char *) storage->blocks->pdata[block] + offset, 0, count);
	}

	storage->length = end;
	base_priv->position = MIN (base_priv->position, end);

	if (base_priv->bound_end != -1)
		base_priv->bound_end = end;

	return 0;
}

/**
 * g_mime_stream_block_to_byte_array:
 * @stream: a #GMimeStreamBlock
 * @error: return location for a #GError, or %NULL
 *
 * Copies the bytes within the stream's bounds into an independent contiguous
 * array without changing position. The caller owns the returned copy.
 *
 * Returns: (transfer full) (nullable): the copied bytes, or %NULL on error,
 * setting @error. Stream errors use %G_IO_ERROR.
 **/
GByteArray *
g_mime_stream_block_to_byte_array (GMimeStreamBlock *stream, GError **error)
{
	GMimeStreamPrivate *stream_priv;
	GMimeStreamBlockPrivate *priv;
	GByteArray *array;
	gint64 length;

	g_return_val_if_fail (GMIME_IS_STREAM_BLOCK (stream), NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	length = stream_length ((GMimeStream *) stream, NULL, error);
	if (length == -1)
		return NULL;

	if ((guint64) length > G_MAXUINT) {
		_g_mime_io_error (error, EOVERFLOW);
		return NULL;
	}

	array = g_byte_array_sized_new ((guint) length);
	g_byte_array_set_size (array, (guint) length);
	priv = _g_mime_stream_block_get_private (stream);

	stream_priv = _g_mime_stream_get_private ((GMimeStream *) stream);

	copy_bytes (priv->storage, stream_priv->bound_start, (char *) array->data, array->len);

	return array;
}
