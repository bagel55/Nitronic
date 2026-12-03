/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_THUNDERBOLT_INDICATOR (shell_thunderbolt_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellThunderboltIndicator, shell_thunderbolt_indicator,
                      SHELL, THUNDERBOLT_INDICATOR, ShellSystemIndicator)

ShellThunderboltIndicator *shell_thunderbolt_indicator_new (void);

G_END_DECLS
