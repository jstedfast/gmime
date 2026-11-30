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

#ifndef GMIME_DKIM_RESULT_PRIVATE_H
#define GMIME_DKIM_RESULT_PRIVATE_H

#include "gmime-dkim-result.h"

struct _GMimeDkimSignatureValidationResult {
	GObject parent;
	GMimeHeader *header;
	char *domain, *selector, *identity, *algorithm;
	char *signature; /* First eight non-FWS bytes of b=, or fewer if shorter. */
	GError *error;
	GMimeDkimSignatureStatus status;
	GMimeDkimCryptographicValidity cryptographic_validity, body_hash_status;
	gint64 timestamp, expires;
	gboolean expired, expiry_known, has_body_length, has_canonicalized_length;
	guint64 body_length, canonicalized_length;
};

#endif /* GMIME_DKIM_RESULT_PRIVATE_H */
