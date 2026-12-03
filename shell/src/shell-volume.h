/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-osd-window-manager.h"
#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_VOLUME_OUTPUT_INDICATOR (shell_volume_output_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellVolumeOutputIndicator, shell_volume_output_indicator,
                      SHELL, VOLUME_OUTPUT_INDICATOR, ShellSystemIndicator)

ShellVolumeOutputIndicator *shell_volume_output_indicator_new (ShellOsdWindowManager *osd);

#define SHELL_TYPE_VOLUME_INPUT_INDICATOR (shell_volume_input_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellVolumeInputIndicator, shell_volume_input_indicator,
                      SHELL, VOLUME_INPUT_INDICATOR, ShellSystemIndicator)

ShellVolumeInputIndicator *shell_volume_input_indicator_new (ShellOsdWindowManager *osd);

G_END_DECLS
