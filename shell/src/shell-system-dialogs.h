/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <meta/meta-close-dialog.h>
#include <meta/meta-inhibit-shortcuts-dialog.h>
#include <meta/window.h>

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_CLOSE_DIALOG (shell_close_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellCloseDialog, shell_close_dialog, SHELL, CLOSE_DIALOG, GObject)

MetaCloseDialog *shell_close_dialog_new (MetaWindow *window);

#define SHELL_TYPE_INHIBIT_SHORTCUTS_DIALOG (shell_inhibit_shortcuts_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellInhibitShortcutsDialog, shell_inhibit_shortcuts_dialog,
                      SHELL, INHIBIT_SHORTCUTS_DIALOG, GObject)

MetaInhibitShortcutsDialog *shell_inhibit_shortcuts_dialog_new (MetaWindow *window);

#define SHELL_TYPE_KBD_A11Y_DIALOG (shell_kbd_a11y_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellKbdA11yDialog, shell_kbd_a11y_dialog, SHELL, KBD_A11Y_DIALOG, GObject)

ShellKbdA11yDialog *shell_kbd_a11y_dialog_new (void);

#define SHELL_TYPE_WELCOME_DIALOG (shell_welcome_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellWelcomeDialog, shell_welcome_dialog, SHELL, WELCOME_DIALOG, ShellModalDialog)

ShellWelcomeDialog *shell_welcome_dialog_new     (void);
gboolean            shell_welcome_dialog_present (ShellWelcomeDialog *self);

G_END_DECLS
