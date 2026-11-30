/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The layout of the shell's UI: the stage hierarchy (windows, chrome,
 * overview, lock screen, dialogs, on-screen keyboard, screenshot UI), the
 * monitors, the chrome actors whose place keeps windows clear (struts) or
 * that hide over fullscreen windows, the hot corners, a background per
 * monitor, and the startup animation.
 */

#include "config.h"

#include <math.h>
#include <meta/barrier.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-background-group.h>
#include <meta/meta-backend.h>
#include <meta/meta-later.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-layout-manager.h"
#include "shell-action-modes.h"
#include "shell-background.h"
#include "shell-blur-manager.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-modal-dialog.h"
#include "shell-panel-autohide.h"
#include "shell-ripples.h"
#include "shell-screen-transition.h"
#include "shell-session-mode.h"

#define STARTUP_ANIMATION_TIME 500
#define BACKGROUND_FADE_ANIMATION_TIME 1000

#define HOT_CORNER_PRESSURE_THRESHOLD 100 /* pixels */
#define HOT_CORNER_PRESSURE_TIMEOUT 1000  /* ms */

static ShellGlobal *
global (void)
{
  return shell_global_get ();
}

static MetaDisplay *
display (void)
{
  return shell_global_get_display (global ());
}

static ClutterActor *
stage (void)
{
  return CLUTTER_ACTOR (shell_global_get_stage (global ()));
}

static gboolean
session_bool (const char *property)
{
  gboolean value = FALSE;

  g_object_get (shell_session_mode_get_default (), property, &value, NULL);
  return value;
}

/* ---------------------------------------------------------------------- */
/* ShellLayoutMonitor                                                     */

struct _ShellLayoutMonitor
{
  GObject parent_instance;

  int index;
  MtkRectangle geometry;
  float geometry_scale;
};

G_DEFINE_FINAL_TYPE (ShellLayoutMonitor, shell_layout_monitor, G_TYPE_OBJECT)

enum
{
  MONITOR_PROP_0,
  MONITOR_PROP_INDEX,
  MONITOR_PROP_X,
  MONITOR_PROP_Y,
  MONITOR_PROP_WIDTH,
  MONITOR_PROP_HEIGHT,
  MONITOR_PROP_GEOMETRY_SCALE,
  MONITOR_PROP_IN_FULLSCREEN,
  N_MONITOR_PROPS
};
static GParamSpec *monitor_props[N_MONITOR_PROPS];

int
shell_layout_monitor_get_index (ShellLayoutMonitor *self)
{
  return self->index;
}

int
shell_layout_monitor_get_x (ShellLayoutMonitor *self)
{
  return self->geometry.x;
}

int
shell_layout_monitor_get_y (ShellLayoutMonitor *self)
{
  return self->geometry.y;
}

int
shell_layout_monitor_get_width (ShellLayoutMonitor *self)
{
  return self->geometry.width;
}

int
shell_layout_monitor_get_height (ShellLayoutMonitor *self)
{
  return self->geometry.height;
}

float
shell_layout_monitor_get_geometry_scale (ShellLayoutMonitor *self)
{
  return self->geometry_scale;
}

/**
 * shell_layout_monitor_get_in_fullscreen:
 * @self: a #ShellLayoutMonitor
 *
 * Returns: whether a fullscreen window covers the monitor
 */
gboolean
shell_layout_monitor_get_in_fullscreen (ShellLayoutMonitor *self)
{
  if (self->index >= meta_display_get_n_monitors (display ()))
    return FALSE;

  return meta_display_get_monitor_in_fullscreen (display (), self->index);
}

static void
shell_layout_monitor_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellLayoutMonitor *self = SHELL_LAYOUT_MONITOR (object);

  switch (prop_id)
    {
    case MONITOR_PROP_INDEX:
      g_value_set_int (value, self->index);
      break;
    case MONITOR_PROP_X:
      g_value_set_int (value, self->geometry.x);
      break;
    case MONITOR_PROP_Y:
      g_value_set_int (value, self->geometry.y);
      break;
    case MONITOR_PROP_WIDTH:
      g_value_set_int (value, self->geometry.width);
      break;
    case MONITOR_PROP_HEIGHT:
      g_value_set_int (value, self->geometry.height);
      break;
    case MONITOR_PROP_GEOMETRY_SCALE:
      g_value_set_float (value, self->geometry_scale);
      break;
    case MONITOR_PROP_IN_FULLSCREEN:
      g_value_set_boolean (value, shell_layout_monitor_get_in_fullscreen (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_layout_monitor_class_init (ShellLayoutMonitorClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags flags = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS;

  object_class->get_property = shell_layout_monitor_get_property;

  monitor_props[MONITOR_PROP_INDEX] = g_param_spec_int ("index", NULL, NULL, -1, G_MAXINT, 0, flags);
  monitor_props[MONITOR_PROP_X] = g_param_spec_int ("x", NULL, NULL, G_MININT, G_MAXINT, 0, flags);
  monitor_props[MONITOR_PROP_Y] = g_param_spec_int ("y", NULL, NULL, G_MININT, G_MAXINT, 0, flags);
  monitor_props[MONITOR_PROP_WIDTH] = g_param_spec_int ("width", NULL, NULL, 0, G_MAXINT, 0, flags);
  monitor_props[MONITOR_PROP_HEIGHT] = g_param_spec_int ("height", NULL, NULL, 0, G_MAXINT, 0, flags);
  monitor_props[MONITOR_PROP_GEOMETRY_SCALE] =
    g_param_spec_float ("geometry-scale", NULL, NULL, 0, G_MAXFLOAT, 1, flags);
  monitor_props[MONITOR_PROP_IN_FULLSCREEN] =
    g_param_spec_boolean ("in-fullscreen", NULL, NULL, FALSE, flags);
  g_object_class_install_properties (object_class, N_MONITOR_PROPS, monitor_props);
}

static void
shell_layout_monitor_init (ShellLayoutMonitor *self)
{
}

static ShellLayoutMonitor *
layout_monitor_new (int index)
{
  ShellLayoutMonitor *self = g_object_new (SHELL_TYPE_LAYOUT_MONITOR, NULL);

  self->index = index;
  meta_display_get_monitor_geometry (display (), index, &self->geometry);
  self->geometry_scale = meta_display_get_monitor_scale (display (), index);

  return self;
}

/* ---------------------------------------------------------------------- */
/* UiActor: the group of all the UI, sized to the stage                   */

#define SHELL_TYPE_UI_ACTOR (ui_actor_get_type ())
G_DECLARE_FINAL_TYPE (UiActor, ui_actor, SHELL, UI_ACTOR, StWidget)

struct _UiActor
{
  StWidget parent_instance;
};

G_DEFINE_FINAL_TYPE (UiActor, ui_actor, ST_TYPE_WIDGET)

static void
ui_actor_get_preferred_width (ClutterActor *actor,
                              float         for_height,
                              float        *min_width,
                              float        *nat_width)
{
  *min_width = *nat_width = clutter_actor_get_width (stage ());
}

static void
ui_actor_get_preferred_height (ClutterActor *actor,
                               float         for_width,
                               float        *min_height,
                               float        *nat_height)
{
  *min_height = *nat_height = clutter_actor_get_height (stage ());
}

static void
ui_actor_class_init (UiActorClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->get_preferred_width = ui_actor_get_preferred_width;
  actor_class->get_preferred_height = ui_actor_get_preferred_height;
}

static void
ui_actor_init (UiActor *self)
{
  g_signal_connect_object (stage (), "notify::size",
                           G_CALLBACK (clutter_actor_queue_relayout), self, G_CONNECT_SWAPPED);
}

/* ---------------------------------------------------------------------- */
/* Pressure barrier: pushing against barriers hard enough triggers        */

typedef struct
{
  MetaBarrier *barrier;
  gboolean horizontal;
  gboolean is_hit;
  gulong hit_id, left_id;
} PressureBarrierItem;

typedef struct
{
  guint32 time;
  double distance;
} BarrierEvent;

typedef struct
{
  double threshold;
  guint32 timeout;
  guint action_mode;
  GArray *barriers;         /* PressureBarrierItem */
  GArray *events;           /* BarrierEvent */
  double current_pressure;
  guint32 last_time;
  gboolean is_triggered;
  void (*trigger) (gpointer user_data);
  gpointer user_data;
} PressureBarrier;

static void
pressure_barrier_reset (PressureBarrier *self)
{
  g_array_set_size (self->events, 0);
  self->current_pressure = 0;
  self->last_time = 0;
}

static PressureBarrier *
pressure_barrier_new (double   threshold,
                      guint32  timeout,
                      guint    action_mode,
                      void   (*trigger) (gpointer user_data),
                      gpointer user_data)
{
  PressureBarrier *self = g_new0 (PressureBarrier, 1);

  self->threshold = threshold;
  self->timeout = timeout;
  self->action_mode = action_mode;
  self->barriers = g_array_new (FALSE, TRUE, sizeof (PressureBarrierItem));
  self->events = g_array_new (FALSE, FALSE, sizeof (BarrierEvent));
  self->trigger = trigger;
  self->user_data = user_data;

  return self;
}

static void
pressure_barrier_trim_events (PressureBarrier *self)
{
  /* Events are in time order, so drop the old ones at the front. */
  guint32 threshold = self->last_time - self->timeout;
  guint first_new = 0;

  while (first_new < self->events->len &&
         g_array_index (self->events, BarrierEvent, first_new).time < threshold)
    {
      self->current_pressure -= g_array_index (self->events, BarrierEvent, first_new).distance;
      first_new++;
    }

  if (first_new > 0)
    g_array_remove_range (self->events, 0, first_new);
}

static PressureBarrierItem *
pressure_barrier_find (PressureBarrier *self,
                       MetaBarrier     *barrier)
{
  for (guint i = 0; i < self->barriers->len; i++)
    {
      PressureBarrierItem *item = &g_array_index (self->barriers, PressureBarrierItem, i);

      if (item->barrier == barrier)
        return item;
    }

  return NULL;
}

static void
on_barrier_left (MetaBarrier      *barrier,
                 MetaBarrierEvent *event,
                 PressureBarrier  *self)
{
  PressureBarrierItem *item = pressure_barrier_find (self, barrier);

  if (item)
    item->is_hit = FALSE;

  for (guint i = 0; i < self->barriers->len; i++)
    {
      if (g_array_index (self->barriers, PressureBarrierItem, i).is_hit)
        return;
    }

  pressure_barrier_reset (self);
  self->is_triggered = FALSE;
}

static void
pressure_barrier_trigger (PressureBarrier *self)
{
  self->is_triggered = TRUE;
  self->trigger (self->user_data);
  pressure_barrier_reset (self);
}

static void
on_barrier_hit (MetaBarrier      *barrier,
                MetaBarrierEvent *event,
                PressureBarrier  *self)
{
  PressureBarrierItem *item = pressure_barrier_find (self, barrier);
  double distance, slide;
  BarrierEvent entry;

  if (!item)
    return;

  item->is_hit = TRUE;

  /* Once triggered, wait until the pointer has left the barrier before
   * triggering again. */
  if (self->is_triggered)
    return;

  if (!(self->action_mode & shell_global_get_action_mode (global ())))
    return;

  slide = item->horizontal ? fabs (event->dx) : fabs (event->dy);
  distance = item->horizontal ? fabs (event->dy) : fabs (event->dx);

  if (distance >= self->threshold)
    {
      pressure_barrier_trigger (self);
      return;
    }

  /* Ignore moves more along the barrier than into it. */
  if (slide > distance)
    return;

  self->last_time = event->time;
  pressure_barrier_trim_events (self);

  entry.time = event->time;
  entry.distance = MIN (15, distance);
  g_array_append_val (self->events, entry);
  self->current_pressure += entry.distance;

  if (self->current_pressure >= self->threshold)
    pressure_barrier_trigger (self);
}

static void
pressure_barrier_add (PressureBarrier *self,
                      int              x1,
                      int              y1,
                      int              x2,
                      int              y2,
                      MetaBarrierDirection directions)
{
  g_autoptr (GError) error = NULL;
  PressureBarrierItem item = { 0 };

  item.barrier = meta_barrier_new (shell_global_get_backend (global ()), x1, y1, x2, y2,
                                   directions, META_BARRIER_FLAG_NONE, &error);
  if (!item.barrier)
    {
      g_warning ("Could not create a hot corner barrier: %s", error->message);
      return;
    }

  item.horizontal = y1 == y2;
  g_array_append_val (self->barriers, item);
}

static void
pressure_barrier_connect_all (PressureBarrier *self)
{
  for (guint i = 0; i < self->barriers->len; i++)
    {
      PressureBarrierItem *item = &g_array_index (self->barriers, PressureBarrierItem, i);

      if (item->hit_id)
        continue;
      item->hit_id = g_signal_connect (item->barrier, "hit", G_CALLBACK (on_barrier_hit), self);
      item->left_id = g_signal_connect (item->barrier, "left", G_CALLBACK (on_barrier_left), self);
    }
}

static void
pressure_barrier_clear (PressureBarrier *self)
{
  for (guint i = 0; i < self->barriers->len; i++)
    {
      PressureBarrierItem *item = &g_array_index (self->barriers, PressureBarrierItem, i);

      g_clear_signal_handler (&item->hit_id, item->barrier);
      g_clear_signal_handler (&item->left_id, item->barrier);
      meta_barrier_destroy (item->barrier);
      g_clear_object (&item->barrier);
    }
  g_array_set_size (self->barriers, 0);
}

static void
pressure_barrier_free (PressureBarrier *self)
{
  pressure_barrier_clear (self);
  g_array_unref (self->barriers);
  g_array_unref (self->events);
  g_free (self);
}

/* ---------------------------------------------------------------------- */
/* Hot corner: push into the top-left corner to toggle the overview       */

typedef struct
{
  ShellLayoutManager *manager;
  int monitor_index;
  int x, y;
  PressureBarrier *pressure;
  ShellRipples *ripples;
} HotCorner;

struct _ShellLayoutManager
{
  GObject parent_instance;

  gboolean rtl;
  GPtrArray *monitors;          /* ShellLayoutMonitor */
  int primary_index;
  int bottom_index;
  int keyboard_index;
  GPtrArray *hot_corners;       /* HotCorner, or NULL where there's none */
  MetaBarrier *right_panel_barrier;

  gboolean in_overview;
  guint update_regions_id;

  GArray *tracked_actors;       /* TrackedActor */
  gboolean starting_up;
  gboolean started;
  gboolean waiting_for_primary;

  ClutterActor *ui_group;
  ClutterActor *overview_group;
  ClutterActor *screen_shield_group;
  ClutterActor *panel_box;
  ClutterActor *modal_dialog_group;
  ClutterActor *keyboard_box;
  ClutterActor *screenshot_ui_group;
  ClutterActor *dummy_cursor;
  ClutterActor *background_group;
  ClutterActor *system_background;
  ClutterActor *cover_pane;

  GPtrArray *bg_managers;       /* ShellBackgroundManager */
  guint bg_pending;
  gboolean waiting_for_backgrounds;

  GSettings *interface_settings;
  ShellPanelAutohide *panel_autohide;
  ShellScreenTransition *screen_transition;
};

typedef struct
{
  ClutterActor *actor;
  ShellChromeFlags flags;
} TrackedActor;

G_DEFINE_FINAL_TYPE (ShellLayoutManager, shell_layout_manager, G_TYPE_OBJECT)

enum
{
  PROP_0,
  PROP_UI_GROUP,
  PROP_OVERVIEW_GROUP,
  PROP_SCREEN_SHIELD_GROUP,
  PROP_PANEL_BOX,
  PROP_MODAL_DIALOG_GROUP,
  PROP_KEYBOARD_BOX,
  PROP_SCREENSHOT_UI_GROUP,
  PROP_DUMMY_CURSOR,
  PROP_PRIMARY_INDEX,
  PROP_BOTTOM_INDEX,
  PROP_KEYBOARD_INDEX,
  PROP_FOCUS_INDEX,
  PROP_PRIMARY_MONITOR,
  PROP_BOTTOM_MONITOR,
  PROP_KEYBOARD_MONITOR,
  PROP_FOCUS_MONITOR,
  PROP_CURRENT_MONITOR,
  PROP_PANEL_AUTOHIDE,
  PROP_SCREEN_TRANSITION,
  N_PROPS
};
static GParamSpec *props[N_PROPS];

enum
{
  HOT_CORNERS_CHANGED,
  STARTUP_COMPLETE,
  STARTUP_PREPARED,
  MONITORS_CHANGED,
  SYSTEM_MODAL_OPENED,
  RUN_OVERVIEW_STARTUP_ANIMATION,
  HOT_CORNER_TRIGGERED,
  N_SIGNALS
};
static guint signals[N_SIGNALS];

static void layout_manager_update_regions (ShellLayoutManager *self);
static void layout_manager_startup_complete (ShellLayoutManager *self);

static void
hot_corner_toggle_overview (gpointer user_data)
{
  HotCorner *corner = user_data;
  gboolean play_ripple = FALSE;

  g_signal_emit (corner->manager, signals[HOT_CORNER_TRIGGERED], 0, corner->monitor_index,
                 &play_ripple);

  if (play_ripple)
    shell_ripples_play_animation (corner->ripples, corner->x, corner->y);
}

static void
hot_corner_set_barrier_size (HotCorner *corner,
                             int        size)
{
  gboolean rtl = corner->manager->rtl;

  pressure_barrier_clear (corner->pressure);

  if (size <= 0)
    return;

  if (rtl)
    {
      pressure_barrier_add (corner->pressure, corner->x, corner->y, corner->x, corner->y + size,
                            META_BARRIER_DIRECTION_NEGATIVE_X);
      pressure_barrier_add (corner->pressure, corner->x - size, corner->y, corner->x, corner->y,
                            META_BARRIER_DIRECTION_POSITIVE_Y);
    }
  else
    {
      pressure_barrier_add (corner->pressure, corner->x, corner->y, corner->x, corner->y + size,
                            META_BARRIER_DIRECTION_POSITIVE_X);
      pressure_barrier_add (corner->pressure, corner->x, corner->y, corner->x + size, corner->y,
                            META_BARRIER_DIRECTION_POSITIVE_Y);
    }

  pressure_barrier_connect_all (corner->pressure);
}

static HotCorner *
hot_corner_new (ShellLayoutManager *manager,
                int                 monitor_index,
                int                 x,
                int                 y)
{
  HotCorner *corner = g_new0 (HotCorner, 1);

  corner->manager = manager;
  corner->monitor_index = monitor_index;
  corner->x = x;
  corner->y = y;
  corner->pressure = pressure_barrier_new (HOT_CORNER_PRESSURE_THRESHOLD,
                                           HOT_CORNER_PRESSURE_TIMEOUT,
                                           SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW,
                                           hot_corner_toggle_overview, corner);

  corner->ripples = shell_ripples_new (manager->rtl ? 1.0f : 0.0f, 0.0f, "ripple-box", FALSE);
  shell_ripples_add_to (corner->ripples, manager->ui_group);

  return corner;
}

static void
hot_corner_free (gpointer data)
{
  HotCorner *corner = data;

  if (!corner)
    return;

  pressure_barrier_free (corner->pressure);
  shell_ripples_destroy (corner->ripples);
  g_object_unref (corner->ripples);
  g_free (corner);
}

/* ---------------------------------------------------------------------- */
/* Monitors                                                               */

static ShellLayoutMonitor *
monitor_at (ShellLayoutManager *self,
            int                 index)
{
  if (index < 0 || (guint) index >= self->monitors->len)
    return NULL;

  return g_ptr_array_index (self->monitors, index);
}

static gboolean
is_above_or_below_primary (ShellLayoutManager *self,
                           ShellLayoutMonitor *monitor)
{
  ShellLayoutMonitor *primary = monitor_at (self, self->primary_index);
  int monitor_left = monitor->geometry.x, monitor_right = monitor->geometry.x + monitor->geometry.width;
  int primary_left = primary->geometry.x, primary_right = primary->geometry.x + primary->geometry.width;

  return (monitor_left >= primary_left && monitor_left < primary_right) ||
         (monitor_right > primary_left && monitor_right <= primary_right) ||
         (primary_left >= monitor_left && primary_left < monitor_right) ||
         (primary_right > monitor_left && primary_right <= monitor_right);
}

static void
layout_manager_update_monitors (ShellLayoutManager *self)
{
  int n_monitors = meta_display_get_n_monitors (display ());

  g_ptr_array_set_size (self->monitors, 0);
  for (int i = 0; i < n_monitors; i++)
    g_ptr_array_add (self->monitors, layout_monitor_new (i));

  if (n_monitors == 0)
    {
      self->primary_index = self->bottom_index = -1;
    }
  else if (n_monitors == 1)
    {
      self->primary_index = self->bottom_index = 0;
    }
  else
    {
      /* With monitors below the primary, the bottom one differs. */
      self->primary_index = self->bottom_index = meta_display_get_primary_monitor (display ());
      for (int i = 0; i < n_monitors; i++)
        {
          ShellLayoutMonitor *monitor = monitor_at (self, i);

          if (is_above_or_below_primary (self, monitor) &&
              monitor->geometry.y > monitor_at (self, self->bottom_index)->geometry.y)
            self->bottom_index = i;
        }
    }

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_PRIMARY_INDEX]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_BOTTOM_INDEX]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_PRIMARY_MONITOR]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_BOTTOM_MONITOR]);
}

static gboolean
point_in_monitor (ShellLayoutMonitor *monitor,
                  int                 x,
                  int                 y)
{
  return x >= monitor->geometry.x && x < monitor->geometry.x + monitor->geometry.width &&
         y >= monitor->geometry.y && y < monitor->geometry.y + monitor->geometry.height;
}

static void
layout_manager_destroy_hot_corners (ShellLayoutManager *self)
{
  g_ptr_array_set_size (self->hot_corners, 0);
}

static void
layout_manager_update_hot_corners (ShellLayoutManager *self)
{
  int size;

  layout_manager_destroy_hot_corners (self);

  if (!g_settings_get_boolean (self->interface_settings, "enable-hot-corners"))
    {
      g_signal_emit (self, signals[HOT_CORNERS_CHANGED], 0);
      return;
    }

  size = clutter_actor_get_height (self->panel_box);

  for (guint i = 0; i < self->monitors->len; i++)
    {
      ShellLayoutMonitor *monitor = monitor_at (self, i);
      int corner_x = self->rtl ? monitor->geometry.x + monitor->geometry.width : monitor->geometry.x;
      int corner_y = monitor->geometry.y;
      gboolean have_corner = TRUE;

      if ((int) i != self->primary_index)
        {
          /* A corner exists only without a monitor directly beside
           * (left, or right for RTL) or above it. */
          int beside_x = self->rtl ? monitor->geometry.x + 1 : corner_x - 1;

          for (guint j = 0; j < self->monitors->len && have_corner; j++)
            {
              ShellLayoutMonitor *other = monitor_at (self, j);

              if (i == j)
                continue;

              if (point_in_monitor (other, beside_x, corner_y) ||
                  point_in_monitor (other, corner_x, corner_y - 1))
                have_corner = FALSE;
            }
        }

      if (have_corner)
        {
          HotCorner *corner = hot_corner_new (self, i, corner_x, corner_y);

          hot_corner_set_barrier_size (corner, size);
          g_ptr_array_add (self->hot_corners, corner);
        }
      else
        {
          g_ptr_array_add (self->hot_corners, NULL);
        }
    }

  g_signal_emit (self, signals[HOT_CORNERS_CHANGED], 0);
}

/* ---------------------------------------------------------------------- */
/* Backgrounds                                                            */

static void
on_bg_manager_changed (ShellBackgroundManager *manager,
                       ShellLayoutManager     *self)
{
  shell_background_menu_add (shell_background_manager_get_background_actor (manager),
                             self->dummy_cursor);
}

static void prepare_startup_finish (ShellLayoutManager *self);

static void
on_bg_manager_loaded (ShellBackgroundManager *manager,
                      ShellLayoutManager     *self)
{
  if (g_object_get_data (G_OBJECT (manager), "shell-loaded-once"))
    return;

  g_object_set_data (G_OBJECT (manager), "shell-loaded-once", GINT_TO_POINTER (TRUE));

  if (self->bg_pending > 0 && --self->bg_pending == 0 && self->waiting_for_backgrounds)
    {
      self->waiting_for_backgrounds = FALSE;
      prepare_startup_finish (self);
    }
}

static void
destroy_bg_manager (gpointer data)
{
  ShellBackgroundManager *manager = data;

  g_signal_handlers_disconnect_matched (manager, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                        on_bg_manager_loaded, NULL);
  g_signal_handlers_disconnect_matched (manager, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                        on_bg_manager_changed, NULL);
  shell_background_manager_destroy (manager);
  g_object_unref (manager);
}

static void
layout_manager_update_backgrounds (ShellLayoutManager *self)
{
  g_ptr_array_set_size (self->bg_managers, 0);
  self->bg_pending = 0;

  if (shell_session_mode_get_is_greeter (shell_session_mode_get_default ()))
    return;

  for (guint i = 0; i < self->monitors->len; i++)
    {
      ShellBackgroundManager *manager = shell_background_manager_new (self->background_group, i);

      g_signal_connect (manager, "changed", G_CALLBACK (on_bg_manager_changed), self);
      g_signal_connect (manager, "loaded", G_CALLBACK (on_bg_manager_loaded), self);
      shell_background_menu_add (shell_background_manager_get_background_actor (manager),
                                 self->dummy_cursor);
      g_ptr_array_add (self->bg_managers, manager);
      self->bg_pending++;

      if ((int) i != self->primary_index && self->starting_up)
        clutter_actor_hide (shell_background_manager_get_background_actor (manager));
    }
}

static void
layout_manager_show_secondary_backgrounds (ShellLayoutManager *self)
{
  for (guint i = 0; i < self->bg_managers->len; i++)
    {
      ClutterActor *actor;

      if ((int) i == self->primary_index)
        continue;

      actor = shell_background_manager_get_background_actor (g_ptr_array_index (self->bg_managers, i));
      clutter_actor_show (actor);
      clutter_actor_set_opacity (actor, 0);
      shell_ease_opacity (actor, 255, BACKGROUND_FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                          NULL, NULL);
    }
}

/* ---------------------------------------------------------------------- */
/* Boxes, barriers, visibility                                            */

static void
layout_manager_update_keyboard_box (ShellLayoutManager *self)
{
  ShellLayoutMonitor *monitor = monitor_at (self, self->keyboard_index);

  if (!monitor)
    return;

  clutter_actor_set_position (self->keyboard_box, monitor->geometry.x,
                              monitor->geometry.y + monitor->geometry.height);
  clutter_actor_set_size (self->keyboard_box, monitor->geometry.width, -1);
}

static void
layout_manager_update_boxes (ShellLayoutManager *self)
{
  ShellLayoutMonitor *primary = monitor_at (self, self->primary_index);

  if (!primary)
    return;

  clutter_actor_set_position (self->panel_box, primary->geometry.x, primary->geometry.y);
  clutter_actor_set_size (self->panel_box, primary->geometry.width, -1);

  shell_layout_manager_set_keyboard_index (self, self->primary_index);
}

static void
layout_manager_destroy_panel_barrier (ShellLayoutManager *self)
{
  if (self->right_panel_barrier)
    {
      meta_barrier_destroy (self->right_panel_barrier);
      g_clear_object (&self->right_panel_barrier);
    }
}

static void
layout_manager_update_panel_barrier (ShellLayoutManager *self)
{
  ShellLayoutMonitor *primary = monitor_at (self, self->primary_index);
  float height = clutter_actor_get_height (self->panel_box);
  g_autoptr (GError) error = NULL;

  layout_manager_destroy_panel_barrier (self);

  if (!primary || height <= 0)
    return;

  self->right_panel_barrier =
    meta_barrier_new (shell_global_get_backend (global ()),
                      primary->geometry.x + primary->geometry.width, primary->geometry.y,
                      primary->geometry.x + primary->geometry.width, primary->geometry.y + height,
                      META_BARRIER_DIRECTION_NEGATIVE_X, META_BARRIER_FLAG_NONE, &error);
  if (!self->right_panel_barrier)
    g_warning ("Could not create the top bar barrier: %s", error->message);
}

static void
on_panel_box_allocation (ShellLayoutManager *self)
{
  int size = clutter_actor_get_height (self->panel_box);

  layout_manager_update_panel_barrier (self);

  for (guint i = 0; i < self->hot_corners->len; i++)
    {
      HotCorner *corner = g_ptr_array_index (self->hot_corners, i);

      if (corner)
        hot_corner_set_barrier_size (corner, size);
    }
}

static int
find_tracked (ShellLayoutManager *self,
              ClutterActor       *actor)
{
  for (guint i = 0; i < self->tracked_actors->len; i++)
    {
      if (g_array_index (self->tracked_actors, TrackedActor, i).actor == actor)
        return i;
    }

  return -1;
}

static void
update_actor_visibility (ShellLayoutManager *self,
                         TrackedActor       *data)
{
  ShellLayoutMonitor *monitor;
  ClutterActor *window_group;

  if (!(data->flags & SHELL_CHROME_TRACK_FULLSCREEN))
    return;

  window_group = shell_global_get_window_group (global ());
  monitor = shell_layout_manager_find_monitor_for_actor (self, data->actor);
  shell_actor_set_visible (data->actor,
                           !(clutter_actor_is_visible (window_group) &&
                             monitor && shell_layout_monitor_get_in_fullscreen (monitor)));
}

static void
layout_manager_update_visibility (ShellLayoutManager *self)
{
  gboolean windows_visible = session_bool ("has-windows") && !self->in_overview;

  shell_actor_set_visible (shell_global_get_window_group (global ()), windows_visible);
  shell_actor_set_visible (shell_global_get_top_window_group (global ()), windows_visible);

  for (guint i = 0; i < self->tracked_actors->len; i++)
    update_actor_visibility (self, &g_array_index (self->tracked_actors, TrackedActor, i));
}

static gboolean
update_regions_later (gpointer user_data)
{
  ShellLayoutManager *self = user_data;

  self->update_regions_id = 0;
  layout_manager_update_regions (self);
  return G_SOURCE_REMOVE;
}

/**
 * shell_layout_manager_queue_update_regions:
 * @self: a #ShellLayoutManager
 *
 * Updates the struts before the next redraw.
 */
void
shell_layout_manager_queue_update_regions (ShellLayoutManager *self)
{
  MetaLaters *laters;

  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  if (self->update_regions_id)
    return;

  laters = meta_compositor_get_laters (shell_global_get_compositor (global ()));
  self->update_regions_id = meta_laters_add (laters, META_LATER_BEFORE_REDRAW,
                                             update_regions_later, self, NULL);
}

static void
layout_manager_update_regions (ShellLayoutManager *self)
{
  MetaWorkspaceManager *workspace_manager = shell_global_get_workspace_manager (global ());
  int screen_width = shell_global_get_screen_width (global ());
  int screen_height = shell_global_get_screen_height (global ());
  g_autoptr (GPtrArray) struts = g_ptr_array_new_with_free_func (g_free);
  GSList *strut_list = NULL;

  if (self->update_regions_id)
    {
      meta_laters_remove (meta_compositor_get_laters (shell_global_get_compositor (global ())),
                          self->update_regions_id);
      self->update_regions_id = 0;
    }

  for (guint i = 0; i < self->tracked_actors->len; i++)
    {
      TrackedActor *data = &g_array_index (self->tracked_actors, TrackedActor, i);
      ShellLayoutMonitor *monitor;
      MtkRectangle *geometry;
      float fx, fy, fw, fh;
      int x, y, w, h, x1, x2, y1, y2;
      MetaSide side;
      MetaStrut *strut;

      if (!(data->flags & SHELL_CHROME_AFFECTS_STRUTS))
        continue;

      if (data->actor == self->panel_box && self->panel_autohide &&
          shell_panel_autohide_get_active (self->panel_autohide))
        continue;

      monitor = shell_layout_manager_find_monitor_for_actor (self, data->actor);
      if (!monitor)
        continue;
      geometry = &monitor->geometry;

      clutter_actor_get_transformed_position (data->actor, &fx, &fy);
      clutter_actor_get_transformed_size (data->actor, &fw, &fh);
      x = roundf (fx);
      y = roundf (fy);
      w = roundf (fw);
      h = roundf (fh);

      /* Limit struts to the size of the screen */
      x1 = MAX (x, 0);
      x2 = MIN (x + w, screen_width);
      y1 = MAX (y, 0);
      y2 = MIN (y + h, screen_height);

      /* The strut's side: the monitor edge it touches. An actor along a
       * whole edge is clear; in a corner one side is picked; one touching
       * no edge, or spanning the middle, makes no strut. */
      if (x1 <= geometry->x && x2 >= geometry->x + geometry->width)
        {
          if (y1 <= geometry->y)
            side = META_SIDE_TOP;
          else if (y2 >= geometry->y + geometry->height)
            side = META_SIDE_BOTTOM;
          else
            continue;
        }
      else if (y1 <= geometry->y && y2 >= geometry->y + geometry->height)
        {
          if (x1 <= geometry->x)
            side = META_SIDE_LEFT;
          else if (x2 >= geometry->x + geometry->width)
            side = META_SIDE_RIGHT;
          else
            continue;
        }
      else if (x1 <= geometry->x)
        side = META_SIDE_LEFT;
      else if (y1 <= geometry->y)
        side = META_SIDE_TOP;
      else if (x2 >= geometry->x + geometry->width)
        side = META_SIDE_RIGHT;
      else if (y2 >= geometry->y + geometry->height)
        side = META_SIDE_BOTTOM;
      else
        continue;

      strut = g_new0 (MetaStrut, 1);
      strut->rect = (MtkRectangle) { x1, y1, x2 - x1, y2 - y1 };
      strut->side = side;
      g_ptr_array_add (struts, strut);
      strut_list = g_slist_append (strut_list, strut);
    }

  for (int i = 0; i < meta_workspace_manager_get_n_workspaces (workspace_manager); i++)
    meta_workspace_set_builtin_struts (meta_workspace_manager_get_workspace_by_index (workspace_manager, i),
                                       strut_list);

  g_slist_free (strut_list);
}

static void
on_monitors_changed (ShellLayoutManager *self)
{
  layout_manager_update_monitors (self);
  layout_manager_update_boxes (self);
  layout_manager_update_hot_corners (self);
  layout_manager_update_backgrounds (self);
  layout_manager_update_visibility (self);
  shell_layout_manager_queue_update_regions (self);

  g_signal_emit (self, signals[MONITORS_CHANGED], 0);
}

static void
on_fullscreen_changed (ShellLayoutManager *self)
{
  layout_manager_update_visibility (self);
  shell_layout_manager_queue_update_regions (self);
}

static void
on_session_updated (ShellLayoutManager *self)
{
  layout_manager_update_visibility (self);
  shell_layout_manager_queue_update_regions (self);
}

/* ---------------------------------------------------------------------- */
/* Chrome                                                                 */

static void
on_tracked_actor_destroy (ClutterActor       *actor,
                          ShellLayoutManager *self)
{
  shell_layout_manager_untrack_chrome (self, actor);
}

static void
track_actor (ShellLayoutManager *self,
             ClutterActor       *actor,
             ShellChromeFlags    flags)
{
  TrackedActor data = { actor, flags };

  if (find_tracked (self, actor) != -1)
    {
      g_warning ("Trying to re-track existing chrome actor %s",
                 clutter_actor_get_name (actor) ? clutter_actor_get_name (actor) : G_OBJECT_TYPE_NAME (actor));
      return;
    }

  g_signal_connect_swapped (actor, "notify::visible",
                            G_CALLBACK (shell_layout_manager_queue_update_regions), self);
  g_signal_connect_swapped (actor, "notify::allocation",
                            G_CALLBACK (shell_layout_manager_queue_update_regions), self);
  g_signal_connect (actor, "destroy", G_CALLBACK (on_tracked_actor_destroy), self);

  g_array_append_val (self->tracked_actors, data);
  update_actor_visibility (self, &g_array_index (self->tracked_actors, TrackedActor,
                                                 self->tracked_actors->len - 1));
  shell_layout_manager_queue_update_regions (self);
}

/**
 * shell_layout_manager_add_chrome:
 * @self: a #ShellLayoutManager
 * @actor: an actor to add to the chrome
 * @flags: how windows and fullscreen affect it
 *
 * Adds @actor below the top window group (popups); its size, position and
 * visibility then update the struts.
 */
void
shell_layout_manager_add_chrome (ShellLayoutManager *self,
                                 ClutterActor       *actor,
                                 ShellChromeFlags    flags)
{
  ClutterActor *top_window_group = shell_global_get_top_window_group (global ());

  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  clutter_actor_add_child (self->ui_group, actor);
  if (clutter_actor_contains (self->ui_group, top_window_group))
    clutter_actor_set_child_below_sibling (self->ui_group, actor, top_window_group);
  track_actor (self, actor, flags);
}

/**
 * shell_layout_manager_add_top_chrome:
 * @self: a #ShellLayoutManager
 * @actor: an actor to add to the chrome
 * @flags: how windows and fullscreen affect it
 *
 * Like shell_layout_manager_add_chrome(), but above all windows, popups too.
 */
void
shell_layout_manager_add_top_chrome (ShellLayoutManager *self,
                                     ClutterActor       *actor,
                                     ShellChromeFlags    flags)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  clutter_actor_add_child (self->ui_group, actor);
  track_actor (self, actor, flags);
}

/**
 * shell_layout_manager_track_chrome_full:
 * @self: a #ShellLayoutManager
 * @actor: a descendant of the chrome
 * @flags: how windows and fullscreen affect it
 *
 * Tracks @actor too, extending the struts to cover it.
 */
void
shell_layout_manager_track_chrome_full (ShellLayoutManager *self,
                                        ClutterActor       *actor,
                                        ShellChromeFlags    flags)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  track_actor (self, actor, flags);
}

/**
 * shell_layout_manager_track_chrome:
 * @self: a #ShellLayoutManager
 * @actor: a descendant of the chrome
 *
 * Tracks @actor with the flags of its tracked ancestor.
 */
void
shell_layout_manager_track_chrome (ShellLayoutManager *self,
                                   ClutterActor       *actor)
{
  ShellChromeFlags flags = SHELL_CHROME_NONE;
  ClutterActor *ancestor;

  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  for (ancestor = clutter_actor_get_parent (actor); ancestor;
       ancestor = clutter_actor_get_parent (ancestor))
    {
      int index = find_tracked (self, ancestor);

      if (index != -1)
        {
          flags = g_array_index (self->tracked_actors, TrackedActor, index).flags;
          break;
        }
    }

  track_actor (self, actor, flags);
}

/**
 * shell_layout_manager_untrack_chrome:
 * @self: a #ShellLayoutManager
 * @actor: a tracked actor
 */
void
shell_layout_manager_untrack_chrome (ShellLayoutManager *self,
                                     ClutterActor       *actor)
{
  int index;

  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  index = find_tracked (self, actor);
  if (index == -1)
    return;

  g_array_remove_index (self->tracked_actors, index);
  g_signal_handlers_disconnect_by_func (actor, shell_layout_manager_queue_update_regions, self);
  g_signal_handlers_disconnect_by_func (actor, on_tracked_actor_destroy, self);

  shell_layout_manager_queue_update_regions (self);
}

/**
 * shell_layout_manager_remove_chrome:
 * @self: a #ShellLayoutManager
 * @actor: a chrome actor
 */
void
shell_layout_manager_remove_chrome (ShellLayoutManager *self,
                                    ClutterActor       *actor)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  clutter_actor_remove_child (self->ui_group, actor);
  shell_layout_manager_untrack_chrome (self, actor);
}

/* ---------------------------------------------------------------------- */
/* Startup                                                                 */

static void
on_startup_eased (ClutterActor *actor,
                  gboolean      finished,
                  gpointer      user_data)
{
  layout_manager_startup_complete (SHELL_LAYOUT_MANAGER (user_data));
}

static void
layout_manager_run_startup_animation (ShellLayoutManager *self)
{
  if (shell_session_mode_get_is_greeter (shell_session_mode_get_default ()))
    {
      shell_ease_float (self->panel_box, "translation-y", 0, STARTUP_ANIMATION_TIME,
                        CLUTTER_EASE_OUT_QUAD, on_startup_eased, self);
    }
  else if (shell_session_mode_get_has_overview (shell_session_mode_get_default ()) &&
           g_signal_has_handler_pending (self, signals[RUN_OVERVIEW_STARTUP_ANIMATION], 0, FALSE))
    {
      /* The overview animates, then calls overview_startup_done() */
      g_signal_emit (self, signals[RUN_OVERVIEW_STARTUP_ANIMATION], 0);
    }
  else if (!shell_session_mode_get_has_overview (shell_session_mode_get_default ()))
    {
      shell_ease_float (self->ui_group, "scale-x", 1, STARTUP_ANIMATION_TIME,
                        CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (self->ui_group, "scale-y", 1, STARTUP_ANIMATION_TIME,
                        CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_opacity (self->ui_group, 255, STARTUP_ANIMATION_TIME,
                          CLUTTER_EASE_OUT_QUAD, on_startup_eased, self);
    }
  else
    {
      layout_manager_startup_complete (self);
    }
}

/**
 * shell_layout_manager_overview_startup_done:
 * @self: a #ShellLayoutManager
 *
 * Tells that the overview's startup animation, started on
 * ::run-overview-startup-animation, is over.
 */
void
shell_layout_manager_overview_startup_done (ShellLayoutManager *self)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  if (self->starting_up)
    layout_manager_startup_complete (self);
}

static gboolean
emit_startup_prepared (gpointer user_data)
{
  g_signal_emit (user_data, signals[STARTUP_PREPARED], 0);
  return G_SOURCE_REMOVE;
}

static void
prepare_startup_finish (ShellLayoutManager *self)
{
  /* Works around a grab issue when testing the greeter nested */
  if (g_strcmp0 (g_getenv ("GDM_GREETER_TEST"), "1") == 0)
    g_timeout_add_full (G_PRIORITY_DEFAULT, 200, emit_startup_prepared,
                        g_object_ref (self), g_object_unref);
  else
    g_signal_emit (self, signals[STARTUP_PREPARED], 0);

  layout_manager_run_startup_animation (self);
}

/* The greeter animates the top bar in from the top and fades the login
 * dialog over what plymouth left on screen; a session grows out of the
 * middle of the screen. */
static void
layout_manager_prepare_startup (ShellLayoutManager *self)
{
  ShellSessionMode *session = shell_session_mode_get_default ();
  ShellLayoutMonitor *monitor = monitor_at (self, self->primary_index);

  /* During the transition, an actor blocks all events, so they don't go to
   * X11 windows that have been transformed. */
  self->cover_pane = g_object_new (CLUTTER_TYPE_ACTOR,
                                   "opacity", 0,
                                   "width", (float) shell_global_get_screen_width (global ()),
                                   "height", (float) shell_global_get_screen_height (global ()),
                                   "reactive", TRUE,
                                   NULL);
  shell_layout_manager_add_chrome (self, self->cover_pane, SHELL_CHROME_NONE);

  /* Update the struts before scaling the UI group, so maximized windows
   * restore to the right size even without an animation. */
  layout_manager_update_regions (self);

  if (shell_session_mode_get_is_greeter (session))
    {
      clutter_actor_set_translation (self->panel_box, 0, -clutter_actor_get_height (self->panel_box), 0);
      prepare_startup_finish (self);
      return;
    }

  clutter_actor_hide (self->keyboard_box);

  if (!shell_session_mode_get_has_overview (session))
    {
      float x = monitor->geometry.x + monitor->geometry.width / 2.0;
      float y = monitor->geometry.y + monitor->geometry.height / 2.0;

      clutter_actor_set_pivot_point (self->ui_group,
                                     x / shell_global_get_screen_width (global ()),
                                     y / shell_global_get_screen_height (global ()));
      clutter_actor_set_scale (self->ui_group, 0.75, 0.75);
      clutter_actor_set_opacity (self->ui_group, 0);
    }

  clutter_actor_set_clip (shell_global_get_window_group (global ()),
                          monitor->geometry.x, monitor->geometry.y,
                          monitor->geometry.width, monitor->geometry.height);

  layout_manager_update_backgrounds (self);
  if (self->bg_pending == 0)
    {
      prepare_startup_finish (self);
      return;
    }

  self->waiting_for_backgrounds = TRUE;
}

static void
layout_manager_startup_complete (ShellLayoutManager *self)
{
  if (!self->starting_up)
    return;

  g_clear_pointer (&self->cover_pane, clutter_actor_destroy);
  g_clear_pointer (&self->system_background, clutter_actor_destroy);

  self->starting_up = FALSE;

  clutter_actor_show (self->keyboard_box);

  if (!shell_session_mode_get_is_greeter (shell_session_mode_get_default ()))
    {
      layout_manager_show_secondary_backgrounds (self);
      clutter_actor_remove_clip (shell_global_get_window_group (global ()));
    }

  shell_layout_manager_queue_update_regions (self);

  g_signal_emit (self, signals[STARTUP_COMPLETE], 0);
}

static gboolean
system_background_loaded (gpointer user_data)
{
  ShellLayoutManager *self = user_data;

  clutter_actor_show (self->system_background);
  clutter_actor_show (stage ());

  layout_manager_prepare_startup (self);
  return G_SOURCE_REMOVE;
}

static void
layout_manager_load_background (ShellLayoutManager *self)
{
  self->system_background = shell_system_background_new ();
  clutter_actor_hide (self->system_background);
  clutter_actor_insert_child_below (stage (), self->system_background, NULL);
  clutter_actor_add_constraint (self->system_background,
                                clutter_bind_constraint_new (stage (), CLUTTER_BIND_ALL, 0));

  g_idle_add_full (G_PRIORITY_DEFAULT, system_background_loaded,
                   g_object_ref (self), g_object_unref);
}

/**
 * shell_layout_manager_start:
 * @self: a #ShellLayoutManager
 *
 * Runs the startup animation, once everything else is constructed.
 */
void
shell_layout_manager_start (ShellLayoutManager *self)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  if (self->started)
    return;
  self->started = TRUE;

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (on_session_updated), self, G_CONNECT_SWAPPED);

  if (self->primary_index < 0)
    {
      self->waiting_for_primary = TRUE;
      return;
    }

  layout_manager_load_background (self);
}

static void
on_monitors_changed_for_startup (ShellLayoutManager *self)
{
  if (self->waiting_for_primary && self->primary_index >= 0)
    {
      self->waiting_for_primary = FALSE;
      layout_manager_load_background (self);
    }
}

/* ---------------------------------------------------------------------- */
/* Public API                                                             */

void
shell_layout_manager_show_overview (ShellLayoutManager *self)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  clutter_actor_show (self->overview_group);
  clutter_actor_hide (CLUTTER_ACTOR (self->screen_transition));

  self->in_overview = TRUE;
  layout_manager_update_visibility (self);
}

void
shell_layout_manager_hide_overview (ShellLayoutManager *self)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  clutter_actor_hide (self->overview_group);
  clutter_actor_hide (CLUTTER_ACTOR (self->screen_transition));

  self->in_overview = FALSE;
  layout_manager_update_visibility (self);
}

/**
 * shell_layout_manager_get_monitors:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer container) (element-type ShellLayoutMonitor): the monitors
 */
GList *
shell_layout_manager_get_monitors (ShellLayoutManager *self)
{
  GList *list = NULL;

  g_return_val_if_fail (SHELL_IS_LAYOUT_MANAGER (self), NULL);

  for (int i = self->monitors->len - 1; i >= 0; i--)
    list = g_list_prepend (list, g_ptr_array_index (self->monitors, i));

  return list;
}

int
shell_layout_manager_get_n_monitors (ShellLayoutManager *self)
{
  return self->monitors->len;
}

/**
 * shell_layout_manager_get_monitor:
 * @self: a #ShellLayoutManager
 * @index: a monitor index
 *
 * Returns: (transfer none) (nullable): the monitor
 */
ShellLayoutMonitor *
shell_layout_manager_get_monitor (ShellLayoutManager *self,
                                  int                 index)
{
  g_return_val_if_fail (SHELL_IS_LAYOUT_MANAGER (self), NULL);

  return monitor_at (self, index);
}

int
shell_layout_manager_get_primary_index (ShellLayoutManager *self)
{
  return self->primary_index;
}

int
shell_layout_manager_get_bottom_index (ShellLayoutManager *self)
{
  return self->bottom_index;
}

int
shell_layout_manager_get_keyboard_index (ShellLayoutManager *self)
{
  return self->keyboard_index;
}

/**
 * shell_layout_manager_set_keyboard_index:
 * @self: a #ShellLayoutManager
 * @index: the monitor for the on-screen keyboard
 */
void
shell_layout_manager_set_keyboard_index (ShellLayoutManager *self,
                                         int                 index)
{
  g_return_if_fail (SHELL_IS_LAYOUT_MANAGER (self));

  self->keyboard_index = index;
  layout_manager_update_keyboard_box (self);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_KEYBOARD_INDEX]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_KEYBOARD_MONITOR]);
}

/**
 * shell_layout_manager_get_focus_index:
 * @self: a #ShellLayoutManager
 *
 * Returns: the monitor of the key focus, else of the focused window
 */
int
shell_layout_manager_get_focus_index (ShellLayoutManager *self)
{
  ClutterActor *key_focus = clutter_stage_get_key_focus (CLUTTER_STAGE (stage ()));
  MetaWindow *focus_window = meta_display_get_focus_window (display ());

  if (key_focus)
    return shell_layout_manager_find_index_for_actor (self, key_focus);
  else if (focus_window)
    return meta_window_get_monitor (focus_window);

  return self->primary_index;
}

/**
 * shell_layout_manager_get_n_backgrounds:
 * @self: the layout manager
 *
 * Returns: how many monitor backgrounds the desktop has, one per monitor
 */
guint
shell_layout_manager_get_n_backgrounds (ShellLayoutManager *self)
{
  g_return_val_if_fail (SHELL_IS_LAYOUT_MANAGER (self), 0);

  return self->bg_managers->len;
}

/**
 * shell_layout_manager_get_primary_monitor:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none) (nullable): the primary monitor
 */
ShellLayoutMonitor *
shell_layout_manager_get_primary_monitor (ShellLayoutManager *self)
{
  return monitor_at (self, self->primary_index);
}

/**
 * shell_layout_manager_get_bottom_monitor:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none) (nullable): the lowest monitor above or below the primary
 */
ShellLayoutMonitor *
shell_layout_manager_get_bottom_monitor (ShellLayoutManager *self)
{
  return monitor_at (self, self->bottom_index);
}

/**
 * shell_layout_manager_get_keyboard_monitor:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none) (nullable): the on-screen keyboard's monitor
 */
ShellLayoutMonitor *
shell_layout_manager_get_keyboard_monitor (ShellLayoutManager *self)
{
  return monitor_at (self, self->keyboard_index);
}

/**
 * shell_layout_manager_get_focus_monitor:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none) (nullable): the monitor of the focus
 */
ShellLayoutMonitor *
shell_layout_manager_get_focus_monitor (ShellLayoutManager *self)
{
  return monitor_at (self, shell_layout_manager_get_focus_index (self));
}

/**
 * shell_layout_manager_get_current_monitor:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none) (nullable): the monitor under the pointer
 */
ShellLayoutMonitor *
shell_layout_manager_get_current_monitor (ShellLayoutManager *self)
{
  return monitor_at (self, meta_display_get_current_monitor (display ()));
}

/**
 * shell_layout_manager_get_work_area_for_monitor:
 * @self: a #ShellLayoutManager
 * @index: a monitor index
 * @area: (out caller-allocates): the work area
 *
 * All workspaces are assumed to have the same struts.
 */
void
shell_layout_manager_get_work_area_for_monitor (ShellLayoutManager *self,
                                                int                 index,
                                                MtkRectangle       *area)
{
  MetaWorkspaceManager *workspace_manager = shell_global_get_workspace_manager (global ());
  MetaWorkspace *workspace = meta_workspace_manager_get_workspace_by_index (workspace_manager, 0);

  meta_workspace_get_work_area_for_monitor (workspace, index, area);
}

static int
find_index_for_rect (float x,
                     float y,
                     float width,
                     float height)
{
  MtkRectangle rect = {
    floorf (x),
    floorf (y),
    ceilf (x + width) - floorf (x),
    ceilf (y + height) - floorf (y),
  };

  return meta_display_get_monitor_index_for_rect (display (), &rect);
}

/**
 * shell_layout_manager_find_index_for_actor:
 * @self: a #ShellLayoutManager
 * @actor: an actor
 *
 * Returns: the monitor @actor is mostly on; always one
 */
int
shell_layout_manager_find_index_for_actor (ShellLayoutManager *self,
                                           ClutterActor       *actor)
{
  float x, y, w, h;

  clutter_actor_get_transformed_position (actor, &x, &y);
  clutter_actor_get_transformed_size (actor, &w, &h);
  return find_index_for_rect (x, y, w, h);
}

/**
 * shell_layout_manager_find_monitor_for_actor:
 * @self: a #ShellLayoutManager
 * @actor: an actor
 *
 * Returns: (transfer none) (nullable): the monitor @actor is mostly on
 */
ShellLayoutMonitor *
shell_layout_manager_find_monitor_for_actor (ShellLayoutManager *self,
                                             ClutterActor       *actor)
{
  return monitor_at (self, shell_layout_manager_find_index_for_actor (self, actor));
}

/**
 * shell_layout_manager_find_monitor_for_point:
 * @self: a #ShellLayoutManager
 * @x: x in stage coordinates
 * @y: y in stage coordinates
 *
 * Returns: (transfer none) (nullable): the monitor at the point
 */
ShellLayoutMonitor *
shell_layout_manager_find_monitor_for_point (ShellLayoutManager *self,
                                             float               x,
                                             float               y)
{
  return monitor_at (self, find_index_for_rect (x, y, 1, 1));
}

/**
 * shell_layout_manager_get_ui_group:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the group of all the UI
 */
ClutterActor *
shell_layout_manager_get_ui_group (ShellLayoutManager *self)
{
  return self->ui_group;
}

/**
 * shell_layout_manager_get_overview_group:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the overview's group
 */
ClutterActor *
shell_layout_manager_get_overview_group (ShellLayoutManager *self)
{
  return self->overview_group;
}

/**
 * shell_layout_manager_get_screen_shield_group:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the lock screen's group
 */
ClutterActor *
shell_layout_manager_get_screen_shield_group (ShellLayoutManager *self)
{
  return self->screen_shield_group;
}

/**
 * shell_layout_manager_get_panel_box:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the top bar's box
 */
ClutterActor *
shell_layout_manager_get_panel_box (ShellLayoutManager *self)
{
  return self->panel_box;
}

/**
 * shell_layout_manager_get_modal_dialog_group:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the group of modal dialogs
 */
ClutterActor *
shell_layout_manager_get_modal_dialog_group (ShellLayoutManager *self)
{
  return self->modal_dialog_group;
}

/**
 * shell_layout_manager_get_keyboard_box:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the on-screen keyboard's box
 */
ClutterActor *
shell_layout_manager_get_keyboard_box (ShellLayoutManager *self)
{
  return self->keyboard_box;
}

/**
 * shell_layout_manager_get_screenshot_ui_group:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): the screenshot UI's group
 */
ClutterActor *
shell_layout_manager_get_screenshot_ui_group (ShellLayoutManager *self)
{
  return self->screenshot_ui_group;
}

/**
 * shell_layout_manager_get_dummy_cursor:
 * @self: a #ShellLayoutManager
 *
 * Returns: (transfer none): an invisible actor menus can pop up from
 */
ClutterActor *
shell_layout_manager_get_dummy_cursor (ShellLayoutManager *self)
{
  return self->dummy_cursor;
}

/**
 * shell_layout_manager_set_dummy_cursor_geometry:
 * @self: a #ShellLayoutManager
 * @x: x
 * @y: y
 * @width: width
 * @height: height
 *
 * Places the dummy cursor, to pop up a menu where the user clicked or where
 * the text cursor is.
 */
void
shell_layout_manager_set_dummy_cursor_geometry (ShellLayoutManager *self,
                                                float               x,
                                                float               y,
                                                float               width,
                                                float               height)
{
  clutter_actor_set_position (self->dummy_cursor, roundf (x), roundf (y));
  clutter_actor_set_size (self->dummy_cursor, roundf (width), roundf (height));
}

/* ---------------------------------------------------------------------- */
/* GObject                                                                */

static void
on_shutdown (ShellLayoutManager *self)
{
  ClutterActor *adopted[] = {
    shell_global_get_window_group (global ()),
    shell_global_get_top_window_group (global ()),
    meta_compositor_get_input_panel_group (shell_global_get_compositor (global ())),
    meta_compositor_get_feedback_group (shell_global_get_compositor (global ())),
  };
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (shell_global_get_backend (global ()));

  g_signal_handlers_disconnect_by_data (monitor_manager, self);

  for (guint i = 0; i < G_N_ELEMENTS (adopted); i++)
    {
      g_object_ref (adopted[i]);
      clutter_actor_remove_child (self->ui_group, adopted[i]);
      clutter_actor_add_child (stage (), adopted[i]);
      g_object_unref (adopted[i]);
    }

  layout_manager_destroy_hot_corners (self);
  layout_manager_destroy_panel_barrier (self);
  g_ptr_array_set_size (self->bg_managers, 0);
  clutter_actor_destroy (self->ui_group);
}

static void
on_modal_ended (ShellLayoutManager *self)
{
  /* The input region isn't updated during a modal */
  shell_layout_manager_queue_update_regions (self);
}

static void
on_system_modal_opened (ShellLayoutManager *self)
{
  g_signal_emit (self, signals[SYSTEM_MODAL_OPENED], 0);
}

static void
reparent_to_ui_group (ShellLayoutManager *self,
                      ClutterActor       *actor)
{
  g_object_ref (actor);
  clutter_actor_remove_child (stage (), actor);
  clutter_actor_add_child (self->ui_group, actor);
  g_object_unref (actor);
}

static void
shell_layout_manager_constructed (GObject *object)
{
  ShellLayoutManager *self = SHELL_LAYOUT_MANAGER (object);
  ShellGlobal *g = global ();
  MetaCompositor *compositor = shell_global_get_compositor (g);
  ClutterActor *window_group = shell_global_get_window_group (g);
  ClutterActor *input_panel_group, *feedback_group;

  G_OBJECT_CLASS (shell_layout_manager_parent_class)->constructed (object);

  self->rtl = clutter_get_default_text_direction () == CLUTTER_TEXT_DIRECTION_RTL;

  g_signal_connect_object (g, "modal-ended", G_CALLBACK (on_modal_ended), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (g, "system-modal-opened", G_CALLBACK (on_system_modal_opened), self,
                           G_CONNECT_SWAPPED);

  /* One container for the whole UI */
  self->ui_group = g_object_new (SHELL_TYPE_UI_ACTOR, "name", "uiGroup", NULL);
  clutter_actor_set_no_layout (self->ui_group, TRUE);
  clutter_actor_add_child (stage (), self->ui_group);
  g_object_set (g, "ui-group", self->ui_group, NULL);

  reparent_to_ui_group (self, window_group);
  g_signal_connect_object (g, "shutdown", G_CALLBACK (on_shutdown), self, G_CONNECT_SWAPPED);

  /* add_chrome() puts actors below the top window group (popups); actors
   * go above it with add_top_chrome() or by adding them directly. */
  reparent_to_ui_group (self, shell_global_get_top_window_group (g));

  self->overview_group = g_object_new (ST_TYPE_WIDGET,
                                       "name", "overviewGroup",
                                       "visible", FALSE,
                                       "reactive", TRUE,
                                       NULL);
  clutter_actor_add_constraint (self->overview_group,
                                clutter_bind_constraint_new (self->ui_group, CLUTTER_BIND_ALL, 0));
  shell_layout_manager_add_chrome (self, self->overview_group, SHELL_CHROME_NONE);

  self->screen_shield_group = g_object_new (ST_TYPE_WIDGET,
                                            "name", "screenShieldGroup",
                                            "visible", FALSE,
                                            "clip-to-allocation", TRUE,
                                            "layout-manager", clutter_bin_layout_new (),
                                            NULL);
  clutter_actor_add_constraint (self->screen_shield_group,
                                clutter_bind_constraint_new (self->ui_group, CLUTTER_BIND_ALL, 0));
  shell_layout_manager_add_chrome (self, self->screen_shield_group, SHELL_CHROME_NONE);

  self->panel_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                  "name", "panelBox",
                                  "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                  NULL);
  shell_layout_manager_add_chrome (self, self->panel_box,
                                   SHELL_CHROME_AFFECTS_STRUTS | SHELL_CHROME_TRACK_FULLSCREEN);
  g_signal_connect_swapped (self->panel_box, "notify::allocation",
                            G_CALLBACK (on_panel_box_allocation), self);

  self->modal_dialog_group = g_object_new (ST_TYPE_WIDGET,
                                           "name", "modalDialogGroup",
                                           "layout-manager", clutter_bin_layout_new (),
                                           NULL);
  clutter_actor_add_child (self->ui_group, self->modal_dialog_group);
  shell_modal_dialog_set_dialog_group (self->modal_dialog_group);

  input_panel_group = meta_compositor_get_input_panel_group (compositor);
  reparent_to_ui_group (self, input_panel_group);

  self->keyboard_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                     "name", "keyboardBox",
                                     "reactive", TRUE,
                                     "track-hover", TRUE,
                                     NULL);
  clutter_actor_add_child (input_panel_group, self->keyboard_box);

  self->screenshot_ui_group = g_object_new (ST_TYPE_WIDGET,
                                            "name", "screenshotUIGroup",
                                            "layout-manager", clutter_bin_layout_new (),
                                            NULL);
  shell_layout_manager_add_top_chrome (self, self->screenshot_ui_group, SHELL_CHROME_NONE);

  /* Tracks the mouse or text cursor, placed by set_dummy_cursor_geometry() */
  self->dummy_cursor = g_object_new (ST_TYPE_WIDGET,
                                     "name", "Dummy Cursor",
                                     "width", 0.f,
                                     "height", 0.f,
                                     "opacity", 0,
                                     NULL);
  clutter_actor_add_child (self->ui_group, self->dummy_cursor);

  feedback_group = meta_compositor_get_feedback_group (compositor);
  reparent_to_ui_group (self, feedback_group);

  self->background_group = CLUTTER_ACTOR (meta_background_group_new ());
  clutter_actor_add_child (window_group, self->background_group);
  clutter_actor_set_child_below_sibling (window_group, self->background_group, NULL);
  shell_blur_manager_set_overview (shell_blur_manager_get_default (),
                                   self->overview_group, self->background_group);

  self->interface_settings = g_settings_new ("org.gnome.desktop.interface");
  g_signal_connect_swapped (self->interface_settings, "changed::enable-hot-corners",
                            G_CALLBACK (layout_manager_update_hot_corners), self);

  /* New workspaces need the struts too */
  g_signal_connect_object (shell_global_get_workspace_manager (g), "notify::n-workspaces",
                           G_CALLBACK (shell_layout_manager_queue_update_regions), self,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (display (), "in-fullscreen-changed",
                           G_CALLBACK (on_fullscreen_changed), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (meta_backend_get_monitor_manager (shell_global_get_backend (g)),
                           "monitors-changed", G_CALLBACK (on_monitors_changed), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (meta_backend_get_monitor_manager (shell_global_get_backend (g)),
                           "monitors-changed", G_CALLBACK (on_monitors_changed_for_startup), self,
                           G_CONNECT_SWAPPED | G_CONNECT_AFTER);

  self->screen_transition = shell_screen_transition_get_default ();

  on_monitors_changed (self);
}

static void
shell_layout_manager_set_property (GObject      *object,
                                   guint         prop_id,
                                   const GValue *value,
                                   GParamSpec   *pspec)
{
  ShellLayoutManager *self = SHELL_LAYOUT_MANAGER (object);

  switch (prop_id)
    {
    case PROP_KEYBOARD_INDEX:
      shell_layout_manager_set_keyboard_index (self, g_value_get_int (value));
      break;
    case PROP_PANEL_AUTOHIDE:
      g_set_object (&self->panel_autohide, g_value_get_object (value));
      shell_layout_manager_queue_update_regions (self);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_layout_manager_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellLayoutManager *self = SHELL_LAYOUT_MANAGER (object);

  switch (prop_id)
    {
    case PROP_UI_GROUP:
      g_value_set_object (value, self->ui_group);
      break;
    case PROP_OVERVIEW_GROUP:
      g_value_set_object (value, self->overview_group);
      break;
    case PROP_SCREEN_SHIELD_GROUP:
      g_value_set_object (value, self->screen_shield_group);
      break;
    case PROP_PANEL_BOX:
      g_value_set_object (value, self->panel_box);
      break;
    case PROP_MODAL_DIALOG_GROUP:
      g_value_set_object (value, self->modal_dialog_group);
      break;
    case PROP_KEYBOARD_BOX:
      g_value_set_object (value, self->keyboard_box);
      break;
    case PROP_SCREENSHOT_UI_GROUP:
      g_value_set_object (value, self->screenshot_ui_group);
      break;
    case PROP_DUMMY_CURSOR:
      g_value_set_object (value, self->dummy_cursor);
      break;
    case PROP_PRIMARY_INDEX:
      g_value_set_int (value, self->primary_index);
      break;
    case PROP_BOTTOM_INDEX:
      g_value_set_int (value, self->bottom_index);
      break;
    case PROP_KEYBOARD_INDEX:
      g_value_set_int (value, self->keyboard_index);
      break;
    case PROP_FOCUS_INDEX:
      g_value_set_int (value, shell_layout_manager_get_focus_index (self));
      break;
    case PROP_PRIMARY_MONITOR:
      g_value_set_object (value, shell_layout_manager_get_primary_monitor (self));
      break;
    case PROP_BOTTOM_MONITOR:
      g_value_set_object (value, shell_layout_manager_get_bottom_monitor (self));
      break;
    case PROP_KEYBOARD_MONITOR:
      g_value_set_object (value, shell_layout_manager_get_keyboard_monitor (self));
      break;
    case PROP_FOCUS_MONITOR:
      g_value_set_object (value, shell_layout_manager_get_focus_monitor (self));
      break;
    case PROP_CURRENT_MONITOR:
      g_value_set_object (value, shell_layout_manager_get_current_monitor (self));
      break;
    case PROP_PANEL_AUTOHIDE:
      g_value_set_object (value, self->panel_autohide);
      break;
    case PROP_SCREEN_TRANSITION:
      g_value_set_object (value, self->screen_transition);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_layout_manager_class_init (ShellLayoutManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);
  GParamFlags ro = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS;
  GParamFlags ro_notify = ro | G_PARAM_EXPLICIT_NOTIFY;

  object_class->constructed = shell_layout_manager_constructed;
  object_class->set_property = shell_layout_manager_set_property;
  object_class->get_property = shell_layout_manager_get_property;

  props[PROP_UI_GROUP] = g_param_spec_object ("ui-group", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_OVERVIEW_GROUP] = g_param_spec_object ("overview-group", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_SCREEN_SHIELD_GROUP] =
    g_param_spec_object ("screen-shield-group", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_PANEL_BOX] = g_param_spec_object ("panel-box", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_MODAL_DIALOG_GROUP] =
    g_param_spec_object ("modal-dialog-group", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_KEYBOARD_BOX] = g_param_spec_object ("keyboard-box", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_SCREENSHOT_UI_GROUP] =
    g_param_spec_object ("screenshot-ui-group", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_DUMMY_CURSOR] = g_param_spec_object ("dummy-cursor", NULL, NULL, CLUTTER_TYPE_ACTOR, ro);
  props[PROP_PRIMARY_INDEX] = g_param_spec_int ("primary-index", NULL, NULL, -1, G_MAXINT, -1, ro_notify);
  props[PROP_BOTTOM_INDEX] = g_param_spec_int ("bottom-index", NULL, NULL, -1, G_MAXINT, -1, ro_notify);
  props[PROP_KEYBOARD_INDEX] =
    g_param_spec_int ("keyboard-index", NULL, NULL, -1, G_MAXINT, -1,
                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_FOCUS_INDEX] = g_param_spec_int ("focus-index", NULL, NULL, -1, G_MAXINT, -1, ro);
  props[PROP_PRIMARY_MONITOR] =
    g_param_spec_object ("primary-monitor", NULL, NULL, SHELL_TYPE_LAYOUT_MONITOR, ro_notify);
  props[PROP_BOTTOM_MONITOR] =
    g_param_spec_object ("bottom-monitor", NULL, NULL, SHELL_TYPE_LAYOUT_MONITOR, ro_notify);
  props[PROP_KEYBOARD_MONITOR] =
    g_param_spec_object ("keyboard-monitor", NULL, NULL, SHELL_TYPE_LAYOUT_MONITOR, ro_notify);
  props[PROP_FOCUS_MONITOR] =
    g_param_spec_object ("focus-monitor", NULL, NULL, SHELL_TYPE_LAYOUT_MONITOR, ro);
  props[PROP_CURRENT_MONITOR] =
    g_param_spec_object ("current-monitor", NULL, NULL, SHELL_TYPE_LAYOUT_MONITOR, ro);
  props[PROP_PANEL_AUTOHIDE] =
    g_param_spec_object ("panel-autohide", NULL, NULL, SHELL_TYPE_PANEL_AUTOHIDE,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  props[PROP_SCREEN_TRANSITION] =
    g_param_spec_object ("screen-transition", NULL, NULL, SHELL_TYPE_SCREEN_TRANSITION, ro);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[HOT_CORNERS_CHANGED] =
    g_signal_new ("hot-corners-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  signals[STARTUP_COMPLETE] =
    g_signal_new ("startup-complete", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  signals[STARTUP_PREPARED] =
    g_signal_new ("startup-prepared", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  signals[MONITORS_CHANGED] =
    g_signal_new ("monitors-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  signals[SYSTEM_MODAL_OPENED] =
    g_signal_new ("system-modal-opened", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  /**
   * ShellLayoutManager::run-overview-startup-animation:
   * @self: the #ShellLayoutManager
   *
   * The session starts in the overview: run its startup animation, then
   * call shell_layout_manager_overview_startup_done().
   */
  signals[RUN_OVERVIEW_STARTUP_ANIMATION] =
    g_signal_new ("run-overview-startup-animation", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  /**
   * ShellLayoutManager::hot-corner-triggered:
   * @self: the #ShellLayoutManager
   * @monitor_index: the monitor of the hot corner
   *
   * The pointer pushed into a hot corner: toggle the overview.
   *
   * Returns: whether the overview animates, so the corner shows ripples
   */
  signals[HOT_CORNER_TRIGGERED] =
    g_signal_new ("hot-corner-triggered", type, G_SIGNAL_RUN_LAST, 0,
                  g_signal_accumulator_first_wins, NULL, NULL,
                  G_TYPE_BOOLEAN, 1, G_TYPE_INT);
}

static void
shell_layout_manager_init (ShellLayoutManager *self)
{
  self->monitors = g_ptr_array_new_with_free_func (g_object_unref);
  self->hot_corners = g_ptr_array_new_with_free_func (hot_corner_free);
  self->tracked_actors = g_array_new (FALSE, TRUE, sizeof (TrackedActor));
  self->bg_managers = g_ptr_array_new_with_free_func (destroy_bg_manager);
  self->primary_index = -1;
  self->bottom_index = -1;
  self->keyboard_index = -1;
  self->starting_up = TRUE;
}

/**
 * shell_layout_manager_get_default:
 *
 * Returns: (transfer none): the layout manager, which sets up the stage
 *   hierarchy when first asked for
 */
ShellLayoutManager *
shell_layout_manager_get_default (void)
{
  static ShellLayoutManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_LAYOUT_MANAGER, NULL);

  return instance;
}
