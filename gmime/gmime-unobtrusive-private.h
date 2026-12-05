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

#ifndef GMIME_UNOBTRUSIVE_PRIVATE_H
#define GMIME_UNOBTRUSIVE_PRIVATE_H

#include <gmime/gmime.h>

G_GNUC_INTERNAL gboolean _g_mime_uosig_eligible (GMimeMessage *message);
G_GNUC_INTERNAL GBytes *_g_mime_uosig_payload (GMimeEntity *part, GError **error);
G_GNUC_INTERNAL GBytes *_g_mime_uosig_decode (GBytes *raw_value, char *type, GError **error);

#endif
