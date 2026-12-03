/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

/**
 * ShellBlurTarget:
 * @SHELL_BLUR_TARGET_PANEL: the top bar
 * @SHELL_BLUR_TARGET_POPUP: menus, quick settings and the calendar
 * @SHELL_BLUR_TARGET_NOTIFICATION: notification banners
 * @SHELL_BLUR_TARGET_OSD: on-screen displays (volume, brightness, ...)
 * @SHELL_BLUR_TARGET_SWITCHER: Alt+Tab and other switchers
 * @SHELL_BLUR_TARGET_DIALOG: everything behind a modal dialog
 * @SHELL_BLUR_TARGET_APP_FOLDER: open app folders
 *
 * Which group of shell surfaces a blurred actor belongs to; each has a
 * switch in the blur settings.
 */
typedef enum
{
  SHELL_BLUR_TARGET_PANEL,
  SHELL_BLUR_TARGET_POPUP,
  SHELL_BLUR_TARGET_NOTIFICATION,
  SHELL_BLUR_TARGET_OSD,
  SHELL_BLUR_TARGET_SWITCHER,
  SHELL_BLUR_TARGET_DIALOG,
  SHELL_BLUR_TARGET_APP_FOLDER,
} ShellBlurTarget;

#define SHELL_TYPE_BLUR_MANAGER (shell_blur_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellBlurManager, shell_blur_manager, SHELL, BLUR_MANAGER, GObject)

ShellBlurManager *shell_blur_manager_get_default  (void);
void              shell_blur_manager_add          (ShellBlurManager *self,
                                                   ClutterActor     *actor,
                                                   ShellBlurTarget   target);
void              shell_blur_manager_set_overview (ShellBlurManager *self,
                                                   ClutterActor     *overview_group,
                                                   ClutterActor     *background_group);

G_END_DECLS
