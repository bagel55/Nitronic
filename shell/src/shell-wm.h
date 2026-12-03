/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */
#pragma once

#include <glib-object.h>
#include <gio/gio.h>
#include <meta/meta-plugin.h>
#include <meta/prefs.h>

#include "shell-action-modes.h"

G_BEGIN_DECLS

/* ShellWM is the compositor plugin's vfuncs (shell-plugin.c) re-emitted as
 * signals, which ShellWindowManager (the window manager proper) handles,
 * and the completed_* calls it answers them with. */
#define SHELL_TYPE_WM (shell_wm_get_type ())
G_DECLARE_FINAL_TYPE (ShellWM, shell_wm, SHELL, WM, GObject)

ShellWM *shell_wm_new                        (MetaPlugin      *plugin);

void     shell_wm_completed_minimize         (ShellWM         *wm,
                                              MetaWindowActor *actor);
void     shell_wm_completed_unminimize       (ShellWM         *wm,
                                              MetaWindowActor *actor);
void     shell_wm_completed_size_change      (ShellWM         *wm,
                                              MetaWindowActor *actor);
void     shell_wm_completed_map              (ShellWM         *wm,
                                              MetaWindowActor *actor);
void     shell_wm_completed_destroy          (ShellWM         *wm,
                                              MetaWindowActor *actor);
void     shell_wm_completed_switch_workspace (ShellWM         *wm);

void     shell_wm_complete_display_change    (ShellWM         *wm,
                                              gboolean         ok);

void            shell_wm_allow_keybinding             (ShellWM             *wm,
                                                       const char          *name,
                                                       guint                modes);
guint           shell_wm_get_allowed_keybinding_modes (ShellWM             *wm,
                                                       const char          *name);
guint           shell_wm_add_keybinding               (ShellWM             *wm,
                                                       const char          *name,
                                                       GSettings           *settings,
                                                       MetaKeyBindingFlags  flags,
                                                       guint                modes,
                                                       MetaKeyHandlerFunc   handler,
                                                       gpointer             user_data,
                                                       GDestroyNotify       free_data);
void            shell_wm_remove_keybinding            (ShellWM             *wm,
                                                       const char          *name);

G_END_DECLS
