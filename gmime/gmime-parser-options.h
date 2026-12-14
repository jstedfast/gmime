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


#ifndef __GMIME_PARSER_OPTIONS_H__
#define __GMIME_PARSER_OPTIONS_H__

#include <glib.h>
#include <glib-object.h>

G_BEGIN_DECLS

/**
 * GMimeFormat:
 * @GMIME_FORMAT_MESSAGE: The stream contains a single message.
 * @GMIME_FORMAT_MBOX: The stream is in the UNIX mbox format.
 * @GMIME_FORMAT_MMDF: The stream is in the MMDF format.
 *
 * The input format used by a reader or parser.
 **/
typedef enum {
	GMIME_FORMAT_MESSAGE,
	GMIME_FORMAT_MBOX,
	GMIME_FORMAT_MMDF
} GMimeFormat;

#define GMIME_TYPE_PARSER_OPTIONS (g_mime_parser_options_get_type ())

/**
 * GMimeRfcComplianceMode:
 * @GMIME_RFC_COMPLIANCE_LOOSE: Attempt to be much more liberal accepting broken and/or invalid formatting.
 * @GMIME_RFC_COMPLIANCE_STRICT: Do not attempt to be overly liberal in accepting broken and/or invalid formatting.
 * @GMIME_RFC_COMPLIANCE_LOOSER: Also allow consecutive or trailing local-part dots and escaped '@' characters in addresses.
 *
 * An RFC compliance mode.
 **/
typedef enum {
	GMIME_RFC_COMPLIANCE_LOOSE,
	GMIME_RFC_COMPLIANCE_STRICT,
	GMIME_RFC_COMPLIANCE_LOOSER
} GMimeRfcComplianceMode;

/**
 * GMimeParserOptions:
 *
 * A reference-counted set of parser options used by #GMimeParser and various
 * other parsing functions. Boxed copies share settings; use
 * g_mime_parser_options_clone() for an independent copy.
 **/
typedef struct _GMimeParserOptions GMimeParserOptions;

GType g_mime_parser_options_get_type (void);

GMimeParserOptions *g_mime_parser_options_get_default (void);

GMimeParserOptions *g_mime_parser_options_new (void);
GMimeParserOptions *g_mime_parser_options_ref (GMimeParserOptions *options);
void g_mime_parser_options_unref (GMimeParserOptions *options);

GMimeParserOptions *g_mime_parser_options_clone (GMimeParserOptions *options);

GMimeRfcComplianceMode g_mime_parser_options_get_address_compliance_mode (GMimeParserOptions *options);
void g_mime_parser_options_set_address_compliance_mode (GMimeParserOptions *options, GMimeRfcComplianceMode mode);

G_DEPRECATED
gboolean g_mime_parser_options_get_allow_addresses_without_domain (GMimeParserOptions *options);
G_DEPRECATED
void g_mime_parser_options_set_allow_addresses_without_domain (GMimeParserOptions *options, gboolean allow);

gboolean g_mime_parser_options_get_allow_unquoted_commas_in_addresses (GMimeParserOptions *options);
void g_mime_parser_options_set_allow_unquoted_commas_in_addresses (GMimeParserOptions *options, gboolean allow);

gboolean g_mime_parser_options_get_respect_content_length (GMimeParserOptions *options);
void g_mime_parser_options_set_respect_content_length (GMimeParserOptions *options, gboolean respect);

gboolean g_mime_parser_options_get_detect_openpgp (GMimeParserOptions *options);
void g_mime_parser_options_set_detect_openpgp (GMimeParserOptions *options, gboolean detect);

int g_mime_parser_options_get_max_address_group_depth (GMimeParserOptions *options);
void g_mime_parser_options_set_max_address_group_depth (GMimeParserOptions *options, int max_depth);

int g_mime_parser_options_get_max_mime_depth (GMimeParserOptions *options);
void g_mime_parser_options_set_max_mime_depth (GMimeParserOptions *options, int max_depth);

int g_mime_parser_options_get_max_header_length (GMimeParserOptions *options);
void g_mime_parser_options_set_max_header_length (GMimeParserOptions *options, int max_length);

GMimeRfcComplianceMode g_mime_parser_options_get_parameter_compliance_mode (GMimeParserOptions *options);
void g_mime_parser_options_set_parameter_compliance_mode (GMimeParserOptions *options, GMimeRfcComplianceMode mode);

GMimeRfcComplianceMode g_mime_parser_options_get_rfc2047_compliance_mode (GMimeParserOptions *options);
void g_mime_parser_options_set_rfc2047_compliance_mode (GMimeParserOptions *options, GMimeRfcComplianceMode mode);

const char *g_mime_parser_options_get_charset_encoding (GMimeParserOptions *options);
gboolean g_mime_parser_options_set_charset_encoding (GMimeParserOptions *options, const char *charset, GError **error);

G_END_DECLS

#endif /* __GMIME_PARSER_OPTIONS_H__ */
