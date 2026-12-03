/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct
{
  int start; /* byte offsets */
  int end;
} ShellUrlMatch;

/* the URLs in @text, as #ShellUrlMatch */
GArray *_shell_message_find_urls (const char *text);

G_END_DECLS
