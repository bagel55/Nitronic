/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_MONITOR_LABELER (shell_monitor_labeler_get_type ())
G_DECLARE_FINAL_TYPE (ShellMonitorLabeler, shell_monitor_labeler, SHELL, MONITOR_LABELER, GObject)

ShellMonitorLabeler *shell_monitor_labeler_new  (ClutterActor        *ui_group);
void                 shell_monitor_labeler_show (ShellMonitorLabeler *self,
                                                 const char          *client,
                                                 GVariant            *labels);
void                 shell_monitor_labeler_hide (ShellMonitorLabeler *self,
                                                 const char          *client);

G_END_DECLS
