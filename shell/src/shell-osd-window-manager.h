/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>
#include <gio/gio.h>

G_BEGIN_DECLS

#define SHELL_TYPE_OSD_WINDOW_MANAGER (shell_osd_window_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellOsdWindowManager, shell_osd_window_manager, SHELL, OSD_WINDOW_MANAGER, GObject)

ShellOsdWindowManager *shell_osd_window_manager_new             (ClutterActor          *ui_group);
ShellOsdWindowManager *shell_osd_window_manager_get_default     (void);

void                   shell_osd_window_manager_show_one        (ShellOsdWindowManager *self,
                                                                 int                    monitor,
                                                                 GIcon                 *icon,
                                                                 const char            *label,
                                                                 double                 level,
                                                                 double                 max_level);
void                   shell_osd_window_manager_show_all        (ShellOsdWindowManager *self,
                                                                 GIcon                 *icon,
                                                                 const char            *label,
                                                                 double                 level,
                                                                 double                 max_level);
void                   shell_osd_window_manager_show_on_monitors (ShellOsdWindowManager *self,
                                                                  GIcon                 *icon,
                                                                  const char            *label,
                                                                  const int             *monitors,
                                                                  const double          *levels,
                                                                  int                    n_monitors);
void                   shell_osd_window_manager_hide_all        (ShellOsdWindowManager *self);

G_END_DECLS
