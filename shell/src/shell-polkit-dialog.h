/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_POLKIT_DIALOG (shell_polkit_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellPolkitDialog, shell_polkit_dialog, SHELL, POLKIT_DIALOG, ShellModalDialog)

ShellPolkitDialog *shell_polkit_dialog_new     (const char         *action_id,
                                                const char         *message,
                                                const char         *cookie,
                                                const char * const *user_names);
void               shell_polkit_dialog_dismiss (ShellPolkitDialog *self);

G_END_DECLS
