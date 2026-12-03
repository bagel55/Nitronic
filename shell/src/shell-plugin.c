/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellPlugin is the shell's way into and out of the compositor:
 * registered with meta_plugin_manager_set_plugin_type(), its vfuncs are
 * called by the compositor at the appropriate time. Each one calls into
 * ShellWindowManager, which runs the effect and reports its completion.
 */
/*
 * Copyright (c) 2008 Red Hat, Inc.
 * Copyright (c) 2008 Intel Corp.
 *
 * Based on plugin skeleton by:
 * Author: Tomas Frydrych <tf@linux.intel.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 */

#include "config.h"

#include <stdlib.h>
#include <string.h>

#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-plugin.h>
#include <meta/util.h>
#include <mtk/mtk.h>

#include "shell-global-private.h"
#include "shell-perf-log.h"
#include "shell-window-manager-private.h"

G_DECLARE_FINAL_TYPE (ShellPlugin, shell_plugin,
                      SHELL, PLUGIN,
                      MetaPlugin)

struct _ShellPlugin
{
  MetaPlugin parent;

  ShellGlobal *global;
};

G_DEFINE_TYPE (ShellPlugin, shell_plugin, META_TYPE_PLUGIN)

static void
shell_plugin_start (MetaPlugin *plugin)
{
  ShellPlugin *shell_plugin = SHELL_PLUGIN (plugin);

  shell_plugin->global = shell_global_get ();
  _shell_global_set_plugin (shell_plugin->global, plugin);
  _shell_window_manager_set_plugin (shell_window_manager_get_default (), plugin);
}

static void
shell_plugin_minimize (MetaPlugin      *plugin,
                       MetaWindowActor *actor)
{
  _shell_window_manager_minimize (shell_window_manager_get_default (), actor);
}

static void
shell_plugin_unminimize (MetaPlugin      *plugin,
                         MetaWindowActor *actor)
{
  _shell_window_manager_unminimize (shell_window_manager_get_default (), actor);
}

static void
shell_plugin_size_changed (MetaPlugin      *plugin,
                           MetaWindowActor *actor)
{
  _shell_window_manager_size_changed (shell_window_manager_get_default (), actor);
}

static void
shell_plugin_size_change (MetaPlugin      *plugin,
                          MetaWindowActor *actor,
                          MetaSizeChange   which_change,
                          MtkRectangle    *old_frame_rect,
                          MtkRectangle    *old_buffer_rect)
{
  _shell_window_manager_size_change (shell_window_manager_get_default (), actor, which_change,
                                     old_frame_rect, old_buffer_rect);
}

static void
shell_plugin_map (MetaPlugin      *plugin,
                  MetaWindowActor *actor)
{
  _shell_window_manager_map (shell_window_manager_get_default (), actor);
}

static void
shell_plugin_destroy (MetaPlugin      *plugin,
                      MetaWindowActor *actor)
{
  _shell_window_manager_destroy (shell_window_manager_get_default (), actor);
}

static void
shell_plugin_switch_workspace (MetaPlugin          *plugin,
                               int                  from,
                               int                  to,
                               MetaMotionDirection  direction)
{
  _shell_window_manager_switch_workspace (shell_window_manager_get_default (), from, to, direction);
}

static void
shell_plugin_kill_window_effects (MetaPlugin      *plugin,
                                  MetaWindowActor *actor)
{
  _shell_window_manager_kill_window_effects (shell_window_manager_get_default (), actor);
}

static void
shell_plugin_kill_switch_workspace (MetaPlugin *plugin)
{
  _shell_window_manager_kill_switch_workspace (shell_window_manager_get_default ());
}

static void
shell_plugin_show_tile_preview (MetaPlugin   *plugin,
                                MetaWindow   *window,
                                MtkRectangle *tile_rect,
                                int           tile_monitor)
{
  _shell_window_manager_show_tile_preview (shell_window_manager_get_default (), window, tile_rect, tile_monitor);
}

static void
shell_plugin_hide_tile_preview (MetaPlugin *plugin)
{
  _shell_window_manager_hide_tile_preview (shell_window_manager_get_default ());
}

static void
shell_plugin_show_window_menu (MetaPlugin         *plugin,
                               MetaWindow         *window,
                               MetaWindowMenuType  menu,
                               int                 x,
                               int                 y)
{
  MtkRectangle rect = { .x = x, .y = y };

  _shell_window_manager_show_window_menu (shell_window_manager_get_default (), window, menu, &rect);
}

static void
shell_plugin_show_window_menu_for_rect (MetaPlugin         *plugin,
                                        MetaWindow         *window,
                                        MetaWindowMenuType  menu,
                                        MtkRectangle       *rect)
{
  _shell_window_manager_show_window_menu (shell_window_manager_get_default (), window, menu, rect);
}

static gboolean
shell_plugin_keybinding_filter (MetaPlugin     *plugin,
                                MetaKeyBinding *binding)
{
  return _shell_window_manager_filter_keybinding (shell_window_manager_get_default (), binding);
}

static void
shell_plugin_confirm_display_change (MetaPlugin *plugin)
{
  _shell_window_manager_confirm_display_change (shell_window_manager_get_default ());
}

static MetaCloseDialog *
shell_plugin_create_close_dialog (MetaPlugin *plugin,
                                  MetaWindow *window)
{
  return _shell_window_manager_create_close_dialog (shell_window_manager_get_default (), window);
}

static MetaInhibitShortcutsDialog *
shell_plugin_create_inhibit_shortcuts_dialog (MetaPlugin *plugin,
                                              MetaWindow *window)
{
  return _shell_window_manager_create_inhibit_shortcuts_dialog (shell_window_manager_get_default (), window);
}

static void
shell_plugin_locate_pointer (MetaPlugin *plugin)
{
  ShellPlugin *shell_plugin = SHELL_PLUGIN (plugin);
  _shell_global_locate_pointer (shell_plugin->global);
}

static void
shell_plugin_class_init (ShellPluginClass *klass)
{
  MetaPluginClass *plugin_class  = META_PLUGIN_CLASS (klass);

  plugin_class->start            = shell_plugin_start;
  plugin_class->map              = shell_plugin_map;
  plugin_class->minimize         = shell_plugin_minimize;
  plugin_class->unminimize       = shell_plugin_unminimize;
  plugin_class->size_changed     = shell_plugin_size_changed;
  plugin_class->size_change      = shell_plugin_size_change;
  plugin_class->destroy          = shell_plugin_destroy;

  plugin_class->switch_workspace = shell_plugin_switch_workspace;

  plugin_class->kill_window_effects   = shell_plugin_kill_window_effects;
  plugin_class->kill_switch_workspace = shell_plugin_kill_switch_workspace;

  plugin_class->show_tile_preview = shell_plugin_show_tile_preview;
  plugin_class->hide_tile_preview = shell_plugin_hide_tile_preview;
  plugin_class->show_window_menu = shell_plugin_show_window_menu;
  plugin_class->show_window_menu_for_rect = shell_plugin_show_window_menu_for_rect;

  plugin_class->keybinding_filter = shell_plugin_keybinding_filter;

  plugin_class->confirm_display_change = shell_plugin_confirm_display_change;

  plugin_class->create_close_dialog = shell_plugin_create_close_dialog;
  plugin_class->create_inhibit_shortcuts_dialog = shell_plugin_create_inhibit_shortcuts_dialog;

  plugin_class->locate_pointer = shell_plugin_locate_pointer;
}

static void
shell_plugin_init (ShellPlugin *shell_plugin)
{
}
