/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_NOTIFICATION_DAEMON (shell_notification_daemon_get_type ())
G_DECLARE_FINAL_TYPE (ShellNotificationDaemon, shell_notification_daemon,
                      SHELL, NOTIFICATION_DAEMON, GObject)

ShellNotificationDaemon *shell_notification_daemon_new (void);

G_END_DECLS
