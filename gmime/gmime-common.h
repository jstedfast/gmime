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


#ifndef __GMIME_COMMON_H__
#define __GMIME_COMMON_H__

#include <sys/types.h>
#include <string.h>
#include <stdlib.h>

#include <gio/gio.h>

G_BEGIN_DECLS

G_GNUC_INTERNAL gboolean _g_mime_io_cancelled (GCancellable *cancellable, GError **error);
G_GNUC_INTERNAL void _g_mime_io_error (GError **error, int errsv);
G_GNUC_INTERNAL int _g_mime_close_fd (int *fd, gboolean owner, GError **error);
G_GNUC_INTERNAL ssize_t _g_mime_read_fd (int fd, char *buf, size_t len, GCancellable *cancellable, GError **error);
G_GNUC_INTERNAL ssize_t _g_mime_write_fd (int fd, const char *buf, size_t len, GCancellable *cancellable, GError **error);

G_GNUC_INTERNAL void g_mime_read_random_pool (unsigned char *buffer, size_t bytes);

G_GNUC_INTERNAL int g_mime_strcase_equal (gconstpointer v, gconstpointer v2);
G_GNUC_INTERNAL guint g_mime_strcase_hash (gconstpointer key);

G_GNUC_INTERNAL char *g_mime_strdup_trim (const char *str);

G_GNUC_INTERNAL gboolean _g_mime_is_valid_boundary (const char *boundary);
G_GNUC_INTERNAL gboolean _g_mime_strcase_equal_trimmed (const char *value, const char *token);
G_GNUC_INTERNAL size_t _g_mime_count_utf16_units (const char *start, const char *end);
G_GNUC_INTERNAL const char *_g_mime_get_utf16_chunk_end (const char *start, const char *end, size_t *length);

G_END_DECLS

#endif /* __GMIME_COMMON_H__ */
