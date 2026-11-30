/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/*
 * The dialogs the screen shield shows: the login screen (greeter) and
 * the unlock screen. Both emit "failed" and "wake-up-screen".
 */

typedef void (*ShellLockDialogDone) (gpointer user_data);

#define SHELL_TYPE_LOGIN_DIALOG (shell_login_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellLoginDialog, shell_login_dialog, SHELL, LOGIN_DIALOG, StWidget)

ShellLoginDialog *shell_login_dialog_new      (ClutterActor *parent);
gboolean          shell_login_dialog_open     (ShellLoginDialog *self);
void              shell_login_dialog_close    (ShellLoginDialog *self);
void              shell_login_dialog_activate (ShellLoginDialog *self);
void              shell_login_dialog_cancel   (ShellLoginDialog *self);
void              shell_login_dialog_finish   (ShellLoginDialog    *self,
                                               ShellLockDialogDone  done,
                                               gpointer             user_data);

#define SHELL_TYPE_UNLOCK_DIALOG (shell_unlock_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellUnlockDialog, shell_unlock_dialog, SHELL, UNLOCK_DIALOG, StWidget)

ShellUnlockDialog *shell_unlock_dialog_new              (ClutterActor *parent);
gboolean           shell_unlock_dialog_open             (ShellUnlockDialog *self);
void               shell_unlock_dialog_activate         (ShellUnlockDialog *self);
void               shell_unlock_dialog_cancel           (ShellUnlockDialog *self);
void               shell_unlock_dialog_finish           (ShellUnlockDialog   *self,
                                                         ShellLockDialogDone  done,
                                                         gpointer             user_data);
void               shell_unlock_dialog_pop_modal        (ShellUnlockDialog *self);
void               shell_unlock_dialog_set_allow_cancel (ShellUnlockDialog *self,
                                                         gboolean           allow);
void               shell_unlock_dialog_set_auth_blocked (ShellUnlockDialog *self,
                                                         gboolean           blocked);

G_END_DECLS
