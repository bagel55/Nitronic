/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What the screenshot UI's files share: the UI and its helpers in
 * shell-screenshot-ui.c, the area and window selectors
 * (shell-screenshot-selectors.c) and the org.gnome.Shell.Screenshot
 * service (shell-screenshot-service.c). Private to them.
 */

#pragma once

#include <math.h>
#include <glib/gi18n-lib.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-sound-player.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>
#include <meta/window.h>
#include <meta/workspace.h>
#include "shell-screenshot-ui.h"
#include "shell-action-modes.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-lightbox.h"
#include "shell-monitor-constraint.h"
#include "shell-notification.h"
#include "shell-screenshot.h"
#include "shell-sender-checker.h"
#include "shell-session-mode.h"
#include "shell-util.h"
#include "shell-wm.h"
#include "shell-window-layout-strategy.h"
#include "shell-schemas.h"

G_BEGIN_DECLS

#define SCREENSHOT_BUS_NAME    "org.gnome.Shell.Screenshot"
#define SCREENSHOT_OBJECT_PATH "/org/gnome/Shell/Screenshot"
#define FLASHSPOT_ANIMATION_OUT_TIME 500
#define SHELL_TYPE_AREA_INDICATOR (screenshot_area_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotAreaIndicator, screenshot_area_indicator, SHELL, AREA_INDICATOR, StWidget)
#define SHELL_TYPE_AREA_SELECTOR (screenshot_area_selector_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotAreaSelector, screenshot_area_selector, SHELL, AREA_SELECTOR, StWidget)
#define SHELL_TYPE_WINDOW_CONTENT (screenshot_window_content_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotWindowContent, screenshot_window_content, SHELL, WINDOW_CONTENT, ClutterActor)
struct _ShellScreenshotWindowContent
{
  ClutterActor parent_instance;

  MtkRectangle bounding_box;
  MtkRectangle buffer_rect;
  float buffer_scale;

  ClutterActor *actor;
  ClutterActor *border;
  float border_size;

  ClutterActor *cursor;
  graphene_point_t cursor_point;
  float cursor_scale;
  gboolean should_show_cursor;
};
#define SHELL_TYPE_WINDOW_SELECTOR_LAYOUT (screenshot_window_selector_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotWindowSelectorLayout, screenshot_window_selector_layout,
                      SHELL, WINDOW_SELECTOR_LAYOUT, ClutterLayoutManager)
#define SHELL_TYPE_WINDOW_SELECTOR (screenshot_window_selector_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotWindowSelector, screenshot_window_selector, SHELL, WINDOW_SELECTOR, StWidget)
#define SHELL_TYPE_SELECT_AREA (screenshot_select_area_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotSelectArea, screenshot_select_area, SHELL, SELECT_AREA, StWidget)
#define SHELL_TYPE_RECOLOR_EFFECT (screenshot_recolor_effect_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotRecolorEffect, screenshot_recolor_effect, SHELL, RECOLOR_EFFECT, ClutterShaderEffect)
#define SHELL_TYPE_PICK_PIXEL (screenshot_pick_pixel_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotPickPixel, screenshot_pick_pixel, SHELL, PICK_PIXEL, StWidget)

MetaDisplay *screenshot_get_display (void);
ClutterSeat *screenshot_get_default_seat (void);
void screenshot_play_capture_sound (void);
void screenshot_area_indicator_set_selection_rect (ShellScreenshotAreaIndicator *self,
                                                   float                         x,
                                                   float                         y,
                                                   float                         width,
                                                   float                         height);
void screenshot_area_selector_get_geometry (ShellScreenshotAreaSelector *self,
                                            int                         *x,
                                            int                         *y,
                                            int                         *width,
                                            int                         *height);
void screenshot_area_selector_reset_area (ShellScreenshotAreaSelector *self);
void screenshot_area_selector_stop_drag (ShellScreenshotAreaSelector *self);
void screenshot_area_selector_reset (ShellScreenshotAreaSelector *self);
gboolean screenshot_direction_is_vertical (StDirectionType direction);
void screenshot_area_selector_move_in_direction (ShellScreenshotAreaSelector *self,
                                                 StDirectionType              direction,
                                                 int                          increment);
void screenshot_area_selector_resize_in_direction (ShellScreenshotAreaSelector *self,
                                                   StDirectionType              direction,
                                                   int                          increment);
void screenshot_window_content_add_cursor_texture (ShellScreenshotWindowContent *self,
                                                   ClutterContent               *content,
                                                   const graphene_point_t       *point,
                                                   float                         scale);
ShellScreenshotWindowContent *screenshot_selector_window_get_content (ClutterActor *window);
ShellScreenshotWindowSelector *screenshot_window_selector_new (int      monitor_index,
                                                               gboolean visible);
void screenshot_window_selector_capture (ShellScreenshotWindowSelector *self);
void screenshot_window_selector_reset (ShellScreenshotWindowSelector *self);
GPtrArray *screenshot_window_selector_get_windows (ShellScreenshotWindowSelector *self);

G_END_DECLS
