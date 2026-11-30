/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <meta/workspace.h>
#include <st/st.h>

#include "shell-overview.h"

G_BEGIN_DECLS

/* Lays out the window previews of a workspace, between where the windows
 * are on screen (state 0) and the window picker grid (state 1) */
#define SHELL_TYPE_WORKSPACE_LAYOUT (shell_workspace_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspaceLayout, shell_workspace_layout,
                      SHELL, WORKSPACE_LAYOUT, ClutterLayoutManager)

StAdjustment *shell_workspace_layout_get_state_adjustment (ShellWorkspaceLayout *self);

/* One workspace on one monitor in the window picker */
#define SHELL_TYPE_WORKSPACE (shell_workspace_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspace, shell_workspace, SHELL, WORKSPACE, StWidget)

ShellWorkspace *shell_workspace_new (MetaWorkspace           *meta_workspace,
                                     int                      monitor_index,
                                     ShellOverviewAdjustment *overview_adjustment);

MetaWorkspace *shell_workspace_get_meta_workspace       (ShellWorkspace *self);
int            shell_workspace_get_monitor_index        (ShellWorkspace *self);
StAdjustment  *shell_workspace_get_state_adjustment     (ShellWorkspace *self);
gboolean       shell_workspace_has_maximized_windows    (ShellWorkspace *self);
gboolean       shell_workspace_is_empty                 (ShellWorkspace *self);
void           shell_workspace_prepare_to_leave_overview (ShellWorkspace *self);
void           shell_workspace_sync_stacking            (ShellWorkspace *self,
                                                         GHashTable     *stack_indices);

G_END_DECLS
