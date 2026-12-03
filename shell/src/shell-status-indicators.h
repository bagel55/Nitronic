/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_CAMERA_INDICATOR (shell_camera_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellCameraIndicator, shell_camera_indicator,
                      SHELL, CAMERA_INDICATOR, ShellSystemIndicator)
ShellCameraIndicator *shell_camera_indicator_new (void);

#define SHELL_TYPE_DO_NOT_DISTURB_INDICATOR (shell_do_not_disturb_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellDoNotDisturbIndicator, shell_do_not_disturb_indicator,
                      SHELL, DO_NOT_DISTURB_INDICATOR, ShellSystemIndicator)
ShellDoNotDisturbIndicator *shell_do_not_disturb_indicator_new (void);

#define SHELL_TYPE_NIGHT_LIGHT_INDICATOR (shell_night_light_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellNightLightIndicator, shell_night_light_indicator,
                      SHELL, NIGHT_LIGHT_INDICATOR, ShellSystemIndicator)
ShellNightLightIndicator *shell_night_light_indicator_new (void);

#define SHELL_TYPE_DARK_MODE_INDICATOR (shell_dark_mode_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellDarkModeIndicator, shell_dark_mode_indicator,
                      SHELL, DARK_MODE_INDICATOR, ShellSystemIndicator)
ShellDarkModeIndicator *shell_dark_mode_indicator_new (void);

#define SHELL_TYPE_RFKILL_INDICATOR (shell_rfkill_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellRfkillIndicator, shell_rfkill_indicator,
                      SHELL, RFKILL_INDICATOR, ShellSystemIndicator)
ShellRfkillIndicator *shell_rfkill_indicator_new (void);

#define SHELL_TYPE_POWER_PROFILES_INDICATOR (shell_power_profiles_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellPowerProfilesIndicator, shell_power_profiles_indicator,
                      SHELL, POWER_PROFILES_INDICATOR, ShellSystemIndicator)
ShellPowerProfilesIndicator *shell_power_profiles_indicator_new (void);

#define SHELL_TYPE_BACKLIGHT_INDICATOR (shell_backlight_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellBacklightIndicator, shell_backlight_indicator,
                      SHELL, BACKLIGHT_INDICATOR, ShellSystemIndicator)
ShellBacklightIndicator *shell_backlight_indicator_new (void);

#define SHELL_TYPE_SYSTEM_MENU_INDICATOR (shell_system_menu_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellSystemMenuIndicator, shell_system_menu_indicator,
                      SHELL, SYSTEM_MENU_INDICATOR, ShellSystemIndicator)
ShellSystemMenuIndicator *shell_system_menu_indicator_new (void);

#define SHELL_TYPE_AUTO_ROTATE_INDICATOR (shell_auto_rotate_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellAutoRotateIndicator, shell_auto_rotate_indicator,
                      SHELL, AUTO_ROTATE_INDICATOR, ShellSystemIndicator)
ShellAutoRotateIndicator *shell_auto_rotate_indicator_new (void);

G_END_DECLS
