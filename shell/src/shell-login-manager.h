/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define SHELL_TYPE_LOGIN_MANAGER (shell_login_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellLoginManager, shell_login_manager,
                      SHELL, LOGIN_MANAGER, GObject)

ShellLoginManager *shell_login_manager_get_default (void);

gboolean shell_login_manager_get_preparing_for_sleep (ShellLoginManager *self);

void        shell_login_manager_get_current_user_proxy        (ShellLoginManager   *self,
                                                               GCancellable        *cancellable,
                                                               GAsyncReadyCallback  callback,
                                                               gpointer             user_data);
GDBusProxy *shell_login_manager_get_current_user_proxy_finish (ShellLoginManager  *self,
                                                               GAsyncResult       *result,
                                                               GError            **error);

void        shell_login_manager_get_current_session_proxy        (ShellLoginManager   *self,
                                                                  GCancellable        *cancellable,
                                                                  GAsyncReadyCallback  callback,
                                                                  gpointer             user_data);
GDBusProxy *shell_login_manager_get_current_session_proxy_finish (ShellLoginManager  *self,
                                                                  GAsyncResult       *result,
                                                                  GError            **error);

void        shell_login_manager_get_session_proxy        (ShellLoginManager   *self,
                                                          const char          *object_path,
                                                          GCancellable        *cancellable,
                                                          GAsyncReadyCallback  callback,
                                                          gpointer             user_data);
GDBusProxy *shell_login_manager_get_session_proxy_finish (ShellLoginManager  *self,
                                                          GAsyncResult       *result,
                                                          GError            **error);

void        shell_login_manager_list_sessions        (ShellLoginManager   *self,
                                                      GCancellable        *cancellable,
                                                      GAsyncReadyCallback  callback,
                                                      gpointer             user_data);
GVariant   *shell_login_manager_list_sessions_finish (ShellLoginManager  *self,
                                                      GAsyncResult       *result,
                                                      GError            **error);

void          shell_login_manager_inhibit        (ShellLoginManager   *self,
                                                  const char          *reason,
                                                  GCancellable        *cancellable,
                                                  GAsyncReadyCallback  callback,
                                                  gpointer             user_data);
GInputStream *shell_login_manager_inhibit_finish (ShellLoginManager  *self,
                                                  GAsyncResult       *result,
                                                  GError            **error);

gboolean shell_login_manager_can_lock                (void);
void     shell_login_manager_register_session_with_gdm (void);
void     shell_login_manager_register_display_with_gdm (void);

G_END_DECLS
