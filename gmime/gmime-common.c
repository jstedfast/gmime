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

#include <sys/types.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>

#include "gmime-table-private.h"
#include "gmime-common.h"

gboolean
_g_mime_io_cancelled (GCancellable *cancellable, GError **error)
{
	if (!g_cancellable_set_error_if_cancelled (cancellable, error))
		return FALSE;

#ifdef ECANCELED
	errno = ECANCELED;
#else
	errno = EINTR;
#endif
	return TRUE;
}

void
_g_mime_io_error (GError **error, int errsv)
{
	if (error && !*error)
		g_set_error_literal (error, G_IO_ERROR, g_io_error_from_errno (errsv), g_strerror (errsv));
	errno = errsv;
}

static gboolean
wait_fd (int fd, gushort events, GCancellable *cancellable, GError **error)
{
	if (!cancellable)
		return TRUE;

	if (_g_mime_io_cancelled (cancellable, error))
		return FALSE;

#ifdef G_OS_UNIX
	GPollFD fds[2] = { { fd, events, 0 } };
	int flags, ret, saved_errno;
	gboolean have_cancel_fd;

	do {
		flags = fcntl (fd, F_GETFL);
	} while (flags == -1 && errno == EINTR && !_g_mime_io_cancelled (cancellable, error));

	if (flags == -1) {
		_g_mime_io_error (error, errno);
		return FALSE;
	}

	/* A nonblocking caller expects EAGAIN immediately. Also let read/write
	 * report EBADF for a wrong-direction descriptor instead of waiting. */
	if ((flags & O_NONBLOCK) ||
	    (events == G_IO_IN && (flags & O_ACCMODE) == O_WRONLY) ||
	    (events == G_IO_OUT && (flags & O_ACCMODE) == O_RDONLY))
		return TRUE;

	have_cancel_fd = g_cancellable_make_pollfd (cancellable, &fds[1]);

	do {
		/* If no descriptor is available, check cancellation periodically. */
		ret = g_poll (fds, have_cancel_fd ? 2 : 1, have_cancel_fd ? -1 : 100);
		saved_errno = errno;

		if (_g_mime_io_cancelled (cancellable, error)) {
			ret = -1;
			saved_errno = errno;
			break;
		}
	} while (ret == 0 || (ret == -1 && saved_errno == EINTR));

	if (have_cancel_fd)
		g_cancellable_release_fd (cancellable);

	if (ret < 0)
		_g_mime_io_error (error, saved_errno);

	return ret >= 0;
#else
	/* CRT descriptors are not pollable Windows handles. */
	return TRUE;
#endif
}

ssize_t
_g_mime_read_fd (int fd, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	ssize_t n;

	do {
		if (len && !wait_fd (fd, G_IO_IN, cancellable, error))
			return -1;
		n = read (fd, buf, len);
	} while (n == -1 && errno == EINTR);

	if (n < 0)
		_g_mime_io_error (error, errno);

	return n;
}

ssize_t
_g_mime_write_fd (int fd, const char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	size_t written = 0, chunk = len;
	ssize_t n;

#ifdef G_OS_UNIX
	struct stat st;

	/* Poll guarantees readiness, not room for an arbitrarily large write.
	 * Don't enter an uninterruptible large write on a pipe or socket. */
	if (cancellable && (fstat (fd, &st) < 0 || !S_ISREG (st.st_mode)))
		chunk = MIN (chunk, _POSIX_PIPE_BUF);
#endif

	do {
		if (len && !wait_fd (fd, G_IO_OUT, cancellable, written ? NULL : error))
			return written ? (ssize_t) written : -1;

		if ((n = write (fd, buf + written, MIN (len - written, chunk))) < 0) {
			if (errno == EINTR)
				continue;

			_g_mime_io_error (written ? NULL : error, errno);
			return written ? (ssize_t) written : -1;
		}

		if (!n && len) {
			_g_mime_io_error (written ? NULL : error, EIO);
			return written ? (ssize_t) written : -1;
		}

		written += n;
	} while (written < len);

	return (ssize_t) written;
}

int
_g_mime_close_fd (int *fd, gboolean owner, GError **error)
{
	int descriptor = *fd, rv;

	*fd = -1;

	if (descriptor == -1 || !owner)
		return 0;

#ifdef POSIX_CLOSE_RESTART
	rv = posix_close (descriptor, 0);
#elif defined (__hpux)
	/* HP-UX leaves the descriptor open on EINTR. */
	do {
		rv = close (descriptor);
	} while (rv == -1 && errno == EINTR);
#else
	/* On Linux the number can already have been reused after EINTR. */
	rv = close (descriptor);
#endif

	if (rv < 0)
		_g_mime_io_error (error, errno);

	return rv;
}

void
g_mime_read_random_pool (unsigned char *buffer, size_t bytes)
{
#ifdef __unix__
	size_t nread = 0;
	ssize_t n;
	int fd;
	
	if ((fd = open ("/dev/urandom", O_RDONLY)) == -1) {
		if ((fd = open ("/dev/random", O_RDONLY)) == -1)
			return;
	}
	
	do {
		do {
			n = read (fd, (char *) buffer + nread, bytes - nread);
		} while (n == -1 && errno == EINTR);
		
		if (n == -1 || n == 0)
			break;
		
		nread += n;
	} while (nread < bytes);
	
	close (fd);
#else
	size_t i;
	
	for (i = 0; i < bytes; i++)
		buffer[i] = (unsigned char) (rand () % 256);
#endif
}

#ifndef g_tolower
#define g_tolower(x) (((x) >= 'A' && (x) <= 'Z') ? (x) - 'A' + 'a' : (x))
#endif

int
g_mime_strcase_equal (gconstpointer v, gconstpointer v2)
{
	return g_ascii_strcasecmp ((const char *) v, (const char *) v2) == 0;
}


guint
g_mime_strcase_hash (gconstpointer key)
{
	const char *p = key;
	guint h = 0;
	
	while (*p != '\0') {
		h = (h << 5) - h + g_tolower (*p);
		p++;
	}
	
	return h;
}


/**
 * g_mime_strdup_trim:
 * @str: (nullable): The string to duplicate and trim
 *
 * Duplicates the given input string while also trimming leading and
 * trailing ASCII linear whitespace (SP, HTAB, CR and LF).
 *
 * Returns: (nullable) (transfer full): a duplicate string without leading
 * or trailing linear whitespace, or %NULL if @str is %NULL.
 **/
char *
g_mime_strdup_trim (const char *str)
{
	register const char *inptr = str;
	register const char *end;
	const char *start;

	if (!str)
		return NULL;
	
	while (is_lwsp (*inptr))
		inptr++;
	
	start = inptr;
	end = inptr;
	
	while (*inptr) {
		if (!is_lwsp (*inptr++))
			end = inptr;
	}
	
	return g_strndup (start, (size_t) (end - start));
}

gboolean
_g_mime_is_valid_boundary (const char *boundary)
{
	gsize length = strlen (boundary), i;

	if (!length || length > 70 || boundary[length - 1] == ' ')
		return FALSE;

	for (i = 0; i < length; i++) {
		if (!is_bchar (boundary[i]))
			return FALSE;
	}

	return TRUE;
}

gboolean
_g_mime_strcase_equal_trimmed (const char *value, const char *token)
{
	size_t length = strlen (token);

	if (!value || !g_utf8_validate (value, -1, NULL))
		return FALSE;

	while (is_lwsp (*value))
		value++;

	if (g_ascii_strncasecmp (value, token, length))
		return FALSE;

	value += length;

	while (is_lwsp (*value))
		value++;

	return *value == '\0';
}

size_t
_g_mime_count_utf16_units (const char *start, const char *end)
{
	size_t length = 0;

	while (start < end) {
		length += g_utf8_get_char (start) >= 0x10000 ? 2 : 1;
		start = g_utf8_next_char (start);
	}

	return length;
}

const char *
_g_mime_get_utf16_chunk_end (const char *start, const char *end, size_t *length)
{
	size_t limit = *length, units = 0;

	while (start < end) {
		size_t count = g_utf8_get_char (start) >= 0x10000 ? 2 : 1;

		/* Never split a surrogate pair between values, or each half would be encoded separately (and lost). */
		if (units && (units >= limit || count > limit - units))
			break;

		units += count;
		start = g_utf8_next_char (start);
	}

	*length = units;

	return start;
}
