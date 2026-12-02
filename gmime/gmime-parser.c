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

#include <fcntl.h>

#include "gmime-parser.h"
#include "gmime-error.h"
#include "gmime-stream-fs.h"
#include "gmime-parser-reader-private.h"
#include "gmime-reader-private.h"
#include "gmime-internal.h"

#include "gmime-object-private.h"

/**
 * SECTION: gmime-parser
 * @title: GMimeParser
 * @short_description: Message and MIME part parser
 *
 * A #GMimeParser builds headers, MIME entities and messages using a single
 * buffered #GMimeReader. Mbox and MMDF streams support successive messages.
 * Optional compliance reporting is enabled with
 * g_mime_parser_set_compliance_logger(), independently of legacy parser
 * warnings. Diagnostic settings never change how input is parsed.
 *
 * A construction operation can be cancelled even while consuming buffered
 * input. Cancellation discards partial models and reports %G_IO_ERROR_CANCELLED.
 * Like a stream error, it remains sticky until the parser is given a new stream.
 **/

struct _GMimeParser {
	GObject parent_instance;

	GMimeReader *reader;
	GMimeFormat format;
	gboolean persist_stream;
	gboolean reading;
};

G_DEFINE_FINAL_TYPE (GMimeParser, g_mime_parser, G_TYPE_OBJECT)

static gboolean parser_header_read (GMimeHeader *header, gboolean toplevel, gpointer user_data, GError **error);

static void
g_mime_parser_finalize (GObject *object)
{
	GMimeParser *parser = (GMimeParser *) object;

	g_clear_object (&parser->reader);
	G_OBJECT_CLASS (g_mime_parser_parent_class)->finalize (object);
}

static void
g_mime_parser_class_init (GMimeParserClass *klass)
{
	G_OBJECT_CLASS (klass)->finalize = g_mime_parser_finalize;
}

static void
g_mime_parser_init (GMimeParser *parser)
{
	parser->format = GMIME_FORMAT_MESSAGE;
	parser->persist_stream = TRUE;
	parser->reader = _g_mime_parser_reader_new (NULL, NULL, TRUE);
	_g_mime_parser_reader_set_header_callback (parser->reader, parser_header_read, NULL);
}

static gboolean
parser_header_read (GMimeHeader *header, gboolean toplevel, gpointer user_data, GError **error)
{
	gconstpointer field;
	gsize length;

	field = g_bytes_get_data (header->raw_name, &length);

	/* Embedded messages can retain an incomplete leading line as raw
	 * pre-header bytes rather than treating it as a malformed root header. */
	if (!*header->name || (toplevel && header->invalid && !memchr (field, '\n', length))) {
		g_set_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR,
			     "Failed to parse header at offset %" G_GINT64_FORMAT ".", header->offset);
		return FALSE;
	}

	return TRUE;
}

static void
parser_propagate_error (GMimeParser *parser, GError *failure, GError **error)
{
	if (!failure)
		return;

	if (g_error_matches (failure, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR) &&
	    _g_mime_reader_header_limit_exceeded (parser->reader))
		failure->code = GMIME_ERROR_HEADER_TOO_LONG;

	g_propagate_error (error, failure);
}

static gboolean
parser_check_source (GMimeStream *stream, GCancellable *cancellable, GError **error)
{
	gint64 position;
	gint64 actual;

	/* Native streams expose no CanSeek property. Probe without moving
	 * the input before parsing, rather than silently copying content. */
	position = g_mime_stream_tell (stream, error);
	if (position < 0)
		return FALSE;
	actual = g_mime_stream_seek (stream, 0, GMIME_STREAM_SEEK_CUR, cancellable, error);
	if (actual < 0)
		return FALSE;
	if (actual == position)
		return !g_cancellable_set_error_if_cancelled (cancellable, error);

	g_set_error_literal (error, GMIME_ERROR, GMIME_ERROR_NOT_SUPPORTED,
			     "Source content storage requires a seekable stream.");
	return FALSE;
}

/**
 * g_mime_parser_new:
 *
 * Creates a new parser object.
 *
 * Returns: (transfer full): a new parser object.
 **/
GMimeParser *
g_mime_parser_new (void)
{
	return g_object_new (GMIME_TYPE_PARSER, NULL);
}

/**
 * g_mime_parser_new_with_stream:
 * @stream: raw message or part stream
 *
 * Creates a parser at the current position of @stream.
 *
 * Content is retained on seekable sources and copied into memory for
 * nonseekable streams. Use g_mime_parser_new_with_stream_and_storage() to
 * choose a storage mode explicitly.
 *
 * Returns: (transfer full): a new parser object.
 **/
GMimeParser *
g_mime_parser_new_with_stream (GMimeStream *stream)
{
	GMimeParser *parser;

	g_return_val_if_fail (GMIME_IS_STREAM (stream), NULL);

	parser = g_mime_parser_new ();
	g_mime_parser_init_with_stream (parser, stream);

	return parser;
}

/**
 * g_mime_parser_new_with_stream_and_storage:
 * @stream: input at the start of the entity, message or mailbox
 * @format: the input format
 * @storage: storage for parsed MIME part content
 * @cancellable: (nullable): a #GCancellable, or %NULL
 * @error: return location for a #GError, or %NULL
 *
 * Creates a parser at the current position of @stream with explicit format
 * and content storage. Memory storage copies content; source storage
 * references leaf content through substreams. Source storage requires
 * working tell, seek and substream operations. Seekability is checked with
 * a zero-offset current-position seek before reading. Unsupported seeking
 * reports an error rather than falling back to memory; substream errors
 * are reported when parsing content.
 *
 * The caller owns @stream in both modes. Neither the parser nor returned
 * models close a stream still owned by the caller. With source storage,
 * keep the backing input open and unchanged while parsed content is used;
 * content views retain it after the parser is released or reinitialized.
 *
 * Returns: (nullable) (transfer full): a new parser, or %NULL on failure.
 **/
GMimeParser *
g_mime_parser_new_with_stream_and_storage (GMimeStream *stream, GMimeFormat format,
					  GMimeContentStorage storage, GCancellable *cancellable, GError **error)
{
	GMimeParser *parser = g_mime_parser_new ();

	if (!g_mime_parser_init_with_stream_and_storage (parser, stream, format, storage, cancellable, error)) {
		int errsv = errno;

		g_object_unref (parser);
		errno = errsv;
		return NULL;
	}

	return parser;
}

/**
 * g_mime_parser_init_with_stream:
 * @parser: a #GMimeParser context
 * @stream: raw message or part stream
 *
 * Replaces the input at its current position, discarding buffered data,
 * metadata and any previous error. Neither stream is reset or closed.
 * Parser format, persistence, compliance options and the compliance logger
 * are retained.
 *
 * Do not read, write, seek or reset @stream while parsing. Persistent part
 * content may be read between operations: its physical source position is
 * restored before the next operation. Use g_mime_parser_tell() for logical
 * positions; the underlying stream can be ahead due to buffered input.
 * Must not be called from a parsing callback.
 **/
void
g_mime_parser_init_with_stream (GMimeParser *parser, GMimeStream *stream)
{
	g_return_if_fail (GMIME_IS_PARSER (parser));
	g_return_if_fail (GMIME_IS_STREAM (stream));
	g_return_if_fail (!parser->reading);

	_g_mime_parser_reader_set_stream (parser->reader, stream, parser->format);
	_g_mime_parser_reader_set_persist (parser->reader, parser->persist_stream);
}

/**
 * g_mime_parser_init_with_stream_and_storage:
 * @parser: a #GMimeParser context
 * @stream: replacement input at its current position
 * @format: the input format
 * @storage: storage for parsed MIME part content
 * @cancellable: (nullable): a #GCancellable, or %NULL
 * @error: return location for a #GError, or %NULL
 *
 * Replaces the input, format and storage, discarding buffered data, metadata
 * and any previous parsing error. Compliance options and the compliance
 * logger are retained.
 * Neither stream is reset or closed. Previously returned models retain
 * their content and are unaffected by stream replacement.
 *
 * Source storage has the capability and lifetime requirements described
 * in g_mime_parser_new_with_stream_and_storage(). Validation occurs before
 * replacing the input: failure leaves the parser's input, buffered data,
 * metadata, format and storage unchanged.
 *
 * Use g_mime_parser_tell() for logical positions. Do not manipulate @stream
 * while parsing; source-backed content may be read between operations.
 * Must not be called from a parsing callback.
 *
 * Returns: %TRUE on success, or %FALSE on failure.
 **/
gboolean
g_mime_parser_init_with_stream_and_storage (GMimeParser *parser, GMimeStream *stream,
					   GMimeFormat format, GMimeContentStorage storage, GCancellable *cancellable, GError **error)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), FALSE);
	g_return_val_if_fail (GMIME_IS_STREAM (stream), FALSE);
	g_return_val_if_fail (format >= GMIME_FORMAT_MESSAGE && format <= GMIME_FORMAT_MMDF, FALSE);
	g_return_val_if_fail (storage == GMIME_CONTENT_STORAGE_MEMORY || storage == GMIME_CONTENT_STORAGE_SOURCE, FALSE);
	g_return_val_if_fail (error == NULL || *error == NULL, FALSE);
	g_return_val_if_fail (!parser->reading, FALSE);

	if (g_cancellable_set_error_if_cancelled (cancellable, error))
		return FALSE;

	g_object_ref (parser);
	parser->reading = TRUE;
	if (storage == GMIME_CONTENT_STORAGE_SOURCE && !parser_check_source (stream, cancellable, error)) {
		parser->reading = FALSE;
		g_object_unref (parser);
		return FALSE;
	}

	parser->format = format;
	parser->persist_stream = storage == GMIME_CONTENT_STORAGE_SOURCE;
	_g_mime_parser_reader_set_stream (parser->reader, stream, parser->format);
	_g_mime_parser_reader_set_persist (parser->reader, parser->persist_stream);
	parser->reading = FALSE;
	g_object_unref (parser);

	return TRUE;
}

/**
 * g_mime_parser_get_format:
 * @parser: a #GMimeParser context
 *
 * Returns: the expected input format.
 **/
GMimeFormat
g_mime_parser_get_format (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), GMIME_FORMAT_MESSAGE);

	return parser->format;
}

/**
 * g_mime_parser_set_format:
 * @parser: a #GMimeParser context
 * @format: the expected input format
 *
 * Changes the input format without discarding buffered input.
 * Must not be called from a parsing callback.
 **/
void
g_mime_parser_set_format (GMimeParser *parser, GMimeFormat format)
{
	g_return_if_fail (GMIME_IS_PARSER (parser));
	g_return_if_fail (format >= GMIME_FORMAT_MESSAGE && format <= GMIME_FORMAT_MMDF);
	g_return_if_fail (!parser->reading);

	parser->format = format;
	_g_mime_reader_set_format (parser->reader, format);
}

/**
 * g_mime_parser_get_compliance_options:
 * @parser: a #GMimeParser context
 *
 * Gets the parser's mutable compliance settings, including before a stream
 * is assigned. Changes apply to the next construction operation, not to
 * an active operation. The settings survive stream replacement.
 *
 * Returns: (transfer none): the parser's compliance settings, valid until
 * replaced by g_mime_parser_set_compliance_options() or the parser is released.
 **/
GMimeComplianceOptions *
g_mime_parser_get_compliance_options (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), NULL);

	return g_mime_reader_get_compliance_options (parser->reader);
}

/**
 * g_mime_parser_set_compliance_options:
 * @parser: a #GMimeParser context
 * @options: (nullable): settings to copy, or %NULL for defaults
 *
 * Copies @options for subsequent header, entity and message construction.
 * Assigning the parser's own settings is safe. Changes made from callbacks
 * apply to the next operation; the active operation retains its snapshot.
 * Settings survive stream replacement and do not enable reporting unless
 * a logger is also assigned. They never change parsing policy.
 **/
void
g_mime_parser_set_compliance_options (GMimeParser *parser, GMimeComplianceOptions *options)
{
	g_return_if_fail (GMIME_IS_PARSER (parser));

	g_mime_reader_set_compliance_options (parser->reader, options);
}

/**
 * g_mime_parser_set_compliance_logger:
 * @parser: a #GMimeParser context
 * @report: (nullable) (scope notified) (closure user_data) (destroy destroy): diagnostic callback
 * @user_data: (nullable): application data
 * @destroy: (nullable): releases @user_data
 *
 * Enables structured MIME compliance reporting during header, entity and
 * message construction, or disables it when @report is %NULL. When disabling,
 * @user_data and @destroy must also be %NULL. Without a logger, compliance
 * validation is skipped; legacy parser warning callbacks are unaffected.
 *
 * The logger may be configured before assigning input and survives stream
 * replacement. Replacing or disabling it from a parsing callback takes effect
 * at the next operation. The previous data is released once no active operation
 * uses it, or when the parser is released if the logger remains installed.
 * Diagnostic budgets reset for each construction operation/message.
 *
 * Callbacks receive borrowed issues and may inspect the parser, change its
 * compliance settings or release their parser reference. They must not start
 * another parse, replace input, or manipulate the underlying stream. Concurrent
 * use of a parser is not supported.
 **/
void
g_mime_parser_set_compliance_logger (GMimeParser *parser, GMimeComplianceIssueFunc report,
				    gpointer user_data, GDestroyNotify destroy)
{
	g_return_if_fail (GMIME_IS_PARSER (parser));

	g_mime_reader_set_compliance_logger (parser->reader, report, user_data, destroy);
}

/**
 * g_mime_parser_construct_headers:
 * @parser: a #GMimeParser context
 * @options: (nullable): parser options, or %NULL for defaults
 * @cancellable: (nullable): a #GCancellable, or %NULL
 * @error: return location for a #GError, or %NULL
 *
 * Reads a header block directly at the current logical position, without
 * searching for a mailbox marker or stripping a byte-order mark. Retains
 * message and content headers, original field bytes and offsets. A blank
 * separator is consumed but is not included in the list.
 *
 * Empty input returns an empty list. Fatal syntax, header limits and I/O
 * errors discard partial results. Errors remain sticky until stream
 * replacement. Options are copied at the start of each operation.
 * Reentrant or concurrent operations are not supported.
 *
 * Returns: (nullable) (transfer full): parsed headers, or %NULL on failure.
 **/
GMimeHeaderList *
g_mime_parser_construct_headers (GMimeParser *parser, GMimeParserOptions *options,
				 GCancellable *cancellable, GError **error)
{
	GMimeHeaderList *headers;
	GError *failure = NULL;

	g_return_val_if_fail (GMIME_IS_PARSER (parser), NULL);
	g_return_val_if_fail (_g_mime_reader_get_stream (parser->reader) != NULL, NULL);
	g_return_val_if_fail (!parser->reading, NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	g_object_ref (parser);
	parser->reading = TRUE;
	g_mime_reader_set_options (parser->reader, options);
	headers = _g_mime_parser_reader_construct_headers (parser->reader, TRUE, cancellable, &failure);
	parser_propagate_error (parser, failure, error);

	parser->reading = FALSE;
	g_object_unref (parser);
	return headers;
}

/**
 * g_mime_parser_construct_part:
 * @parser: a #GMimeParser context
 * @options: (nullable): parser options, or %NULL for defaults
 * @cancellable: (nullable): a #GCancellable, or %NULL
 * @error: return location for a #GError, or %NULL
 *
 * Constructs a MIME entity directly at the current logical position,
 * without mailbox marker search or byte-order-mark stripping. All input
 * operations share the same reader and buffered bytes.
 *
 * Fatal syntax, header limits and I/O errors discard partial results and
 * remain sticky until stream replacement. Options are copied per operation.
 * Reentrant or concurrent operations are not supported.
 *
 * Returns: (nullable) (transfer full): an entity, or %NULL on failure or
 * end of input. End of input does not set @error.
 **/
GMimeEntity *
g_mime_parser_construct_part (GMimeParser *parser, GMimeParserOptions *options,
			      GCancellable *cancellable, GError **error)
{
	GMimeEntity *entity;
	GError *failure = NULL;

	g_return_val_if_fail (GMIME_IS_PARSER (parser), NULL);
	g_return_val_if_fail (_g_mime_reader_get_stream (parser->reader) != NULL, NULL);
	g_return_val_if_fail (!parser->reading, NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	g_object_ref (parser);
	parser->reading = TRUE;
	g_mime_reader_set_options (parser->reader, options);
	entity = _g_mime_parser_reader_construct_part (parser->reader, cancellable, &failure);
	parser_propagate_error (parser, failure, error);
	parser->reading = FALSE;
	g_object_unref (parser);

	return entity;
}

/**
 * g_mime_parser_construct_message:
 * @parser: a #GMimeParser context
 * @options: (nullable): parser options, or %NULL for defaults
 * @cancellable: (nullable): a #GCancellable, or %NULL
 * @error: return location for a #GError, or %NULL
 *
 * Constructs a message through EOF or the next mailbox delimiter. The
 * first message operation on a newly assigned stream strips an optional
 * UTF-8 byte-order mark. Mbox and MMDF inputs search for an opening marker.
 * Persistent content may be read between successive message operations.
 *
 * Fatal syntax, header limits and I/O errors discard partial results and
 * remain sticky until stream replacement. Options are copied per operation.
 * Reentrant or concurrent operations are not supported.
 *
 * Returns: (nullable) (transfer full): a message, or %NULL on failure or
 * end of input. End of input does not set @error.
 **/
GMimeMessage *
g_mime_parser_construct_message (GMimeParser *parser, GMimeParserOptions *options,
				 GCancellable *cancellable, GError **error)
{
	GMimeMessage *message;
	GError *failure = NULL;

	g_return_val_if_fail (GMIME_IS_PARSER (parser), NULL);
	g_return_val_if_fail (_g_mime_reader_get_stream (parser->reader) != NULL, NULL);
	g_return_val_if_fail (!parser->reading, NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	g_object_ref (parser);
	parser->reading = TRUE;
	g_mime_reader_set_options (parser->reader, options);
	message = _g_mime_parser_reader_construct_message (parser->reader, cancellable, &failure);
	parser_propagate_error (parser, failure, error);
	parser->reading = FALSE;
	g_object_unref (parser);

	return message;
}

GMimeEntity *
_g_mime_parser_load (GMimeParserOptions *options, GMimeStream *stream, GMimeContentStorage storage,
		     gboolean message, GCancellable *cancellable, GError **error)
{
	GMimeParser *parser;
	GMimeEntity *entity;
	GError *failure = NULL;
	int errsv;

	if (!(parser = g_mime_parser_new_with_stream_and_storage (stream, GMIME_FORMAT_MESSAGE, storage, cancellable, error)))
		return NULL;

	errno = 0;
	entity = message ? (GMimeEntity *) g_mime_parser_construct_message (parser, options, cancellable, &failure) :
		g_mime_parser_construct_part (parser, options, cancellable, &failure);
	errsv = errno;

	g_object_unref (parser);

	if (!entity && !failure)
		g_set_error_literal (&failure, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR, "End of stream.");

	if (failure)
		g_propagate_error (error, failure);

	errno = errsv;

	return entity;
}

GMimeEntity *
_g_mime_parser_load_from_file (GMimeParserOptions *options, const char *filename, gboolean message,
			       GCancellable *cancellable, GError **error)
{
	GMimeStream *stream;
	GMimeEntity *entity;
	GError *failure = NULL;
	int errsv;

	g_return_val_if_fail (filename != NULL, NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	if (g_cancellable_set_error_if_cancelled (cancellable, error))
		return NULL;

	if (!(stream = g_mime_stream_fs_open (filename, O_RDONLY, 0, error)))
		return NULL;

	entity = _g_mime_parser_load (options, stream, GMIME_CONTENT_STORAGE_MEMORY, message, cancellable, &failure);
	errsv = errno;

	/* Closing must not replace an earlier parsing or read failure. */
	errno = 0;

	if (g_mime_stream_close (stream, NULL, failure ? NULL : &failure) < 0 && entity) {
		errsv = errno;
		g_clear_object (&entity);
	}

	g_object_unref (stream);
	if (!failure && g_cancellable_set_error_if_cancelled (cancellable, &failure))
		g_clear_object (&entity);

	if (failure)
		g_propagate_error (error, failure);

	errno = errsv;

	return entity;
}

GMimeStream *
_g_mime_parser_read_to_eos (GMimeParser *parser, GCancellable *cancellable, GError **error)
{
	GMimeStream *stream;

	g_return_val_if_fail (GMIME_IS_PARSER (parser), NULL);
	g_return_val_if_fail (parser->reader != NULL, NULL);
	g_return_val_if_fail (!parser->reading, NULL);
	g_return_val_if_fail (error == NULL || *error == NULL, NULL);

	g_object_ref (parser);
	parser->reading = TRUE;

	/* The Office365 status-group recovery must drain buffered bytes too;
	 * a decoded, nonseekable source cannot be rewound to the logical offset. */
	stream = _g_mime_reader_read_to_eos (parser->reader, cancellable, error);
	parser->reading = FALSE;
	g_object_unref (parser);

	return stream;
}

/**
 * g_mime_parser_tell:
 * @parser: a #GMimeParser context
 *
 * Gets the logical input position, excluding unread buffered bytes.
 * Nonseekable streams use offset 0 as their initial origin.
 *
 * Returns: the logical offset, or %-1 if no stream has been assigned.
 **/
gint64
g_mime_parser_tell (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), -1);

	return _g_mime_reader_get_stream (parser->reader) ? g_mime_reader_tell (parser->reader) : -1;
}

/**
 * g_mime_parser_eos:
 * @parser: a #GMimeParser context
 *
 * Returns: %TRUE if parsing has reached EOF, or no stream is assigned.
 **/
gboolean
g_mime_parser_eos (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), TRUE);

	return !_g_mime_reader_get_stream (parser->reader) || _g_mime_reader_input_eos (parser->reader);
}

/**
 * g_mime_parser_get_mbox_marker:
 * @parser: a #GMimeParser context
 *
 * Gets the opening From-line, excluding CRLF, of the last successfully
 * constructed mbox message. The next construction operation clears it.
 *
 * Returns: (nullable) (transfer full): the From-line, or %NULL if unavailable.
 **/
char *
g_mime_parser_get_mbox_marker (GMimeParser *parser)
{
	GBytes *marker;
	gconstpointer data;
	gsize length;

	g_return_val_if_fail (GMIME_IS_PARSER (parser), NULL);

	if (!parser->reader || parser->format != GMIME_FORMAT_MBOX ||
	    !(marker = _g_mime_parser_reader_get_mbox_marker (parser->reader)))
		return NULL;

	data = g_bytes_get_data (marker, &length);

	return g_strndup (data, length);
}

/**
 * g_mime_parser_get_mbox_marker_offset:
 * @parser: a #GMimeParser context
 *
 * Returns: the last successfully constructed mbox message's opening
 * From-line offset, or %-1 if unavailable.
 **/
gint64
g_mime_parser_get_mbox_marker_offset (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), -1);

	if (!parser->reader || parser->format != GMIME_FORMAT_MBOX)
		return -1;

	return _g_mime_parser_reader_get_mbox_marker_offset (parser->reader);
}

/**
 * g_mime_parser_get_headers_begin:
 * @parser: a #GMimeParser context
 *
 * Returns: the most recent top-level header block's starting offset,
 * or %-1 if unavailable.
 **/
gint64
g_mime_parser_get_headers_begin (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), -1);

	return parser->reader ? _g_mime_parser_reader_get_headers_begin (parser->reader) : -1;
}

/**
 * g_mime_parser_get_headers_end:
 * @parser: a #GMimeParser context
 *
 * Returns: the start of the most recent top-level header block's blank
 * separator, or %-1 if no separator was encountered.
 **/
gint64
g_mime_parser_get_headers_end (GMimeParser *parser)
{
	g_return_val_if_fail (GMIME_IS_PARSER (parser), -1);

	return parser->reader ? _g_mime_parser_reader_get_headers_end (parser->reader) : -1;
}
