/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/**
 * ShellScreenshotUIMode:
 * @SHELL_SCREENSHOT_UI_MODE_SCREENSHOT: start on taking a screenshot
 * @SHELL_SCREENSHOT_UI_MODE_SCREENCAST: start on recording the screen
 * @SHELL_SCREENSHOT_UI_MODE_SCREENSHOT_ONLY: screenshots only, for another app
 */
typedef enum
{
  SHELL_SCREENSHOT_UI_MODE_SCREENSHOT,
  SHELL_SCREENSHOT_UI_MODE_SCREENCAST,
  SHELL_SCREENSHOT_UI_MODE_SCREENSHOT_ONLY,
} ShellScreenshotUIMode;

#define SHELL_TYPE_SCREENSHOT_UI (shell_screenshot_ui_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotUI, shell_screenshot_ui, SHELL, SCREENSHOT_UI, StWidget)

ShellScreenshotUI *shell_screenshot_ui_new                        (ClutterActor          *screenshot_ui_group);
ShellScreenshotUI *shell_screenshot_ui_get_default                (void);
void               shell_screenshot_ui_open                       (ShellScreenshotUI     *self,
                                                                   ShellScreenshotUIMode  mode);
void               shell_screenshot_ui_close                      (ShellScreenshotUI     *self,
                                                                   gboolean               instantly);
void               shell_screenshot_ui_stop_screencast            (ShellScreenshotUI     *self);
gboolean           shell_screenshot_ui_get_screencast_in_progress (ShellScreenshotUI     *self);

void               shell_screenshot_ui_capture_texture            (CoglTexture           *texture);

#define SHELL_TYPE_SCREENSHOT_SERVICE (shell_screenshot_service_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotService, shell_screenshot_service,
                      SHELL, SCREENSHOT_SERVICE, GObject)

ShellScreenshotService *shell_screenshot_service_get_default (void);

G_END_DECLS
