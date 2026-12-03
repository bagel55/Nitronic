/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

#include "shell-modal-dialog.h"

G_BEGIN_DECLS

#define SHELL_TYPE_MOUNT_QUESTION_DIALOG (shell_mount_question_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellMountQuestionDialog, shell_mount_question_dialog,
                      SHELL, MOUNT_QUESTION_DIALOG, ShellModalDialog)

ShellMountQuestionDialog *shell_mount_question_dialog_new    (void);
void                      shell_mount_question_dialog_update (ShellMountQuestionDialog *self,
                                                              const char               *message,
                                                              const char * const       *choices);

#define SHELL_TYPE_MOUNT_PASSWORD_DIALOG (shell_mount_password_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellMountPasswordDialog, shell_mount_password_dialog,
                      SHELL, MOUNT_PASSWORD_DIALOG, ShellModalDialog)

ShellMountPasswordDialog *shell_mount_password_dialog_new            (const char               *message,
                                                                      GAskPasswordFlags         flags);
void                      shell_mount_password_dialog_reask_password (ShellMountPasswordDialog *self);

#define SHELL_TYPE_PROCESSES_DIALOG (shell_processes_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellProcessesDialog, shell_processes_dialog,
                      SHELL, PROCESSES_DIALOG, ShellModalDialog)

ShellProcessesDialog *shell_processes_dialog_new    (void);
void                  shell_processes_dialog_update (ShellProcessesDialog *self,
                                                     const char           *message,
                                                     const int            *pids,
                                                     guint                 n_pids,
                                                     const char * const   *choices);

#define SHELL_TYPE_MOUNT_OPERATION_HANDLER (shell_mount_operation_handler_get_type ())
G_DECLARE_FINAL_TYPE (ShellMountOperationHandler, shell_mount_operation_handler,
                      SHELL, MOUNT_OPERATION_HANDLER, GObject)

ShellMountOperationHandler *shell_mount_operation_handler_new (void);

G_END_DECLS
