/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The overview's contents: the search entry and results, the workspace
 * thumbnails, the window picker, the app grid and the dash, laid out and
 * animated along the overview states. Replaces js/ui/overviewControls.js.
 */

#include "config.h"

#include <math.h>
#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/keybindings.h>

#include "shell-action-modes.h"
#include "shell-app-display.h"
#include "shell-dash.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "shell-search.h"
#include "shell-switcher-popup.h"
#include "shell-window-manager.h"
#include "shell-workspace-thumbnail.h"
#include "shell-workspaces-view.h"
#include "shell-util.h"
#include "shell-schemas.h"

#define STARTUP_ANIMATION_TIME 500

#define SMALL_WORKSPACE_RATIO 0.15
#define DASH_MAX_HEIGHT_RATIO 0.16
/* The gaps between search, workspaces and dash. GNOME 46 used a fixed 12 px;
 * GNOME 47 made it 2% of the height (29 px at 1440p, 43 px at 2160p), which
 * spread the overview out on large monitors: half that ratio, never under
 * 12 px at the theme's scale. */
#define VERTICAL_SPACING_RATIO 0.01
#define VERTICAL_SPACING_MIN 12
#define THUMBNAILS_SPACING_ADJUSTMENT_TOP 0.6
#define THUMBNAILS_SPACING_ADJUSTMENT_BOTTOM 0.4

#define N_STATES 3

typedef struct
{
  gboolean transitioning;
  double current;
  int initial;
  int final;
  double progress;
} TransitionParams;

static TransitionParams
get_transition_params (ShellOverviewAdjustment *adjustment)
{
  TransitionParams params;

  params.transitioning =
    shell_overview_adjustment_get_state_transition_params (adjustment, &params.current,
                                                           &params.initial, &params.final,
                                                           &params.progress);
  return params;
}

/* ControlsManagerLayout */

typedef void (*PostAllocationFunc) (gpointer data);

#define SHELL_TYPE_CONTROLS_MANAGER_LAYOUT (shell_controls_manager_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellControlsManagerLayout, shell_controls_manager_layout,
                      SHELL, CONTROLS_MANAGER_LAYOUT, ClutterLayoutManager)

struct _ShellControlsManagerLayout
{
  ClutterLayoutManager parent_instance;

  ClutterActor *search_entry;
  ClutterActor *app_display;
  ClutterActor *workspaces_display;
  ShellThumbnailsBox *workspaces_thumbnails;
  ClutterActor *search_controller;
  ShellDash *dash;
  ShellOverviewAdjustment *state_adjustment;

  ClutterActorBox cached_workspace_boxes[N_STATES];
  ClutterActorBox work_area_box;

  PostAllocationFunc post_allocation;
  gpointer post_allocation_data;
  guint post_allocation_id;
};

G_DEFINE_FINAL_TYPE (ShellControlsManagerLayout, shell_controls_manager_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void
update_work_area_box (ShellControlsManagerLayout *self)
{
  ShellLayoutMonitor *monitor = shell_layout_manager_get_primary_monitor (shell_layout_manager_get_default ());
  MtkRectangle work_area;
  float start_x, start_y;

  if (!monitor)
    return;

  shell_layout_manager_get_work_area_for_monitor (shell_layout_manager_get_default (),
                                                  shell_layout_monitor_get_index (monitor),
                                                  &work_area);
  start_x = work_area.x - shell_layout_monitor_get_x (monitor);
  start_y = work_area.y - shell_layout_monitor_get_y (monitor);
  clutter_actor_box_init (&self->work_area_box, start_x, start_y,
                          start_x + work_area.width, start_y + work_area.height);
}

static void
compute_workspaces_box_for_state (ShellControlsManagerLayout *self,
                                  ShellControlsState          state,
                                  const ClutterActorBox      *box,
                                  float                       search_height,
                                  float                       dash_height,
                                  float                       thumbnails_height,
                                  float                       spacing,
                                  ClutterActorBox            *workspace_box)
{
  float width = clutter_actor_box_get_width (box);
  float height = clutter_actor_box_get_height (box);
  float start_y = self->work_area_box.y1;
  double expand_fraction = shell_thumbnails_box_get_expand_fraction (self->workspaces_thumbnails);
  float top = roundf (spacing * THUMBNAILS_SPACING_ADJUSTMENT_TOP);
  float bottom = roundf (spacing * THUMBNAILS_SPACING_ADJUSTMENT_BOTTOM) * expand_fraction;
  float y, h;

  *workspace_box = *box;

  switch (state)
    {
    case SHELL_CONTROLS_STATE_HIDDEN:
      *workspace_box = self->work_area_box;
      break;
    case SHELL_CONTROLS_STATE_WINDOW_PICKER:
      y = start_y + search_height + top + thumbnails_height + bottom;
      h = height - dash_height - spacing - search_height - top - thumbnails_height - bottom;
      clutter_actor_box_init (workspace_box, 0, y, width, y + h);
      break;
    case SHELL_CONTROLS_STATE_APP_GRID:
      y = start_y + search_height + spacing;
      clutter_actor_box_init (workspace_box, 0, y, width, y + roundf (height * SMALL_WORKSPACE_RATIO));
      break;
    }
}

static void
get_app_display_box_for_state (ShellControlsManagerLayout *self,
                               ShellControlsState          state,
                               const ClutterActorBox      *box,
                               float                       search_height,
                               float                       dash_height,
                               const ClutterActorBox      *workspaces_box,
                               float                       spacing,
                               ClutterActorBox            *app_display_box)
{
  float width = clutter_actor_box_get_width (box);
  float height = clutter_actor_box_get_height (box);
  float start_y = self->work_area_box.y1;
  float workspaces_height = clutter_actor_box_get_height (workspaces_box);
  float y, h;

  if (state == SHELL_CONTROLS_STATE_APP_GRID)
    y = start_y + search_height + spacing + workspaces_height + spacing;
  else
    y = box->y2;

  h = height - search_height - spacing - workspaces_height - spacing - dash_height - spacing;
  clutter_actor_box_init (app_display_box, 0, y, width, y + h);
}

static void
shell_controls_manager_layout_get_preferred_width (ClutterLayoutManager *manager,
                                                   ClutterActor         *container,
                                                   float                 for_height,
                                                   float                *min_width,
                                                   float                *nat_width)
{
  /* The MonitorConstraint will allocate us a fixed size anyway */
  if (min_width)
    *min_width = 0;
  if (nat_width)
    *nat_width = 0;
}

static void
shell_controls_manager_layout_get_preferred_height (ClutterLayoutManager *manager,
                                                    ClutterActor         *container,
                                                    float                 for_width,
                                                    float                *min_height,
                                                    float                *nat_height)
{
  if (min_height)
    *min_height = 0;
  if (nat_height)
    *nat_height = 0;
}

static gboolean
run_post_allocation (gpointer data)
{
  ShellControlsManagerLayout *self = data;
  PostAllocationFunc post_allocation = g_steal_pointer (&self->post_allocation);

  self->post_allocation_id = 0;
  if (post_allocation)
    post_allocation (self->post_allocation_data);
  return G_SOURCE_REMOVE;
}

static void
shell_controls_manager_layout_allocate (ClutterLayoutManager  *manager,
                                        ClutterActor          *container,
                                        const ClutterActorBox *allocation)
{
  ShellControlsManagerLayout *self = SHELL_CONTROLS_MANAGER_LAYOUT (manager);
  ClutterActorBox box = *allocation, child_box, workspaces_box;
  float start_y = self->work_area_box.y1;
  float width, height, spacing, available_height, search_height, dash_height;
  float max_dash_height, thumbnails_height = 0;
  TransitionParams params;

  box.y1 += start_y;
  width = clutter_actor_box_get_width (&box);
  height = clutter_actor_box_get_height (&box);
  spacing = MAX (roundf (height * VERTICAL_SPACING_RATIO),
                 VERTICAL_SPACING_MIN * shell_global_get_scale_factor (shell_global_get ()));
  available_height = height;

  /* Search entry */
  clutter_actor_get_preferred_height (self->search_entry, width, &search_height, NULL);
  clutter_actor_box_init (&child_box, 0, start_y, width, start_y + search_height);
  clutter_actor_allocate (self->search_entry, &child_box);

  available_height -= search_height + spacing;

  /* Dash */
  max_dash_height = roundf (height * DASH_MAX_HEIGHT_RATIO);
  shell_dash_set_max_size (self->dash, width, max_dash_height);

  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->dash), width, NULL, &dash_height);
  dash_height = MIN (dash_height, max_dash_height);
  clutter_actor_box_init (&child_box, 0, start_y + height - dash_height,
                          width, start_y + height);
  clutter_actor_allocate (CLUTTER_ACTOR (self->dash), &child_box);

  available_height -= dash_height + spacing;

  /* Workspace thumbnails */
  if (clutter_actor_is_visible (CLUTTER_ACTOR (self->workspaces_thumbnails)))
    {
      double expand_fraction = shell_thumbnails_box_get_expand_fraction (self->workspaces_thumbnails);
      float y = start_y + search_height + roundf (spacing * THUMBNAILS_SPACING_ADJUSTMENT_TOP);

      clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->workspaces_thumbnails), width,
                                          &thumbnails_height, NULL);
      thumbnails_height =
        MIN (thumbnails_height * expand_fraction,
             height * shell_thumbnails_box_get_max_thumbnail_scale (self->workspaces_thumbnails));
      clutter_actor_box_init (&child_box, 0, y, width, y + thumbnails_height);
      clutter_actor_allocate (CLUTTER_ACTOR (self->workspaces_thumbnails), &child_box);
    }

  /* Workspaces */
  params = get_transition_params (self->state_adjustment);

  /* Update cached boxes */
  for (int state = 0; state < N_STATES; state++)
    compute_workspaces_box_for_state (self, state, &box, search_height, dash_height,
                                      thumbnails_height, spacing,
                                      &self->cached_workspace_boxes[state]);

  if (!params.transitioning)
    workspaces_box = self->cached_workspace_boxes[(int) params.current];
  else
    clutter_actor_box_interpolate (&self->cached_workspace_boxes[params.initial],
                                   &self->cached_workspace_boxes[params.final],
                                   params.progress, &workspaces_box);

  clutter_actor_allocate (self->workspaces_display, &workspaces_box);

  /* AppDisplay */
  if (clutter_actor_is_visible (self->app_display))
    {
      ClutterActorBox *app_grid_box = &self->cached_workspace_boxes[SHELL_CONTROLS_STATE_APP_GRID];
      ClutterActorBox app_display_box;

      if (!params.transitioning)
        {
          get_app_display_box_for_state (self, (int) params.current, &box, search_height,
                                         dash_height, app_grid_box, spacing, &app_display_box);
        }
      else
        {
          ClutterActorBox initial_box, final_box;

          get_app_display_box_for_state (self, params.initial, &box, search_height,
                                         dash_height, app_grid_box, spacing, &initial_box);
          get_app_display_box_for_state (self, params.final, &box, search_height,
                                         dash_height, app_grid_box, spacing, &final_box);
          clutter_actor_box_interpolate (&initial_box, &final_box, params.progress, &app_display_box);
        }

      clutter_actor_allocate (self->app_display, &app_display_box);
    }

  /* Search */
  clutter_actor_box_init (&child_box, 0, start_y + search_height + spacing,
                          width, start_y + search_height + spacing + available_height);
  clutter_actor_allocate (self->search_controller, &child_box);

  /* Run what waited for an allocation once the relayout is over, as GNOME's
   * awaited promise resumed: run inside it, a startup that finishes at once
   * (no animations) destroys actors the stage is still allocating. */
  if (self->post_allocation && !self->post_allocation_id)
    {
      self->post_allocation_id = g_idle_add_full (G_PRIORITY_HIGH, run_post_allocation,
                                                  g_object_ref (self), g_object_unref);
      g_source_set_name_by_id (self->post_allocation_id, "[nitronic-shell] overview post-allocation");
    }
}

static void
shell_controls_manager_layout_class_init (ShellControlsManagerLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  layout_class->get_preferred_width = shell_controls_manager_layout_get_preferred_width;
  layout_class->get_preferred_height = shell_controls_manager_layout_get_preferred_height;
  layout_class->allocate = shell_controls_manager_layout_allocate;
}

static void
shell_controls_manager_layout_init (ShellControlsManagerLayout *self)
{
}

/* ShellOverviewControls */

struct _ShellOverviewControls
{
  StWidget parent_instance;

  gboolean ignore_show_apps_button_toggle;

  ShellSearchEntry *search_entry;
  ClutterActor *search_entry_bin;
  ShellDash *dash;
  StButton *show_apps_button;
  StAdjustment *workspace_adjustment;
  ShellOverviewAdjustment *state_adjustment;
  ShellSearchController *search_controller;
  ShellThumbnailsBox *thumbnails_box;
  ShellWorkspacesDisplay *workspaces_display;
  ShellAppDisplay *app_display;
  ShellControlsManagerLayout *layout;

  GSettings *a11y_settings;
  double last_overlay_key_time;

  /* The startup animation */
  int startup_pending;
};

enum
{
  PROP_0,
  PROP_DASH,
  N_PROPS,
};

static GParamSpec *props[N_PROPS];

G_DEFINE_FINAL_TYPE (ShellOverviewControls, shell_overview_controls, ST_TYPE_WIDGET)

static ShellFitMode
get_fit_mode_for_state (int state)
{
  return state == SHELL_CONTROLS_STATE_APP_GRID ? SHELL_FIT_MODE_ALL : SHELL_FIT_MODE_SINGLE;
}

static void
get_thumbnails_params_for_state (ShellOverviewControls *self,
                                 int                    state,
                                 double                *opacity,
                                 double                *scale,
                                 double                *translation_y)
{
  if (state == SHELL_CONTROLS_STATE_APP_GRID)
    {
      *opacity = 0;
      *scale = 0.5;
      *translation_y = clutter_actor_get_height (CLUTTER_ACTOR (self->thumbnails_box)) / 2;
    }
  else
    {
      *opacity = 255;
      *scale = 1;
      *translation_y = 0;
    }
}

static void
on_thumbnails_ease_done (ClutterActor *actor,
                         gboolean      finished,
                         gpointer      data)
{
  gboolean visible = GPOINTER_TO_INT (data);
  ShellThumbnailsBox *box = SHELL_THUMBNAILS_BOX (actor);

  if (!finished)
    return;

  shell_actor_set_visible (actor, visible);
  if (!visible)
    shell_thumbnails_box_set_expand_fraction (box, 0.0);
}

static void
update_thumbnails_box (ShellOverviewControls *self,
                       gboolean               animate)
{
  ClutterActor *box;
  gboolean should_show, search_active;
  TransitionParams params;
  double initial_opacity, initial_scale, initial_ty, final_opacity, final_scale, final_ty;
  double opacity, scale, translation_y;
  guint duration = animate ? SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME : 0;
  gboolean visible;

  if (!self->thumbnails_box || !self->search_controller)
    return;  /* destroyed: an ease ending at shutdown */

  box = CLUTTER_ACTOR (self->thumbnails_box);
  should_show = shell_thumbnails_box_get_should_show (self->thumbnails_box);
  search_active = shell_search_controller_get_search_active (self->search_controller);
  params = get_transition_params (self->state_adjustment);

  get_thumbnails_params_for_state (self, params.initial, &initial_opacity, &initial_scale, &initial_ty);
  get_thumbnails_params_for_state (self, params.final, &final_opacity, &final_scale, &final_ty);
  opacity = shell_util_lerp (initial_opacity, final_opacity, params.progress);
  scale = shell_util_lerp (initial_scale, final_scale, params.progress);
  translation_y = shell_util_lerp (initial_ty, final_ty, params.progress);

  visible = should_show && !search_active && opacity != 0;
  if (visible)
    {
      clutter_actor_set_opacity (box, 0);
      clutter_actor_show (box);
      shell_thumbnails_box_set_expand_fraction (self->thumbnails_box, 1.0);
    }

  if (!search_active)
    {
      shell_ease_float (box, "scale-x", scale, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (box, "scale-y", scale, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (box, "translation-y", translation_y, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    }
  shell_ease_opacity (box, search_active ? 0 : (guint8) opacity, duration, CLUTTER_EASE_OUT_QUAD,
                      on_thumbnails_ease_done, GINT_TO_POINTER (visible));
}

static void
update_app_display_visibility (ShellOverviewControls *self)
{
  TransitionParams params;
  int state;

  if (!self->app_display || !self->search_controller)
    return;  /* destroyed: an ease ending at shutdown */

  params = get_transition_params (self->state_adjustment);
  state = MAX (params.initial, params.final);
  shell_actor_set_visible (CLUTTER_ACTOR (self->app_display),
                           state > SHELL_CONTROLS_STATE_WINDOW_PICKER &&
                           !shell_search_controller_get_search_active (self->search_controller));
}

static void
update (ShellOverviewControls *self)
{
  TransitionParams params = get_transition_params (self->state_adjustment);
  StAdjustment *fit_mode_adjustment =
    shell_workspaces_display_get_fit_mode_adjustment (self->workspaces_display);

  st_adjustment_set_value (fit_mode_adjustment,
                           shell_util_lerp (get_fit_mode_for_state (params.initial),
                                 get_fit_mode_for_state (params.final),
                                 params.progress));

  update_thumbnails_box (self, FALSE);
  update_app_display_visibility (self);

  if (params.progress == 1.0)
    clutter_actor_grab_key_focus (CLUTTER_ACTOR (self));
}

static void
on_app_display_faded (ClutterActor *actor,
                      gboolean      finished,
                      gpointer      data)
{
  ShellOverviewControls *self = data;

  if (finished)
    update_app_display_visibility (self);
  g_object_unref (self);
}

static void
on_workspaces_faded (ClutterActor *actor,
                     gboolean      finished,
                     gpointer      data)
{
  ShellOverviewControls *self = data;

  /* destroy clears the children; an ease that ends at shutdown finds them gone */
  if (finished && self->search_controller && self->workspaces_display)
    {
      gboolean search_active = shell_search_controller_get_search_active (self->search_controller);

      clutter_actor_set_reactive (actor, !search_active);
      shell_workspaces_display_set_primary_workspace_visible (self->workspaces_display, !search_active);
    }
  g_object_unref (self);
}

static void
on_search_faded (ClutterActor *actor,
                 gboolean      finished,
                 gpointer      data)
{
  ShellOverviewControls *self = data;

  if (finished && self->search_controller)
    shell_actor_set_visible (actor, shell_search_controller_get_search_active (self->search_controller));
  g_object_unref (self);
}

static void
on_search_changed (ShellOverviewControls *self)
{
  gboolean search_active = shell_search_controller_get_search_active (self->search_controller);

  if (!search_active)
    {
      update_app_display_visibility (self);
      clutter_actor_set_reactive (CLUTTER_ACTOR (self->workspaces_display), TRUE);
      shell_workspaces_display_set_primary_workspace_visible (self->workspaces_display, TRUE);
    }
  else
    {
      clutter_actor_show (CLUTTER_ACTOR (self->search_controller));
    }

  update_thumbnails_box (self, TRUE);

  shell_ease_opacity (CLUTTER_ACTOR (self->app_display), search_active ? 0 : 255,
                      SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_app_display_faded, g_object_ref (self));
  shell_ease_opacity (CLUTTER_ACTOR (self->workspaces_display), search_active ? 0 : 255,
                      SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_workspaces_faded, g_object_ref (self));
  shell_ease_opacity (CLUTTER_ACTOR (self->search_controller), search_active ? 255 : 0,
                      SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_search_faded, g_object_ref (self));
}

static void
on_show_apps_button_toggled (ShellOverviewControls *self)
{
  gboolean checked;

  if (self->ignore_show_apps_button_toggle)
    return;

  checked = st_button_get_checked (self->show_apps_button);
  st_adjustment_remove_transition (ST_ADJUSTMENT (self->state_adjustment), "value");
  shell_ease_adjustment (ST_ADJUSTMENT (self->state_adjustment),
                         checked ? SHELL_CONTROLS_STATE_APP_GRID : SHELL_CONTROLS_STATE_WINDOW_PICKER,
                         SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME, CLUTTER_EASE_OUT_SINE);
}

static void
on_thumbnails_expand_done (ClutterActor *actor,
                           gboolean      finished,
                           gpointer      data)
{
  ShellOverviewControls *self = data;

  /* GNOME's onComplete: only a finished ease updates the box */
  if (finished && self->thumbnails_box)
    update_thumbnails_box (self, FALSE);
  g_object_unref (self);
}

static void
on_thumbnails_should_show (ShellOverviewControls *self)
{
  ClutterActor *box = CLUTTER_ACTOR (self->thumbnails_box);
  g_auto (GValue) v = G_VALUE_INIT;

  clutter_actor_show (box);
  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, shell_thumbnails_box_get_should_show (self->thumbnails_box) ? 1 : 0);
  shell_ease_property (box, "expand-fraction", &v, SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME,
                       CLUTTER_EASE_OUT_QUAD, on_thumbnails_expand_done, g_object_ref (self));
}

static void
on_monitors_changed (ShellOverviewControls *self)
{
  shell_thumbnails_box_set_monitor_index (self->thumbnails_box,
                                          shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()));
  update_work_area_box (self->layout);
}

static void
on_shift_done (StAdjustment *adjustment,
               gboolean      finished,
               gpointer      data)
{
  ShellOverviewControls *self = data;
  int final = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (self), "shell-shift-final"));

  if (finished)
    st_button_set_checked (self->show_apps_button, final == SHELL_CONTROLS_STATE_APP_GRID);
  g_object_unref (self);
}

static void
shift_state (ShellOverviewControls *self,
             MetaMotionDirection    direction)
{
  TransitionParams params = get_transition_params (self->state_adjustment);
  int final = params.final;

  if (direction == META_MOTION_DOWN)
    final = MAX (final - 1, SHELL_CONTROLS_STATE_HIDDEN);
  else if (direction == META_MOTION_UP)
    final = MIN (final + 1, SHELL_CONTROLS_STATE_APP_GRID);

  if (final == params.current)
    return;

  if (params.current == SHELL_CONTROLS_STATE_HIDDEN && final == SHELL_CONTROLS_STATE_WINDOW_PICKER)
    {
      shell_overview_show (shell_overview_get_default ());
    }
  else if (final == SHELL_CONTROLS_STATE_HIDDEN)
    {
      shell_overview_hide (shell_overview_get_default ());
    }
  else
    {
      g_object_set_data (G_OBJECT (self), "shell-shift-final", GINT_TO_POINTER (final));
      shell_ease_adjustment_full (ST_ADJUSTMENT (self->state_adjustment), final,
                                  SHELL_OVERVIEW_SIDE_CONTROLS_ANIMATION_TIME,
                                  CLUTTER_EASE_OUT_QUAD, on_shift_done, g_object_ref (self));
    }
}

static void
on_overlay_key (ShellOverviewControls *self)
{
  TransitionParams params;
  double time, time_diff;
  gboolean enable_animations, should_shift;

  if (g_settings_get_boolean (self->a11y_settings, "stickykeys-enable"))
    return;

  params = get_transition_params (self->state_adjustment);

  time = g_get_monotonic_time () / 1000.0;
  time_diff = time - self->last_overlay_key_time;
  self->last_overlay_key_time = time;

  enable_animations = st_settings_get_enable_animations (st_settings_get ());
  should_shift = enable_animations
                 ? params.transitioning && params.final > params.initial
                 : shell_overview_get_visible (shell_overview_get_default ()) && time_diff < SHELL_OVERVIEW_ANIMATION_TIME;

  if (should_shift)
    shift_state (self, META_MOTION_UP);
  else
    shell_overview_toggle (shell_overview_get_default ());
}

static void
on_toggle_application_view (MetaDisplay        *display,
                            MetaWindow         *window,
                            const ClutterEvent *event,
                            MetaKeyBinding     *binding,
                            gpointer            data)
{
  ShellOverviewControls *self = data;

  if (shell_overview_get_visible (shell_overview_get_default ()))
    st_button_set_checked (self->show_apps_button, !st_button_get_checked (self->show_apps_button));
  else
    shell_overview_show_state (shell_overview_get_default (), SHELL_CONTROLS_STATE_APP_GRID);
}

static void
on_shift_overview_up (MetaDisplay        *display,
                      MetaWindow         *window,
                      const ClutterEvent *event,
                      MetaKeyBinding     *binding,
                      gpointer            data)
{
  shift_state (data, META_MOTION_UP);
}

static void
on_shift_overview_down (MetaDisplay        *display,
                        MetaWindow         *window,
                        const ClutterEvent *event,
                        MetaKeyBinding     *binding,
                        gpointer            data)
{
  shift_state (data, META_MOTION_DOWN);
}

static void
focus_apps (guint32  timestamp,
            gpointer data)
{
  ShellOverviewControls *self = data;

  st_button_set_checked (self->show_apps_button, TRUE);
  st_widget_navigate_focus (ST_WIDGET (self->app_display), NULL, ST_DIR_TAB_FORWARD, FALSE);
}

static void
focus_windows (guint32  timestamp,
               gpointer data)
{
  ShellOverviewControls *self = data;

  st_button_set_checked (self->show_apps_button, FALSE);
  st_widget_navigate_focus (ST_WIDGET (self->workspaces_display), NULL, ST_DIR_TAB_FORWARD, FALSE);
}

static gboolean
shell_overview_controls_navigate_focus (StWidget        *widget,
                                        ClutterActor    *from,
                                        StDirectionType  direction)
{
  ShellOverviewControls *self = SHELL_OVERVIEW_CONTROLS (widget);
  TransitionParams params;
  ClutterActor *keynav_display;

  if (from)
    return FALSE;

  params = get_transition_params (self->state_adjustment);
  if (params.final == SHELL_CONTROLS_STATE_WINDOW_PICKER)
    keynav_display = CLUTTER_ACTOR (self->workspaces_display);
  else if (params.final == SHELL_CONTROLS_STATE_APP_GRID)
    keynav_display = CLUTTER_ACTOR (self->app_display);
  else
    return FALSE;

  clutter_actor_grab_key_focus (keynav_display);
  return TRUE;
}

static void
shell_overview_controls_key_focus_in (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_overview_controls_parent_class)->key_focus_in (actor);
  st_widget_navigate_focus (ST_WIDGET (actor), NULL, ST_DIR_TAB_FORWARD, FALSE);
}

static void
shell_overview_controls_unmap (ClutterActor *actor)
{
  ShellOverviewControls *self = SHELL_OVERVIEW_CONTROLS (actor);

  CLUTTER_ACTOR_CLASS (shell_overview_controls_parent_class)->unmap (actor);
  if (self->workspaces_display)
    clutter_actor_hide (CLUTTER_ACTOR (self->workspaces_display));
}

static void
shell_overview_controls_get_property (GObject    *object,
                                      guint       prop_id,
                                      GValue     *value,
                                      GParamSpec *pspec)
{
  ShellOverviewControls *self = SHELL_OVERVIEW_CONTROLS (object);

  switch (prop_id)
    {
    case PROP_DASH:
      g_value_set_object (value, self->dash);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_overview_controls_destroy (ClutterActor *actor)
{
  ShellOverviewControls *self = SHELL_OVERVIEW_CONTROLS (actor);

  self->search_entry_bin = NULL;
  self->app_display = NULL;
  self->dash = NULL;
  self->search_controller = NULL;
  self->thumbnails_box = NULL;
  self->workspaces_display = NULL;

  CLUTTER_ACTOR_CLASS (shell_overview_controls_parent_class)->destroy (actor);
}

static void
shell_overview_controls_finalize (GObject *object)
{
  ShellOverviewControls *self = SHELL_OVERVIEW_CONTROLS (object);

  g_clear_object (&self->workspace_adjustment);
  g_clear_object (&self->state_adjustment);
  g_clear_object (&self->a11y_settings);

  G_OBJECT_CLASS (shell_overview_controls_parent_class)->finalize (object);
}

static void
shell_overview_controls_class_init (ShellOverviewControlsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->get_property = shell_overview_controls_get_property;
  object_class->finalize = shell_overview_controls_finalize;

  actor_class->key_focus_in = shell_overview_controls_key_focus_in;
  actor_class->unmap = shell_overview_controls_unmap;
  actor_class->destroy = shell_overview_controls_destroy;

  widget_class->navigate_focus = shell_overview_controls_navigate_focus;

  props[PROP_DASH] =
    g_param_spec_object ("dash", NULL, NULL, ST_TYPE_WIDGET,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_overview_controls_init (ShellOverviewControls *self)
{
}

/**
 * shell_overview_controls_new:
 *
 * Returns: the overview's contents
 */
ShellOverviewControls *
shell_overview_controls_new (void)
{
  ShellGlobal *global = shell_global_get ();
  ShellWindowManager *wm = shell_window_manager_get_default ();
  ShellCtrlAltTabManager *ctrl_alt_tab = shell_ctrl_alt_tab_manager_get_default ();
  ShellOverviewControls *self;
  ShellControlsManagerLayout *layout;
  g_autoptr (GSettings) keybindings = NULL;
  int primary_index = shell_layout_manager_get_primary_index (shell_layout_manager_get_default ());

  self = g_object_new (SHELL_TYPE_OVERVIEW_CONTROLS,
                       "style-class", "controls-manager",
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       "clip-to-allocation", TRUE,
                       "reactive", TRUE,
                       NULL);

  self->search_entry = shell_search_entry_new ();
  clutter_actor_set_offscreen_redirect (CLUTTER_ACTOR (self->search_entry),
                                        CLUTTER_OFFSCREEN_REDIRECT_ALWAYS);
  self->search_entry_bin = g_object_new (ST_TYPE_BIN,
                                         "child", self->search_entry,
                                         "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                         NULL);

  self->dash = shell_dash_new ();
  self->show_apps_button = shell_dash_get_show_apps_button (self->dash);

  self->workspace_adjustment =
    shell_window_manager_create_workspaces_adjustment (shell_window_manager_get_default (),
                                                       CLUTTER_ACTOR (self));

  self->state_adjustment = shell_overview_adjustment_new (CLUTTER_ACTOR (self));
  g_signal_connect_object (self->state_adjustment, "notify::value",
                           G_CALLBACK (update), self, G_CONNECT_SWAPPED);

  self->search_controller = shell_search_controller_new (self->search_entry, self->show_apps_button);
  g_signal_connect_object (self->search_controller, "notify::search-active",
                           G_CALLBACK (on_search_changed), self, G_CONNECT_SWAPPED);

  self->thumbnails_box = shell_thumbnails_box_new (self->workspace_adjustment, primary_index);
  g_signal_connect_object (self->thumbnails_box, "notify::should-show",
                           G_CALLBACK (on_thumbnails_should_show), self, G_CONNECT_SWAPPED);

  self->workspaces_display = shell_workspaces_display_new (self, self->workspace_adjustment,
                                                           self->state_adjustment);
  self->app_display = shell_app_display_new ();

  clutter_actor_add_child (CLUTTER_ACTOR (self), self->search_entry_bin);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->app_display));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->dash));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->search_controller));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->thumbnails_box));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->workspaces_display));

  st_focus_manager_add_group (shell_global_get_focus_manager (global), ST_WIDGET (self));

  layout = g_object_new (SHELL_TYPE_CONTROLS_MANAGER_LAYOUT, NULL);
  layout->search_entry = self->search_entry_bin;
  layout->app_display = CLUTTER_ACTOR (self->app_display);
  layout->workspaces_display = CLUTTER_ACTOR (self->workspaces_display);
  layout->workspaces_thumbnails = self->thumbnails_box;
  layout->search_controller = CLUTTER_ACTOR (self->search_controller);
  layout->dash = self->dash;
  layout->state_adjustment = self->state_adjustment;
  self->layout = layout;
  g_signal_connect_object (self->state_adjustment, "notify::value",
                           G_CALLBACK (clutter_layout_manager_layout_changed), layout,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_display (global), "workareas-changed",
                           G_CALLBACK (update_work_area_box), layout, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_layout_manager_get_default (), "monitors-changed",
                           G_CALLBACK (on_monitors_changed), self, G_CONNECT_SWAPPED);
  update_work_area_box (layout);
  clutter_actor_set_layout_manager (CLUTTER_ACTOR (self), CLUTTER_LAYOUT_MANAGER (layout));

  g_signal_connect_object (self->show_apps_button, "notify::checked",
                           G_CALLBACK (on_show_apps_button_toggled), self, G_CONNECT_SWAPPED);

  shell_ctrl_alt_tab_manager_add_group_full (ctrl_alt_tab, CLUTTER_ACTOR (self->app_display),
                                             _("Apps"), "shell-focus-app-grid-symbolic",
                                             SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE,
                                             CLUTTER_ACTOR (self), focus_apps, self, NULL);
  shell_ctrl_alt_tab_manager_add_group_full (ctrl_alt_tab, CLUTTER_ACTOR (self->workspaces_display),
                                             _("Windows"), "shell-focus-windows-symbolic",
                                             SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE,
                                             CLUTTER_ACTOR (self), focus_windows, self, NULL);

  self->a11y_settings = g_settings_new (A11Y_KEYBOARD_SCHEMA);

  g_signal_connect_object (shell_global_get_display (global), "overlay-key",
                           G_CALLBACK (on_overlay_key), self, G_CONNECT_SWAPPED);

  keybindings = g_settings_new (SHELL_KEYBINDINGS_SCHEMA);
  if (wm)
    {
      guint modes = SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW;

      shell_window_manager_add_keybinding (wm, "toggle-application-view", keybindings,
                               META_KEY_BINDING_IGNORE_AUTOREPEAT, modes,
                               on_toggle_application_view, self, NULL);
      shell_window_manager_add_keybinding (wm, "shift-overview-up", keybindings,
                               META_KEY_BINDING_IGNORE_AUTOREPEAT, modes,
                               on_shift_overview_up, self, NULL);
      shell_window_manager_add_keybinding (wm, "shift-overview-down", keybindings,
                               META_KEY_BINDING_IGNORE_AUTOREPEAT, modes,
                               on_shift_overview_down, self, NULL);
    }

  update (self);

  return self;
}

void
shell_overview_controls_prepare_to_enter_overview (ShellOverviewControls *self)
{
  shell_search_controller_prepare_to_enter_overview (self->search_controller);
  shell_workspaces_display_prepare_to_enter_overview (self->workspaces_display);
}

void
shell_overview_controls_prepare_to_leave_overview (ShellOverviewControls *self)
{
  shell_search_controller_prepare_to_leave_overview (self->search_controller);
  shell_workspaces_display_prepare_to_leave_overview (self->workspaces_display);
}

static void
on_transition_done (StAdjustment *adjustment,
                    gboolean      finished,
                    gpointer      data)
{
  /* A new swipe stopping the ease takes the overview over */
  if (finished)
    shell_overview_transition_done (shell_overview_get_default ());
}

static void
on_animated_to_overview (StAdjustment *adjustment,
                         gboolean      finished,
                         gpointer      data)
{
  /* Runs however the ease ends, as GNOME's onStopped did: a second Super press
   * or Super+A cuts it short with a shift, and the overview must still finish
   * showing or it stays covered and refuses to hide. */
  shell_overview_transition_done (shell_overview_get_default ());
}

/**
 * shell_overview_controls_animate_to_overview:
 * @self: the controls
 * @state: the state to show
 *
 * Animates from hidden to @state, then tells the overview.
 */
void
shell_overview_controls_animate_to_overview (ShellOverviewControls *self,
                                             ShellControlsState     state)
{
  StAdjustment *adjustment = ST_ADJUSTMENT (self->state_adjustment);

  self->ignore_show_apps_button_toggle = TRUE;

  st_adjustment_set_value (adjustment, SHELL_CONTROLS_STATE_HIDDEN);
  shell_ease_adjustment_full (adjustment, state, SHELL_OVERVIEW_ANIMATION_TIME,
                              CLUTTER_EASE_OUT_SINE, on_animated_to_overview, NULL);

  st_button_set_checked (self->show_apps_button, state == SHELL_CONTROLS_STATE_APP_GRID);

  self->ignore_show_apps_button_toggle = FALSE;
}

static void
on_animated_from_overview (StAdjustment *adjustment,
                           gboolean      finished,
                           gpointer      data)
{
  ShellOverviewControls *self = data;

  if (self->show_apps_button)
    st_button_set_checked (self->show_apps_button, FALSE);
  self->ignore_show_apps_button_toggle = FALSE;
  shell_overview_transition_done (shell_overview_get_default ());
  g_object_unref (self);
}

/**
 * shell_overview_controls_animate_from_overview:
 * @self: the controls
 *
 * Animates to hidden, then tells the overview.
 */
void
shell_overview_controls_animate_from_overview (ShellOverviewControls *self)
{
  self->ignore_show_apps_button_toggle = TRUE;

  shell_ease_adjustment_full (ST_ADJUSTMENT (self->state_adjustment), SHELL_CONTROLS_STATE_HIDDEN,
                              SHELL_OVERVIEW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                              on_animated_from_overview, g_object_ref (self));
}

/* The startup animation */

static void
startup_step_done (ShellOverviewControls *self)
{
  if (--self->startup_pending > 0)
    return;

  shell_overview_startup_animation_done (shell_overview_get_default ());
  g_object_unref (self);
}

static void
on_startup_adjustment_done (StAdjustment *adjustment,
                            gboolean      finished,
                            gpointer      data)
{
  startup_step_done (data);
}

static void
on_startup_actor_done (ClutterActor *actor,
                       gboolean      finished,
                       gpointer      data)
{
  startup_step_done (data);
}

static void
run_startup_after_allocation (gpointer data)
{
  ShellOverviewControls *self = data;
  ShellLayoutMonitor *primary = shell_layout_manager_get_primary_monitor (shell_layout_manager_get_default ());
  g_auto (GValue) v = G_VALUE_INIT;
  float x, y, y_offset;

  /* Opacity */
  self->startup_pending++;
  shell_ease_opacity (CLUTTER_ACTOR (self), 255, STARTUP_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_startup_actor_done, self);

  /* Search bar falls from the ceiling */
  clutter_actor_get_transformed_position (self->search_entry_bin, &x, &y);
  y_offset = y - (primary ? shell_layout_monitor_get_y (primary) : 0);
  clutter_actor_set_translation (self->search_entry_bin, 0,
                                 -(y_offset + clutter_actor_get_height (self->search_entry_bin)), 0);
  self->startup_pending++;
  shell_ease_float (self->search_entry_bin, "translation-y", 0, STARTUP_ANIMATION_TIME,
                    CLUTTER_EASE_OUT_QUAD, on_startup_actor_done, self);

  /* The dash rises from the bottom. This is the last animation to finish */
  clutter_actor_set_translation (CLUTTER_ACTOR (self->dash), 0,
                                 clutter_actor_get_height (CLUTTER_ACTOR (self->dash)) +
                                 clutter_actor_get_margin_bottom (CLUTTER_ACTOR (self->dash)), 0);
  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, 0);
  self->startup_pending++;
  shell_ease_property_full (CLUTTER_ACTOR (self->dash), "translation-y", &v,
                            STARTUP_ANIMATION_TIME, STARTUP_ANIMATION_TIME, FALSE,
                            CLUTTER_EASE_OUT_QUAD, on_startup_actor_done, self);

  /* The allocation step itself */
  startup_step_done (self);
}

/**
 * shell_overview_controls_run_startup_animation:
 * @self: the controls
 *
 * Animates in at login, then tells the overview.
 */
void
shell_overview_controls_run_startup_animation (ShellOverviewControls *self)
{
  StAdjustment *adjustment = ST_ADJUSTMENT (self->state_adjustment);

  g_object_ref (self);
  /* One for the allocation */
  self->startup_pending = 1;

  self->ignore_show_apps_button_toggle = TRUE;

  shell_overview_controls_prepare_to_enter_overview (self);

  st_adjustment_set_value (adjustment, SHELL_CONTROLS_STATE_HIDDEN);
  self->startup_pending++;
  shell_ease_adjustment_full (adjustment, SHELL_CONTROLS_STATE_WINDOW_PICKER,
                              SHELL_OVERVIEW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                              on_startup_adjustment_done, self);

  st_button_set_checked (self->show_apps_button, FALSE);
  self->ignore_show_apps_button_toggle = FALSE;

  /* Set the opacity here to avoid a 1-frame flicker */
  clutter_actor_set_opacity (CLUTTER_ACTOR (self), 0);

  /* We can't run the animation before the first allocation happens */
  self->layout->post_allocation = run_startup_after_allocation;
  self->layout->post_allocation_data = self;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self->layout));
}

/**
 * shell_overview_controls_gesture_begin:
 * @self: the controls
 * @tracker: the swipe tracker
 *
 * A swipe between states starts.
 */
void
shell_overview_controls_gesture_begin (ShellOverviewControls *self,
                                       ShellSwipeTracker     *tracker)
{
  StAdjustment *adjustment = ST_ADJUSTMENT (self->state_adjustment);
  static const double points[] = {
    SHELL_CONTROLS_STATE_HIDDEN,
    SHELL_CONTROLS_STATE_WINDOW_PICKER,
    SHELL_CONTROLS_STATE_APP_GRID,
  };
  float base_distance = clutter_actor_get_height (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
  double progress = st_adjustment_get_value (adjustment);
  ClutterTransition *transition = st_adjustment_get_transition (adjustment, "value");
  double cancel_progress;

  if (transition)
    {
      const GValue *final = clutter_interval_peek_final_value (clutter_transition_get_interval (transition));

      cancel_progress = g_value_get_double (final);
    }
  else
    {
      cancel_progress = round (progress);
    }
  st_adjustment_remove_transition (adjustment, "value");

  shell_swipe_tracker_confirm_swipe (tracker, base_distance, points, G_N_ELEMENTS (points),
                                     progress, cancel_progress);
  shell_overview_controls_prepare_to_enter_overview (self);
  shell_overview_adjustment_set_gesture_in_progress (self->state_adjustment, TRUE);
}

void
shell_overview_controls_gesture_progress (ShellOverviewControls *self,
                                          double                 progress)
{
  st_adjustment_set_value (ST_ADJUSTMENT (self->state_adjustment), progress);
}

/**
 * shell_overview_controls_gesture_end:
 * @self: the controls
 * @target: the state to end in
 * @duration: the animation time
 *
 * The swipe ended: animates to @target, then tells the overview.
 */
void
shell_overview_controls_gesture_end (ShellOverviewControls *self,
                                     double                 target,
                                     guint                  duration)
{
  StAdjustment *adjustment = ST_ADJUSTMENT (self->state_adjustment);

  if (target == SHELL_CONTROLS_STATE_HIDDEN)
    shell_overview_controls_prepare_to_leave_overview (self);

  st_button_set_checked (self->show_apps_button, target == SHELL_CONTROLS_STATE_APP_GRID);

  st_adjustment_remove_transition (adjustment, "value");
  shell_ease_adjustment_full (adjustment, target, duration, CLUTTER_EASE_OUT_CUBIC,
                              on_transition_done, NULL);

  shell_overview_adjustment_set_gesture_in_progress (self->state_adjustment, FALSE);
}

/**
 * shell_overview_controls_get_workspaces_box_for_state:
 * @self: the controls
 * @state: an overview state
 *
 * Returns: (transfer full): the workspaces' box in @state, relative to @self
 */
ClutterActorBox *
shell_overview_controls_get_workspaces_box_for_state (ShellOverviewControls *self,
                                                      ShellControlsState     state)
{
  return clutter_actor_box_copy (&self->layout->cached_workspace_boxes[state]);
}

void
shell_overview_controls_focus_search (ShellOverviewControls *self)
{
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->search_entry));
}

void
shell_overview_controls_select_app (ShellOverviewControls *self,
                                    const char            *app_id)
{
  shell_app_display_select_app (self->app_display, app_id);
}

int
shell_overview_controls_get_dash_icon_size (ShellOverviewControls *self)
{
  return shell_dash_get_icon_size (self->dash);
}

/**
 * shell_overview_controls_get_dash:
 * @self: the controls
 *
 * Returns: (transfer none): the dash
 */
StWidget *
shell_overview_controls_get_dash (ShellOverviewControls *self)
{
  return ST_WIDGET (self->dash);
}
