/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_RUN_DIALOG (shell_run_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellRunDialog, shell_run_dialog, SHELL, RUN_DIALOG, ShellModalDialog)

ShellRunDialog *shell_run_dialog_new     (void);
gboolean        shell_run_dialog_present (ShellRunDialog *self);

G_END_DECLS
