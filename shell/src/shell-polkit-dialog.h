#pragma once

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_POLKIT_DIALOG (shell_polkit_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellPolkitDialog, shell_polkit_dialog, SHELL, POLKIT_DIALOG, ShellModalDialog)

ShellPolkitDialog *shell_polkit_dialog_new     (const char         *action_id,
                                                const char         *message,
                                                const char         *cookie,
                                                const char * const *user_names);
StEntry           *shell_polkit_dialog_get_password_entry (ShellPolkitDialog *self);
void               shell_polkit_dialog_dismiss (ShellPolkitDialog *self);

G_END_DECLS
