/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_END_SESSION_DIALOG (shell_end_session_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellEndSessionDialog, shell_end_session_dialog,
                      SHELL, END_SESSION_DIALOG, ShellModalDialog)

ShellEndSessionDialog *shell_end_session_dialog_new (void);

G_END_DECLS
