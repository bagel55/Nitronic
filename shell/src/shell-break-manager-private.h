/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-break-manager.h"
#include "shell-screen-time-clock.h"

G_BEGIN_DECLS

ShellBreakManager *shell_break_manager_new_full (const ShellScreenTimeClock *clock,
                                                 gpointer                    clock_data);

G_END_DECLS
