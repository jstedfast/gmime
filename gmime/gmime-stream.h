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


#ifndef __GMIME_STREAM_H__
#define __GMIME_STREAM_H__

#include <gio/gio.h>
#include <glib-object.h>

#include <stdio.h>
#include <sys/types.h>
#include <stdarg.h>

G_BEGIN_DECLS

#define GMIME_TYPE_STREAM            (g_mime_stream_get_type ())



/**
 * GMimeSeekWhence:
 * @GMIME_STREAM_SEEK_SET: Seek relative to the beginning of the stream.
 * @GMIME_STREAM_SEEK_CUR: Seek relative to the current position in the stream.
 * @GMIME_STREAM_SEEK_END: Seek relative to the end of the stream.
 *
 * Relative seek position.
 **/
typedef enum {
	GMIME_STREAM_SEEK_SET = SEEK_SET,
	GMIME_STREAM_SEEK_CUR = SEEK_CUR,
	GMIME_STREAM_SEEK_END = SEEK_END
} GMimeSeekWhence;


/**
 * GMimeStreamIOVector:
 * @data: data to pass to the I/O function.
 * @len: length of the data, in bytes.
 *
 * An I/O vector for use with g_mime_stream_writev().
 **/
typedef struct {
	void *data;
	size_t len;
} GMimeStreamIOVector;


/**
 * GMimeStream:
 *
 * Abstract I/O stream class.
 **/
G_DECLARE_DERIVABLE_TYPE (GMimeStream, g_mime_stream, GMIME, STREAM, GObject)

struct _GMimeStreamClass {
	GObjectClass parent_class;
	
	ssize_t  (* read)   (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error);
	ssize_t  (* write)  (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error);
	int      (* flush)  (GMimeStream *stream, GCancellable *cancellable, GError **error);
	int      (* close)  (GMimeStream *stream, GCancellable *cancellable, GError **error);
	gboolean (* eos)    (GMimeStream *stream);
	int      (* reset)  (GMimeStream *stream, GCancellable *cancellable, GError **error);
	gint64   (* seek)   (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error);
	gint64   (* tell)   (GMimeStream *stream, GError **error);
	gint64   (* length) (GMimeStream *stream, GCancellable *cancellable, GError **error);
	GMimeStream * (* substream) (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error);
};


void g_mime_stream_construct (GMimeStream *stream, gint64 start, gint64 end);


/* public methods */
ssize_t   g_mime_stream_read    (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error);
ssize_t   g_mime_stream_write   (GMimeStream *stream, const char *buf, size_t len, GCancellable *cancellable, GError **error);
int       g_mime_stream_flush   (GMimeStream *stream, GCancellable *cancellable, GError **error);
int       g_mime_stream_close   (GMimeStream *stream, GCancellable *cancellable, GError **error);
gboolean  g_mime_stream_eos     (GMimeStream *stream);
int       g_mime_stream_reset   (GMimeStream *stream, GCancellable *cancellable, GError **error);
gint64    g_mime_stream_seek    (GMimeStream *stream, gint64 offset, GMimeSeekWhence whence, GCancellable *cancellable, GError **error);
gint64    g_mime_stream_tell    (GMimeStream *stream, GError **error);
gint64    g_mime_stream_length  (GMimeStream *stream, GCancellable *cancellable, GError **error);

GMimeStream *g_mime_stream_substream (GMimeStream *stream, gint64 start, gint64 end, GCancellable *cancellable, GError **error);

void      g_mime_stream_set_bounds (GMimeStream *stream, gint64 start, gint64 end);
void      g_mime_stream_get_bounds (GMimeStream *stream, gint64 *start, gint64 *end);

gint64    g_mime_stream_get_position (GMimeStream *stream);
void      g_mime_stream_set_position (GMimeStream *stream, gint64 position);

ssize_t   g_mime_stream_write_string (GMimeStream *stream, const char *str, GCancellable *cancellable, GError **error);
ssize_t   g_mime_stream_printf       (GMimeStream *stream, GCancellable *cancellable, GError **error, const char *fmt, ...) G_GNUC_PRINTF (4, 5);

gint64    g_mime_stream_write_to_stream (GMimeStream *src, GMimeStream *dest, GCancellable *cancellable, GError **error);

gint64    g_mime_stream_writev (GMimeStream *stream, GMimeStreamIOVector *vector, size_t count, GCancellable *cancellable, GError **error);

G_END_DECLS

#endif /* __GMIME_STREAM_H__ */
