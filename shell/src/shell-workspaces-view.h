/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-overview.h"

G_BEGIN_DECLS

/**
 * ShellFitMode:
 * @SHELL_FIT_MODE_SINGLE: one workspace fills the view
 * @SHELL_FIT_MODE_ALL: all workspaces fit in the view
 */
typedef enum
{
  SHELL_FIT_MODE_SINGLE,
  SHELL_FIT_MODE_ALL,
} ShellFitMode;

/* The workspaces of every monitor in the overview */
#define SHELL_TYPE_WORKSPACES_DISPLAY (shell_workspaces_display_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspacesDisplay, shell_workspaces_display,
                      SHELL, WORKSPACES_DISPLAY, StWidget)

ShellWorkspacesDisplay *shell_workspaces_display_new (ShellOverviewControls   *controls,
                                                      StAdjustment            *scroll_adjustment,
                                                      ShellOverviewAdjustment *overview_adjustment);

StAdjustment *shell_workspaces_display_get_fit_mode_adjustment (ShellWorkspacesDisplay *self);
void          shell_workspaces_display_set_primary_workspace_visible (ShellWorkspacesDisplay *self,
                                                                      gboolean                visible);
void          shell_workspaces_display_prepare_to_enter_overview (ShellWorkspacesDisplay *self);
void          shell_workspaces_display_prepare_to_leave_overview (ShellWorkspacesDisplay *self);
gboolean      shell_workspaces_display_active_workspace_has_maximized_windows (ShellWorkspacesDisplay *self);

G_END_DECLS
