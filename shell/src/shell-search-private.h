/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* matches any of @terms, or NULL when there are none */
GRegex *_shell_search_highlighter_new (GStrv terms);
/* @text as markup, with what @regex matches in bold */
char   *_shell_search_highlight_terms (GRegex     *regex,
                                       const char *text);

G_END_DECLS
