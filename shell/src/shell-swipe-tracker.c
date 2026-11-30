/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Swipe gestures that page through something: touch drags, three-finger
 * touchpad swipes and smooth (touchpad) scrolling all feed one progress
 * value that snaps to the points the user of the tracker gives.
 *
 * In the "begin" handler the user must stop any running animation and call
 * shell_swipe_tracker_confirm_swipe(), otherwise the swipe is ignored.
 * "update" carries the progress to show, and "end" the duration and the
 * snap point to animate to. A duration of 0 means finishing instantly.
 */

#include "config.h"

#include <math.h>
#include <mtk/mtk.h>
#include <meta/display.h>

#include "shell-swipe-tracker.h"
#include "shell-global.h"

/* Ideally these would match the physical touchpad size, but GTK apps cannot
 * know it, so use the same arbitrary size they do. */
#define TOUCHPAD_BASE_HEIGHT 300
#define TOUCHPAD_BASE_WIDTH 400

#define EVENT_HISTORY_THRESHOLD_MS 150
#define SCROLL_MULTIPLIER 10

#define MIN_ANIMATION_DURATION 100
#define MAX_ANIMATION_DURATION 400
#define VELOCITY_THRESHOLD_TOUCH 0.3
#define VELOCITY_THRESHOLD_TOUCHPAD 0.6
#define DECELERATION_TOUCH 0.998
#define DECELERATION_TOUCHPAD 0.997
#define VELOCITY_CURVE_THRESHOLD 2
#define DECELERATION_PARABOLA_MULTIPLIER 0.35
#define DRAG_THRESHOLD_DISTANCE 16

/* Derivative of easeOutCubic at t=0 */
#define DURATION_MULTIPLIER 3
#define ANIMATION_BASE_VELOCITY 0.002
#define EPSILON 0.005

#define GESTURE_FINGER_COUNT 3

typedef enum
{
  TOUCHPAD_NONE,
  TOUCHPAD_PENDING,
  TOUCHPAD_HANDLING,
  TOUCHPAD_IGNORED,
} TouchpadState;

typedef struct
{
  guint32 time;
  double  delta;
} HistoryEntry;

struct _ShellSwipeTracker
{
  GObject parent_instance;

  ClutterActor *actor;
  guint allowed_modes;
  gboolean enabled;
  ClutterOrientation orientation;
  double distance;
  gboolean allow_long_swipes;
  ClutterModifierType scroll_modifiers;

  ClutterAction *pan_gesture;
  gulong touchpad_handler;
  gulong scroll_handler;
  gboolean allow_scroll;

  /* the swipe */
  gboolean scrolling;
  GArray *snap_points;
  double initial_progress;
  double cancel_progress;
  double progress;
  gboolean cancelled;
  GArray *history;

  /* touchpad swipe */
  TouchpadState touchpad_state;
  double cumulative_x;
  double cumulative_y;

  /* smooth scrolling */
  gboolean scroll_began;
};

enum
{
  PROP_0,
  PROP_ENABLED,
  PROP_ORIENTATION,
  PROP_DISTANCE,
  PROP_ALLOW_LONG_SWIPES,
  PROP_SCROLL_MODIFIERS,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

enum
{
  BEGIN,
  UPDATE,
  END,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellSwipeTracker, shell_swipe_tracker, G_TYPE_OBJECT)

static gboolean
mode_allowed (ShellSwipeTracker *self)
{
  return (self->allowed_modes &
          shell_global_get_action_mode (shell_global_get ())) != 0;
}

static double
snap_point (ShellSwipeTracker *self,
            int                index)
{
  return g_array_index (self->snap_points, double, index);
}

static int
n_snap_points (ShellSwipeTracker *self)
{
  return (int) self->snap_points->len;
}

/* Event history, for the velocity at the end of a touchpad swipe */

static void
history_trim (ShellSwipeTracker *self,
              guint32            time)
{
  guint32 threshold = time - EVENT_HISTORY_THRESHOLD_MS;
  guint i;

  for (i = 0; i < self->history->len; i++)
    {
      if (g_array_index (self->history, HistoryEntry, i).time >= threshold)
        break;
    }

  if (i > 0 && i < self->history->len)
    g_array_remove_range (self->history, 0, i);
}

static void
history_append (ShellSwipeTracker *self,
                guint32            time,
                double             delta)
{
  HistoryEntry entry = { time, delta };

  history_trim (self, time);
  g_array_append_val (self->history, entry);
}

static double
history_velocity (ShellSwipeTracker *self)
{
  GArray *h = self->history;
  guint32 first, last;
  double total = 0;
  guint i;

  if (h->len < 2)
    return 0;

  first = g_array_index (h, HistoryEntry, 0).time;
  last = g_array_index (h, HistoryEntry, h->len - 1).time;
  if (first == last)
    return 0;

  for (i = 1; i < h->len; i++)
    total += g_array_index (h, HistoryEntry, i).delta;

  return total / (double) (last - first);
}

static void
reset (ShellSwipeTracker *self)
{
  self->scrolling = FALSE;
  g_array_set_size (self->snap_points, 0);
  self->initial_progress = 0;
  self->cancel_progress = 0;
  self->progress = 0;
  self->cancelled = FALSE;
  g_array_set_size (self->history, 0);
}

static void
interrupt (ShellSwipeTracker *self)
{
  g_signal_emit (self, signals[END], 0, (guint64) 0, self->cancel_progress);
  if (self->pan_gesture)
    clutter_gesture_cancel (CLUTTER_GESTURE (self->pan_gesture));
  reset (self);
}

static void
begin_gesture (ShellSwipeTracker *self,
               float              x,
               float              y)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  MtkRectangle rect = { (int) x, (int) y, 1, 1 };

  if (self->scrolling)
    return;

  g_signal_emit (self, signals[BEGIN], 0,
                 (guint) meta_display_get_monitor_index_for_rect (display, &rect));
}

static int
find_closest_point (ShellSwipeTracker *self,
                    double             pos)
{
  double min = INFINITY;
  int index = -1;

  for (int i = 0; i < n_snap_points (self); i++)
    {
      double d = fabs (snap_point (self, i) - pos);

      if (d < min)
        {
          min = d;
          index = i;
        }
    }

  return index;
}

static int
find_next_point (ShellSwipeTracker *self,
                 double             pos)
{
  for (int i = 0; i < n_snap_points (self); i++)
    {
      if (snap_point (self, i) >= pos)
        return i;
    }

  return -1;
}

static int
find_previous_point (ShellSwipeTracker *self,
                     double             pos)
{
  for (int i = n_snap_points (self) - 1; i >= 0; i--)
    {
      if (snap_point (self, i) <= pos)
        return i;
    }

  g_warning ("Swipe tracker: invalid position %f", pos);
  return n_snap_points (self) - 1;
}

static int
find_point_for_projection (ShellSwipeTracker *self,
                           double             pos,
                           double             velocity)
{
  int initial = find_closest_point (self, self->initial_progress);
  int prev = find_previous_point (self, pos);
  int next = find_next_point (self, pos);

  if ((velocity > 0 ? prev : next) == initial)
    return velocity > 0 ? next : prev;

  return find_closest_point (self, pos);
}

static void
get_bounds (ShellSwipeTracker *self,
            double             pos,
            double            *lower,
            double            *upper)
{
  int closest, prev, next;

  if (self->allow_long_swipes)
    {
      *lower = snap_point (self, 0);
      *upper = snap_point (self, n_snap_points (self) - 1);
      return;
    }

  closest = find_closest_point (self, pos);
  if (fabs (snap_point (self, closest) - pos) < EPSILON)
    {
      prev = next = closest;
    }
  else
    {
      prev = find_previous_point (self, pos);
      next = find_next_point (self, pos);
      if (next < 0)
        next = n_snap_points (self) - 1;
    }

  *lower = snap_point (self, MAX (prev - 1, 0));
  *upper = snap_point (self, MIN (next + 1, n_snap_points (self) - 1));
}

static void
update_gesture (ShellSwipeTracker *self,
                double             delta,
                double             distance)
{
  double lower, upper;

  if (!self->scrolling || n_snap_points (self) == 0)
    return;

  self->progress += delta / distance;
  get_bounds (self, self->initial_progress, &lower, &upper);
  self->progress = CLAMP (self->progress, lower, upper);

  g_signal_emit (self, signals[UPDATE], 0, self->progress);
}

static double
get_end_progress (ShellSwipeTracker *self,
                  double             velocity,
                  gboolean           is_touchpad)
{
  double threshold, decel, slope, pos, lower, upper;

  if (self->cancelled)
    return self->cancel_progress;

  threshold = is_touchpad ? VELOCITY_THRESHOLD_TOUCHPAD : VELOCITY_THRESHOLD_TOUCH;
  if (fabs (velocity) < threshold)
    return snap_point (self, find_closest_point (self, self->progress));

  decel = is_touchpad ? DECELERATION_TOUCHPAD : DECELERATION_TOUCH;
  slope = decel / (1.0 - decel) / 1000.0;

  if (fabs (velocity) > VELOCITY_CURVE_THRESHOLD)
    {
      double c = slope / 2 / DECELERATION_PARABOLA_MULTIPLIER;
      double x = fabs (velocity) - VELOCITY_CURVE_THRESHOLD + c;

      pos = slope * VELOCITY_CURVE_THRESHOLD +
            DECELERATION_PARABOLA_MULTIPLIER * x * x -
            DECELERATION_PARABOLA_MULTIPLIER * c * c;
    }
  else
    {
      pos = fabs (velocity) * slope;
    }

  pos = pos * (velocity > 0 ? 1 : -1) + self->progress;
  get_bounds (self, self->initial_progress, &lower, &upper);
  pos = CLAMP (pos, lower, upper);

  return snap_point (self, find_point_for_projection (self, pos, velocity));
}

static void
end_gesture (ShellSwipeTracker *self,
             double             velocity,
             double             distance,
             gboolean           is_touchpad)
{
  double end_progress, max_duration, duration;
  int n_points;

  if (!self->scrolling)
    return;

  if (!mode_allowed (self) || !self->enabled || n_snap_points (self) == 0)
    {
      interrupt (self);
      return;
    }

  end_progress = get_end_progress (self, velocity, is_touchpad);

  velocity /= distance;
  if ((end_progress - self->progress) * velocity <= 0)
    velocity = ANIMATION_BASE_VELOCITY;

  n_points = MAX (1, (int) ceil (fabs (self->progress - end_progress)));
  max_duration = MAX_ANIMATION_DURATION * log2 (1 + n_points);

  duration = fabs ((self->progress - end_progress) / velocity * DURATION_MULTIPLIER);
  if (duration > 0)
    duration = CLAMP (duration, MIN_ANIMATION_DURATION, max_duration);

  reset (self);
  g_signal_emit (self, signals[END], 0, (guint64) duration, end_progress);
}

static double
gesture_dir_factor (ShellSwipeTracker *self)
{
  if (self->orientation == CLUTTER_ORIENTATION_HORIZONTAL &&
      clutter_get_default_text_direction () == CLUTTER_TEXT_DIRECTION_RTL)
    return 1;

  return -1;
}

/* Touch drags */

static gboolean
on_pan_may_recognize (ClutterGesture    *gesture,
                      ShellSwipeTracker *self)
{
  return mode_allowed (self);
}

static void
on_pan_recognize (ClutterGesture    *gesture,
                  ShellSwipeTracker *self)
{
  graphene_point_t coords;

  clutter_pan_gesture_get_begin_centroid (CLUTTER_PAN_GESTURE (gesture), &coords);
  begin_gesture (self, coords.x, coords.y);
}

static void
on_pan_update (ClutterPanGesture *gesture,
               ShellSwipeTracker *self)
{
  graphene_vec2_t delta;
  double d;

  clutter_pan_gesture_get_delta_abs (gesture, &delta);
  d = self->orientation == CLUTTER_ORIENTATION_HORIZONTAL
    ? graphene_vec2_get_x (&delta) : graphene_vec2_get_y (&delta);

  update_gesture (self, gesture_dir_factor (self) * d, self->distance);
}

static void
on_pan_end (ClutterGesture    *gesture,
            ShellSwipeTracker *self)
{
  graphene_vec2_t velocity;
  double v;

  clutter_pan_gesture_get_velocity (CLUTTER_PAN_GESTURE (gesture), &velocity);
  v = self->orientation == CLUTTER_ORIENTATION_HORIZONTAL
    ? graphene_vec2_get_x (&velocity) : graphene_vec2_get_y (&velocity);

  end_gesture (self, gesture_dir_factor (self) * v, self->distance, FALSE);
}

static void
on_pan_cancel (ClutterGesture    *gesture,
               ShellSwipeTracker *self)
{
  if (!self->scrolling)
    return;

  self->cancelled = TRUE;
  end_gesture (self, 0, self->distance, FALSE);
}

static void
sync_pan_axis (ShellSwipeTracker *self)
{
  if (!self->pan_gesture)
    return;

  clutter_pan_gesture_set_pan_axis (CLUTTER_PAN_GESTURE (self->pan_gesture),
                                    self->orientation == CLUTTER_ORIENTATION_HORIZONTAL
                                    ? CLUTTER_PAN_AXIS_X : CLUTTER_PAN_AXIS_Y);
}

/* Touchpad swipes and smooth scrolling share these */

static void
touchpad_begin (ShellSwipeTracker *self,
                guint32            time,
                float              x,
                float              y)
{
  history_append (self, time, 0);
  begin_gesture (self, x, y);
}

static void
touchpad_update (ShellSwipeTracker *self,
                 guint32            time,
                 double             delta,
                 double             distance)
{
  if (!mode_allowed (self) || !self->enabled)
    {
      interrupt (self);
      return;
    }

  if (self->orientation == CLUTTER_ORIENTATION_HORIZONTAL &&
      clutter_get_default_text_direction () == CLUTTER_TEXT_DIRECTION_RTL)
    delta = -delta;

  history_append (self, time, delta);
  update_gesture (self, delta, distance);
}

static void
touchpad_end (ShellSwipeTracker *self,
              guint32            time,
              double             distance)
{
  if (!mode_allowed (self) || !self->enabled)
    {
      interrupt (self);
      return;
    }

  history_trim (self, time);
  end_gesture (self, history_velocity (self), distance, TRUE);
}

static gboolean
natural_scroll (void)
{
  static GSettings *settings = NULL;

  if (!settings)
    settings = g_settings_new ("org.gnome.desktop.peripherals.touchpad");

  return g_settings_get_boolean (settings, "natural-scroll");
}

static gboolean
on_touchpad_event (ClutterActor      *actor,
                   ClutterEvent      *event,
                   ShellSwipeTracker *self)
{
  ClutterTouchpadGesturePhase phase;
  gboolean vertical;
  double dx, dy, delta, distance;
  float x, y;
  guint32 time;

  if (clutter_event_type (event) != CLUTTER_TOUCHPAD_SWIPE)
    return CLUTTER_EVENT_PROPAGATE;

  phase = clutter_event_get_gesture_phase (event);
  if (phase == CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN)
    self->touchpad_state = TOUCHPAD_NONE;

  if (clutter_event_get_touchpad_gesture_finger_count (event) < GESTURE_FINGER_COUNT)
    return CLUTTER_EVENT_PROPAGATE;

  if (!mode_allowed (self) || !self->enabled)
    return CLUTTER_EVENT_PROPAGATE;

  if (self->touchpad_state == TOUCHPAD_IGNORED)
    return CLUTTER_EVENT_PROPAGATE;

  time = clutter_event_get_time (event);
  clutter_event_get_coords (event, &x, &y);
  clutter_event_get_gesture_motion_delta_unaccelerated (event, &dx, &dy);

  if (self->touchpad_state == TOUCHPAD_NONE)
    {
      if (dx == 0 && dy == 0)
        return CLUTTER_EVENT_PROPAGATE;

      self->cumulative_x = 0;
      self->cumulative_y = 0;
      self->touchpad_state = TOUCHPAD_PENDING;
    }

  if (self->touchpad_state == TOUCHPAD_PENDING)
    {
      double cdx, cdy;

      self->cumulative_x += dx;
      self->cumulative_y += dy;
      cdx = self->cumulative_x;
      cdy = self->cumulative_y;

      if (sqrt (cdx * cdx + cdy * cdy) < DRAG_THRESHOLD_DISTANCE)
        return CLUTTER_EVENT_PROPAGATE;

      self->cumulative_x = 0;
      self->cumulative_y = 0;

      if ((fabs (cdx) > fabs (cdy) ? CLUTTER_ORIENTATION_HORIZONTAL
                                   : CLUTTER_ORIENTATION_VERTICAL) != self->orientation)
        {
          self->touchpad_state = TOUCHPAD_IGNORED;
          return CLUTTER_EVENT_PROPAGATE;
        }

      self->touchpad_state = TOUCHPAD_HANDLING;
      touchpad_begin (self, time, x, y);
    }

  vertical = self->orientation == CLUTTER_ORIENTATION_VERTICAL;
  delta = vertical ? dy : dx;
  distance = vertical ? TOUCHPAD_BASE_HEIGHT : TOUCHPAD_BASE_WIDTH;

  switch (phase)
    {
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_BEGIN:
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_UPDATE:
      if (natural_scroll ())
        delta = -delta;
      touchpad_update (self, time, delta, distance);
      break;

    case CLUTTER_TOUCHPAD_GESTURE_PHASE_END:
    case CLUTTER_TOUCHPAD_GESTURE_PHASE_CANCEL:
      touchpad_end (self, time, distance);
      self->touchpad_state = TOUCHPAD_NONE;
      break;
    }

  return self->touchpad_state == TOUCHPAD_HANDLING
    ? CLUTTER_EVENT_STOP : CLUTTER_EVENT_PROPAGATE;
}

static gboolean
scroll_can_handle (ShellSwipeTracker  *self,
                   const ClutterEvent *event)
{
  ClutterInputDevice *device;

  if (clutter_event_type (event) != CLUTTER_SCROLL)
    return FALSE;

  device = clutter_event_get_source_device (event);
  if (clutter_event_get_scroll_source (event) != CLUTTER_SCROLL_SOURCE_FINGER &&
      (!device ||
       clutter_input_device_get_device_type (device) != CLUTTER_TOUCHPAD_DEVICE))
    return FALSE;

  if (!self->enabled || !mode_allowed (self))
    return FALSE;

  if (!self->scroll_began && self->scroll_modifiers != 0 &&
      (clutter_event_get_state (event) & self->scroll_modifiers) != self->scroll_modifiers)
    return FALSE;

  return TRUE;
}

static gboolean
on_scroll_event (ClutterActor      *actor,
                 ClutterEvent      *event,
                 ShellSwipeTracker *self)
{
  gboolean vertical;
  double dx, dy, distance;
  guint32 time;

  if (!scroll_can_handle (self, event))
    return CLUTTER_EVENT_PROPAGATE;

  if (clutter_event_get_scroll_direction (event) != CLUTTER_SCROLL_SMOOTH)
    return CLUTTER_EVENT_PROPAGATE;

  vertical = self->orientation == CLUTTER_ORIENTATION_VERTICAL;
  distance = vertical ? TOUCHPAD_BASE_HEIGHT : TOUCHPAD_BASE_WIDTH;
  time = clutter_event_get_time (event);
  clutter_event_get_scroll_delta (event, &dx, &dy);

  if (dx == 0 && dy == 0)
    {
      touchpad_end (self, time, distance);
      self->scroll_began = FALSE;
      return CLUTTER_EVENT_STOP;
    }

  if (!self->scroll_began)
    {
      float x, y;

      clutter_event_get_coords (event, &x, &y);
      touchpad_begin (self, time, x, y);
      self->scroll_began = TRUE;
    }

  touchpad_update (self, time, (vertical ? dy : dx) * SCROLL_MULTIPLIER, distance);

  return CLUTTER_EVENT_STOP;
}

/* Public API */

/**
 * shell_swipe_tracker_new:
 * @actor: the actor that receives the gestures
 * @orientation: the swipe direction
 * @allowed_modes: the #ShellActionMode flags the tracker works in
 * @allow_drag: whether one-finger touch drags swipe (otherwise three fingers)
 * @allow_scroll: whether smooth scrolling swipes
 * @phase: the event phase the drag gesture runs in
 * @name: a name for the drag gesture
 *
 * Returns: (transfer full): a new #ShellSwipeTracker
 */
ShellSwipeTracker *
shell_swipe_tracker_new (ClutterActor       *actor,
                         ClutterOrientation  orientation,
                         guint               allowed_modes,
                         gboolean            allow_drag,
                         gboolean            allow_scroll,
                         ClutterEventPhase   phase,
                         const char         *name)
{
  ShellSwipeTracker *self;
  ClutterAction *pan;

  g_return_val_if_fail (CLUTTER_IS_ACTOR (actor), NULL);

  self = g_object_new (SHELL_TYPE_SWIPE_TRACKER,
                       "orientation", orientation,
                       NULL);
  self->allowed_modes = allowed_modes;
  self->actor = actor;
  g_object_add_weak_pointer (G_OBJECT (actor), (gpointer *) &self->actor);

  pan = clutter_pan_gesture_new ();
  clutter_pan_gesture_set_min_n_points (CLUTTER_PAN_GESTURE (pan),
                                        allow_drag ? 1 : GESTURE_FINGER_COUNT);
  clutter_pan_gesture_set_max_n_points (CLUTTER_PAN_GESTURE (pan),
                                        allow_drag ? 0 : GESTURE_FINGER_COUNT);
  g_signal_connect (pan, "may-recognize", G_CALLBACK (on_pan_may_recognize), self);
  g_signal_connect (pan, "recognize", G_CALLBACK (on_pan_recognize), self);
  g_signal_connect (pan, "pan-update", G_CALLBACK (on_pan_update), self);
  g_signal_connect (pan, "end", G_CALLBACK (on_pan_end), self);
  g_signal_connect (pan, "cancel", G_CALLBACK (on_pan_cancel), self);
  self->pan_gesture = g_object_ref (pan);
  sync_pan_axis (self);
  clutter_actor_add_action_full (actor, name ? name : "SwipeTracker", phase, pan);

  self->touchpad_handler =
    g_signal_connect (actor, "event::touchpad", G_CALLBACK (on_touchpad_event), self);

  self->allow_scroll = allow_scroll;
  if (allow_scroll)
    self->scroll_handler =
      g_signal_connect (actor, "scroll-event", G_CALLBACK (on_scroll_event), self);

  return self;
}

/**
 * shell_swipe_tracker_confirm_swipe:
 * @self: a #ShellSwipeTracker
 * @distance: the page size in pixels
 * @snap_points: (array length=n_snap_points): snap points in ascending order
 * @n_snap_points: the number of snap points
 * @current_progress: the progress to start from
 * @cancel_progress: the progress to return to if the swipe is cancelled;
 *   a snap point or another non-transient value
 *
 * Starts the swipe. Must be called from the "begin" handler.
 */
void
shell_swipe_tracker_confirm_swipe (ShellSwipeTracker *self,
                                   double             distance,
                                   const double      *snap_points,
                                   guint              n_snap_points,
                                   double             current_progress,
                                   double             cancel_progress)
{
  g_return_if_fail (SHELL_IS_SWIPE_TRACKER (self));

  if (self->distance != distance)
    {
      self->distance = distance;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DISTANCE]);
    }

  g_array_set_size (self->snap_points, 0);
  g_array_append_vals (self->snap_points, snap_points, n_snap_points);
  self->initial_progress = current_progress;
  self->progress = current_progress;
  self->cancel_progress = cancel_progress;
  self->scrolling = TRUE;
}

/**
 * shell_swipe_tracker_can_handle_scroll_event:
 * @self: a #ShellSwipeTracker
 * @event: a scroll event
 *
 * For combining the swipe with mouse wheel scrolling.
 *
 * Returns: whether the tracker would handle @event
 */
gboolean
shell_swipe_tracker_can_handle_scroll_event (ShellSwipeTracker  *self,
                                             const ClutterEvent *event)
{
  g_return_val_if_fail (SHELL_IS_SWIPE_TRACKER (self), FALSE);

  if (!self->enabled || !self->allow_scroll)
    return FALSE;

  return scroll_can_handle (self, event);
}

gboolean
shell_swipe_tracker_get_enabled (ShellSwipeTracker *self)
{
  g_return_val_if_fail (SHELL_IS_SWIPE_TRACKER (self), FALSE);

  return self->enabled;
}

void
shell_swipe_tracker_set_enabled (ShellSwipeTracker *self,
                                 gboolean           enabled)
{
  g_return_if_fail (SHELL_IS_SWIPE_TRACKER (self));

  enabled = !!enabled;
  if (self->enabled == enabled)
    return;

  self->enabled = enabled;
  if (!enabled && self->scrolling)
    interrupt (self);

  self->scroll_began = FALSE;
  if (self->pan_gesture)
    clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->pan_gesture), enabled);

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ENABLED]);
}

ClutterOrientation
shell_swipe_tracker_get_orientation (ShellSwipeTracker *self)
{
  g_return_val_if_fail (SHELL_IS_SWIPE_TRACKER (self), CLUTTER_ORIENTATION_HORIZONTAL);

  return self->orientation;
}

void
shell_swipe_tracker_set_orientation (ShellSwipeTracker  *self,
                                     ClutterOrientation  orientation)
{
  g_return_if_fail (SHELL_IS_SWIPE_TRACKER (self));

  if (self->orientation == orientation)
    return;

  self->orientation = orientation;
  sync_pan_axis (self);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ORIENTATION]);
}

/**
 * shell_swipe_tracker_destroy:
 * @self: a #ShellSwipeTracker
 *
 * Stops tracking gestures on the actor.
 */
void
shell_swipe_tracker_destroy (ShellSwipeTracker *self)
{
  g_return_if_fail (SHELL_IS_SWIPE_TRACKER (self));

  if (self->actor)
    {
      g_clear_signal_handler (&self->touchpad_handler, self->actor);
      g_clear_signal_handler (&self->scroll_handler, self->actor);
      /* the actor may already have dropped its actions while being destroyed */
      if (self->pan_gesture &&
          clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (self->pan_gesture)) == self->actor)
        clutter_actor_remove_action (self->actor, self->pan_gesture);
      g_object_remove_weak_pointer (G_OBJECT (self->actor), (gpointer *) &self->actor);
      self->actor = NULL;
    }

  if (self->pan_gesture)
    {
      g_signal_handlers_disconnect_by_data (self->pan_gesture, self);
      g_clear_object (&self->pan_gesture);
    }
}

static void
shell_swipe_tracker_finalize (GObject *object)
{
  ShellSwipeTracker *self = SHELL_SWIPE_TRACKER (object);

  shell_swipe_tracker_destroy (self);
  g_array_unref (self->snap_points);
  g_array_unref (self->history);

  G_OBJECT_CLASS (shell_swipe_tracker_parent_class)->finalize (object);
}

static void
shell_swipe_tracker_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ShellSwipeTracker *self = SHELL_SWIPE_TRACKER (object);

  switch (prop_id)
    {
    case PROP_ENABLED:
      g_value_set_boolean (value, self->enabled);
      break;
    case PROP_ORIENTATION:
      g_value_set_enum (value, self->orientation);
      break;
    case PROP_DISTANCE:
      g_value_set_double (value, self->distance);
      break;
    case PROP_ALLOW_LONG_SWIPES:
      g_value_set_boolean (value, self->allow_long_swipes);
      break;
    case PROP_SCROLL_MODIFIERS:
      g_value_set_flags (value, self->scroll_modifiers);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_swipe_tracker_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  ShellSwipeTracker *self = SHELL_SWIPE_TRACKER (object);

  switch (prop_id)
    {
    case PROP_ENABLED:
      shell_swipe_tracker_set_enabled (self, g_value_get_boolean (value));
      break;
    case PROP_ORIENTATION:
      shell_swipe_tracker_set_orientation (self, g_value_get_enum (value));
      break;
    case PROP_DISTANCE:
      if (self->distance != g_value_get_double (value))
        {
          self->distance = g_value_get_double (value);
          g_object_notify_by_pspec (object, pspec);
        }
      break;
    case PROP_ALLOW_LONG_SWIPES:
      if (self->allow_long_swipes != g_value_get_boolean (value))
        {
          self->allow_long_swipes = g_value_get_boolean (value);
          g_object_notify_by_pspec (object, pspec);
        }
      break;
    case PROP_SCROLL_MODIFIERS:
      if (self->scroll_modifiers != g_value_get_flags (value))
        {
          self->scroll_modifiers = g_value_get_flags (value);
          g_object_notify_by_pspec (object, pspec);
        }
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_swipe_tracker_class_init (ShellSwipeTrackerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_swipe_tracker_finalize;
  object_class->get_property = shell_swipe_tracker_get_property;
  object_class->set_property = shell_swipe_tracker_set_property;

  props[PROP_ENABLED] =
    g_param_spec_boolean ("enabled", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                          G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_ORIENTATION] =
    g_param_spec_enum ("orientation", NULL, NULL,
                       CLUTTER_TYPE_ORIENTATION, CLUTTER_ORIENTATION_HORIZONTAL,
                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                       G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_DISTANCE] =
    g_param_spec_double ("distance", NULL, NULL, 0, G_MAXDOUBLE, 0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                         G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_ALLOW_LONG_SWIPES] =
    g_param_spec_boolean ("allow-long-swipes", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                          G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_SCROLL_MODIFIERS] =
    g_param_spec_flags ("scroll-modifiers", NULL, NULL,
                        CLUTTER_TYPE_MODIFIER_TYPE, 0,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                        G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[BEGIN] =
    g_signal_new ("begin", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
  signals[UPDATE] =
    g_signal_new ("update", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_DOUBLE);
  signals[END] =
    g_signal_new ("end", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_UINT64, G_TYPE_DOUBLE);
}

static void
shell_swipe_tracker_init (ShellSwipeTracker *self)
{
  self->enabled = TRUE;
  self->orientation = CLUTTER_ORIENTATION_HORIZONTAL;
  self->distance = shell_global_get_screen_height (shell_global_get ());
  self->snap_points = g_array_new (FALSE, FALSE, sizeof (double));
  self->history = g_array_new (FALSE, FALSE, sizeof (HistoryEntry));
}
