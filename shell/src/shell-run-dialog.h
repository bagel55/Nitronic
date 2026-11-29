#pragma once

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_RUN_DIALOG (shell_run_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellRunDialog, shell_run_dialog, SHELL, RUN_DIALOG, ShellModalDialog)

ShellRunDialog *shell_run_dialog_new     (void);
gboolean        shell_run_dialog_present (ShellRunDialog *self);
StEntry        *shell_run_dialog_get_entry (ShellRunDialog *self);

G_END_DECLS
