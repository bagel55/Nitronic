/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The overview: showing and hiding it, its modal grab, the drags in it,
 * and switching to a window held under a drag from an application.
 */
#include "config.h"

#include <math.h>
#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/compositor.h>
#include <meta/keybindings.h>
#include <meta/meta-workspace-manager.h>
#include <meta/meta-window-actor.h>
#include <meta/workspace.h>

#include "shell-action-modes.h"
#include "shell-date-menu.h"
#include "shell-dnd.h"
#include "shell-enum-types.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-monitor-constraint.h"
#include "shell-overview.h"
#include "shell-session-mode.h"
#include "shell-window-preview.h"
#include "shell-wm.h"

#define DND_WINDOW_SWITCH_TIMEOUT 750
#define OVERVIEW_ACTIVATION_TIMEOUT 0.5

/* ShellOverviewAdjustment */

struct _ShellOverviewAdjustment
{
  StAdjustment parent_instance;

  gboolean gesture_in_progress;
};

G_DEFINE_FINAL_TYPE (ShellOverviewAdjustment, shell_overview_adjustment, ST_TYPE_ADJUSTMENT)

enum
{
  ADJ_PROP_0,
  ADJ_PROP_GESTURE_IN_PROGRESS,
  ADJ_N_PROPS
};

static GParamSpec *adj_props[ADJ_N_PROPS];

static void
shell_overview_adjustment_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellOverviewAdjustment *self = SHELL_OVERVIEW_ADJUSTMENT (object);

  switch (prop_id)
    {
    case ADJ_PROP_GESTURE_IN_PROGRESS:
      g_value_set_boolean (value, self->gesture_in_progress);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_overview_adjustment_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellOverviewAdjustment *self = SHELL_OVERVIEW_ADJUSTMENT (object);

  switch (prop_id)
    {
    case ADJ_PROP_GESTURE_IN_PROGRESS:
      shell_overview_adjustment_set_gesture_in_progress (self, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_overview_adjustment_class_init (ShellOverviewAdjustmentClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_overview_adjustment_get_property;
  object_class->set_property = shell_overview_adjustment_set_property;

  adj_props[ADJ_PROP_GESTURE_IN_PROGRESS] =
    g_param_spec_boolean ("gesture-in-progress", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, ADJ_N_PROPS, adj_props);
}

static void
shell_overview_adjustment_init (ShellOverviewAdjustment *self)
{
}

/**
 * shell_overview_adjustment_new:
 * @actor: (nullable): the actor whose frame clock drives transitions
 *
 * Returns: (transfer full): a new adjustment, at the window picker
 */
ShellOverviewAdjustment *
shell_overview_adjustment_new (ClutterActor *actor)
{
  return g_object_new (SHELL_TYPE_OVERVIEW_ADJUSTMENT,
                       "actor", actor,
                       "value", (double) SHELL_CONTROLS_STATE_WINDOW_PICKER,
                       "lower", (double) SHELL_CONTROLS_STATE_HIDDEN,
                       "upper", (double) SHELL_CONTROLS_STATE_APP_GRID,
                       NULL);
}

gboolean
shell_overview_adjustment_get_gesture_in_progress (ShellOverviewAdjustment *self)
{
  return self->gesture_in_progress;
}

void
shell_overview_adjustment_set_gesture_in_progress (ShellOverviewAdjustment *self,
                                                   gboolean                 in_progress)
{
  if (self->gesture_in_progress == !!in_progress)
    return;
  self->gesture_in_progress = !!in_progress;
  g_object_notify_by_pspec (G_OBJECT (self), adj_props[ADJ_PROP_GESTURE_IN_PROGRESS]);
}

/**
 * shell_overview_adjustment_get_state_transition_params:
 * @self: a #ShellOverviewAdjustment
 * @current_state: (out) (optional): the current value
 * @initial_state: (out) (optional): the state the transition comes from
 * @final_state: (out) (optional): the state the transition goes to
 * @progress: (out) (optional): how far along, 0 to 1
 *
 * Returns: whether a transition or gesture is in progress
 */
gboolean
shell_overview_adjustment_get_state_transition_params (ShellOverviewAdjustment *self,
                                                       double                  *current_state,
                                                       int                     *initial_state,
                                                       int                     *final_state,
                                                       double                  *progress)
{
  double current = st_adjustment_get_value (ST_ADJUSTMENT (self));
  ClutterTransition *transition = st_adjustment_get_transition (ST_ADJUSTMENT (self), "value");
  double initial = current, final = current;
  int initial_i, final_i, length;

  if (transition)
    {
      ClutterInterval *interval = clutter_transition_get_interval (transition);

      initial = g_value_get_double (clutter_interval_peek_initial_value (interval));
      final = g_value_get_double (clutter_interval_peek_final_value (interval));
    }

  if (initial > final)
    {
      initial_i = (int) ceil (initial);
      final_i = (int) floor (final);
    }
  else
    {
      initial_i = (int) floor (initial);
      final_i = (int) ceil (final);
    }

  length = ABS (final_i - initial_i);

  if (current_state)
    *current_state = current;
  if (initial_state)
    *initial_state = initial_i;
  if (final_state)
    *final_state = final_i;
  if (progress)
    *progress = length > 0 ? fabs ((current - initial_i) / length) : 1;

  return transition != NULL || self->gesture_in_progress;
}

/* ShellOverviewControls */

G_DEFINE_INTERFACE (ShellOverviewControls, shell_overview_controls, CLUTTER_TYPE_ACTOR)

static void
shell_overview_controls_default_init (ShellOverviewControlsInterface *iface)
{
}

#define CONTROLS_CALL(self, vfunc, ...)                                          \
  G_STMT_START {                                                                 \
    ShellOverviewControlsInterface *_iface = SHELL_OVERVIEW_CONTROLS_GET_IFACE (self); \
    if (_iface->vfunc)                                                           \
      _iface->vfunc (self, ##__VA_ARGS__);                                       \
  } G_STMT_END

/**
 * shell_overview_controls_get_workspaces_box_for_state:
 * @self: a #ShellOverviewControls
 * @state: an overview state
 *
 * Returns: (transfer full): the workspaces' box in @state, relative to @self
 */
ClutterActorBox *
shell_overview_controls_get_workspaces_box_for_state (ShellOverviewControls *self,
                                                      ShellControlsState     state)
{
  ShellOverviewControlsInterface *iface = SHELL_OVERVIEW_CONTROLS_GET_IFACE (self);

  if (!iface->get_workspaces_box_for_state)
    return clutter_actor_box_new (0, 0, 0, 0);
  return iface->get_workspaces_box_for_state (self, state);
}

/* ShellOverview */

typedef enum
{
  SHOWN_STATE_HIDDEN,
  SHOWN_STATE_HIDING,
  SHOWN_STATE_SHOWING,
  SHOWN_STATE_SHOWN,
} ShownState;

typedef enum
{
  PENDING_NONE,
  PENDING_SHOW_DONE,
  PENDING_HIDE_DONE,
  PENDING_STARTUP,
} PendingDone;

struct _ShellOverview
{
  GObject parent_instance;

  gboolean init_called;
  GType controls_type;
  gboolean is_dummy;
  gboolean created;

  ClutterActor *overview_actor;
  ShellOverviewControls *controls;
  ClutterActor *cover_pane;
  ShellSwipeTracker *swipe_tracker;

  double activation_time;
  gboolean visible;          /* animating to the overview, in it, or animating out */
  gboolean shown;            /* show() and not hide() */
  gboolean modal;            /* have a modal grab */
  gboolean animation_in_progress;
  gboolean visible_target;
  ShownState shown_state;
  ClutterGrab *grab;

  gboolean in_xdnd_drag;
  gboolean in_item_drag;
  gboolean in_window_drag;
  gulong drag_motion_id;
  int last_active_workspace_index;
  guint window_switch_timeout_id;
  guint32 window_switch_timestamp;
  MetaWindow *last_hovered_window;

  PendingDone pending;
  GTask *startup_task;
};

G_DEFINE_FINAL_TYPE (ShellOverview, shell_overview, G_TYPE_OBJECT)

enum
{
  PROP_0,
  PROP_VISIBLE,
  PROP_VISIBLE_TARGET,
  PROP_ANIMATION_IN_PROGRESS,
  PROP_CLOSING,
  PROP_IS_DUMMY,
  PROP_CONTROLS,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

enum
{
  SHOWING,
  SHOWN,
  HIDING,
  HIDDEN,
  ITEM_DRAG_BEGIN,
  ITEM_DRAG_CANCELLED,
  ITEM_DRAG_END,
  WINDOW_DRAG_BEGIN,
  WINDOW_DRAG_CANCELLED,
  WINDOW_DRAG_END,
  WINDOWS_RESTACKED,
  SCROLL_EVENT,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

static ShellLayoutManager *
layout (void)
{
  return shell_layout_manager_get_default ();
}

static ClutterActor *
overview_group (void)
{
  return shell_layout_manager_get_overview_group (layout ());
}

static void animate_visible (ShellOverview *self, ShellControlsState state);
static void animate_not_visible (ShellOverview *self);

static void
notify_flags (ShellOverview *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_VISIBLE]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_VISIBLE_TARGET]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ANIMATION_IN_PROGRESS]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_CLOSING]);
}

static void
change_shown_state (ShellOverview *self, ShownState state)
{
  static const guint allowed[] = {
    [SHOWN_STATE_HIDDEN] = 1 << SHOWN_STATE_SHOWING,
    [SHOWN_STATE_HIDING] = 1 << SHOWN_STATE_HIDDEN | 1 << SHOWN_STATE_SHOWING,
    [SHOWN_STATE_SHOWING] = 1 << SHOWN_STATE_SHOWN | 1 << SHOWN_STATE_HIDING,
    [SHOWN_STATE_SHOWN] = 1 << SHOWN_STATE_HIDING,
  };
  static const guint state_signals[] = {
    [SHOWN_STATE_HIDDEN] = HIDDEN,
    [SHOWN_STATE_HIDING] = HIDING,
    [SHOWN_STATE_SHOWING] = SHOWING,
    [SHOWN_STATE_SHOWN] = SHOWN,
  };
  MetaCompositor *compositor = shell_global_get_compositor (shell_global_get ());

  if (!(allowed[self->shown_state] & (1 << state)))
    {
      g_critical ("Invalid overview shown transition from %d to %d", self->shown_state, state);
      return;
    }

  if (self->shown_state == SHOWN_STATE_HIDDEN)
    meta_compositor_disable_unredirect (compositor);
  else if (state == SHOWN_STATE_HIDDEN)
    meta_compositor_enable_unredirect (compositor);

  self->shown_state = state;
  notify_flags (self);
  g_signal_emit (self, signals[state_signals[state]], 0);
}

static void
set_panel_style (const char *style)
{
  ClutterActor *panel_box = shell_layout_manager_get_panel_box (layout ());
  ClutterActor *panel;

  if (!panel_box)
    return;

  for (panel = clutter_actor_get_first_child (panel_box); panel;
       panel = clutter_actor_get_next_sibling (panel))
    {
      if (ST_IS_WIDGET (panel) && g_strcmp0 (clutter_actor_get_name (panel), "panel") == 0)
        {
          st_widget_set_style (ST_WIDGET (panel), style);
          return;
        }
    }
}

static void
show_cover_pane (ShellOverview *self)
{
  clutter_actor_set_child_above_sibling (overview_group (), self->cover_pane, NULL);
  clutter_actor_show (self->cover_pane);
}

/* Grab changes wait for the end of animations, so that the release of a
 * click that removed the overview does not go to an application. */
static gboolean
sync_grab (ShellOverview *self)
{
  ShellGlobal *global = shell_global_get ();

  if (self->animation_in_progress)
    return TRUE;

  if (self->shown)
    {
      gboolean should_be_modal = !self->in_xdnd_drag;

      if (should_be_modal && !self->modal)
        {
          if (meta_display_is_grabbed (shell_global_get_display (global)))
            {
              shell_overview_hide (self);
              return FALSE;
            }

          self->grab = shell_global_push_modal (global, CLUTTER_ACTOR (shell_global_get_stage (global)),
                                                SHELL_ACTION_MODE_OVERVIEW);
          self->modal = TRUE;
        }
    }
  else if (self->modal)
    {
      shell_global_pop_modal (global, self->grab);
      self->grab = NULL;
      self->modal = FALSE;
    }
  return TRUE;
}

static void
show_done (ShellOverview *self)
{
  self->animation_in_progress = FALSE;
  clutter_actor_hide (self->cover_pane);

  if (self->shown_state != SHOWN_STATE_SHOWN)
    change_shown_state (self, SHOWN_STATE_SHOWN);
  else
    notify_flags (self);

  /* Handle calls to hide while showing */
  if (!self->shown)
    animate_not_visible (self);

  sync_grab (self);
}

static void
hide_done (ShellOverview *self)
{
  clutter_actor_hide (self->cover_pane);

  self->visible = FALSE;
  self->animation_in_progress = FALSE;

  /* Handle calls to show while hiding */
  if (self->shown)
    {
      change_shown_state (self, SHOWN_STATE_HIDDEN);
      animate_visible (self, SHELL_CONTROLS_STATE_WINDOW_PICKER);
    }
  else
    {
      shell_layout_manager_hide_overview (layout ());
      change_shown_state (self, SHOWN_STATE_HIDDEN);
    }

  set_panel_style (NULL);

  sync_grab (self);
}

static void
startup_done (ShellOverview *self)
{
  g_autoptr (GTask) task = g_steal_pointer (&self->startup_task);

  /* Hidden during the startup animation */
  if (self->shown_state == SHOWN_STATE_SHOWING)
    {
      if (!sync_grab (self))
        shell_overview_hide (self);
      else
        {
          set_panel_style (NULL);
          change_shown_state (self, SHOWN_STATE_SHOWN);
        }
    }

  if (task)
    g_task_return_boolean (task, TRUE);
}

/**
 * shell_overview_transition_done:
 * @self: the #ShellOverview
 *
 * Called by the controls when an animation the overview asked for ended.
 */
void
shell_overview_transition_done (ShellOverview *self)
{
  PendingDone pending = self->pending;

  self->pending = PENDING_NONE;
  switch (pending)
    {
    case PENDING_SHOW_DONE:
      show_done (self);
      break;
    case PENDING_HIDE_DONE:
      hide_done (self);
      break;
    case PENDING_STARTUP:
      startup_done (self);
      break;
    case PENDING_NONE:
      break;
    }
}

static void
animate_visible (ShellOverview *self, ShellControlsState state)
{
  if (self->visible || self->animation_in_progress)
    return;

  self->visible = TRUE;
  self->animation_in_progress = TRUE;
  self->visible_target = TRUE;
  self->activation_time = g_get_monotonic_time () / (double) G_USEC_PER_SEC;

  show_cover_pane (self);

  CONTROLS_CALL (self->controls, prepare_to_enter_overview);
  change_shown_state (self, SHOWN_STATE_SHOWING);
  self->pending = PENDING_SHOW_DONE;
  CONTROLS_CALL (self->controls, animate_to_overview, state);
}

static void
animate_not_visible (ShellOverview *self)
{
  if (!self->visible || self->animation_in_progress)
    return;

  self->animation_in_progress = TRUE;
  self->visible_target = FALSE;

  show_cover_pane (self);

  CONTROLS_CALL (self->controls, prepare_to_leave_overview);
  change_shown_state (self, SHOWN_STATE_HIDING);
  self->pending = PENDING_HIDE_DONE;
  CONTROLS_CALL (self->controls, animate_from_overview);
}

/* Drags from applications: hovering a window switches to it */

static void
reset_window_switch_timeout (ShellOverview *self)
{
  g_clear_handle_id (&self->window_switch_timeout_id, g_source_remove);
}

static void
window_switch_timeout (gpointer data)
{
  ShellOverview *self = data;
  MetaWindow *window = self->last_hovered_window;

  self->window_switch_timeout_id = 0;
  if (window)
    shell_overview_activate_window (self, window, self->window_switch_timestamp, -1);
  shell_overview_hide (self);
  g_clear_weak_pointer (&self->last_hovered_window);
}

static MetaWindow *
window_of_target (ClutterActor *target)
{
  GObject *delegate = target ? shell_dnd_get_delegate (target) : NULL;
  MetaWindow *window = NULL;

  /* Window previews in the window picker, not in the thumbnails */
  if (delegate && SHELL_IS_WINDOW_PREVIEW (delegate))
    window = shell_window_preview_get_meta_window (SHELL_WINDOW_PREVIEW (delegate));
  return window;
}

static ShellDragMotionResult
on_drag_motion (ShellDnd *dnd, ShellDragEvent *event, ShellOverview *self)
{
  MetaWindow *window = window_of_target (shell_drag_event_get_target_actor (event));

  self->window_switch_timestamp = shell_global_get_current_time (shell_global_get ());

  if (window && window == self->last_hovered_window)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  g_clear_weak_pointer (&self->last_hovered_window);
  reset_window_switch_timeout (self);

  if (window)
    {
      g_set_weak_pointer (&self->last_hovered_window, window);
      self->window_switch_timeout_id =
        g_timeout_add_once (DND_WINDOW_SWITCH_TIMEOUT, window_switch_timeout, self);
      g_source_set_name_by_id (self->window_switch_timeout_id, "[nitronic] overview window switch");
    }

  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
on_xdnd_drag_begin (ShellOverview *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());

  self->in_xdnd_drag = TRUE;
  if (!self->drag_motion_id)
    self->drag_motion_id = g_signal_connect (shell_dnd_get_default (), "drag-motion",
                                             G_CALLBACK (on_drag_motion), self);
  /* Remember the workspace we started from */
  self->last_active_workspace_index = meta_workspace_manager_get_active_workspace_index (wsm);
}

static void
on_xdnd_drag_end (ShellOverview *self)
{
  self->in_xdnd_drag = FALSE;

  /* A drag cancelled in the overview goes back where it started */
  if (self->shown)
    {
      ShellGlobal *global = shell_global_get ();
      MetaWorkspace *ws =
        meta_workspace_manager_get_workspace_by_index (shell_global_get_workspace_manager (global),
                                                       self->last_active_workspace_index);
      if (ws)
        meta_workspace_activate (ws, shell_global_get_current_time (global));
      shell_overview_hide (self);
    }
  reset_window_switch_timeout (self);
  g_clear_weak_pointer (&self->last_hovered_window);
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());
  shell_overview_end_item_drag (self, NULL);
}

static gboolean
on_scroll_event (ClutterActor *actor, ClutterEvent *event, ShellOverview *self)
{
  g_signal_emit (self, signals[SCROLL_EVENT], 0, event);
  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_restacked (ShellOverview *self)
{
  g_autoptr (GHashTable) indices = g_hash_table_new (NULL, NULL);
  GList *stack = shell_global_get_window_actors (shell_global_get ());
  int i = 0;

  /* Keyed by stable sequence */
  for (GList *l = stack; l; l = l->next, i++)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      g_hash_table_insert (indices, GUINT_TO_POINTER (meta_window_get_stable_sequence (window)),
                           GINT_TO_POINTER (i));
    }
  g_list_free (stack);

  g_signal_emit (self, signals[WINDOWS_RESTACKED], 0, indices);
}

/* Swipes between the session and the overview states */

static void
on_gesture_begin (ShellSwipeTracker *tracker, guint monitor, ShellOverview *self)
{
  CONTROLS_CALL (self->controls, gesture_begin, tracker);
}

static void
on_gesture_update (ShellSwipeTracker *tracker, double progress, ShellOverview *self)
{
  if (progress == 0)
    return;

  if (!self->shown)
    {
      self->shown = TRUE;
      self->visible = TRUE;
      self->visible_target = TRUE;

      show_cover_pane (self);
      change_shown_state (self, SHOWN_STATE_SHOWING);

      shell_layout_manager_show_overview (layout ());
      sync_grab (self);

      self->animation_in_progress = TRUE;
      notify_flags (self);
    }

  CONTROLS_CALL (self->controls, gesture_progress, progress);
}

static void
on_gesture_end (ShellSwipeTracker *tracker, guint64 duration, double end_progress, ShellOverview *self)
{
  if (end_progress == 0)
    {
      g_autofree char *style = g_strdup_printf ("transition-duration: %" G_GUINT64_FORMAT "ms;", duration);

      self->shown = FALSE;
      self->visible_target = FALSE;
      change_shown_state (self, SHOWN_STATE_HIDING);
      set_panel_style (style);
      self->pending = PENDING_HIDE_DONE;
    }
  else
    {
      self->pending = PENDING_SHOW_DONE;
    }

  CONTROLS_CALL (self->controls, gesture_end, end_progress, (guint) duration);
}

static void
relayout (ShellOverview *self)
{
  ShellGlobal *global = shell_global_get ();

  /* Hide rather than reposition; showing again positions everything */
  shell_overview_hide (self);

  clutter_actor_set_position (self->cover_pane, 0, 0);
  clutter_actor_set_size (self->cover_pane,
                          shell_global_get_screen_width (global),
                          shell_global_get_screen_height (global));
}

static void
on_toggle_keybinding (MetaDisplay           *display,
                      MetaWindow            *window,
                      const ClutterEvent    *event,
                      MetaKeyBinding        *binding,
                      gpointer               data)
{
  shell_overview_toggle (data);
}

static void
do_init (ShellOverview *self)
{
  ShellGlobal *global = shell_global_get ();
  ShellWM *wm = shell_global_get_window_manager (global);
  g_autoptr (GSettings) keybindings = NULL;

  self->init_called = TRUE;

  if (self->is_dummy || self->overview_actor || !self->controls_type)
    return;

  /* Translators: This is the main view to select activities.
   * See also note for "Activities" string. */
  self->overview_actor = g_object_new (ST_TYPE_BOX_LAYOUT,
                                       "name", "overview",
                                       "accessible-name", _("Overview"),
                                       "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                       NULL);
  clutter_actor_add_constraint (self->overview_actor,
                                g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT, "primary", TRUE, NULL));

  self->controls = g_object_new (self->controls_type, NULL);
  clutter_actor_add_child (self->overview_actor, CLUTTER_ACTOR (self->controls));
  clutter_actor_add_child (overview_group (), self->overview_actor);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_CONTROLS]);

  g_signal_connect_object (layout (), "monitors-changed", G_CALLBACK (relayout),
                           self, G_CONNECT_SWAPPED);
  relayout (self);

  keybindings = g_settings_new ("io.github.bagel55.Nitronic.Shell.keybindings");
  if (wm)
    shell_wm_add_keybinding (wm, "toggle-overview", keybindings,
                             META_KEY_BINDING_IGNORE_AUTOREPEAT,
                             SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW,
                             on_toggle_keybinding, self, NULL);

  self->swipe_tracker = shell_swipe_tracker_new (CLUTTER_ACTOR (shell_global_get_stage (global)),
                                                 CLUTTER_ORIENTATION_VERTICAL,
                                                 SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW,
                                                 FALSE, FALSE, CLUTTER_PHASE_CAPTURE,
                                                 "Overview swipe tracker");
  shell_swipe_tracker_set_orientation (self->swipe_tracker, CLUTTER_ORIENTATION_VERTICAL);
  g_signal_connect (self->swipe_tracker, "begin", G_CALLBACK (on_gesture_begin), self);
  g_signal_connect (self->swipe_tracker, "update", G_CALLBACK (on_gesture_update), self);
  g_signal_connect (self->swipe_tracker, "end", G_CALLBACK (on_gesture_end), self);
}

static void
create_overview (ShellOverview *self)
{
  ShellGlobal *global = shell_global_get ();

  if (self->created || self->is_dummy)
    return;
  self->created = TRUE;

  self->activation_time = 0;
  self->visible = FALSE;
  self->shown = FALSE;
  self->modal = FALSE;
  self->animation_in_progress = FALSE;
  self->visible_target = FALSE;
  self->shown_state = SHOWN_STATE_HIDDEN;

  /* Raised to the top during transitions, so the overview is not
   * reactive then: double clicks on the dash, hover in workspaces... */
  self->cover_pane = clutter_actor_new ();
  clutter_actor_set_opacity (self->cover_pane, 0);
  clutter_actor_set_reactive (self->cover_pane, TRUE);
  clutter_actor_add_child (overview_group (), self->cover_pane);
  clutter_actor_hide (self->cover_pane);

  g_signal_connect_object (overview_group (), "scroll-event", G_CALLBACK (on_scroll_event), self, 0);
  g_signal_connect_object (shell_xdnd_handler_get_default (), "drag-begin",
                           G_CALLBACK (on_xdnd_drag_begin), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_xdnd_handler_get_default (), "drag-end",
                           G_CALLBACK (on_xdnd_drag_end), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_display (global), "restacked",
                           G_CALLBACK (on_restacked), self, G_CONNECT_SWAPPED);

  if (self->init_called)
    do_init (self);
}

static void
session_updated (ShellOverview *self)
{
  gboolean has_overview = shell_session_mode_get_has_overview (shell_session_mode_get_default ());

  if (!has_overview)
    shell_overview_hide (self);

  self->is_dummy = !has_overview;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_IS_DUMMY]);
  create_overview (self);
}

static void
shell_overview_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellOverview *self = SHELL_OVERVIEW (object);

  switch (prop_id)
    {
    case PROP_VISIBLE:
      g_value_set_boolean (value, self->visible);
      break;
    case PROP_VISIBLE_TARGET:
      g_value_set_boolean (value, self->visible_target);
      break;
    case PROP_ANIMATION_IN_PROGRESS:
      g_value_set_boolean (value, self->animation_in_progress);
      break;
    case PROP_CLOSING:
      g_value_set_boolean (value, shell_overview_get_closing (self));
      break;
    case PROP_IS_DUMMY:
      g_value_set_boolean (value, self->is_dummy);
      break;
    case PROP_CONTROLS:
      g_value_set_object (value, self->controls);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_overview_class_init (ShellOverviewClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags ro = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY;
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->get_property = shell_overview_get_property;

  /* Animating to the overview, in it, or animating out */
  props[PROP_VISIBLE] = g_param_spec_boolean ("visible", NULL, NULL, FALSE, ro);
  props[PROP_VISIBLE_TARGET] = g_param_spec_boolean ("visible-target", NULL, NULL, FALSE, ro);
  props[PROP_ANIMATION_IN_PROGRESS] =
    g_param_spec_boolean ("animation-in-progress", NULL, NULL, FALSE, ro);
  /* Animating out */
  props[PROP_CLOSING] = g_param_spec_boolean ("closing", NULL, NULL, FALSE, ro);
  /* The session mode has no overview */
  props[PROP_IS_DUMMY] = g_param_spec_boolean ("is-dummy", NULL, NULL, FALSE, ro);
  props[PROP_CONTROLS] = g_param_spec_object ("controls", NULL, NULL, SHELL_TYPE_OVERVIEW_CONTROLS, ro);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[SHOWING] = g_signal_new ("showing", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SHOWN] = g_signal_new ("shown", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[HIDING] = g_signal_new ("hiding", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[HIDDEN] = g_signal_new ("hidden", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[ITEM_DRAG_BEGIN] =
    g_signal_new ("item-drag-begin", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_OBJECT);
  signals[ITEM_DRAG_CANCELLED] =
    g_signal_new ("item-drag-cancelled", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_OBJECT);
  signals[ITEM_DRAG_END] =
    g_signal_new ("item-drag-end", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_OBJECT);
  signals[WINDOW_DRAG_BEGIN] =
    g_signal_new ("window-drag-begin", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, META_TYPE_WINDOW);
  signals[WINDOW_DRAG_CANCELLED] =
    g_signal_new ("window-drag-cancelled", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, META_TYPE_WINDOW);
  signals[WINDOW_DRAG_END] =
    g_signal_new ("window-drag-end", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, META_TYPE_WINDOW);
  /*
   * ShellOverview::windows-restacked:
   * @indices: (element-type guint int): stacking index by stable sequence
   */
  signals[WINDOWS_RESTACKED] =
    g_signal_new ("windows-restacked", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, G_TYPE_HASH_TABLE);
  signals[SCROLL_EVENT] =
    g_signal_new ("scroll-event", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, CLUTTER_TYPE_EVENT | G_SIGNAL_TYPE_STATIC_SCOPE);
}

static void
shell_overview_init (ShellOverview *self)
{
  self->shown_state = SHOWN_STATE_HIDDEN;
}

/**
 * shell_overview_get_default:
 *
 * Returns: (transfer none): the overview
 */
ShellOverview *
shell_overview_get_default (void)
{
  static ShellOverview *instance;

  if (!instance)
    {
      instance = g_object_new (SHELL_TYPE_OVERVIEW, NULL);
      g_signal_connect_object (shell_session_mode_get_default (), "updated",
                               G_CALLBACK (session_updated), instance, G_CONNECT_SWAPPED);
      session_updated (instance);
    }
  return instance;
}

/**
 * shell_overview_init_controls:
 * @self: the #ShellOverview
 * @controls_type: the type of the #ShellOverviewControls to show
 *
 * Builds the overview's contents. Kept separate from construction so the
 * contents can use the overview.
 */
void
shell_overview_init_controls (ShellOverview *self,
                              GType          controls_type)
{
  g_return_if_fail (g_type_is_a (controls_type, SHELL_TYPE_OVERVIEW_CONTROLS));

  self->controls_type = controls_type;
  do_init (self);
}

/**
 * shell_overview_get_controls:
 * @self: the #ShellOverview
 *
 * Returns: (transfer none) (nullable): the overview's contents
 */
ShellOverviewControls *
shell_overview_get_controls (ShellOverview *self)
{
  return self->controls;
}

gboolean
shell_overview_get_visible (ShellOverview *self)
{
  return self->visible;
}

gboolean
shell_overview_get_visible_target (ShellOverview *self)
{
  return self->visible_target;
}

gboolean
shell_overview_get_animation_in_progress (ShellOverview *self)
{
  return self->animation_in_progress;
}

gboolean
shell_overview_get_closing (ShellOverview *self)
{
  return self->animation_in_progress && !self->visible_target;
}

gboolean
shell_overview_get_is_dummy (ShellOverview *self)
{
  return self->is_dummy;
}

/**
 * shell_overview_show:
 * @self: the #ShellOverview
 *
 * Animates the window picker in and grabs input.
 */
void
shell_overview_show (ShellOverview *self)
{
  shell_overview_show_state (self, SHELL_CONTROLS_STATE_WINDOW_PICKER);
}

/**
 * shell_overview_show_state:
 * @self: the #ShellOverview
 * @state: the state to show, not hidden
 *
 * Animates the overview in to @state and grabs input.
 */
void
shell_overview_show_state (ShellOverview      *self,
                           ShellControlsState  state)
{
  g_return_if_fail (state != SHELL_CONTROLS_STATE_HIDDEN);

  if (self->is_dummy || self->shown)
    return;
  self->shown = TRUE;

  if (!sync_grab (self))
    return;

  shell_layout_manager_show_overview (layout ());
  animate_visible (self, state);
}

/**
 * shell_overview_hide:
 * @self: the #ShellOverview
 *
 * Reverses shell_overview_show(). Ctrl-clicks leave the overview open.
 */
void
shell_overview_hide (ShellOverview *self)
{
  const ClutterEvent *event;

  if (self->is_dummy || !self->shown)
    return;

  event = clutter_get_current_event ();
  if (event)
    {
      ClutterEventType type = clutter_event_type (event);
      gboolean button = type == CLUTTER_BUTTON_PRESS || type == CLUTTER_BUTTON_RELEASE;
      gboolean ctrl = (clutter_event_get_state (event) & CLUTTER_CONTROL_MASK) != 0;

      if (button && ctrl)
        return;
    }

  self->shown = FALSE;

  animate_not_visible (self);
  sync_grab (self);
}

void
shell_overview_toggle (ShellOverview *self)
{
  if (self->is_dummy)
    return;

  if (self->visible)
    shell_overview_hide (self);
  else
    shell_overview_show (self);
}

void
shell_overview_show_apps (ShellOverview *self)
{
  shell_overview_show_state (self, SHELL_CONTROLS_STATE_APP_GRID);
}

void
shell_overview_select_app (ShellOverview *self,
                           const char    *app_id)
{
  shell_overview_show_apps (self);
  if (self->controls)
    CONTROLS_CALL (self->controls, select_app, app_id);
}

void
shell_overview_focus_search (ShellOverview *self)
{
  shell_overview_show (self);
  if (self->controls)
    CONTROLS_CALL (self->controls, focus_search);
}

/**
 * shell_overview_should_toggle_by_corner_or_button:
 * @self: the #ShellOverview
 *
 * The first call within a short time of the hot corner triggering returns
 * %FALSE, so triggering the hot corner and clicking Activities does not
 * open and close the overview.
 *
 * Returns: whether the Activities button and hot corner toggle now
 */
gboolean
shell_overview_should_toggle_by_corner_or_button (ShellOverview *self)
{
  double now = g_get_monotonic_time () / (double) G_USEC_PER_SEC;

  if (self->animation_in_progress)
    return FALSE;
  if (self->in_item_drag || self->in_window_drag)
    return FALSE;
  if (!self->activation_time || now - self->activation_time > OVERVIEW_ACTIVATION_TIMEOUT)
    return TRUE;
  return FALSE;
}

/**
 * shell_overview_run_startup_animation:
 * @self: the #ShellOverview
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called when the animation is over
 * @user_data: data for @callback
 *
 * Shows the overview with the login animation.
 */
void
shell_overview_run_startup_animation (ShellOverview       *self,
                                      GCancellable        *cancellable,
                                      GAsyncReadyCallback  callback,
                                      gpointer             user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_task_set_source_tag (task, shell_overview_run_startup_animation);

  if (self->is_dummy || !self->controls || self->startup_task)
    {
      g_task_return_boolean (task, TRUE);
      g_object_unref (task);
      return;
    }

  set_panel_style ("transition-duration: 0ms;");

  self->shown = TRUE;
  self->visible = TRUE;
  self->visible_target = TRUE;
  shell_layout_manager_show_overview (layout ());
  /* The grab comes after the animation: very early grabs can fail */

  change_shown_state (self, SHOWN_STATE_SHOWING);

  self->startup_task = task;
  self->pending = PENDING_STARTUP;
  CONTROLS_CALL (self->controls, run_startup_animation);
}

gboolean
shell_overview_run_startup_animation_finish (ShellOverview  *self,
                                             GAsyncResult   *result,
                                             GError        **error)
{
  return g_task_propagate_boolean (G_TASK (result), error);
}

/**
 * shell_overview_begin_item_drag:
 * @self: the #ShellOverview
 * @source: (nullable): the dragged item
 */
void
shell_overview_begin_item_drag (ShellOverview *self,
                                GObject       *source)
{
  g_signal_emit (self, signals[ITEM_DRAG_BEGIN], 0, source);
  self->in_item_drag = TRUE;
}

/**
 * shell_overview_cancelled_item_drag:
 * @self: the #ShellOverview
 * @source: (nullable): the dragged item
 */
void
shell_overview_cancelled_item_drag (ShellOverview *self,
                                    GObject       *source)
{
  g_signal_emit (self, signals[ITEM_DRAG_CANCELLED], 0, source);
}

/**
 * shell_overview_end_item_drag:
 * @self: the #ShellOverview
 * @source: (nullable): the dragged item
 */
void
shell_overview_end_item_drag (ShellOverview *self,
                              GObject       *source)
{
  if (!self->in_item_drag)
    return;
  g_signal_emit (self, signals[ITEM_DRAG_END], 0, source);
  self->in_item_drag = FALSE;
}

void
shell_overview_begin_window_drag (ShellOverview *self,
                                  MetaWindow    *window)
{
  g_signal_emit (self, signals[WINDOW_DRAG_BEGIN], 0, window);
  self->in_window_drag = TRUE;
}

void
shell_overview_cancelled_window_drag (ShellOverview *self,
                                      MetaWindow    *window)
{
  g_signal_emit (self, signals[WINDOW_DRAG_CANCELLED], 0, window);
}

void
shell_overview_end_window_drag (ShellOverview *self,
                                MetaWindow    *window)
{
  if (!self->in_window_drag)
    return;
  g_signal_emit (self, signals[WINDOW_DRAG_END], 0, window);
  self->in_window_drag = FALSE;
}

/**
 * shell_overview_activate_window:
 * @self: the #ShellOverview
 * @window: the window
 * @time: event time, or 0 for now
 * @workspace_index: the window's workspace, or -1 for the one it is on
 *
 * Activates @window, switching to its workspace first if needed, and
 * leaves the overview.
 */
void
shell_overview_activate_window (ShellOverview *self,
                                MetaWindow    *window,
                                guint32        time,
                                int            workspace_index)
{
  ShellGlobal *global = shell_global_get ();
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (global);
  int active = meta_workspace_manager_get_active_workspace_index (wsm);

  if (workspace_index < 0)
    {
      MetaWorkspace *ws = meta_window_get_workspace (window);

      workspace_index = ws ? meta_workspace_index (ws) : active;
    }

  if (!time)
    time = shell_global_get_current_time (global);

  if (workspace_index != active)
    {
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wsm, workspace_index);

      meta_workspace_activate_with_focus (ws, window, time);
    }
  else
    {
      meta_window_activate (window, time);
    }

  shell_overview_hide (self);
  shell_date_menu_button_close_all ();
}

typedef struct
{
  MetaWindow *window;
  int workspace_index;
  gboolean append;
  gulong handler_id;
} MoveData;

static void
move_data_free (gpointer data, GClosure *closure)
{
  MoveData *d = data;

  g_clear_weak_pointer (&d->window);
  g_free (d);
}

static void
on_window_entered_monitor (MetaDisplay *display, int monitor, MetaWindow *window, MoveData *d)
{
  if (window != d->window)
    return;
  meta_window_change_workspace_by_index (window, d->workspace_index, d->append);
  g_signal_handler_disconnect (display, d->handler_id);
}

/**
 * shell_move_window_to_monitor_and_workspace:
 * @window: the window to move
 * @monitor_index: the monitor
 * @workspace_index: the workspace
 * @append: create the workspace if it does not exist
 *
 * Moves the window to the monitor first: entering the primary monitor can
 * change its workspace.
 */
void
shell_move_window_to_monitor_and_workspace (MetaWindow *window,
                                            int         monitor_index,
                                            int         workspace_index,
                                            gboolean    append)
{
  if (meta_window_get_monitor (window) != monitor_index)
    {
      MetaDisplay *display = shell_global_get_display (shell_global_get ());
      MoveData *d = g_new0 (MoveData, 1);

      g_set_weak_pointer (&d->window, window);
      d->workspace_index = workspace_index;
      d->append = append;
      /* Change the workspace once the monitor change took effect */
      d->handler_id = g_signal_connect_data (display, "window-entered-monitor",
                                             G_CALLBACK (on_window_entered_monitor), d,
                                             move_data_free, 0);
      meta_window_move_to_monitor (window, monitor_index);
    }
  else
    {
      meta_window_change_workspace_by_index (window, workspace_index, append);
    }
}
