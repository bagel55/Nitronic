/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_INPUT_METHOD (shell_input_method_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputMethod, shell_input_method,
                      SHELL, INPUT_METHOD, ClutterInputMethod)

ShellInputMethod  *shell_input_method_new                  (void);
const char        *shell_input_method_get_surrounding_text (ShellInputMethod *self,
                                                            guint            *cursor,
                                                            guint            *anchor);
gboolean           shell_input_method_has_preedit          (ShellInputMethod *self);

#define SHELL_TYPE_KEYBOARD_MANAGER (shell_keyboard_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellKeyboardManager, shell_keyboard_manager,
                      SHELL, KEYBOARD_MANAGER, GObject)

ShellKeyboardManager *shell_keyboard_manager_get_default        (void);
gboolean              shell_keyboard_manager_get_visible        (ShellKeyboardManager *self);

G_END_DECLS
