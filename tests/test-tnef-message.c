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

#include <config.h>
#include <string.h>
#include <gmime/gmime.h>
#include <gmime/gmime-tnef-message.h>

#define ATTR(name) GMIME_TNEF_ATTRIBUTE_TAG_##name
#define TAG(name) GMIME_TNEF_PROPERTY_TAG_##name

static void
append32 (GByteArray *buf, guint32 value)
{
	value = GUINT32_TO_LE (value);
	g_byte_array_append (buf, (guint8 *) &value, 4);
}

static GByteArray *
header (void)
{
	const guint8 data[] = { 0x78, 0x9f, 0x3e, 0x22, 0xab, 0xcd };
	return g_byte_array_append (g_byte_array_new (), data, sizeof data);
}

static void
attribute (GByteArray *wire, guint8 level, GMimeTnefAttributeTag tag, const void *data, guint len)
{
	guint16 sum = 0;
	guint i;
	for (i = 0; i < len; i++)
		sum += ((const guint8 *) data)[i];
	sum = GUINT16_TO_LE (sum);
	g_byte_array_append (wire, &level, 1);
	append32 (wire, tag);
	append32 (wire, len);
	g_byte_array_append (wire, data, len);
	g_byte_array_append (wire, (guint8 *) &sum, 2);
}

static void
variable (GByteArray *props, GMimeTnefPropertyTag tag, const void *data, guint len)
{
	const guint8 zero[4] = { 0 };
	append32 (props, tag);
	append32 (props, 1);
	append32 (props, len);
	g_byte_array_append (props, data, len);
	g_byte_array_append (props, zero, (4 - (len & 3)) & 3);
}

static GMimeStream *
input (GByteArray *buf)
{
	return g_mime_stream_mem_new_with_buffer ((const char *) buf->data, buf->len, NULL);
}

static void
test_preference (void)
{
	static const guint8 render[14] = { 0 };
	static const guint8 rtf[] = { 19, 0, 0, 0, 7, 0, 0, 0, 'M', 'E', 'L', 'A', 0, 0, 0, 0,
				      '{', '\\', 'r', 't', 'f', '1', '}' };
	GByteArray *buf = header (), *props = g_byte_array_new ();
	GMimeTnefMessage *message;
	GMimeTnefMessageBody *body;
	GMimeStream *stream, *a, *b;
	GMimeTnefRecipient *recipient;
	GMimeTnefAttachment *attachment;
	GError *error = NULL;
	char *text, block[8];

	attribute (buf, 1, ATTR (SUBJECT), "legacy", 7);
	attribute (buf, 1, ATTR (BODY), "legacy", 7);
	append32 (props, 1); /* table rows */
	append32 (props, 2);
	append32 (props, TAG (RECIPIENT_TYPE));
	append32 (props, 0x10000003);
	variable (props, TAG (SMTP_ADDRESS_A), "test@example.org", 17);
	attribute (buf, 1, ATTR (RECIPIENT_TABLE), props->data, props->len);
	g_byte_array_set_size (props, 0);
	append32 (props, 6);
	variable (props, TAG (SUBJECT_A), "preferred", 10);
	variable (props, TAG (BODY_A), "caf\xc3\xa9\0", 7);
	variable (props, TAG (BODY_W), "x\0\0", 4);
	variable (props, TAG (BODY_HTML_B), "<b>\xc3\xa9", 5);
	variable (props, TAG (RTF_COMPRESSED), rtf, sizeof rtf);
	append32 (props, TAG (INTERNET_CODEPAGE));
	append32 (props, 65001);
	attribute (buf, 1, ATTR (MAPI_PROPERTIES), props->data, props->len);
	attribute (buf, 2, ATTR (ATTACH_RENDER_DATA), render, sizeof render);
	attribute (buf, 2, ATTR (ATTACH_TITLE), "a.bin", 6);
	attribute (buf, 2, ATTR (ATTACH_DATA), "legacy", 6);
	g_byte_array_set_size (props, 0);
	append32 (props, 2);
	variable (props, TAG (ATTACH_DATA_BIN), "data", 4);
	variable (props, TAG (ATTACH_DATA_BIN), "ignored", 7);
	attribute (buf, 2, ATTR (ATTACHMENT), props->data, props->len);
	stream = input (buf);
	message = g_mime_tnef_message_load (stream, NULL, &error);
	g_assert_no_error (error);
	g_object_unref (stream);
	g_byte_array_unref (buf);
	g_byte_array_unref (props);
	g_assert_cmpstr (g_mime_tnef_message_get_subject (message), ==, "preferred");
	g_assert_cmpint (g_mime_tnef_message_get_codepage (message), ==, 65001);
	g_assert_cmpuint (g_mime_tnef_message_get_legacy_key (message), ==, 0xcdab);
	g_assert_cmpuint (g_mime_tnef_message_get_recipient_count (message), ==, 1);
	recipient = g_mime_tnef_message_get_recipient (message, 0);
	g_assert_cmpint (g_mime_tnef_recipient_get_recipient_type (recipient), ==, GMIME_TNEF_RECIPIENT_TYPE_BCC);
	g_assert_cmpstr (g_mime_tnef_recipient_get_email_address (recipient), ==, "test@example.org");
	body = g_mime_tnef_message_get_text_body (message);
	g_assert_cmpint (g_mime_tnef_message_body_get_length (body), ==, 5);
	text = g_mime_tnef_message_body_get_text (body, &error);
	g_assert_no_error (error);
	g_assert_cmpstr (text, ==, "caf\xc3\xa9");
	g_free (text);
	text = g_mime_tnef_message_body_get_text (g_mime_tnef_message_get_html_body (message), &error);
	g_assert_no_error (error);
	g_assert_cmpstr (text, ==, "<b>\xc3\xa9");
	g_free (text);
	body = g_mime_tnef_message_get_rtf_body (message);
	g_assert_null (g_mime_tnef_message_body_get_charset (body));
	text = g_mime_tnef_message_body_get_text (body, &error);
	g_assert_no_error (error);
	g_assert_cmpstr (text, ==, "{\\rtf1}");
	g_free (text);
	g_assert_cmpuint (g_mime_tnef_message_get_attachment_count (message), ==, 1);
	attachment = g_mime_tnef_message_get_attachment (message, 0);
	g_assert_cmpstr (g_mime_tnef_attachment_get_file_name (attachment), ==, "a.bin");
	a = g_mime_tnef_attachment_open_read (attachment);
	b = g_mime_tnef_attachment_open_read (attachment);
	g_object_unref (message);
	g_assert_cmpint (g_mime_stream_read (a, block, 2, NULL, NULL), ==, 2);
	g_assert_cmpint (g_mime_stream_read (b, block, sizeof block, NULL, NULL), ==, 4);
	g_assert_cmpmem (block, 4, "data", 4);
	g_assert_cmpint (g_mime_stream_read (a, block, sizeof block, NULL, NULL), ==, 2);
	g_assert_cmpmem (block, 2, "ta", 2);
	g_object_unref (a);
	g_object_unref (b);
}

static void
test_property_merging (gconstpointer arg)
{
	static const guint8 render[14] = { 0 };
	static const guint8 property_set[16] = { 0 };
	static const char second[] = "s\0e\0c\0o\0n\0d\0\0";
	gboolean attachment_case = GPOINTER_TO_INT (arg);
	guint8 level = attachment_case ? 2 : 1;
	GMimeTnefAttributeTag legacy = attachment_case ? ATTR (ATTACH_TITLE) : ATTR (SUBJECT);
	GMimeTnefAttributeTag retained = attachment_case ? ATTR (ATTACH_TRANSPORT_FILENAME) : ATTR (ORIGINAL_MESSAGE_CLASS);
	GMimeTnefPropertyTag first_tag = attachment_case ? TAG (ATTACH_LONG_FILENAME_A) : TAG (SUBJECT_A);
	GMimeTnefPropertyTag second_tag = attachment_case ? TAG (ATTACH_LONG_FILENAME_W) : TAG (SUBJECT_W);
	GMimeTnefPropertyTag int_tag = attachment_case ? TAG (ATTACH_METHOD) : TAG (IMPORTANCE);
	GByteArray *buf = header (), *props = g_byte_array_new ();
	GMimeTnefMessage *message;
	GMimeTnefPropertySet *set;
	GMimeTnefAttachment *attachment;
	GMimeTnefProperty *property;
	GMimeStream *stream;
	GError *error = NULL;

	attribute (buf, level, legacy, "legacy", 7);
	attribute (buf, level, legacy, "duplicate", 10);
	attribute (buf, level, retained, "retained", 9);
	append32 (props, attachment_case ? 5 : 4);
	append32 (props, (0x8000u << 16) | GMIME_TNEF_PROPERTY_TYPE_LONG);
	g_byte_array_append (props, property_set, sizeof property_set);
	append32 (props, GMIME_TNEF_NAME_ID_KIND_ID);
	append32 (props, 7);
	append32 (props, 42);
	variable (props, first_tag, "first", 6);
	append32 (props, int_tag);
	append32 (props, attachment_case ? GMIME_TNEF_ATTACH_METHOD_BY_VALUE : 0);
	variable (props, second_tag, second, sizeof second);
	if (attachment_case)
		variable (props, TAG (ATTACH_DATA_BIN), "data", 4);
	attribute (buf, level, attachment_case ? ATTR (ATTACHMENT) : ATTR (MAPI_PROPERTIES), props->data, props->len);
	attribute (buf, level, legacy, "late legacy", 12);
	if (attachment_case) {
		attribute (buf, level, ATTR (ATTACH_RENDER_DATA), render, sizeof render);
		attribute (buf, level, ATTR (ATTACH_TITLE), "next", 5);
	} else {
		static const guint8 priority[] = { 1, 0 };
		attribute (buf, level, ATTR (PRIORITY), priority, sizeof priority);
	}

	stream = input (buf);
	message = g_mime_tnef_message_load (stream, NULL, &error);
	g_assert_no_error (error);
	g_assert_nonnull (message);
	if (attachment_case) {
		g_assert_cmpuint (g_mime_tnef_message_get_attachment_count (message), ==, 2);
		attachment = g_mime_tnef_message_get_attachment (message, 0);
		g_assert_cmpstr (g_mime_tnef_attachment_get_file_name (attachment), ==, "first");
		g_assert_cmpint (g_mime_tnef_attachment_get_length (attachment), ==, 4);
		set = g_mime_tnef_attachment_get_properties (attachment);
		attachment = g_mime_tnef_message_get_attachment (message, 1);
		g_assert_cmpstr (g_mime_tnef_attachment_get_file_name (attachment), ==, "next");
	} else {
		g_assert_cmpstr (g_mime_tnef_message_get_subject (message), ==, "first");
		set = g_mime_tnef_message_get_properties (message);
	}

	g_assert_cmpuint (g_mime_tnef_property_set_get_count (set), ==, 5);
	property = g_mime_tnef_property_set_get_property (set, 0);
	g_assert_cmpstr (g_value_get_string (g_mime_tnef_property_get_value (property, 0)), ==, "retained");
	property = g_mime_tnef_property_set_get_property (set, 1);
	g_assert_nonnull (g_mime_tnef_property_get_name (property));
	g_assert_true (g_mime_tnef_property_set_lookup_name (set, g_mime_tnef_property_get_name (property)) == property);
	g_assert_cmpint (g_value_get_int (g_mime_tnef_property_get_value (property, 0)), ==, 42);
	property = g_mime_tnef_property_set_get_property (set, 2);
	g_assert_cmpuint (g_mime_tnef_property_get_tag (property), ==, first_tag);
	g_assert_cmpstr (g_value_get_string (g_mime_tnef_property_get_value (property, 0)), ==, "first");
	property = g_mime_tnef_property_set_get_property (set, 3);
	g_assert_cmpuint (g_mime_tnef_property_get_tag (property), ==, int_tag);
	g_assert_cmpint (g_value_get_int (g_mime_tnef_property_get_value (property, 0)), ==, attachment_case ? 1 : 0);
	property = g_mime_tnef_property_set_get_property (set, 4);
	g_assert_cmpuint (g_mime_tnef_property_get_tag (property), ==, second_tag);
	g_assert_cmpstr (g_value_get_string (g_mime_tnef_property_get_value (property, 0)), ==, "second");

	g_object_unref (message);
	g_object_unref (stream);
	g_byte_array_unref (props);
	g_byte_array_unref (buf);
}

static void
test_empty_mapi_property (gconstpointer arg)
{
	static const char next[] = "n\0e\0x\0t\0\0";
	gboolean class_case = GPOINTER_TO_INT (arg);
	GMimeTnefPropertyTag tag = class_case ? TAG (MESSAGE_CLASS_W) : TAG (SUBJECT_W);
	GByteArray *buf = header (), *props = g_byte_array_new ();
	GMimeTnefMessage *message;
	GMimeTnefPropertySet *set;
	GMimeTnefProperty *property;
	GMimeStream *stream;
	GError *error = NULL;

	attribute (buf, 1, class_case ? ATTR (MESSAGE_CLASS) : ATTR (SUBJECT), "legacy", 7);
	append32 (props, 2);
	append32 (props, tag);
	append32 (props, 0);
	append32 (props, TAG (IMPORTANCE));
	append32 (props, 0);
	attribute (buf, 1, ATTR (MAPI_PROPERTIES), props->data, props->len);

	stream = input (buf);
	message = g_mime_tnef_message_load (stream, NULL, &error);
	g_assert_no_error (error);
	g_assert_nonnull (message);
	g_assert_cmpstr (class_case ? g_mime_tnef_message_get_message_class (message) :
			g_mime_tnef_message_get_subject (message), ==, "legacy");
	set = g_mime_tnef_message_get_properties (message);
	g_assert_cmpuint (g_mime_tnef_property_set_get_count (set), ==, 3);
	property = g_mime_tnef_property_set_get_property (set, 1);
	g_assert_cmpuint (g_mime_tnef_property_get_count (property), ==, 0);
	g_object_unref (message);
	g_object_unref (stream);

	/* The populated property removes only the legacy slot. The first
	 * retained MAPI property remains empty, so scalar lookup cannot skip it. */
	g_byte_array_set_size (props, 0);
	append32 (props, 1);
	variable (props, tag, next, sizeof next);
	attribute (buf, 1, ATTR (MAPI_PROPERTIES), props->data, props->len);
	stream = input (buf);
	message = g_mime_tnef_message_load (stream, NULL, &error);
	g_assert_no_error (error);
	g_assert_nonnull (message);
	g_assert_null (class_case ? g_mime_tnef_message_get_message_class (message) :
		       g_mime_tnef_message_get_subject (message));
	set = g_mime_tnef_message_get_properties (message);
	g_assert_cmpuint (g_mime_tnef_property_set_get_count (set), ==, 3);
	property = g_mime_tnef_property_set_get_property (set, 0);
	g_assert_cmpuint (g_mime_tnef_property_get_tag (property), ==, tag);
	g_assert_cmpuint (g_mime_tnef_property_get_count (property), ==, 0);
	property = g_mime_tnef_property_set_get_property (set, 1);
	g_assert_cmpuint (g_mime_tnef_property_get_tag (property), ==, TAG (IMPORTANCE));
	property = g_mime_tnef_property_set_get_property (set, 2);
	g_assert_cmpstr (g_value_get_string (g_mime_tnef_property_get_value (property, 0)), ==, "next");

	g_object_unref (message);
	g_object_unref (stream);
	g_byte_array_unref (props);
	g_byte_array_unref (buf);
}

static void
test_repeated_legacy_attributes (void)
{
	GByteArray *buf = header (), *props = g_byte_array_new ();
	GMimeTnefMessage *message;
	GMimeTnefPropertySet *set;
	GMimeStream *stream;
	GError *error = NULL;
	guint i;

	append32 (props, 4097);
	for (i = 0; i < 4096; i++) {
		append32 (props, ((0x4000 + i) << 16) | GMIME_TNEF_PROPERTY_TYPE_LONG);
		append32 (props, i);
	}
	variable (props, TAG (SUBJECT_A), "mapi", 5);
	attribute (buf, 1, ATTR (MAPI_PROPERTIES), props->data, props->len);
	for (i = 0; i < 2048; i++) {
		attribute (buf, 1, ATTR (SUBJECT), "ignored", 8);
		attribute (buf, 1, ATTR (ORIGINAL_MESSAGE_CLASS), "IPM.Note", 9);
	}

	stream = input (buf);
	message = g_mime_tnef_message_load (stream, NULL, &error);
	g_assert_no_error (error);
	g_assert_nonnull (message);
	g_assert_cmpstr (g_mime_tnef_message_get_subject (message), ==, "mapi");
	set = g_mime_tnef_message_get_properties (message);
	g_assert_cmpuint (g_mime_tnef_property_set_get_count (set), ==, 4098);
	g_assert_cmpstr (g_value_get_string (g_mime_tnef_property_get_value (
		g_mime_tnef_property_set_get_property (set, 4097), 0)), ==, "IPM.Note");
	g_object_unref (message);
	g_object_unref (stream);
	g_byte_array_unref (props);
	g_byte_array_unref (buf);
}

typedef GMimeStreamMem FailingStream;
typedef GMimeStreamMemClass FailingStreamClass;
G_DEFINE_TYPE (FailingStream, failing_stream, GMIME_TYPE_STREAM_MEM)

static ssize_t
failing_stream_read (GMimeStream *stream, char *buf, size_t len, GCancellable *cancellable, GError **error)
{
	ssize_t nread = GMIME_STREAM_CLASS (failing_stream_parent_class)->read (stream, buf, len, cancellable, error);

	if (!nread) {
		g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Test input failure after TNEF properties");
		return -1;
	}

	return nread;
}

static void
failing_stream_init (FailingStream *stream)
{
}

static void
failing_stream_class_init (FailingStreamClass *klass)
{
	GMIME_STREAM_CLASS (klass)->read = failing_stream_read;
}

static void
test_merging_input_failure (gconstpointer arg)
{
	gboolean attachment_case = GPOINTER_TO_INT (arg);
	GByteArray *buf = header (), *props = g_byte_array_new ();
	GMimeStream *stream = g_object_new (failing_stream_get_type (), NULL);
	GError *error = NULL;

	attribute (buf, attachment_case ? 2 : 1, attachment_case ? ATTR (ATTACH_TITLE) : ATTR (SUBJECT), "legacy", 7);
	append32 (props, 1);
	variable (props, attachment_case ? TAG (ATTACH_LONG_FILENAME_A) : TAG (SUBJECT_A), "mapi", 5);
	attribute (buf, attachment_case ? 2 : 1, attachment_case ? ATTR (ATTACHMENT) : ATTR (MAPI_PROPERTIES),
		   props->data, props->len);
	g_mime_stream_mem_set_byte_array (GMIME_STREAM_MEM (stream), buf);
	g_mime_stream_mem_set_owner (GMIME_STREAM_MEM (stream), FALSE);
	g_assert_null (g_mime_tnef_message_load (stream, NULL, &error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
	g_clear_error (&error);
	g_object_unref (stream);
	g_byte_array_unref (props);
	g_byte_array_unref (buf);
}

static void
test_legacy_owner (void)
{
	static const guint8 owner[] = { 4, 0, 'B', 'o', 'b', 0, 8, 0, 'E', 'X', ':', 'u', 's', 'e', 'r', 0 };
	static const char message_class[] = " Microsoft Mail v3.0 IPM.Microsoft Schedule.MtgRespP ";
	GByteArray *buf = header ();
	GMimeTnefPropertySet *set;
	GMimeTnefProperty *p;
	GMimeTnefMessage *message;
	GMimeStream *stream;
	GError *error = NULL;
	attribute (buf, 1, ATTR (OWNER), owner, sizeof owner);
	attribute (buf, 1, ATTR (MESSAGE_CLASS), message_class, sizeof message_class);
	stream = input (buf);
	message = g_mime_tnef_message_load (stream, NULL, &error);
	g_assert_no_error (error);
	g_assert_cmpstr (g_mime_tnef_message_get_message_class (message), ==, "IPM.Schedule.Meeting.Resp.Pos");
	set = g_mime_tnef_message_get_properties (message);
	p = g_mime_tnef_property_set_lookup (set, TAG (RCVD_REPRESENTING_EMAIL_ADDRESS_W));
	g_assert_nonnull (p);
	g_assert_cmpstr (g_value_get_string (g_mime_tnef_property_get_value (p, 0)), ==, "user");
	g_assert_null (g_mime_tnef_property_set_lookup (set, TAG (SENT_REPRESENTING_ENTRY_ID)));
	p = g_mime_tnef_property_set_lookup (set, TAG (RCVD_REPRESENTING_ENTRY_ID));
	g_assert_nonnull (p);
	g_assert_cmpuint (g_bytes_get_size (g_value_get_boxed (g_mime_tnef_property_get_value (p, 0))), ==,
			  24 + 2 * (4 + 3 + 5));
	g_object_unref (message);
	g_object_unref (stream);
	g_byte_array_unref (buf);
}

typedef struct {
	guint data_limit, depth_limit, destroyed;
	gint64 offset;
} Report;

static void
report_issue (const GMimeTnefComplianceIssue *issue, gpointer user_data)
{
	Report *report = user_data;
	if (issue->violation == GMIME_TNEF_COMPLIANCE_VIOLATION_DATA_SIZE_LIMIT_EXCEEDED)
		report->data_limit++;
	else if (issue->violation == GMIME_TNEF_COMPLIANCE_VIOLATION_NESTING_TOO_DEEP)
		report->depth_limit++;
	else
		return;
	g_assert_cmpuint (issue->depth, ==, 1);
	report->offset = issue->stream_offset;
}

static void
report_destroy (gpointer user_data)
{
	((Report *) user_data)->destroyed++;
}

static void
test_replay (gconstpointer depth_case)
{
	GByteArray *inner = header (), *outer = header (), *props = g_byte_array_new ();
	const guint8 prefix[16] = { 0 };
	GByteArray *data = g_byte_array_append (g_byte_array_new (), prefix, sizeof prefix);
	GMimeTnefOptions *options = g_mime_tnef_options_new ();
	GMimeTnefReader *reader;
	GMimeTnefMessage *message, *child;
	GMimeTnefAttachment *attachment;
	GMimeStream *stream, *weak_stream;
	GError *error = NULL;
	Report report = { 0 };
	attribute (inner, 1, ATTR (SUBJECT), "nested", 7);
	g_byte_array_append (data, inner->data, inner->len);
	append32 (props, 2);
	variable (props, TAG (ATTACH_DATA_BIN), data->data, data->len);
	append32 (props, TAG (ATTACH_METHOD));
	append32 (props, GMIME_TNEF_ATTACH_METHOD_EMBEDDED_MESSAGE);
	attribute (outer, 2, ATTR (ATTACHMENT), props->data, props->len);
	/* Only the first replay may materialize the subject. */
	g_mime_tnef_options_set_max_total_data_bytes (options, data->len + 7);
	if (depth_case)
		g_mime_tnef_options_set_max_nesting_depth (options, 0);
	weak_stream = stream = input (outer);
	g_object_add_weak_pointer (G_OBJECT (stream), (gpointer *) &weak_stream);
	reader = g_mime_tnef_reader_new (stream, options);
	g_mime_tnef_reader_set_compliance_logger (reader, report_issue, &report, report_destroy);
	message = g_mime_tnef_message_load_from_reader (reader, &error);
	g_assert_no_error (error);
	attachment = g_object_ref (g_mime_tnef_message_get_attachment (message, 0));
	g_assert_true (g_mime_tnef_attachment_is_embedded_message (attachment));
	g_assert_cmpint (g_mime_tnef_attachment_get_length (attachment), ==, inner->len);
	g_object_unref (reader);
	g_object_unref (message);
	g_object_unref (stream);
	g_assert_null (weak_stream);
	g_assert_cmpuint (report.destroyed, ==, 0);
	g_assert_cmpuint (report.depth_limit, ==, 0);
	child = g_mime_tnef_attachment_load_embedded_message (attachment, &error);
	g_assert_no_error (error);
	if (depth_case) {
		g_assert_null (g_mime_tnef_message_get_subject (child));
		g_assert_cmpuint (report.depth_limit, ==, 1);
	} else {
		g_assert_cmpstr (g_mime_tnef_message_get_subject (child), ==, "nested");
		g_object_unref (child);
		child = g_mime_tnef_attachment_load_embedded_message (attachment, &error);
		g_assert_no_error (error);
		g_assert_null (g_mime_tnef_message_get_subject (child));
		g_assert_cmpuint (report.data_limit, ==, 1);
	}
	g_assert_cmpint (report.offset, >, 16);
	g_object_unref (child);
	g_object_unref (attachment);
	g_assert_cmpuint (report.destroyed, ==, 1);
	g_mime_tnef_options_unref (options);
	g_byte_array_unref (inner);
	g_byte_array_unref (outer);
	g_byte_array_unref (data);
	g_byte_array_unref (props);
}

static void
test_limits (void)
{
	const guint8 render[14] = { 0 };
	GMimeTnefOptions *options = g_mime_tnef_options_new ();
	GByteArray *buf = header (), *props = g_byte_array_new ();
	GMimeTnefReader *reader;
	GMimeTnefMessage *message;
	GMimeTnefAttachment *attachment;
	GMimeStream *stream;
	GError *error = NULL;
	attribute (buf, 2, ATTR (ATTACH_RENDER_DATA), render, sizeof render);
	attribute (buf, 2, ATTR (ATTACH_DATA), "old", 3);
	append32 (props, 1);
	variable (props, TAG (ATTACH_DATA_BIN), "new but oversized", 17);
	attribute (buf, 2, ATTR (ATTACHMENT), props->data, props->len);
	attribute (buf, 2, ATTR (ATTACH_RENDER_DATA), render, sizeof render);
	g_mime_tnef_options_set_max_property_value_length (options, sizeof render);
	g_mime_tnef_options_set_max_attachments (options, 1);
	stream = input (buf);
	reader = g_mime_tnef_reader_new (stream, options);
	message = g_mime_tnef_message_load_from_reader (reader, &error);
	g_assert_no_error (error);
	g_assert_cmpuint (g_mime_tnef_message_get_attachment_count (message), ==, 1);
	attachment = g_mime_tnef_message_get_attachment (message, 0);
	g_assert_true (g_mime_tnef_attachment_has_content (attachment));
	g_assert_cmpint (g_mime_tnef_attachment_get_length (attachment), ==, 3);
	g_object_unref (message);
	g_assert_null (g_mime_tnef_message_load_from_reader (reader, &error));
	g_assert_error (error, GMIME_ERROR, GMIME_ERROR_INVALID_OPERATION);
	g_clear_error (&error);
	g_object_unref (reader);
	g_object_unref (stream);
	buf->data[0] = 0;
	stream = input (buf);
	g_assert_null (g_mime_tnef_message_load (stream, NULL, &error));
	g_assert_error (error, GMIME_ERROR, GMIME_ERROR_PARSE_ERROR);
	g_clear_error (&error);
	g_object_unref (stream);
	g_byte_array_unref (props);
	g_byte_array_unref (buf);
	g_mime_tnef_options_unref (options);
}

int
main (int argc, char **argv)
{
	int result;
	g_test_init (&argc, &argv, NULL);
	g_mime_init ();
	g_test_add_func ("/tnef-message/preference-and-storage", test_preference);
	g_test_add_func ("/tnef-message/legacy-owner", test_legacy_owner);
	g_test_add_data_func ("/tnef-message/merging/message", NULL, test_property_merging);
	g_test_add_data_func ("/tnef-message/merging/attachment", GINT_TO_POINTER (TRUE), test_property_merging);
	g_test_add_data_func ("/tnef-message/merging/empty-subject", NULL, test_empty_mapi_property);
	g_test_add_data_func ("/tnef-message/merging/empty-class", GINT_TO_POINTER (TRUE), test_empty_mapi_property);
	g_test_add_func ("/tnef-message/merging/repeated-legacy", test_repeated_legacy_attributes);
	g_test_add_data_func ("/tnef-message/merging/message-error", NULL, test_merging_input_failure);
	g_test_add_data_func ("/tnef-message/merging/attachment-error", GINT_TO_POINTER (TRUE), test_merging_input_failure);
	g_test_add_data_func ("/tnef-message/replay-data-budget", NULL, test_replay);
	g_test_add_data_func ("/tnef-message/replay-depth-budget", GINT_TO_POINTER (1), test_replay);
	g_test_add_func ("/tnef-message/limits-and-errors", test_limits);
	result = g_test_run ();
	g_mime_shutdown ();
	return result;
}
