/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>
#include <st/st.h>
#include <meta/keybindings.h>
#include <meta/window.h>
#include <meta/workspace.h>

G_BEGIN_DECLS

/**
 * ShellFrameChangeFlags:
 * @SHELL_FRAME_CHANGE_NONE: a plain move or resize
 * @SHELL_FRAME_CHANGE_SKIP_EFFECT: a step on the way runs the compositor's
 *   own effect (an unmaximize), which is skipped
 */
typedef enum
{
  SHELL_FRAME_CHANGE_NONE = 0,
  SHELL_FRAME_CHANGE_SKIP_EFFECT = 1 << 0,
} ShellFrameChangeFlags;

#define SHELL_TYPE_WINDOW_MANAGER (shell_window_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellWindowManager, shell_window_manager,
                      SHELL, WINDOW_MANAGER, GObject)

ShellWindowManager *shell_window_manager_get_default              (void);
void                shell_window_manager_start                    (ShellWindowManager *self);

void                shell_window_manager_insert_workspace         (ShellWindowManager *self,
                                                                   int                 pos);
void                shell_window_manager_keep_workspace_alive     (ShellWindowManager *self,
                                                                   MetaWorkspace      *workspace,
                                                                   guint               duration);
void                shell_window_manager_block_workspace_updates  (ShellWindowManager *self);
void                shell_window_manager_unblock_workspace_updates (ShellWindowManager *self);
void                shell_window_manager_animate_frame_change     (ShellWindowManager   *self,
                                                                   MetaWindow           *window,
                                                                   const MtkRectangle   *old_frame,
                                                                   const MtkRectangle   *new_frame,
                                                                   ShellFrameChangeFlags flags);
void                shell_window_manager_frame_change_requested   (ShellWindowManager *self,
                                                                   MetaWindow         *window);
void                shell_window_manager_nudge                    (ShellWindowManager *self,
                                                                   MetaWindow         *window,
                                                                   int                 dx,
                                                                   int                 dy);
void                shell_window_manager_skip_next_effect         (ShellWindowManager *self,
                                                                   ClutterActor       *actor);
void                shell_window_manager_action_move_workspace    (ShellWindowManager *self,
                                                                   MetaWorkspace      *workspace);
void                shell_window_manager_action_move_window       (ShellWindowManager *self,
                                                                   MetaWindow         *window,
                                                                   MetaWorkspace      *workspace);
gboolean            shell_window_manager_handle_workspace_scroll  (ShellWindowManager *self,
                                                                   const ClutterEvent *event);
StAdjustment       *shell_window_manager_create_workspaces_adjustment (ShellWindowManager *self,
                                                                       ClutterActor       *actor);

void                shell_window_manager_allow_keybinding         (ShellWindowManager *self,
                                                                   const char         *name,
                                                                   guint               modes);
guint               shell_window_manager_get_allowed_keybinding_modes (ShellWindowManager *self,
                                                                       const char         *name);
guint               shell_window_manager_add_keybinding           (ShellWindowManager  *self,
                                                                   const char          *name,
                                                                   GSettings           *settings,
                                                                   MetaKeyBindingFlags  flags,
                                                                   guint                modes,
                                                                   MetaKeyHandlerFunc   handler,
                                                                   gpointer             user_data,
                                                                   GDestroyNotify       free_data);
void                shell_window_manager_remove_keybinding        (ShellWindowManager *self,
                                                                   const char         *name);

G_END_DECLS
