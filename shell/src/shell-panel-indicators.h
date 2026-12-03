/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-panel-button.h"
#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_DWELL_CLICK_INDICATOR (shell_dwell_click_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellDwellClickIndicator, shell_dwell_click_indicator,
                      SHELL, DWELL_CLICK_INDICATOR, ShellPanelButton)
ShellDwellClickIndicator *shell_dwell_click_indicator_new (void);

#define SHELL_TYPE_ACCESSIBILITY_INDICATOR (shell_accessibility_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellAccessibilityIndicator, shell_accessibility_indicator,
                      SHELL, ACCESSIBILITY_INDICATOR, ShellPanelButton)
ShellAccessibilityIndicator *shell_accessibility_indicator_new (void);

void shell_accessibility_add_toggles (ShellQuickSettingsMenu *menu,
                                      int                     column_span);

#define SHELL_TYPE_SCREEN_RECORDING_INDICATOR (shell_screen_recording_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenRecordingIndicator, shell_screen_recording_indicator,
                      SHELL, SCREEN_RECORDING_INDICATOR, ShellPanelButtonBox)
ShellScreenRecordingIndicator *shell_screen_recording_indicator_new (void);

#define SHELL_TYPE_SCREEN_SHARING_INDICATOR (shell_screen_sharing_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenSharingIndicator, shell_screen_sharing_indicator,
                      SHELL, SCREEN_SHARING_INDICATOR, ShellPanelButtonBox)
ShellScreenSharingIndicator *shell_screen_sharing_indicator_new (void);

#define SHELL_TYPE_REMOTE_ACCESS_INDICATOR (shell_remote_access_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellRemoteAccessIndicator, shell_remote_access_indicator,
                      SHELL, REMOTE_ACCESS_INDICATOR, ShellSystemIndicator)
ShellRemoteAccessIndicator *shell_remote_access_indicator_new (void);

G_END_DECLS
