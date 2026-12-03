/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_BACKGROUND_APPS_INDICATOR (shell_background_apps_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellBackgroundAppsIndicator, shell_background_apps_indicator,
                      SHELL, BACKGROUND_APPS_INDICATOR, ShellSystemIndicator)

ShellBackgroundAppsIndicator *shell_background_apps_indicator_new (void);

G_END_DECLS
