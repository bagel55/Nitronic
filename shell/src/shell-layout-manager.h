/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>
#include <mtk/mtk.h>

G_BEGIN_DECLS

#define SHELL_TYPE_LAYOUT_MONITOR (shell_layout_monitor_get_type ())
G_DECLARE_FINAL_TYPE (ShellLayoutMonitor, shell_layout_monitor, SHELL, LAYOUT_MONITOR, GObject)

int      shell_layout_monitor_get_index          (ShellLayoutMonitor *self);
int      shell_layout_monitor_get_x              (ShellLayoutMonitor *self);
int      shell_layout_monitor_get_y              (ShellLayoutMonitor *self);
int      shell_layout_monitor_get_width          (ShellLayoutMonitor *self);
int      shell_layout_monitor_get_height         (ShellLayoutMonitor *self);
float    shell_layout_monitor_get_geometry_scale (ShellLayoutMonitor *self);
gboolean shell_layout_monitor_get_in_fullscreen  (ShellLayoutMonitor *self);

/**
 * ShellChromeFlags:
 * @SHELL_CHROME_NONE: only the input region follows the actor
 * @SHELL_CHROME_TRACK_FULLSCREEN: hide the actor while a fullscreen window is
 *   on its monitor
 * @SHELL_CHROME_AFFECTS_STRUTS: windows keep clear of the actor if it is along
 *   a monitor edge
 */
typedef enum
{
  SHELL_CHROME_NONE             = 0,
  SHELL_CHROME_TRACK_FULLSCREEN = 1 << 0,
  SHELL_CHROME_AFFECTS_STRUTS   = 1 << 1,
} ShellChromeFlags;

#define SHELL_TYPE_LAYOUT_MANAGER (shell_layout_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellLayoutManager, shell_layout_manager, SHELL, LAYOUT_MANAGER, GObject)

ShellLayoutManager *shell_layout_manager_get_default             (void);
void                shell_layout_manager_start                   (ShellLayoutManager *self);
void                shell_layout_manager_overview_startup_done   (ShellLayoutManager *self);
void                shell_layout_manager_show_overview           (ShellLayoutManager *self);
void                shell_layout_manager_hide_overview           (ShellLayoutManager *self);

GList              *shell_layout_manager_get_monitors            (ShellLayoutManager *self);
int                 shell_layout_manager_get_n_monitors          (ShellLayoutManager *self);
ShellLayoutMonitor *shell_layout_manager_get_monitor             (ShellLayoutManager *self,
                                                                  int                 index);
int                 shell_layout_manager_get_primary_index       (ShellLayoutManager *self);
int                 shell_layout_manager_get_bottom_index        (ShellLayoutManager *self);
int                 shell_layout_manager_get_keyboard_index      (ShellLayoutManager *self);
void                shell_layout_manager_set_keyboard_index      (ShellLayoutManager *self,
                                                                  int                 index);
int                 shell_layout_manager_get_focus_index         (ShellLayoutManager *self);
ShellLayoutMonitor *shell_layout_manager_get_primary_monitor     (ShellLayoutManager *self);
guint               shell_layout_manager_get_n_backgrounds       (ShellLayoutManager *self);
ShellLayoutMonitor *shell_layout_manager_get_bottom_monitor      (ShellLayoutManager *self);
ShellLayoutMonitor *shell_layout_manager_get_keyboard_monitor    (ShellLayoutManager *self);
ShellLayoutMonitor *shell_layout_manager_get_focus_monitor       (ShellLayoutManager *self);
ShellLayoutMonitor *shell_layout_manager_get_current_monitor     (ShellLayoutManager *self);
void                shell_layout_manager_get_work_area_for_monitor (ShellLayoutManager *self,
                                                                    int                 index,
                                                                    MtkRectangle       *area);
int                 shell_layout_manager_find_index_for_actor    (ShellLayoutManager *self,
                                                                  ClutterActor       *actor);
ShellLayoutMonitor *shell_layout_manager_find_monitor_for_actor  (ShellLayoutManager *self,
                                                                  ClutterActor       *actor);
ShellLayoutMonitor *shell_layout_manager_find_monitor_for_point  (ShellLayoutManager *self,
                                                                  float               x,
                                                                  float               y);

ClutterActor       *shell_layout_manager_get_ui_group            (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_overview_group      (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_screen_shield_group (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_panel_box           (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_modal_dialog_group  (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_keyboard_box        (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_screenshot_ui_group (ShellLayoutManager *self);
ClutterActor       *shell_layout_manager_get_dummy_cursor        (ShellLayoutManager *self);
void                shell_layout_manager_set_dummy_cursor_geometry (ShellLayoutManager *self,
                                                                    float               x,
                                                                    float               y,
                                                                    float               width,
                                                                    float               height);

void                shell_layout_manager_add_chrome              (ShellLayoutManager *self,
                                                                  ClutterActor       *actor,
                                                                  ShellChromeFlags    flags);
void                shell_layout_manager_add_top_chrome          (ShellLayoutManager *self,
                                                                  ClutterActor       *actor,
                                                                  ShellChromeFlags    flags);
void                shell_layout_manager_track_chrome            (ShellLayoutManager *self,
                                                                  ClutterActor       *actor);
void                shell_layout_manager_track_chrome_full       (ShellLayoutManager *self,
                                                                  ClutterActor       *actor,
                                                                  ShellChromeFlags    flags);
void                shell_layout_manager_untrack_chrome          (ShellLayoutManager *self,
                                                                  ClutterActor       *actor);
void                shell_layout_manager_remove_chrome           (ShellLayoutManager *self,
                                                                  ClutterActor       *actor);
void                shell_layout_manager_queue_update_regions    (ShellLayoutManager *self);

G_END_DECLS
