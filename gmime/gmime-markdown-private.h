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

#ifndef GMIME_MARKDOWN_PRIVATE_H
#define GMIME_MARKDOWN_PRIVATE_H

#include <string.h>

#include "gmime-html-to-markdown.h"
#include "gmime-html-tokenizer.h"
#include "gmime-text-private.h"

typedef struct _MarkdownNode MarkdownNode;

struct _MarkdownNode {
	char *name;
	GMimeHtmlToken *tag;
	const char *text;
	MarkdownNode *first, *last, *next, *parent;
	gboolean skip_initial_lf;
};

typedef struct {
	guint width;
	gboolean links, skip_fragments;
	GMimeMarkdownImageMode images;
	GMimeMarkdownHardBreak hard_break;
	gsize output_limit;
	GError **error;
} MarkdownState;

static inline gboolean
markdown_node_is_named (const MarkdownNode *node, const char *name)
{
	return node && node->name && !strcmp (node->name, name);
}

G_GNUC_INTERNAL const char *markdown_node_get_attribute (MarkdownNode *node, const char *name);
G_GNUC_INTERNAL gboolean markdown_tag_is_block (const char *name);
G_GNUC_INTERNAL gboolean markdown_inline_renderer_render_node (MarkdownState *state, MarkdownNode *node, GString *out);
G_GNUC_INTERNAL gboolean markdown_blocks_render_document (MarkdownState *state, MarkdownNode *root, GMimeStream *output);

#endif
