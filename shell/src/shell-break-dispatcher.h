/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-break-manager.h"

G_BEGIN_DECLS

#define SHELL_TYPE_BREAK_DISPATCHER (shell_break_dispatcher_get_type ())
G_DECLARE_FINAL_TYPE (ShellBreakDispatcher, shell_break_dispatcher, SHELL, BREAK_DISPATCHER, GObject)

ShellBreakDispatcher *shell_break_dispatcher_new (ShellBreakManager *manager);

G_END_DECLS
