/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The workspaces in the overview: on the primary monitor a row of them,
 * scrolled to the active one or all fitted in; on other monitors their
 * own workspaces and thumbnails, or only their windows when workspaces
 * are on the primary monitor only. Replaces js/ui/workspacesView.js.
 */

#include "config.h"

#include <math.h>
#include <meta/display.h>
#include <meta/meta-workspace-manager.h>
#include <meta/workspace.h>

#include "shell-action-modes.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-monitor-constraint.h"
#include "shell-overview.h"
#include "shell-swipe-tracker.h"
#include "shell-window-manager.h"
#include "shell-workspace.h"
#include "shell-workspace-thumbnail.h"
#include "shell-workspaces-view.h"
#include "shell-util.h"
#include "shell-schemas.h"

#define WORKSPACE_SWITCH_TIME 250

#define WORKSPACE_MIN_SPACING 24
#define WORKSPACE_MAX_SPACING 80

#define WORKSPACE_INACTIVE_SCALE 0.94

#define SECONDARY_WORKSPACE_SCALE 0.80

static gboolean
layout_is_vertical (void)
{
  int rows;

  g_object_get (shell_global_get_workspace_manager (shell_global_get ()), "layout-rows", &rows, NULL);
  return rows == -1;
}

/* ShellWorkspacesView: the workspaces of one monitor */

#define SHELL_TYPE_WORKSPACES_VIEW (shell_workspaces_view_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspacesView, shell_workspaces_view, SHELL, WORKSPACES_VIEW, StWidget)

struct _ShellWorkspacesView
{
  StWidget parent_instance;

  /* Only the windows of a monitor without workspaces */
  gboolean extra;

  int monitor_index;
  ShellOverviewControls *controls;   /* weak */
  StAdjustment *scroll_adjustment;
  StAdjustment *fit_mode_adjustment;
  ShellOverviewAdjustment *overview_adjustment;

  gboolean animating;       /* easing */
  gboolean gesture_active;  /* touch(pad) gestures */
  gboolean untracked;       /* kept while the overview is hidden */

  GPtrArray *workspaces;    /* ShellWorkspace */
};

G_DEFINE_FINAL_TYPE (ShellWorkspacesView, shell_workspaces_view, ST_TYPE_WIDGET)

static void
view_get_preferred_size (ClutterActor *actor, float for_size, float *min, float *nat)
{
  if (min)
    *min = 0;
  if (nat)
    *nat = 0;
}

static ShellWorkspace *
view_workspace (ShellWorkspacesView *self, guint i)
{
  return g_ptr_array_index (self->workspaces, i);
}

static double
workspace_mode_for_state (int state)
{
  return state == SHELL_CONTROLS_STATE_WINDOW_PICKER ? 1 : 0;
}

static void
update_workspaces_state (ShellWorkspacesView *self)
{
  double fit_mode = st_adjustment_get_value (self->fit_mode_adjustment);
  double scroll = st_adjustment_get_value (self->scroll_adjustment);
  int initial, final;
  double progress, mode;

  shell_overview_adjustment_get_state_transition_params (self->overview_adjustment,
                                                         NULL, &initial, &final, &progress);
  mode = (1 - fit_mode) * shell_util_lerp (workspace_mode_for_state (initial),
                                workspace_mode_for_state (final), progress);

  /* Fade and scale inactive workspaces */
  for (guint i = 0; i < self->workspaces->len; i++)
    {
      ShellWorkspace *w = view_workspace (self, i);
      double distance = fabs (scroll - i);
      double scale = shell_util_lerp (WORKSPACE_INACTIVE_SCALE, 1, 1 - CLAMP (distance, 0, 1));

      st_adjustment_set_value (shell_workspace_get_state_adjustment (w), mode);
      clutter_actor_set_scale (CLUTTER_ACTOR (w), scale, scale);
    }
}

static void
update_workspace_mode (ShellWorkspacesView *self)
{
  if (self->extra)
    {
      double state = st_adjustment_get_value (ST_ADJUSTMENT (self->overview_adjustment));

      if (self->workspaces->len)
        st_adjustment_set_value (shell_workspace_get_state_adjustment (view_workspace (self, 0)),
                                 CLAMP (state, SHELL_CONTROLS_STATE_HIDDEN,
                                        SHELL_CONTROLS_STATE_WINDOW_PICKER));
      return;
    }

  update_workspaces_state (self);
}

static void
update_visibility (ShellWorkspacesView *self)
{
  int active = meta_workspace_manager_get_active_workspace_index (shell_global_get_workspace_manager (shell_global_get ()));
  gboolean single = st_adjustment_get_value (self->fit_mode_adjustment) == SHELL_FIT_MODE_SINGLE;

  for (guint w = 0; w < self->workspaces->len; w++)
    {
      ClutterActor *workspace = CLUTTER_ACTOR (view_workspace (self, w));

      if (self->animating || self->gesture_active || !single)
        clutter_actor_show (workspace);
      else
        shell_actor_set_visible (workspace, ABS ((int) w - active) <= 1);
    }
}

static ShellWorkspace *
view_get_active_workspace (ShellWorkspacesView *self)
{
  int active;

  if (self->extra)
    return self->workspaces->len ? view_workspace (self, 0) : NULL;

  active = meta_workspace_manager_get_active_workspace_index (shell_global_get_workspace_manager (shell_global_get ()));
  return active >= 0 && (guint) active < self->workspaces->len ? view_workspace (self, active) : NULL;
}

static void
raise_active_workspace (ShellWorkspacesView *self)
{
  ShellWorkspace *active = view_get_active_workspace (self);

  if (active)
    clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (self), CLUTTER_ACTOR (active), NULL);
}

static void
scrolled_to_active (StAdjustment *adjustment, gboolean finished, gpointer data)
{
  ShellWorkspacesView *self = data;

  if (finished)
    {
      self->animating = FALSE;
      update_visibility (self);
    }
  g_object_unref (self);
}

static void
scroll_to_active (ShellWorkspacesView *self)
{
  int active = meta_workspace_manager_get_active_workspace_index (shell_global_get_workspace_manager (shell_global_get ()));

  self->animating = TRUE;
  update_visibility (self);

  st_adjustment_remove_transition (self->scroll_adjustment, "value");
  shell_ease_adjustment_full (self->scroll_adjustment, active, WORKSPACE_SWITCH_TIME,
                              CLUTTER_EASE_OUT_CUBIC, scrolled_to_active, g_object_ref (self));
}

static void
update_workspaces (ShellWorkspacesView *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  int n = meta_workspace_manager_get_n_workspaces (wsm);

  for (int j = 0; j < n; j++)
    {
      MetaWorkspace *meta_workspace = meta_workspace_manager_get_workspace_by_index (wsm, j);

      if ((guint) j >= self->workspaces->len)
        {
          /* Added */
          ShellWorkspace *workspace = shell_workspace_new (meta_workspace, self->monitor_index,
                                                           self->overview_adjustment);

          clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (workspace));
          g_ptr_array_add (self->workspaces, workspace);
        }
      else if (shell_workspace_get_meta_workspace (view_workspace (self, j)) != meta_workspace)
        {
          /* Removed */
          clutter_actor_destroy (CLUTTER_ACTOR (view_workspace (self, j)));
          g_ptr_array_remove_index (self->workspaces, j);
        }
    }

  for (int j = self->workspaces->len - 1; j >= n; j--)
    {
      clutter_actor_destroy (CLUTTER_ACTOR (view_workspace (self, j)));
      g_ptr_array_remove_index (self->workspaces, j);
    }

  update_workspaces_state (self);
  update_visibility (self);
  raise_active_workspace (self);
}

static int
compare_workspace_index (gconstpointer a, gconstpointer b)
{
  return meta_workspace_index (shell_workspace_get_meta_workspace (*(ShellWorkspace **) a)) -
         meta_workspace_index (shell_workspace_get_meta_workspace (*(ShellWorkspace **) b));
}

static void
workspaces_reordered (ShellWorkspacesView *self)
{
  g_ptr_array_sort (self->workspaces, compare_workspace_index);
  for (guint i = 0; i < self->workspaces->len; i++)
    clutter_actor_set_child_at_index (CLUTTER_ACTOR (self), CLUTTER_ACTOR (view_workspace (self, i)), i);
}

static void
active_workspace_changed (ShellWorkspacesView *self)
{
  scroll_to_active (self);
  raise_active_workspace (self);
}

/* Follow the scroll adjustment, and switch the active workspace */
static void
scroll_adjustment_changed (ShellWorkspacesView *self)
{
  StAdjustment *adj = self->scroll_adjustment;
  gboolean allow_switch;
  int active, current;

  if (!clutter_actor_has_allocation (CLUTTER_ACTOR (self)))
    return;

  allow_switch = !st_adjustment_get_transition (adj, "value") && !self->gesture_active;
  active = meta_workspace_manager_get_active_workspace_index (shell_global_get_workspace_manager (shell_global_get ()));
  current = (int) round (st_adjustment_get_value (adj));

  if (allow_switch && active != current && self->workspaces->len > 0)
    {
      /* The current workspace was destroyed (on the last, empty one after
       * moving its windows away through the thumbnails): stay on the
       * last workspace */
      if ((guint) current >= self->workspaces->len)
        current = self->workspaces->len - 1;

      meta_workspace_activate (shell_workspace_get_meta_workspace (view_workspace (self, current)),
                               shell_global_get_current_time (shell_global_get ()));
    }

  update_workspaces_state (self);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
on_fit_mode_changed (ShellWorkspacesView *self)
{
  update_visibility (self);
  update_workspaces_state (self);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
first_fit_all_box (ShellWorkspacesView *self, const ClutterActorBox *box, float spacing,
                   gboolean vertical, ClutterActorBox *out)
{
  int n = meta_workspace_manager_get_n_workspaces (shell_global_get_workspace_manager (shell_global_get ()));
  ClutterActor *workspace = CLUTTER_ACTOR (view_workspace (self, 0));
  float width = clutter_actor_box_get_width (box), height = clutter_actor_box_get_height (box);
  float x1 = box->x1, y1 = box->y1;

  /* The spacing is also before the first and after the last workspace, so
   * they do not touch the edges */
  if (vertical)
    {
      float available = height - spacing * (n + 1);
      float ws_height = available / n, ws_width;

      clutter_actor_get_preferred_width (workspace, ws_height, NULL, &ws_width);

      y1 = spacing;
      if (ws_width > width)
        {
          clutter_actor_get_preferred_height (workspace, width, NULL, &ws_height);
          y1 += MAX ((available - ws_height * n) / 2, 0);
        }

      clutter_actor_box_init (out, x1, y1, x1 + width, y1 + ws_height);
    }
  else
    {
      float available = width - spacing * (n + 1);
      float ws_width = available / n, ws_height;

      clutter_actor_get_preferred_height (workspace, ws_width, NULL, &ws_height);

      x1 = spacing;
      if (ws_height > height)
        {
          clutter_actor_get_preferred_width (workspace, height, NULL, &ws_width);
          x1 += MAX ((available - ws_width * n) / 2, 0);
        }

      clutter_actor_box_init (out, x1, y1, x1 + ws_width, y1 + height);
    }
}

static void
first_fit_single_box (ShellWorkspacesView *self, const ClutterActorBox *box, float spacing,
                      gboolean vertical, ClutterActorBox *out)
{
  ClutterActor *workspace = CLUTTER_ACTOR (view_workspace (self, 0));
  float width = clutter_actor_box_get_width (box), height = clutter_actor_box_get_height (box);
  gboolean rtl = shell_util_is_rtl (CLUTTER_ACTOR (self));
  StAdjustment *adj = self->scroll_adjustment;
  double upper, value = st_adjustment_get_value (adj);
  double current;
  float x1 = box->x1, y1 = box->y1;

  g_object_get (adj, "upper", &upper, NULL);
  current = vertical || !rtl ? value : upper - value - 1;

  /* Single fit mode implies centered too */
  if (vertical)
    {
      float ws_height;

      clutter_actor_get_preferred_height (workspace, width, NULL, &ws_height);
      y1 += (height - ws_height) / 2;
      y1 -= current * (ws_height + spacing);
      clutter_actor_box_init (out, x1, y1, x1 + width, y1 + ws_height);
    }
  else
    {
      float ws_width;

      clutter_actor_get_preferred_width (workspace, height, NULL, &ws_width);
      x1 += (width - ws_width) / 2;
      x1 -= current * (ws_width + spacing);
      clutter_actor_box_init (out, x1, y1, x1 + ws_width, y1 + height);
    }
}

static float
get_spacing (ShellWorkspacesView *self, const ClutterActorBox *box, double fit_mode, gboolean vertical)
{
  ClutterActor *workspace = CLUTTER_ACTOR (view_workspace (self, 0));
  float width = clutter_actor_box_get_width (box), height = clutter_actor_box_get_height (box);
  float available, ws_size, spacing;
  int sf = shell_global_get_scale_factor (shell_global_get ());

  if (vertical)
    {
      clutter_actor_get_preferred_height (workspace, width, NULL, &ws_size);
      available = (height - ws_size) / 2;
    }
  else
    {
      clutter_actor_get_preferred_width (workspace, height, NULL, &ws_size);
      available = (width - ws_size) / 2;
    }

  spacing = (available - ws_size * 0.4) * (1 - fit_mode);
  return CLAMP (spacing, WORKSPACE_MIN_SPACING * sf, WORKSPACE_MAX_SPACING * sf);
}

static ShellFitMode
fit_mode_for_state (int state)
{
  return state == SHELL_CONTROLS_STATE_APP_GRID ? SHELL_FIT_MODE_ALL : SHELL_FIT_MODE_SINGLE;
}

static void
get_initial_boxes (ShellWorkspacesView *self, const ClutterActorBox *box,
                   ClutterActorBox *fit_single, ClutterActorBox *fit_all)
{
  int initial, final;
  gboolean transitioning;
  gboolean is_primary = shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()) == self->monitor_index;

  clutter_actor_box_init (fit_single, 0, 0, clutter_actor_box_get_width (box), clutter_actor_box_get_height (box));
  *fit_all = *fit_single;

  transitioning = shell_overview_adjustment_get_state_transition_params (self->overview_adjustment,
                                                                         NULL, &initial, &final, NULL);

  /* Relative boxes only for transitions between different fit modes */
  if (is_primary && transitioning && self->controls &&
      fit_mode_for_state (initial) != fit_mode_for_state (final))
    {
      g_autoptr (ClutterActorBox) initial_box =
        shell_overview_controls_get_workspaces_box_for_state (self->controls, initial);
      g_autoptr (ClutterActorBox) final_box =
        shell_overview_controls_get_workspaces_box_for_state (self->controls, final);
      ClutterActor *parent = clutter_actor_get_parent (CLUTTER_ACTOR (self));
      ClutterActorBox parent_box = { 0, };

      /* The boxes are relative to the controls: transform them */
      if (parent)
        clutter_actor_get_allocation_box (parent, &parent_box);
      clutter_actor_box_set_origin (initial_box, initial_box->x1 - parent_box.x1, initial_box->y1 - parent_box.y1);
      clutter_actor_box_set_origin (final_box, final_box->x1 - parent_box.x1, final_box->y1 - parent_box.y1);

      if (fit_mode_for_state (initial) == SHELL_FIT_MODE_SINGLE)
        {
          *fit_single = *initial_box;
          *fit_all = *final_box;
        }
      else
        {
          *fit_all = *initial_box;
          *fit_single = *final_box;
        }
    }
}

static void
shell_workspaces_view_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellWorkspacesView *self = SHELL_WORKSPACES_VIEW (actor);
  gboolean vertical, rtl;
  double fit_mode;
  ClutterActorBox fit_single, fit_all;
  float single_spacing, all_spacing;
  float single_x1, single_y1, single_width, single_height;
  float all_x1, all_y1, all_width, all_height;

  clutter_actor_set_allocation (actor, box);

  if (self->workspaces->len == 0)
    return;

  if (self->extra)
    {
      ClutterActor *workspace = CLUTTER_ACTOR (view_workspace (self, 0));
      float width = clutter_actor_box_get_width (box), height = clutter_actor_box_get_height (box);
      float child_width;
      ClutterActorBox child_box;

      clutter_actor_get_preferred_width (workspace, height, NULL, &child_width);
      child_box.x1 = roundf ((width - child_width) / 2);
      child_box.y1 = 0;
      child_box.x2 = child_box.x1 + child_width;
      child_box.y2 = height;
      clutter_actor_allocate (workspace, &child_box);
      return;
    }

  vertical = layout_is_vertical ();
  rtl = shell_util_is_rtl (actor);
  fit_mode = st_adjustment_get_value (self->fit_mode_adjustment);

  get_initial_boxes (self, box, &fit_single, &fit_all);
  single_spacing = get_spacing (self, &fit_single, SHELL_FIT_MODE_SINGLE, vertical);
  first_fit_single_box (self, &fit_single, single_spacing, vertical, &fit_single);
  all_spacing = get_spacing (self, &fit_all, SHELL_FIT_MODE_ALL, vertical);
  first_fit_all_box (self, &fit_all, all_spacing, vertical, &fit_all);

  clutter_actor_box_get_origin (&fit_single, &single_x1, &single_y1);
  clutter_actor_box_get_size (&fit_single, &single_width, &single_height);
  clutter_actor_box_get_origin (&fit_all, &all_x1, &all_y1);
  clutter_actor_box_get_size (&fit_all, &all_width, &all_height);

  /* Right to left: the last workspace comes first */
  for (guint n = 0; n < self->workspaces->len; n++)
    {
      guint i = rtl ? self->workspaces->len - 1 - n : n;
      ClutterActor *child = CLUTTER_ACTOR (view_workspace (self, i));
      ClutterActorBox child_box;

      if (fit_mode == SHELL_FIT_MODE_SINGLE)
        child_box = fit_single;
      else if (fit_mode == SHELL_FIT_MODE_ALL)
        child_box = fit_all;
      else
        clutter_actor_box_interpolate (&fit_single, &fit_all, fit_mode, &child_box);

      clutter_actor_allocate_align_fill (child, &child_box, 0.5, 0.5, FALSE, FALSE);

      if (vertical)
        {
          clutter_actor_box_set_origin (&fit_single, single_x1, fit_single.y1 + single_height + single_spacing);
          clutter_actor_box_set_origin (&fit_all, all_x1, fit_all.y1 + all_height + all_spacing);
        }
      else
        {
          clutter_actor_box_set_origin (&fit_single, fit_single.x1 + single_width + single_spacing, single_y1);
          clutter_actor_box_set_origin (&fit_all, fit_all.x1 + all_width + all_spacing, all_y1);
        }
    }
}

static void
shell_workspaces_view_dispose (GObject *object)
{
  ShellWorkspacesView *self = SHELL_WORKSPACES_VIEW (object);

  g_clear_pointer (&self->workspaces, g_ptr_array_unref);
  g_clear_object (&self->scroll_adjustment);
  g_clear_object (&self->fit_mode_adjustment);
  g_clear_object (&self->overview_adjustment);
  g_clear_weak_pointer (&self->controls);

  G_OBJECT_CLASS (shell_workspaces_view_parent_class)->dispose (object);
}

static void
shell_workspaces_view_destroy (ClutterActor *actor)
{
  ShellWorkspacesView *self = SHELL_WORKSPACES_VIEW (actor);

  if (self->workspaces)
    g_ptr_array_set_size (self->workspaces, 0);

  /* A reference held elsewhere may keep us alive past destruction */
  if (self->overview_adjustment)
    g_signal_handlers_disconnect_by_data (self->overview_adjustment, self);
  if (self->fit_mode_adjustment)
    g_signal_handlers_disconnect_by_data (self->fit_mode_adjustment, self);
  if (self->scroll_adjustment)
    g_signal_handlers_disconnect_by_data (self->scroll_adjustment, self);
  g_signal_handlers_disconnect_by_data (shell_global_get_workspace_manager (shell_global_get ()), self);
  g_signal_handlers_disconnect_by_data (shell_window_manager_get_default (), self);

  CLUTTER_ACTOR_CLASS (shell_workspaces_view_parent_class)->destroy (actor);
}

static void
shell_workspaces_view_class_init (ShellWorkspacesViewClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->dispose = shell_workspaces_view_dispose;
  actor_class->destroy = shell_workspaces_view_destroy;
  actor_class->allocate = shell_workspaces_view_allocate;
  actor_class->get_preferred_width = view_get_preferred_size;
  actor_class->get_preferred_height = view_get_preferred_size;
}

static void
shell_workspaces_view_init (ShellWorkspacesView *self)
{
  self->workspaces = g_ptr_array_new ();
}

static ShellWorkspacesView *
shell_workspaces_view_new (gboolean                 extra,
                           int                      monitor_index,
                           ShellOverviewControls   *controls,
                           StAdjustment            *scroll_adjustment,
                           StAdjustment            *fit_mode_adjustment,
                           ShellOverviewAdjustment *overview_adjustment)
{
  ShellWorkspacesView *self = g_object_new (SHELL_TYPE_WORKSPACES_VIEW,
                                            "style-class", "workspaces-view",
                                            "x-expand", TRUE,
                                            "y-expand", TRUE,
                                            "reactive", TRUE,
                                            NULL);
  ShellGlobal *global = shell_global_get ();

  st_focus_manager_add_group (st_focus_manager_get_for_stage (shell_global_get_stage (global)),
                              ST_WIDGET (self));

  self->extra = extra;
  self->monitor_index = monitor_index;
  self->overview_adjustment = g_object_ref (overview_adjustment);
  g_signal_connect_object (overview_adjustment, "notify::value",
                           G_CALLBACK (update_workspace_mode), self, G_CONNECT_SWAPPED);

  if (extra)
    {
      ShellWorkspace *workspace = shell_workspace_new (NULL, monitor_index, overview_adjustment);

      clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (workspace));
      g_ptr_array_add (self->workspaces, workspace);
      return self;
    }

  g_set_weak_pointer (&self->controls, controls);
  self->fit_mode_adjustment = g_object_ref (fit_mode_adjustment);
  g_signal_connect_object (fit_mode_adjustment, "notify::value",
                           G_CALLBACK (on_fit_mode_changed), self, G_CONNECT_SWAPPED);

  self->scroll_adjustment = g_object_ref (scroll_adjustment);
  g_signal_connect_object (scroll_adjustment, "notify::value",
                           G_CALLBACK (scroll_adjustment_changed), self, G_CONNECT_SWAPPED);

  update_workspaces (self);
  g_signal_connect_object (shell_global_get_workspace_manager (shell_global_get ()), "notify::n-workspaces",
                           G_CALLBACK (update_workspaces), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_workspace_manager (shell_global_get ()), "workspaces-reordered",
                           G_CALLBACK (workspaces_reordered), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (shell_window_manager_get_default (), "switch-workspace",
                           G_CALLBACK (active_workspace_changed), self, G_CONNECT_SWAPPED);

  return self;
}

static void
view_prepare_to_leave_overview (ShellWorkspacesView *self)
{
  for (guint w = 0; w < self->workspaces->len; w++)
    shell_workspace_prepare_to_leave_overview (view_workspace (self, w));
}

static void
block_view_signals (ShellWorkspacesView *self,
                    gboolean             block)
{
  gpointer instances[] = {
    self->overview_adjustment,
    self->fit_mode_adjustment,
    self->scroll_adjustment,
    shell_global_get_workspace_manager (shell_global_get ()),
    shell_window_manager_get_default (),
  };

  for (guint i = 0; i < G_N_ELEMENTS (instances); i++)
    {
      if (!instances[i])
        continue;
      if (block)
        g_signal_handlers_block_matched (instances[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
      else
        g_signal_handlers_unblock_matched (instances[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
    }
}

/* Whether the workspaces are the manager's, in its order */
static gboolean
workspaces_current (ShellWorkspacesView *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());

  if (self->workspaces->len != (guint) meta_workspace_manager_get_n_workspaces (wsm))
    return FALSE;
  for (guint w = 0; w < self->workspaces->len; w++)
    {
      if (shell_workspace_get_meta_workspace (view_workspace (self, w)) !=
          meta_workspace_manager_get_workspace_by_index (wsm, w))
        return FALSE;
    }
  return TRUE;
}

/* The view is kept while the overview is hidden: it stops following
 * workspaces, windows and the overview's adjustments, and catches up when
 * the overview shows again (workspaces changed meanwhile are rebuilt) */
static void
view_set_tracking (ShellWorkspacesView *self,
                   gboolean             tracking)
{
  if (self->untracked == !tracking)
    return;

  self->untracked = !tracking;
  block_view_signals (self, !tracking);

  if (!tracking)
    {
      self->gesture_active = FALSE;
      for (guint w = 0; w < self->workspaces->len; w++)
        shell_workspace_set_tracking (view_workspace (self, w), FALSE);
      return;
    }

  if (!self->extra && !workspaces_current (self))
    {
      for (guint w = 0; w < self->workspaces->len; w++)
        clutter_actor_destroy (CLUTTER_ACTOR (view_workspace (self, w)));
      g_ptr_array_set_size (self->workspaces, 0);
    }

  for (guint w = 0; w < self->workspaces->len; w++)
    shell_workspace_set_tracking (view_workspace (self, w), TRUE);

  if (self->extra)
    update_workspace_mode (self);
  else
    update_workspaces (self);
}

static void
view_sync_stacking (ShellWorkspacesView *self, GHashTable *indices)
{
  for (guint i = 0; i < self->workspaces->len; i++)
    shell_workspace_sync_stacking (view_workspace (self, i), indices);
}

static void
view_start_touch_gesture (ShellWorkspacesView *self)
{
  if (self->extra)
    return;

  self->gesture_active = TRUE;
  update_visibility (self);
}

static void
view_end_touch_gesture (ShellWorkspacesView *self)
{
  if (self->extra)
    return;

  self->gesture_active = FALSE;

  /* Show title captions etc. as needed */
  scroll_to_active (self);
  update_visibility (self);
}

/* ShellSecondaryMonitorDisplay: workspaces and thumbnails of another monitor */

#define SHELL_TYPE_SECONDARY_MONITOR_DISPLAY (shell_secondary_monitor_display_get_type ())
G_DECLARE_FINAL_TYPE (ShellSecondaryMonitorDisplay, shell_secondary_monitor_display,
                      SHELL, SECONDARY_MONITOR_DISPLAY, StWidget)

struct _ShellSecondaryMonitorDisplay
{
  StWidget parent_instance;

  int monitor_index;
  ShellOverviewControls *controls;   /* weak */
  StAdjustment *scroll_adjustment;
  StAdjustment *fit_mode_adjustment;
  ShellOverviewAdjustment *overview_adjustment;

  ShellThumbnailsBox *thumbnails;
  ShellWorkspacesView *workspaces_view;
  GSettings *settings;
};

G_DEFINE_FINAL_TYPE (ShellSecondaryMonitorDisplay, shell_secondary_monitor_display, ST_TYPE_WIDGET)

static void
thumbnail_params_for_state (int state, double *opacity, double *scale)
{
  if (state == SHELL_CONTROLS_STATE_APP_GRID)
    {
      *opacity = 0;
      *scale = 0.5;
    }
  else
    {
      *opacity = 255;
      *scale = 1;
    }
}

static void
update_thumbnail_params (ShellSecondaryMonitorDisplay *self)
{
  int initial, final;
  double progress, initial_opacity, initial_scale, final_opacity, final_scale, scale;

  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self->thumbnails)))
    return;

  shell_overview_adjustment_get_state_transition_params (self->overview_adjustment,
                                                         NULL, &initial, &final, &progress);
  thumbnail_params_for_state (initial, &initial_opacity, &initial_scale);
  thumbnail_params_for_state (final, &final_opacity, &final_scale);

  scale = shell_util_lerp (initial_scale, final_scale, progress);
  clutter_actor_set_opacity (CLUTTER_ACTOR (self->thumbnails),
                             shell_util_lerp (initial_opacity, final_opacity, progress));
  clutter_actor_set_scale (CLUTTER_ACTOR (self->thumbnails), scale, scale);
}

static float
thumbnails_height (ShellSecondaryMonitorDisplay *self, const ClutterActorBox *box)
{
  float height;

  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self->thumbnails)))
    return 0;

  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->thumbnails),
                                      clutter_actor_box_get_width (box), &height, NULL);
  return MIN (height * shell_thumbnails_box_get_expand_fraction (self->thumbnails),
              clutter_actor_box_get_height (box) *
              shell_thumbnails_box_get_max_thumbnail_scale (self->thumbnails));
}

static void
workspaces_box_for_state (int state, const ClutterActorBox *box, float padding,
                          float thumbnails_height, float spacing, ClutterActorBox *out)
{
  float width = clutter_actor_box_get_width (box), height = clutter_actor_box_get_height (box);

  *out = *box;
  switch (state)
    {
    case SHELL_CONTROLS_STATE_WINDOW_PICKER:
      clutter_actor_box_init (out, 0, padding + thumbnails_height + spacing, width,
                              padding + thumbnails_height + spacing +
                              height - 2 * padding - thumbnails_height - spacing);
      break;
    case SHELL_CONTROLS_STATE_APP_GRID:
      clutter_actor_box_init (out, 0, padding, width, padding + height - 2 * padding);
      break;
    default:
      break;
    }
}

static void
shell_secondary_monitor_display_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellSecondaryMonitorDisplay *self = SHELL_SECONDARY_MONITOR_DISPLAY (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  ClutterActorBox content_box, workspaces_box;
  float width, height, spacing, padding, thumbs_height;
  double current, progress;
  int initial, final;
  gboolean transitioning;

  clutter_actor_set_allocation (actor, box);

  st_theme_node_get_content_box (node, box, &content_box);
  clutter_actor_box_get_size (&content_box, &width, &height);
  spacing = st_theme_node_get_length (node, "spacing") *
            shell_thumbnails_box_get_expand_fraction (self->thumbnails);
  padding = roundf ((1 - SECONDARY_WORKSPACE_SCALE) * height / 2);

  thumbs_height = thumbnails_height (self, &content_box);

  if (clutter_actor_is_visible (CLUTTER_ACTOR (self->thumbnails)))
    {
      ClutterActorBox child_box = { 0, padding, width, padding + thumbs_height };

      clutter_actor_allocate (CLUTTER_ACTOR (self->thumbnails), &child_box);
    }

  transitioning = shell_overview_adjustment_get_state_transition_params (self->overview_adjustment,
                                                                         &current, &initial, &final,
                                                                         &progress);
  if (!transitioning)
    {
      workspaces_box_for_state ((int) current, &content_box, padding, thumbs_height, spacing,
                                &workspaces_box);
    }
  else
    {
      ClutterActorBox initial_box, final_box;

      workspaces_box_for_state (initial, &content_box, padding, thumbs_height, spacing, &initial_box);
      workspaces_box_for_state (final, &content_box, padding, thumbs_height, spacing, &final_box);
      clutter_actor_box_interpolate (&initial_box, &final_box, progress, &workspaces_box);
    }

  clutter_actor_allocate (CLUTTER_ACTOR (self->workspaces_view), &workspaces_box);
}

static void
update_secondary_workspaces_view (ShellSecondaryMonitorDisplay *self)
{
  if (self->workspaces_view)
    clutter_actor_destroy (CLUTTER_ACTOR (self->workspaces_view));

  self->workspaces_view =
    shell_workspaces_view_new (g_settings_get_boolean (self->settings, "workspaces-only-on-primary"),
                               self->monitor_index, self->controls, self->scroll_adjustment,
                               self->fit_mode_adjustment, self->overview_adjustment);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->workspaces_view));
  /* Kept for the overview's next open */
  if (!shell_overview_get_visible (shell_overview_get_default ()))
    view_set_tracking (self->workspaces_view, FALSE);
}

typedef struct
{
  ShellSecondaryMonitorDisplay *display;
  gboolean visible;
} ThumbsDone;

static void
thumbnails_eased (ClutterActor *actor, gboolean finished, gpointer data)
{
  ThumbsDone *d = data;

  if (finished)
    shell_actor_set_visible (actor, d->visible);
  g_object_unref (d->display);
  g_free (d);
}

static void
update_thumbnail_visibility (ShellSecondaryMonitorDisplay *self)
{
  ClutterActor *thumbnails = CLUTTER_ACTOR (self->thumbnails);
  gboolean visible = shell_thumbnails_box_get_should_show (self->thumbnails) &&
                     !g_settings_get_boolean (self->settings, "workspaces-only-on-primary");
  g_auto (GValue) v = G_VALUE_INIT;
  ThumbsDone *d;

  if (clutter_actor_is_visible (thumbnails) == visible)
    return;

  clutter_actor_show (thumbnails);
  update_thumbnail_params (self);

  d = g_new0 (ThumbsDone, 1);
  d->display = g_object_ref (self);
  d->visible = visible;
  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, visible ? 1 : 0);
  shell_ease_property (thumbnails, "expand-fraction", &v, SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME,
                       CLUTTER_EASE_OUT_QUAD, thumbnails_eased, d);
}

static void
workspaces_on_primary_changed (ShellSecondaryMonitorDisplay *self)
{
  update_secondary_workspaces_view (self);
  update_thumbnail_visibility (self);
}

static void
on_secondary_overview_changed (ShellSecondaryMonitorDisplay *self)
{
  update_thumbnail_params (self);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
shell_secondary_monitor_display_destroy (ClutterActor *actor)
{
  ShellSecondaryMonitorDisplay *self = SHELL_SECONDARY_MONITOR_DISPLAY (actor);

  if (self->settings)
    {
      g_signal_handlers_disconnect_by_data (self->settings, self);
      g_clear_object (&self->settings);
    }
  if (self->overview_adjustment)
    g_signal_handlers_disconnect_by_data (self->overview_adjustment, self);

  CLUTTER_ACTOR_CLASS (shell_secondary_monitor_display_parent_class)->destroy (actor);
}

static void
shell_secondary_monitor_display_dispose (GObject *object)
{
  ShellSecondaryMonitorDisplay *self = SHELL_SECONDARY_MONITOR_DISPLAY (object);

  g_clear_object (&self->settings);
  g_clear_object (&self->scroll_adjustment);
  g_clear_object (&self->fit_mode_adjustment);
  g_clear_object (&self->overview_adjustment);
  g_clear_weak_pointer (&self->controls);

  G_OBJECT_CLASS (shell_secondary_monitor_display_parent_class)->dispose (object);
}

static void
shell_secondary_monitor_display_class_init (ShellSecondaryMonitorDisplayClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->dispose = shell_secondary_monitor_display_dispose;
  actor_class->destroy = shell_secondary_monitor_display_destroy;
  actor_class->allocate = shell_secondary_monitor_display_allocate;
}

static void
shell_secondary_monitor_display_init (ShellSecondaryMonitorDisplay *self)
{
}

static ShellSecondaryMonitorDisplay *
shell_secondary_monitor_display_new (int                      monitor_index,
                                     ShellOverviewControls   *controls,
                                     StAdjustment            *scroll_adjustment,
                                     StAdjustment            *fit_mode_adjustment,
                                     ShellOverviewAdjustment *overview_adjustment)
{
  ShellSecondaryMonitorDisplay *self = g_object_new (SHELL_TYPE_SECONDARY_MONITOR_DISPLAY,
                                                     "style-class", "secondary-monitor-workspaces",
                                                     "clip-to-allocation", TRUE,
                                                     NULL);

  clutter_actor_add_constraint (CLUTTER_ACTOR (self),
                                g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT,
                                              "index", monitor_index,
                                              "work-area", TRUE,
                                              NULL));

  self->monitor_index = monitor_index;
  g_set_weak_pointer (&self->controls, controls);
  self->scroll_adjustment = g_object_ref (scroll_adjustment);
  self->fit_mode_adjustment = g_object_ref (fit_mode_adjustment);
  self->overview_adjustment = g_object_ref (overview_adjustment);

  self->thumbnails = shell_thumbnails_box_new (scroll_adjustment, monitor_index);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->thumbnails));
  g_signal_connect_object (self->thumbnails, "notify::should-show",
                           G_CALLBACK (update_thumbnail_visibility), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (overview_adjustment, "notify::value",
                           G_CALLBACK (on_secondary_overview_changed), self, G_CONNECT_SWAPPED);

  self->settings = g_settings_new (COMPOSITOR_SCHEMA);
  g_signal_connect_swapped (self->settings, "changed::workspaces-only-on-primary",
                            G_CALLBACK (workspaces_on_primary_changed), self);
  workspaces_on_primary_changed (self);

  return self;
}

/* ShellWorkspacesDisplay */

struct _ShellWorkspacesDisplay
{
  StWidget parent_instance;

  ShellOverviewControls *controls;   /* weak */
  ShellOverviewAdjustment *overview_adjustment;
  StAdjustment *fit_mode_adjustment;
  StAdjustment *scroll_adjustment;
  ShellSwipeTracker *swipe_tracker;

  gboolean primary_visible;
  int primary_index;
  GPtrArray *views;   /* ShellWorkspacesView or ShellSecondaryMonitorDisplay, by monitor */

  GSettings *settings;
  gboolean in_window_drag;
  gboolean leaving_overview;
  gboolean views_stale;     /* the monitors changed while the views showed */
  gboolean gesture_active;
  gboolean overview_signals;
};

G_DEFINE_FINAL_TYPE (ShellWorkspacesDisplay, shell_workspaces_display, ST_TYPE_WIDGET)

static gboolean
only_on_primary (ShellWorkspacesDisplay *self)
{
  return g_settings_get_boolean (self->settings, "workspaces-only-on-primary");
}

static void
each_view (ShellWorkspacesDisplay *self, void (*func) (ShellWorkspacesView *, gpointer), gpointer data)
{
  for (guint i = 0; i < self->views->len; i++)
    {
      ClutterActor *view = g_ptr_array_index (self->views, i);

      if (SHELL_IS_SECONDARY_MONITOR_DISPLAY (view))
        func (SHELL_SECONDARY_MONITOR_DISPLAY (view)->workspaces_view, data);
      else
        func (SHELL_WORKSPACES_VIEW (view), data);
    }
}

static void
update_swipe_tracker (ShellWorkspacesDisplay *self)
{
  shell_swipe_tracker_set_enabled (self->swipe_tracker,
                                   clutter_actor_is_mapped (CLUTTER_ACTOR (self)) &&
                                   !self->in_window_drag &&
                                   !self->leaving_overview);
}

static void
on_window_drag_begin (ShellWorkspacesDisplay *self)
{
  self->in_window_drag = TRUE;
  update_swipe_tracker (self);
}

static void
on_window_drag_end (ShellWorkspacesDisplay *self)
{
  self->in_window_drag = FALSE;
  update_swipe_tracker (self);
}

static void
display_workspaces_reordered (ShellWorkspacesDisplay *self)
{
  st_adjustment_set_value (self->scroll_adjustment,
                           meta_workspace_manager_get_active_workspace_index (shell_global_get_workspace_manager (shell_global_get ())));
}

static void
display_active_workspace_changed (ShellWindowManager *wm, int from, int to, MetaMotionDirection direction,
                                  ShellWorkspacesDisplay *self)
{
  if (self->gesture_active)
    return;

  shell_ease_adjustment (self->scroll_adjustment, to, WORKSPACE_SWITCH_TIME, CLUTTER_EASE_OUT_CUBIC);
}

static void
update_tracker_orientation (ShellWorkspacesDisplay *self)
{
  shell_swipe_tracker_set_orientation (self->swipe_tracker,
                                       layout_is_vertical () ? CLUTTER_ORIENTATION_VERTICAL
                                                             : CLUTTER_ORIENTATION_HORIZONTAL);
}

static void
start_gesture (ShellWorkspacesView *view, gpointer data)
{
  view_start_touch_gesture (view);
}

static void
end_gesture (ShellWorkspacesView *view, gpointer data)
{
  view_end_touch_gesture (view);
}

static void
switch_workspace_begin (ShellSwipeTracker *tracker, guint monitor, ShellWorkspacesDisplay *self)
{
  StAdjustment *adj = self->scroll_adjustment;
  int n = meta_workspace_manager_get_n_workspaces (shell_global_get_workspace_manager (shell_global_get ()));
  g_autofree double *points = g_new (double, MAX (n, 1));
  double page_size, progress;
  float distance;

  if (only_on_primary (self) && (int) monitor != self->primary_index)
    return;

  if (self->gesture_active)
    st_adjustment_remove_transition (adj, "value");

  distance = layout_is_vertical () ? clutter_actor_get_height (CLUTTER_ACTOR (self))
                                   : clutter_actor_get_width (CLUTTER_ACTOR (self));

  each_view (self, start_gesture, NULL);

  g_object_get (adj, "page-size", &page_size, NULL);
  progress = st_adjustment_get_value (adj) / page_size;
  for (int i = 0; i < n; i++)
    points[i] = i;

  shell_swipe_tracker_confirm_swipe (tracker, distance, points, n, progress, round (progress));

  self->gesture_active = TRUE;
}

static void
switch_workspace_update (ShellSwipeTracker *tracker, double progress, ShellWorkspacesDisplay *self)
{
  double page_size;

  g_object_get (self->scroll_adjustment, "page-size", &page_size, NULL);
  st_adjustment_set_value (self->scroll_adjustment, progress * page_size);
}

static void
end_touch_gesture (ShellWorkspacesDisplay *self)
{
  each_view (self, end_gesture, NULL);
  self->gesture_active = FALSE;
}

typedef struct
{
  ShellWorkspacesDisplay *display;
  MetaWorkspace *workspace;
} SwitchDone;

static void
switch_done (StAdjustment *adjustment, gboolean finished, gpointer data)
{
  SwitchDone *d = data;

  if (finished)
    {
      if (d->workspace && !shell_util_workspace_is_active (d->workspace))
        meta_workspace_activate (d->workspace, shell_global_get_current_time (shell_global_get ()));
      end_touch_gesture (d->display);
    }

  g_object_unref (d->display);
  g_clear_object (&d->workspace);
  g_free (d);
}

static void
switch_workspace_end (ShellSwipeTracker *tracker, guint64 duration, double end_progress,
                      ShellWorkspacesDisplay *self)
{
  SwitchDone *d = g_new0 (SwitchDone, 1);
  MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (shell_global_get_workspace_manager (shell_global_get ()), (int) end_progress);

  d->display = g_object_ref (self);
  d->workspace = ws ? g_object_ref (ws) : NULL;
  shell_ease_adjustment_full (self->scroll_adjustment, end_progress, duration,
                              CLUTTER_EASE_OUT_CUBIC, switch_done, d);
}

static ClutterActor *
primary_view (ShellWorkspacesDisplay *self)
{
  if (self->views->len == 0 || self->primary_index < 0 || (guint) self->primary_index >= self->views->len)
    return NULL;
  return g_ptr_array_index (self->views, self->primary_index);
}

static gboolean
shell_workspaces_display_navigate_focus (StWidget *widget, ClutterActor *from, StDirectionType direction)
{
  ShellWorkspacesDisplay *self = SHELL_WORKSPACES_DISPLAY (widget);
  ClutterActor *view = primary_view (self);

  if (from == CLUTTER_ACTOR (self) && direction == ST_DIR_DOWN)
    direction = ST_DIR_TAB_FORWARD;

  return view ? st_widget_navigate_focus (ST_WIDGET (view), from, direction, FALSE) : FALSE;
}

static void
destroy_views (ShellWorkspacesDisplay *self)
{
  for (guint i = 0; i < self->views->len; i++)
    clutter_actor_destroy (g_ptr_array_index (self->views, i));
  g_ptr_array_set_size (self->views, 0);
}

/* Views are made per monitor: new ones at the next open */
static void
on_monitors_changed (ShellWorkspacesDisplay *self)
{
  if (shell_overview_get_visible (shell_overview_get_default ()))
    self->views_stale = TRUE;
  else
    destroy_views (self);
}

static void
update_workspaces_views (ShellWorkspacesDisplay *self)
{
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  int n_monitors = shell_layout_manager_get_n_monitors (layout);

  destroy_views (self);

  self->primary_index = shell_layout_manager_get_primary_index (layout);
  for (int i = 0; i < n_monitors; i++)
    {
      ClutterActor *view;

      if (i == self->primary_index)
        {
          view = CLUTTER_ACTOR (shell_workspaces_view_new (FALSE, i, self->controls, self->scroll_adjustment,
                                                           self->fit_mode_adjustment,
                                                           self->overview_adjustment));
          shell_actor_set_visible (view, self->primary_visible);
          g_object_bind_property (self, "opacity", view, "opacity", G_BINDING_SYNC_CREATE);
          clutter_actor_add_child (CLUTTER_ACTOR (self), view);
        }
      else
        {
          view = CLUTTER_ACTOR (shell_secondary_monitor_display_new (i, self->controls, self->scroll_adjustment,
                                                                     self->fit_mode_adjustment,
                                                                     self->overview_adjustment));
          clutter_actor_add_child (shell_layout_manager_get_overview_group (layout), view);
        }

      g_ptr_array_add (self->views, view);
    }
}

static void
restack_view (ShellWorkspacesView *view, gpointer indices)
{
  view_sync_stacking (view, indices);
}

static void
on_restacked (ShellOverview *overview, GHashTable *indices, ShellWorkspacesDisplay *self)
{
  each_view (self, restack_view, indices);
}

static int
monitor_index_for_event (const ClutterEvent *event)
{
  float x, y;
  MtkRectangle rect;

  clutter_event_get_coords (event, &x, &y);
  rect = (MtkRectangle) { (int) x, (int) y, 1, 1 };
  return meta_display_get_monitor_index_for_rect (shell_global_get_display (shell_global_get ()), &rect);
}

static void
on_scroll_event (ShellOverview *overview, ClutterEvent *event, ShellWorkspacesDisplay *self)
{
  if (shell_swipe_tracker_can_handle_scroll_event (self->swipe_tracker, event))
    return;

  if (!clutter_actor_is_mapped (CLUTTER_ACTOR (self)))
    return;

  if (only_on_primary (self) && monitor_index_for_event (event) != self->primary_index)
    return;

  shell_window_manager_handle_workspace_scroll (shell_window_manager_get_default (), event);
}

static void
disconnect_overview (ShellWorkspacesDisplay *self)
{
  if (!self->overview_signals)
    return;

  g_signal_handlers_disconnect_by_func (shell_overview_get_default (), on_restacked, self);
  g_signal_handlers_disconnect_by_func (shell_overview_get_default (), on_scroll_event, self);
  self->overview_signals = FALSE;
}

static gboolean
move_to_workspace (ShellWorkspacesDisplay *self, MetaMotionDirection which)
{
  MetaWorkspace *ws;

  if (st_adjustment_get_value (ST_ADJUSTMENT (self->overview_adjustment)) != SHELL_CONTROLS_STATE_WINDOW_PICKER)
    return CLUTTER_EVENT_PROPAGATE;

  if (!clutter_actor_get_reactive (CLUTTER_ACTOR (self)))
    return CLUTTER_EVENT_PROPAGATE;

  ws = meta_workspace_get_neighbor (meta_workspace_manager_get_active_workspace (shell_global_get_workspace_manager (shell_global_get ())), which);
  if (ws)
    shell_window_manager_action_move_workspace (shell_window_manager_get_default (), ws);

  return CLUTTER_EVENT_STOP;
}

static gboolean
on_binding (GObject             *object,
            const char          *action_name,
            guint                key_val,
            ClutterModifierType  modifiers,
            gpointer             data)
{
  ShellWorkspacesDisplay *self = SHELL_WORKSPACES_DISPLAY (object);
  gboolean vertical = layout_is_vertical ();
  gboolean rtl = shell_util_is_rtl (CLUTTER_ACTOR (self));
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *ws = NULL;

  if (g_str_equal (action_name, "next"))
    return move_to_workspace (self, vertical ? META_MOTION_DOWN : rtl ? META_MOTION_LEFT : META_MOTION_RIGHT);
  if (g_str_equal (action_name, "prev"))
    return move_to_workspace (self, vertical ? META_MOTION_UP : rtl ? META_MOTION_RIGHT : META_MOTION_LEFT);

  if (g_str_equal (action_name, "first"))
    ws = meta_workspace_manager_get_workspace_by_index (wsm, 0);
  else if (g_str_equal (action_name, "last"))
    ws = meta_workspace_manager_get_workspace_by_index (wsm, meta_workspace_manager_get_n_workspaces (wsm) - 1);

  if (ws)
    shell_window_manager_action_move_workspace (shell_window_manager_get_default (), ws);
  return CLUTTER_EVENT_PROPAGATE;
}

static void
set_view_tracking (ShellWorkspacesView *view, gpointer data)
{
  view_set_tracking (view, GPOINTER_TO_INT (data));
}

static void
shell_workspaces_display_hide (ClutterActor *actor)
{
  ShellWorkspacesDisplay *self = SHELL_WORKSPACES_DISPLAY (actor);

  disconnect_overview (self);
  /* Kept for the next open, unless the monitors they were made for
   * changed while they showed */
  if (self->views_stale)
    destroy_views (self);
  else
    each_view (self, set_view_tracking, GINT_TO_POINTER (FALSE));
  self->views_stale = FALSE;
  self->leaving_overview = FALSE;

  CLUTTER_ACTOR_CLASS (shell_workspaces_display_parent_class)->hide (actor);
}

static void
shell_workspaces_display_destroy (ClutterActor *actor)
{
  ShellWorkspacesDisplay *self = SHELL_WORKSPACES_DISPLAY (actor);

  disconnect_overview (self);
  if (self->views)
    destroy_views (self);
  g_clear_pointer (&self->swipe_tracker, shell_swipe_tracker_destroy);
  g_signal_handlers_disconnect_by_data (shell_overview_get_default (), self);
  g_signal_handlers_disconnect_by_data (shell_global_get_workspace_manager (shell_global_get ()), self);
  g_signal_handlers_disconnect_by_data (shell_window_manager_get_default (), self);

  CLUTTER_ACTOR_CLASS (shell_workspaces_display_parent_class)->destroy (actor);
}

static void
shell_workspaces_display_dispose (GObject *object)
{
  ShellWorkspacesDisplay *self = SHELL_WORKSPACES_DISPLAY (object);

  g_clear_pointer (&self->views, g_ptr_array_unref);
  g_clear_object (&self->settings);
  g_clear_object (&self->fit_mode_adjustment);
  g_clear_object (&self->scroll_adjustment);
  g_clear_object (&self->overview_adjustment);
  g_clear_weak_pointer (&self->controls);

  G_OBJECT_CLASS (shell_workspaces_display_parent_class)->dispose (object);
}

static void
shell_workspaces_display_class_init (ShellWorkspacesDisplayClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->dispose = shell_workspaces_display_dispose;
  actor_class->hide = shell_workspaces_display_hide;
  actor_class->destroy = shell_workspaces_display_destroy;
  widget_class->navigate_focus = shell_workspaces_display_navigate_focus;

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "next", CLUTTER_KEY_Page_Down, 0, G_CALLBACK (on_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "prev", CLUTTER_KEY_Page_Up, 0, G_CALLBACK (on_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "first", CLUTTER_KEY_Home, 0, G_CALLBACK (on_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "last", CLUTTER_KEY_End, 0, G_CALLBACK (on_binding), NULL, NULL);
}

static void
shell_workspaces_display_init (ShellWorkspacesDisplay *self)
{
  self->views = g_ptr_array_new ();
  self->primary_visible = TRUE;
}

/**
 * shell_workspaces_display_new:
 * @controls: the overview controls
 * @scroll_adjustment: the workspace scroll position
 * @overview_adjustment: the overview state
 *
 * Returns: (transfer floating): a new #ShellWorkspacesDisplay
 */
ShellWorkspacesDisplay *
shell_workspaces_display_new (ShellOverviewControls   *controls,
                              StAdjustment            *scroll_adjustment,
                              ShellOverviewAdjustment *overview_adjustment)
{
  ShellWorkspacesDisplay *self = g_object_new (SHELL_TYPE_WORKSPACES_DISPLAY,
                                               "layout-manager", clutter_bin_layout_new (),
                                               "reactive", TRUE,
                                               NULL);
  ShellOverview *overview = shell_overview_get_default ();

  g_set_weak_pointer (&self->controls, controls);
  self->overview_adjustment = g_object_ref (overview_adjustment);
  self->fit_mode_adjustment = g_object_new (ST_TYPE_ADJUSTMENT,
                                            "actor", self,
                                            "value", (double) SHELL_FIT_MODE_SINGLE,
                                            "lower", (double) SHELL_FIT_MODE_SINGLE,
                                            "upper", (double) SHELL_FIT_MODE_ALL,
                                            NULL);
  self->scroll_adjustment = g_object_ref (scroll_adjustment);

  g_signal_connect_object (shell_window_manager_get_default (), "switch-workspace",
                           G_CALLBACK (display_active_workspace_changed), self, 0);

  self->swipe_tracker = shell_swipe_tracker_new (shell_layout_manager_get_overview_group (shell_layout_manager_get_default ()),
                                                 CLUTTER_ORIENTATION_HORIZONTAL, SHELL_ACTION_MODE_OVERVIEW,
                                                 FALSE, TRUE, CLUTTER_PHASE_BUBBLE,
                                                 "WorkspacesView swipe tracker");
  g_object_set (self->swipe_tracker, "allow-long-swipes", TRUE, NULL);
  g_signal_connect (self->swipe_tracker, "begin", G_CALLBACK (switch_workspace_begin), self);
  g_signal_connect (self->swipe_tracker, "update", G_CALLBACK (switch_workspace_update), self);
  g_signal_connect (self->swipe_tracker, "end", G_CALLBACK (switch_workspace_end), self);
  g_signal_connect (self, "notify::mapped", G_CALLBACK (update_swipe_tracker), NULL);

  g_signal_connect_object (shell_global_get_workspace_manager (shell_global_get ()), "workspaces-reordered",
                           G_CALLBACK (display_workspaces_reordered), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_workspace_manager (shell_global_get ()), "notify::layout-rows",
                           G_CALLBACK (update_tracker_orientation), self, G_CONNECT_SWAPPED);
  update_tracker_orientation (self);

  g_signal_connect_object (shell_layout_manager_get_default (), "monitors-changed",
                           G_CALLBACK (on_monitors_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "window-drag-begin", G_CALLBACK (on_window_drag_begin),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "window-drag-end", G_CALLBACK (on_window_drag_end),
                           self, G_CONNECT_SWAPPED);

  self->primary_index = shell_layout_manager_get_primary_index (shell_layout_manager_get_default ());
  self->settings = g_settings_new (COMPOSITOR_SCHEMA);

  return self;
}

/**
 * shell_workspaces_display_get_fit_mode_adjustment:
 * @self: a #ShellWorkspacesDisplay
 *
 * Returns: (transfer none): a #ShellFitMode value, from one workspace to all
 */
StAdjustment *
shell_workspaces_display_get_fit_mode_adjustment (ShellWorkspacesDisplay *self)
{
  return self->fit_mode_adjustment;
}

void
shell_workspaces_display_set_primary_workspace_visible (ShellWorkspacesDisplay *self,
                                                        gboolean                visible)
{
  ClutterActor *view;

  if (self->primary_visible == !!visible)
    return;

  self->primary_visible = !!visible;

  view = primary_view (self);
  if (view)
    shell_actor_set_visible (view, visible);
}

void
shell_workspaces_display_prepare_to_enter_overview (ShellWorkspacesDisplay *self)
{
  ShellOverview *overview = shell_overview_get_default ();

  clutter_actor_show (CLUTTER_ACTOR (self));
  if (self->views->len == 0)
    update_workspaces_views (self);
  each_view (self, set_view_tracking, GINT_TO_POINTER (TRUE));

  if (!self->overview_signals)
    {
      g_signal_connect (overview, "windows-restacked", G_CALLBACK (on_restacked), self);
      g_signal_connect (overview, "scroll-event", G_CALLBACK (on_scroll_event), self);
      self->overview_signals = TRUE;
    }
}

static void
leave_view (ShellWorkspacesView *view, gpointer data)
{
  view_prepare_to_leave_overview (view);
}

void
shell_workspaces_display_prepare_to_leave_overview (ShellWorkspacesDisplay *self)
{
  each_view (self, leave_view, NULL);

  self->leaving_overview = TRUE;
  update_swipe_tracker (self);
}
