/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-time-limits-manager.h"

G_BEGIN_DECLS

#define SHELL_TYPE_TIME_LIMITS_DISPATCHER (shell_time_limits_dispatcher_get_type ())
G_DECLARE_FINAL_TYPE (ShellTimeLimitsDispatcher, shell_time_limits_dispatcher,
                      SHELL, TIME_LIMITS_DISPATCHER, GObject)

ShellTimeLimitsDispatcher *shell_time_limits_dispatcher_new (ShellTimeLimitsManager *manager);

G_END_DECLS
