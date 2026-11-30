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


#ifndef __GMIME_H__
#define __GMIME_H__

#include <glib.h>
#include <gmime/gmime-version.h>
#include <gmime/gmime-error.h>
#include <gmime/gmime-anonymizer.h>
#include <gmime/gmime-authentication-results.h>
#include <gmime/gmime-dkim.h>
#include <gmime/gmime-arc.h>
#include <gmime/gmime-dmarc-record.h>
#include <gmime/gmime-dmarc.h>
#include <gmime/gmime-charset.h>
#include <gmime/gmime-iconv.h>
#include <gmime/gmime-iconv-utils.h>
#include <gmime/gmime-param.h>
#include <gmime/gmime-content-type.h>
#include <gmime/gmime-disposition.h>
#include <gmime/gmime-header-list-collection.h>
#include <gmime/gmime-received-clause.h>
#include <gmime/gmime-received.h>
#include <gmime/gmime-content.h>
#include <gmime/gmime-entity.h>
#include <gmime/gmime-attachment-collection.h>
#include <gmime/gmime-body-builder.h>
#include <gmime/gmime-part.h>
#include <gmime/gmime-openpgp.h>
#include <gmime/gmime-text-part.h>
#include <gmime/gmime-text-converter.h>
#include <gmime/gmime-html-compliance.h>
#include <gmime/gmime-rtf-compliance.h>
#include <gmime/gmime-rtf-to-text.h>
#include <gmime/gmime-rtf-to-html.h>
#include <gmime/gmime-html-entity.h>
#include <gmime/gmime-html-token.h>
#include <gmime/gmime-html-tokenizer.h>
#include <gmime/gmime-html-utils.h>
#include <gmime/gmime-html-writer.h>
#include <gmime/gmime-html-tag-context.h>
#include <gmime/gmime-html-to-html.h>
#include <gmime/gmime-html-to-text.h>
#include <gmime/gmime-html-to-markdown.h>
#include <gmime/gmime-text-to-html.h>
#include <gmime/gmime-flowed-to-html.h>
#include <gmime/gmime-enriched-to-html.h>
#include <gmime/gmime-text-previewer.h>
#include <gmime/gmime-url-scanner.h>
#include <gmime/gmime-iterator.h>
#include <gmime/gmime-application-pkcs7-mime.h>
#include <gmime/gmime-multipart.h>
#include <gmime/gmime-multipart-alternative.h>
#include <gmime/gmime-multipart-related.h>
#include <gmime/gmime-multipart-report.h>
#include <gmime/gmime-multipart-encrypted.h>
#include <gmime/gmime-multipart-signed.h>
#include <gmime/gmime-message.h>
#include <gmime/gmime-autocrypt-peer-state.h>
#include <gmime/gmime-message-delivery-status.h>
#include <gmime/gmime-message-disposition-notification.h>
#include <gmime/gmime-message-feedback-report.h>
#include <gmime/gmime-message-part.h>
#include <gmime/gmime-text-rfc822-headers.h>
#include <gmime/gmime-message-partial.h>
#include <gmime/gmime-visitor.h>
#include <gmime/gmime-internet-address.h>
#include <gmime/gmime-smtp-address-validator.h>
#include <gmime/gmime-domain-list.h>
#include <gmime/gmime-encodings.h>
#include <gmime/gmime-codecs.h>
#include <gmime/gmime-yenc.h>
#include <gmime/gmime-tnef-types.h>
#include <gmime/gmime-tnef-options.h>
#include <gmime/gmime-tnef-reader.h>
#include <gmime/gmime-tnef-message.h>
#include <gmime/gmime-tnef-part.h>
#include <gmime/gmime-tnef-conversion.h>
#include <gmime/gmime-tnef-property.h>
#include <gmime/gmime-tnef-writer.h>
#include <gmime/gmime-filter-rtf-compressed.h>
#include <gmime/gmime-compliance.h>
#include <gmime/gmime-format-options.h>
#include <gmime/gmime-parser-options.h>
#include <gmime/gmime-parser.h>
#include <gmime/gmime-utils.h>
#include <gmime/gmime-types.h>
#include <gmime/gmime-message-id-list.h>
#include <gmime/gmime-stream.h>
#include <gmime/gmime-reader.h>
#include <gmime/gmime-stream-block.h>
#include <gmime/gmime-stream-buffer.h>
#include <gmime/gmime-stream-cat.h>
#include <gmime/gmime-stream-file.h>
#include <gmime/gmime-stream-filter.h>
#include <gmime/gmime-stream-fs.h>
#include <gmime/gmime-stream-gio.h>
#include <gmime/gmime-stream-mem.h>
#include <gmime/gmime-stream-mmap.h>
#include <gmime/gmime-stream-null.h>
#include <gmime/gmime-stream-pipe.h>
#include <gmime/gmime-filter.h>
#include <gmime/gmime-filter-anonymize.h>
#include <gmime/gmime-filter-basic.h>
#include <gmime/gmime-filter-best.h>
#include <gmime/gmime-filter-charset.h>
#include <gmime/gmime-filter-checksum.h>
#include <gmime/gmime-filter-dos2unix.h>
#include <gmime/gmime-filter-enriched.h>
#include <gmime/gmime-filter-from.h>
#include <gmime/gmime-filter-gzip.h>
#include <gmime/gmime-filter-openpgp.h>
#include <gmime/gmime-filter-pass-through.h>
#include <gmime/gmime-filter-smtp-data.h>
#include <gmime/gmime-filter-strip.h>
#include <gmime/gmime-filter-unix2dos.h>
#include <gmime/gmime-filter-windows.h>

G_BEGIN_DECLS

/* GMIME version */

/**
 * gmime_major_version:
 *
 * GMime's major version.
 **/
extern const guint gmime_major_version;

/**
 * gmime_minor_version:
 *
 * GMime's minor version.
 **/
extern const guint gmime_minor_version;

/**
 * gmime_micro_version:
 *
 * GMime's micro version.
 **/
extern const guint gmime_micro_version;

/**
 * gmime_interface_age:
 *
 * GMime's interface age.
 **/
extern const guint gmime_interface_age;

/**
 * gmime_binary_age:
 *
 * GMime's binary age.
 **/
extern const guint gmime_binary_age;

gboolean g_mime_check_version (guint major, guint minor, guint micro);

void g_mime_init (void);
void g_mime_shutdown (void);

G_END_DECLS

#endif /* __GMIME_H__ */
