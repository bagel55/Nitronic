/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <meta/window.h>
#include <st/st.h>

#include "shell-swipe-tracker.h"

G_BEGIN_DECLS

/**
 * ShellControlsState:
 * @SHELL_CONTROLS_STATE_HIDDEN: the overview is hidden
 * @SHELL_CONTROLS_STATE_WINDOW_PICKER: the window picker
 * @SHELL_CONTROLS_STATE_APP_GRID: the app grid
 *
 * The overview states, the values of the #ShellOverviewAdjustment.
 */
typedef enum
{
  SHELL_CONTROLS_STATE_HIDDEN,
  SHELL_CONTROLS_STATE_WINDOW_PICKER,
  SHELL_CONTROLS_STATE_APP_GRID,
} ShellControlsState;

#define SHELL_OVERVIEW_ANIMATION_TIME 250
#define SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME 250

/* The adjustment moving between the overview states */
#define SHELL_TYPE_OVERVIEW_ADJUSTMENT (shell_overview_adjustment_get_type ())
G_DECLARE_FINAL_TYPE (ShellOverviewAdjustment, shell_overview_adjustment,
                      SHELL, OVERVIEW_ADJUSTMENT, StAdjustment)

ShellOverviewAdjustment *shell_overview_adjustment_new (ClutterActor *actor);
gboolean shell_overview_adjustment_get_gesture_in_progress (ShellOverviewAdjustment *self);
void     shell_overview_adjustment_set_gesture_in_progress (ShellOverviewAdjustment *self,
                                                            gboolean                 in_progress);
gboolean shell_overview_adjustment_get_state_transition_params (ShellOverviewAdjustment *self,
                                                                double                  *current_state,
                                                                int                     *initial_state,
                                                                int                     *final_state,
                                                                double                  *progress);

/* What the overview shows: search, window picker, app grid and dash */
#define SHELL_TYPE_OVERVIEW_CONTROLS (shell_overview_controls_get_type ())
G_DECLARE_FINAL_TYPE (ShellOverviewControls, shell_overview_controls,
                      SHELL, OVERVIEW_CONTROLS, StWidget)

ShellOverviewControls *shell_overview_controls_new (void);

void             shell_overview_controls_prepare_to_enter_overview (ShellOverviewControls *self);
void             shell_overview_controls_prepare_to_leave_overview (ShellOverviewControls *self);
void             shell_overview_controls_animate_to_overview   (ShellOverviewControls *self,
                                                                ShellControlsState     state);
void             shell_overview_controls_animate_from_overview (ShellOverviewControls *self);
void             shell_overview_controls_run_startup_animation (ShellOverviewControls *self);
void             shell_overview_controls_gesture_begin         (ShellOverviewControls *self,
                                                                ShellSwipeTracker     *tracker);
void             shell_overview_controls_gesture_progress      (ShellOverviewControls *self,
                                                                double                 progress);
void             shell_overview_controls_gesture_end           (ShellOverviewControls *self,
                                                                double                 target,
                                                                guint                  duration);
ClutterActorBox *shell_overview_controls_get_workspaces_box_for_state (ShellOverviewControls *self,
                                                                       ShellControlsState     state);
void             shell_overview_controls_focus_search          (ShellOverviewControls *self);
void             shell_overview_controls_select_app            (ShellOverviewControls *self,
                                                                const char            *app_id);
int              shell_overview_controls_get_dash_icon_size    (ShellOverviewControls *self);
StWidget        *shell_overview_controls_get_dash              (ShellOverviewControls *self);

/* The overview */
#define SHELL_TYPE_OVERVIEW (shell_overview_get_type ())
G_DECLARE_FINAL_TYPE (ShellOverview, shell_overview, SHELL, OVERVIEW, GObject)

ShellOverview *shell_overview_get_default (void);
void           shell_overview_setup       (ShellOverview *self);

ShellOverviewControls   *shell_overview_get_controls         (ShellOverview *self);

gboolean shell_overview_get_visible               (ShellOverview *self);
gboolean shell_overview_get_visible_target        (ShellOverview *self);
gboolean shell_overview_get_animation_in_progress (ShellOverview *self);
gboolean shell_overview_get_closing               (ShellOverview *self);
gboolean shell_overview_get_is_dummy              (ShellOverview *self);

void     shell_overview_show       (ShellOverview      *self);
void     shell_overview_show_state (ShellOverview      *self,
                                    ShellControlsState  state);
void     shell_overview_hide       (ShellOverview      *self);
void     shell_overview_toggle     (ShellOverview      *self);
void     shell_overview_show_apps  (ShellOverview      *self);
void     shell_overview_select_app (ShellOverview      *self,
                                    const char         *app_id);
void     shell_overview_focus_search (ShellOverview    *self);
gboolean shell_overview_should_toggle_by_corner_or_button (ShellOverview *self);

void     shell_overview_transition_done (ShellOverview *self);
void     shell_overview_startup_animation_done (ShellOverview *self);

void     shell_overview_run_startup_animation        (ShellOverview       *self,
                                                      GCancellable        *cancellable,
                                                      GAsyncReadyCallback  callback,
                                                      gpointer             user_data);
gboolean shell_overview_run_startup_animation_finish (ShellOverview       *self,
                                                      GAsyncResult        *result,
                                                      GError             **error);

void shell_overview_begin_item_drag     (ShellOverview *self,
                                         GObject       *source);
void shell_overview_cancelled_item_drag (ShellOverview *self,
                                         GObject       *source);
void shell_overview_end_item_drag       (ShellOverview *self,
                                         GObject       *source);
void shell_overview_begin_window_drag     (ShellOverview *self,
                                           MetaWindow    *window);
void shell_overview_cancelled_window_drag (ShellOverview *self,
                                           MetaWindow    *window);
void shell_overview_end_window_drag       (ShellOverview *self,
                                           MetaWindow    *window);

void shell_overview_activate_window (ShellOverview *self,
                                     MetaWindow    *window,
                                     guint32        time,
                                     int            workspace_index);

void shell_move_window_to_monitor_and_workspace (MetaWindow *window,
                                                 int         monitor_index,
                                                 int         workspace_index,
                                                 gboolean    append);

G_END_DECLS
