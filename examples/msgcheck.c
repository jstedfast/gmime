/*
 *  Example application demonstrating the GMime parser's feature for
 *  detecting and reporting RFC violations in messages.
 *
 *  Written by (C) Albrecht Dreß <albrecht.dress@arcor.de> 2017
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdlib.h>
#include <gmime/gmime.h>

static void
parser_issue (const GMimeComplianceIssue *issue, gpointer user_data)
{
	guint *issues = user_data;

	g_printf ("offset %" G_GINT64_FORMAT ", line %" G_GUINT64_FORMAT ", column %" G_GUINT64_FORMAT
		  ": [%s] %s\n", issue->stream_offset, issue->line_number, issue->column_number,
		  g_mime_compliance_violation_get_name (issue->violation),
		  g_mime_compliance_violation_get_description (issue->violation));
	(*issues)++;
}


static void
check_msg_file (const gchar *filename)
{
	GMimeStream *stream;
	GError *error = NULL;

	stream = g_mime_stream_file_open (filename, "r", &error);

	if (stream == NULL) {
		g_warning ("failed to open %s: %s", filename, error->message);
		g_error_free (error);
	} else {
		GMimeParser *parser;
		GMimeMessage *message;
		guint issues = 0;

		parser = g_mime_parser_new ();
		g_mime_parser_init_with_stream (parser, stream);
		g_mime_compliance_options_set_enabled_validators (g_mime_parser_get_compliance_options (parser),
							GMIME_COMPLIANCE_VALIDATOR_ALL);
		g_mime_parser_set_compliance_logger (parser, parser_issue, &issues, NULL);
		message = g_mime_parser_construct_message (parser, NULL, NULL, &error);
		g_object_unref (parser);
		g_object_unref (stream);
		if (error != NULL) {
			g_warning ("failed to parse %s: %s", filename, error->message);
			g_error_free (error);
			return;
		}
		if (message != NULL) {
			g_object_unref (message);
		}

		if (issues == 0) {
			g_printf ("%s: message looks benign\n", filename);
		} else {
			g_printf ("%s: message contained %u RFC violations.\n", filename, issues);
		}
	}
}


int
main (int argc, char **argv)
{
	int n;

	if (argc < 2) {
		g_message ("usage: %s <filename> [<filename> ...]", argv[0]);
		exit (1);
	}

	g_mime_init ();

	for (n = 1; n < argc; n++) {
		check_msg_file (argv[n]);
	}

	g_mime_shutdown ();
	return 0;
}
