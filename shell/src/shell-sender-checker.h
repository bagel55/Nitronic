/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SENDER_CHECKER (shell_sender_checker_get_type ())
G_DECLARE_FINAL_TYPE (ShellSenderChecker, shell_sender_checker, SHELL, SENDER_CHECKER, GObject)

ShellSenderChecker *shell_sender_checker_new          (const char * const *allowlist);
void                shell_sender_checker_check        (ShellSenderChecker    *self,
                                                       GDBusMethodInvocation *invocation,
                                                       GAsyncReadyCallback    callback,
                                                       gpointer               user_data);
gboolean            shell_sender_checker_check_finish (ShellSenderChecker  *self,
                                                       GAsyncResult        *result,
                                                       GError             **error);

G_END_DECLS
