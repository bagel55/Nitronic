/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <meta/meta-monitor-manager.h>

#include "shell-osd-window-manager.h"
#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_BRIGHTNESS_SCALE (shell_brightness_scale_get_type ())
G_DECLARE_FINAL_TYPE (ShellBrightnessScale, shell_brightness_scale,
                      SHELL, BRIGHTNESS_SCALE, GObject)

void                shell_brightness_scale_set_value   (ShellBrightnessScale *self,
                                                        double                value);
void                shell_brightness_scale_step_up     (ShellBrightnessScale *self);
void                shell_brightness_scale_step_down   (ShellBrightnessScale *self);
void                shell_brightness_scale_cycle_up    (ShellBrightnessScale *self);

#define SHELL_TYPE_BRIGHTNESS_MANAGER (shell_brightness_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellBrightnessManager, shell_brightness_manager,
                      SHELL, BRIGHTNESS_MANAGER, GObject)

ShellBrightnessManager *shell_brightness_manager_new                (ShellOsdWindowManager  *osd);
void                    shell_brightness_manager_set_dimming        (ShellBrightnessManager *self,
                                                                     gboolean                dimming);
void                    shell_brightness_manager_set_auto_brightness_target (ShellBrightnessManager *self,
                                                                             double                  target);

#define SHELL_TYPE_BRIGHTNESS_INDICATOR (shell_brightness_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellBrightnessIndicator, shell_brightness_indicator,
                      SHELL, BRIGHTNESS_INDICATOR, ShellSystemIndicator)

ShellBrightnessIndicator *shell_brightness_indicator_new (ShellBrightnessManager *manager);

G_END_DECLS
