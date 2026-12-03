/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <meta/meta-close-dialog.h>
#include <meta/meta-inhibit-shortcuts-dialog.h>
#include <meta/meta-plugin.h>

#include "shell-window-manager.h"

G_BEGIN_DECLS

/* What the compositor plugin (shell-plugin.c) calls into */

void     _shell_window_manager_set_plugin              (ShellWindowManager  *self,
                                                        MetaPlugin          *plugin);
void     _shell_window_manager_minimize                (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor);
void     _shell_window_manager_unminimize              (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor);
void     _shell_window_manager_size_change             (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor,
                                                        MetaSizeChange       which_change,
                                                        MtkRectangle        *old_frame_rect,
                                                        MtkRectangle        *old_buffer_rect);
void     _shell_window_manager_size_changed            (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor);
void     _shell_window_manager_map                     (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor);
void     _shell_window_manager_destroy                 (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor);
void     _shell_window_manager_switch_workspace        (ShellWindowManager  *self,
                                                        int                  from,
                                                        int                  to,
                                                        MetaMotionDirection  direction);
void     _shell_window_manager_kill_window_effects     (ShellWindowManager  *self,
                                                        MetaWindowActor     *actor);
void     _shell_window_manager_kill_switch_workspace   (ShellWindowManager  *self);
void     _shell_window_manager_show_tile_preview       (ShellWindowManager  *self,
                                                        MetaWindow          *window,
                                                        MtkRectangle        *tile_rect,
                                                        int                  tile_monitor);
void     _shell_window_manager_hide_tile_preview       (ShellWindowManager  *self);
void     _shell_window_manager_show_window_menu        (ShellWindowManager  *self,
                                                        MetaWindow          *window,
                                                        MetaWindowMenuType   menu,
                                                        MtkRectangle        *rect);
gboolean _shell_window_manager_filter_keybinding       (ShellWindowManager  *self,
                                                        MetaKeyBinding      *binding);
void     _shell_window_manager_confirm_display_change  (ShellWindowManager  *self);
void     _shell_window_manager_complete_display_change (ShellWindowManager  *self,
                                                        gboolean             ok);

MetaCloseDialog            *_shell_window_manager_create_close_dialog             (ShellWindowManager *self,
                                                                                   MetaWindow         *window);
MetaInhibitShortcutsDialog *_shell_window_manager_create_inhibit_shortcuts_dialog (ShellWindowManager *self,
                                                                                   MetaWindow         *window);

G_END_DECLS
