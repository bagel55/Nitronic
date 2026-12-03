/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

#define SHELL_TYPE_MONITOR_CONSTRAINT (shell_monitor_constraint_get_type ())
G_DECLARE_FINAL_TYPE (ShellMonitorConstraint, shell_monitor_constraint,
                      SHELL, MONITOR_CONSTRAINT, ClutterConstraint)

ClutterConstraint *shell_monitor_constraint_new (void);

G_END_DECLS
