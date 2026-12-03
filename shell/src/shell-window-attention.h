/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_WINDOW_ATTENTION_HANDLER (shell_window_attention_handler_get_type ())
G_DECLARE_FINAL_TYPE (ShellWindowAttentionHandler, shell_window_attention_handler,
                      SHELL, WINDOW_ATTENTION_HANDLER, GObject)

ShellWindowAttentionHandler *shell_window_attention_handler_new (void);

G_END_DECLS
