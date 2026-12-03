/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

#include "shell-monitor-labeler.h"

G_BEGIN_DECLS

#define SHELL_TYPE_SHELL_DBUS (shell_shell_dbus_get_type ())
G_DECLARE_FINAL_TYPE (ShellShellDBus, shell_shell_dbus, SHELL, SHELL_DBUS, GObject)

ShellShellDBus *shell_shell_dbus_new (ShellMonitorLabeler *monitor_labeler);

G_END_DECLS
