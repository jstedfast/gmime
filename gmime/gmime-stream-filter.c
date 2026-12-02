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

#include "gmime-common.h"
#include "gmime-stream-filter.h"
#include "gmime-internal.h"
#include "gmime-object-private.h"

/**
 * SECTION: gmime-stream-filter
 * @title: GMimeStreamFilter
 * @short_description: A filtering stream
 * @see_also: #Filters
 *
 * A #GMimeStream meant for filtering data passing through it.
 *
 * This stream class is useful for converting data of one type to
 * another using #GMimeFilter objects.
 *
 * When data passes through a #GMimeStreamFilter, it will pass through
 * #GMimeFilter filters in the order they were added.
 *
 * Flushing completes the write-side filters once until more input is
 * written. Unwritten completion output is retained if the source fails,
 * so flushing or closing again can retry it without completing the filters
 * twice. Closing reports these errors before closing an owned source.
 * Flush does not flush the source stream itself.
 *
 * Reading completes the filters once at end-of-stream and drains their
 * final output before reporting EOF. Reset discards buffered output and
 * filter state and starts a fresh conversion at the source's reset position.
 * Do not manipulate filters or the source while output is buffered.
 **/


#define READ_PAD (64)		/* bytes padded before buffer */
#define READ_SIZE (4096)

struct _GMimeStreamFilterPrivate {
	GMimeStream *source;
	gboolean owner;

	GPtrArray *filters;
	
	char *realbuffer;	/* buffer - READ_PAD */
	char *buffer;		/* READ_SIZE bytes */
	
	char *filtered;		/* the filtered data */
	size_t filteredlen;
	ssize_t written;
	
	unsigned int last_was_read:1;	/* was the last op read or write? */
	unsigned int flushed:1;		/* have the write-side filters been flushed? */
	unsigned int eos:1;		/* have the read-side filters reached EOF? */
};

static void g_mime_stream_filter_class_init (GMimeStreamFilterClass *klass);
static void g_mime_stream_filter_init (GMimeStreamFilter *stream);
static void g_mime_stream_filter_finalize (GObject *object);

static ssize_t stream_read (GMimeStream *stream, char *buf, size_t n, GCancellable *cancellable, GError **error);
static ssize_t stream_write (GMimeStream *stream, const char *buf, size_t n, GCancellable *cancellable, GError **error);
static int stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error);
static int stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error);
static gboolean stream_eos (GMimeStream *stream);
static int stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error);
static gint64 stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error);
static gint64 stream_tell (GMimeStream *stream, GError **error);
static gint64 stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error);
static GMimeStream *stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error);


static GMimeStreamClass *parent_class = NULL;


G_DEFINE_TYPE_WITH_PRIVATE (GMimeStreamFilter, g_mime_stream_filter, GMIME_TYPE_STREAM)

GMimeStreamFilterPrivate *
_g_mime_stream_filter_get_private (GMimeStreamFilter *object)
{
	return g_mime_stream_filter_get_instance_private (object);
}


static void
g_mime_stream_filter_class_init (GMimeStreamFilterClass *klass)
{
	GMimeStreamClass *stream_class = GMIME_STREAM_CLASS (klass);
	GObjectClass *object_class = G_OBJECT_CLASS (klass);
	
	parent_class = g_type_class_ref (GMIME_TYPE_STREAM);
	
	object_class->finalize = g_mime_stream_filter_finalize;
	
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
g_mime_stream_filter_init (GMimeStreamFilter *stream)
{
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (stream);

	priv->source = NULL;
	priv->owner = FALSE;
	priv->filters = g_ptr_array_new_with_free_func (g_object_unref);
	priv->realbuffer = g_malloc (READ_SIZE + READ_PAD);
	priv->buffer = priv->realbuffer + READ_PAD;
	priv->last_was_read = FALSE;
	priv->filteredlen = 0;
	priv->flushed = FALSE;
	priv->eos = FALSE;
	priv->written = 0;
}

static void
g_mime_stream_filter_finalize (GObject *object)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) object;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);

	g_ptr_array_unref (priv->filters);
	
	g_free (priv->realbuffer);
	
	if (priv->source)
		g_object_unref (priv->source);
	
	G_OBJECT_CLASS (parent_class)->finalize (object);
}


static ssize_t
stream_read (GMimeStream *stream, char *buf, size_t n, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	ssize_t nread;
	guint i;
	
	priv->last_was_read = TRUE;
	
	/* Filters may consume input without producing output (for example, a
	 * trailing CR), so keep reading until output or completed EOF. */
	while (priv->filteredlen == 0) {
		size_t presize = READ_PAD;
		
		if (priv->eos)
			return 0;

		nread = g_mime_stream_read (priv->source, priv->buffer, READ_SIZE, cancellable, error);
		if (nread < 0)
			return -1;

		if (nread == 0) {
			if (g_mime_stream_eos (priv->source)) {
				/* At EOF, flush any data buffered by the filters once. */
				priv->filtered = priv->buffer;
				priv->filteredlen = 0;
				
				for (i = 0; i < priv->filters->len; i++) {
					g_mime_filter_complete (priv->filters->pdata[i], priv->filtered, priv->filteredlen,
								presize, &priv->filtered, &priv->filteredlen,
								&presize);
				}
				
				nread = priv->filteredlen;
				priv->eos = TRUE;
			}
			
			if (nread <= 0)
				return nread;
		} else {
			priv->filtered = priv->buffer;
			priv->filteredlen = nread;
			
			for (i = 0; i < priv->filters->len; i++) {
				g_mime_filter_filter (priv->filters->pdata[i], priv->filtered, priv->filteredlen, presize,
						      &priv->filtered, &priv->filteredlen, &presize);
			}
		}
	}
	
	nread = MIN (n, priv->filteredlen);
	memcpy (buf, priv->filtered, nread);
	priv->filteredlen -= nread;
	priv->filtered += nread;
	
	return nread;
}

static int
write_filtered (GMimeStreamFilter *filter, char **buffer, size_t *len, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	ssize_t nwritten;

	if (*len > (size_t) (G_MAXSSIZE - priv->written)) {
		_g_mime_io_error (error, EOVERFLOW);
		return -1;
	}

	/* Native writes can be short. Retain the unwritten suffix on failure,
	 * rather than replaying bytes already accepted by the source. */
	while (*len > 0) {
		if ((nwritten = g_mime_stream_write (priv->source, *buffer, *len, cancellable, error)) == -1)
			return -1;

		if (nwritten == 0) {
			_g_mime_io_error (error, EIO);
			return -1;
		}

		priv->written += nwritten;
		*buffer += nwritten;
		*len -= nwritten;
	}

	return 0;
}

ssize_t
_g_mime_stream_filter_get_written (GMimeStreamFilter *stream)
{
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (stream);

	return priv->written;
}

static ssize_t
stream_write (GMimeStream *stream, const char *buf, size_t n, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	char *buffer = (char *) buf;
	ssize_t nwritten = n;
	size_t presize;
	guint i;
	
	/* Do not overwrite a filter's retained completion buffer with new input
	 * until a previous failed flush has finished writing it. */
	if (!priv->last_was_read && priv->flushed && priv->filteredlen > 0 && stream_flush (stream, cancellable, error) == -1)
		return -1;

	priv->last_was_read = FALSE;
	priv->flushed = FALSE;
	
	presize = 0;

	for (i = 0; i < priv->filters->len; i++)
		g_mime_filter_filter (priv->filters->pdata[i], buffer, n, presize, &buffer, &n, &presize);
	
	if (write_filtered (filter, &buffer, &n, cancellable, error) == -1)
		return -1;
	
	/* return original input len because that's what our caller expects */
	return nwritten;
}

static int
stream_flush (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	size_t presize;
	guint i;
	
	if (priv->last_was_read) {
		/* no-op */
		return 0;
	}
	
	if (!priv->flushed) {
		priv->filtered = "";
		priv->filteredlen = 0;
		presize = 0;

		for (i = 0; i < priv->filters->len; i++) {
			g_mime_filter_complete (priv->filters->pdata[i], priv->filtered, priv->filteredlen, presize,
						&priv->filtered, &priv->filteredlen, &presize);
		}

		/* Completion changes filter state. Keep its output for retries
		 * instead of completing again after a source write failure. */
		priv->flushed = TRUE;
	}
	
	return write_filtered (filter, &priv->filtered, &priv->filteredlen, cancellable, error);
}

static int
stream_close (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	
	if (!priv->last_was_read && stream_flush (stream, cancellable, error) == -1) {
		int errsv = errno;

		/* Preserve pending completion bytes for retry on ordinary write
		 * failures, but cancellation must not strand an owned source. */
		if (priv->owner && g_cancellable_is_cancelled (cancellable))
			g_mime_stream_close (priv->source, cancellable, NULL);

		errno = errsv;
		return -1;
	}
	
	if (priv->owner)
		return g_mime_stream_close (priv->source, cancellable, error);
	
	return 0;
}

static gboolean
stream_eos (GMimeStream *stream)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	
	if (priv->filteredlen > 0)
		return FALSE;
	
	return priv->eos != 0;
}

static int
stream_reset (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilterPrivate *priv = _g_mime_stream_filter_get_private (filter);
	guint i;
	
	if (g_mime_stream_reset (priv->source, cancellable, error) == -1)
		return -1;
	
	priv->filteredlen = 0;
	priv->flushed = FALSE;
	priv->eos = FALSE;
	priv->last_was_read = FALSE;
	priv->written = 0;
	
	for (i = 0; i < priv->filters->len; i++)
		g_mime_filter_reset (priv->filters->pdata[i]);
	
	return 0;
}

static gint64
stream_seek (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error)
{
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Filter streams do not support seeking");
	errno = ESPIPE;
	return -1;
}

static gint64
stream_tell (GMimeStream *stream, GError **error)
{
	g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Filter streams do not report a position");
	errno = ESPIPE;
	return -1;
}

static gint64
stream_length (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	GMimeStreamPrivate *priv = _g_mime_stream_get_private (stream);

	return priv->bound_end < 0 ? -1 : priv->bound_end - priv->bound_start;
}

static GMimeStream *
stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error)
{
	GMimeStreamFilterPrivate *filter_priv;
	GMimeStreamFilterPrivate *sub_priv;
	GMimeStreamFilter *filter = (GMimeStreamFilter *) stream;
	GMimeStreamFilter *sub;
	guint i;
	
	sub = g_object_new (GMIME_TYPE_STREAM_FILTER, NULL);

	filter_priv = _g_mime_stream_filter_get_private (filter);
	sub_priv = _g_mime_stream_filter_get_private (sub);

	sub_priv->source = filter_priv->source;
	g_object_ref (sub_priv->source);
	
	for (i = 0; i < filter_priv->filters->len; i++)
		g_ptr_array_add (sub_priv->filters, g_mime_filter_copy (filter_priv->filters->pdata[i]));

	g_mime_stream_construct ((GMimeStream *) sub, start, end);
	
	return (GMimeStream *) sub;
}


/**
 * g_mime_stream_filter_new:
 * @stream: source stream
 *
 * Creates a new #GMimeStreamFilter object using @stream as the source
 * stream.
 *
 * Returns: a new filter stream with @stream as its source.
 **/
GMimeStreamFilter *
g_mime_stream_filter_new (GMimeStream *stream)
{
	GMimeStreamFilterPrivate *filter_priv;
	GMimeStreamPrivate *stream_priv;
	GMimeStreamFilter *filter;
	
	g_return_val_if_fail (GMIME_IS_STREAM (stream), NULL);

	filter = g_object_new (GMIME_TYPE_STREAM_FILTER, NULL);
	filter_priv = _g_mime_stream_filter_get_private (filter);

	filter_priv->source = stream;
	g_object_ref (stream);

	stream_priv = _g_mime_stream_get_private (stream);

	g_mime_stream_construct ((GMimeStream *) filter,
				 stream_priv->bound_start,
				 stream_priv->bound_end);

	return filter;
}


/**
 * g_mime_stream_filter_get_source:
 * @stream: a #GMimeStreamFilter
 *
 * Gets the underlying source stream. Manipulating the source directly is
 * generally unsafe because filters retain state about previous input and
 * may have buffered output.
 *
 * Returns: (transfer none): the source stream.
 **/
GMimeStream *
g_mime_stream_filter_get_source (GMimeStreamFilter *stream)
{
	GMimeStreamFilterPrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), NULL);

	priv = _g_mime_stream_filter_get_private (stream);

	return priv->source;
}


/**
 * g_mime_stream_filter_add:
 * @stream: a #GMimeStreamFilter
 * @filter: a #GMimeFilter
 *
 * Adds @filter to @stream. Filters are applied in the same order in
 * which they are added. The same filter can be added more than once;
 * each occurrence retains its own reference.
 **/
void
g_mime_stream_filter_add (GMimeStreamFilter *stream, GMimeFilter *filter)
{
	GMimeStreamFilterPrivate *priv;
	
	g_return_if_fail (GMIME_IS_STREAM_FILTER (stream));
	g_return_if_fail (GMIME_IS_FILTER (filter));
	
	priv = _g_mime_stream_filter_get_private (stream);
	g_ptr_array_add (priv->filters, g_object_ref (filter));
}

/**
 * g_mime_stream_filter_insert:
 * @stream: a #GMimeStreamFilter
 * @index: zero-based insertion position, up to and including the filter count
 * @filter: a #GMimeFilter
 *
 * Inserts a reference to @filter before the entry at @index, or appends it
 * if @index equals the count. Do not modify the chain while filtered output
 * is buffered.
 **/
void
g_mime_stream_filter_insert (GMimeStreamFilter *stream, int index, GMimeFilter *filter)
{
	GMimeStreamFilterPrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM_FILTER (stream));
	g_return_if_fail (GMIME_IS_FILTER (filter));

	priv = _g_mime_stream_filter_get_private (stream);

	g_return_if_fail (index >= 0 && (guint) index <= priv->filters->len);

	g_ptr_array_insert (priv->filters, index, g_object_ref (filter));
}


/**
 * g_mime_stream_filter_contains:
 * @stream: a #GMimeStreamFilter
 * @filter: a #GMimeFilter
 *
 * Checks whether @stream contains @filter, comparing filters by identity.
 *
 * Returns: %TRUE if @filter is present or %FALSE otherwise.
 **/
gboolean
g_mime_stream_filter_contains (GMimeStreamFilter *stream, GMimeFilter *filter)
{
	return g_mime_stream_filter_index_of (stream, filter) != -1;
}

/**
 * g_mime_stream_filter_index_of:
 * @stream: a #GMimeStreamFilter
 * @filter: a #GMimeFilter
 *
 * Returns: the zero-based index of the first occurrence of @filter,
 * compared by identity, or -1 if it is not present.
 **/
int
g_mime_stream_filter_index_of (GMimeStreamFilter *stream, GMimeFilter *filter)
{
	GMimeStreamFilterPrivate *stream_priv;
	guint index;

	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), -1);
	g_return_val_if_fail (GMIME_IS_FILTER (filter), -1);

	stream_priv = _g_mime_stream_filter_get_private (stream);

	return g_ptr_array_find (stream_priv->filters, filter, &index) ? (int) index : -1;
}

/**
 * g_mime_stream_filter_remove:
 * @stream: a #GMimeStreamFilter
 * @filter: a #GMimeFilter
 *
 * Removes the first occurrence of @filter, comparing filters by identity.
 * Remaining filters keep their order and state. Removing a filter releases
 * only the reference belonging to that occurrence.
 *
 * Do not modify the chain while filtered output is buffered.
 *
 * Returns: %TRUE if an occurrence was removed or %FALSE if not found.
 **/
gboolean
g_mime_stream_filter_remove (GMimeStreamFilter *stream, GMimeFilter *filter)
{
	GMimeStreamFilterPrivate *stream_priv;
	guint index;

	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), FALSE);
	g_return_val_if_fail (GMIME_IS_FILTER (filter), FALSE);

	stream_priv = _g_mime_stream_filter_get_private (stream);

	if (!g_ptr_array_find (stream_priv->filters, filter, &index))
		return FALSE;

	/* Detach before unref: a finalizer may modify the chain. */
	g_object_unref (g_ptr_array_steal_index (stream_priv->filters, index));

	return TRUE;
}


/**
 * g_mime_stream_filter_remove_at:
 * @stream: a #GMimeStreamFilter
 * @index: zero-based position of an existing filter
 *
 * Removes the entry at @index. Later entries shift down by one.
 * Do not modify the chain while filtered output is buffered.
 *
 * Returns: (transfer full): the removed filter.
 **/
GMimeFilter *
g_mime_stream_filter_remove_at (GMimeStreamFilter *stream, int index)
{
	GMimeStreamFilterPrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), NULL);

	priv = _g_mime_stream_filter_get_private (stream);

	g_return_val_if_fail (index >= 0 && (guint) index < priv->filters->len, NULL);

	return g_ptr_array_steal_index (priv->filters, index);
}

/**
 * g_mime_stream_filter_get_filter:
 * @stream: a #GMimeStreamFilter
 * @index: zero-based position of an existing filter
 *
 * Returns: (transfer none): the filter at @index.
 **/
GMimeFilter *
g_mime_stream_filter_get_filter (GMimeStreamFilter *stream, int index)
{
	GMimeStreamFilterPrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), NULL);

	priv = _g_mime_stream_filter_get_private (stream);

	g_return_val_if_fail (index >= 0 && (guint) index < priv->filters->len, NULL);

	return priv->filters->pdata[index];
}

/**
 * g_mime_stream_filter_get_count:
 * @stream: a #GMimeStreamFilter
 *
 * Returns: the number of entries in the filter chain, including duplicates.
 **/
int
g_mime_stream_filter_get_count (GMimeStreamFilter *stream)
{
	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), -1);

	return _g_mime_stream_filter_get_private (stream)->filters->len;
}

/**
 * g_mime_stream_filter_set_owner:
 * @stream: a #GMimeStreamFilter
 * @owner: %TRUE if this stream should own the source stream or %FALSE otherwise
 *
 * Sets whether or not @stream owns the source stream..
 *
 * Note: @owner should be %TRUE if explicitly closing the stream should
 * close its source, or %FALSE to leave the source open. Finalization
 * does not complete the filters or explicitly close the source.
 **/
void
g_mime_stream_filter_set_owner (GMimeStreamFilter *stream, gboolean owner)
{
	GMimeStreamFilterPrivate *priv;

	g_return_if_fail (GMIME_IS_STREAM_FILTER (stream));
	
	priv = _g_mime_stream_filter_get_private (stream);

	priv->owner = owner;
}


/**
 * g_mime_stream_filter_get_owner:
 * @stream: a #GMimeStreamFilter
 *
 * Gets whether or not @stream owns the source stream.
 *
 * Returns: %TRUE if @stream owns the source stream or %FALSE
 * otherwise.
 **/
gboolean
g_mime_stream_filter_get_owner (GMimeStreamFilter *stream)
{
	GMimeStreamFilterPrivate *priv;

	g_return_val_if_fail (GMIME_IS_STREAM_FILTER (stream), FALSE);
	
	priv = _g_mime_stream_filter_get_private (stream);

	return priv->owner;
}
