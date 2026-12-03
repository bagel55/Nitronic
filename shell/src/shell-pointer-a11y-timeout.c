/*
 * Pointer accessibility timeouts (secondary click by holding, dwell click):
 * a pie filling up at the pointer while the timeout runs, zooming out when it
 * fires; a crosshair cursor while a dwell gesture is pending.
 * Replaces js/ui/pointerA11yTimeout.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>
#include <st/st.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-pointer-a11y-timeout.h"

#define SUCCESS_ZOOM_OUT_DURATION 150

/* The pie: an St.DrawingArea with an animatable angle */

#define PIE_TYPE_TIMER (pie_timer_get_type ())
G_DECLARE_FINAL_TYPE (ShellPieTimer, pie_timer, PIE, TIMER, StDrawingArea)

struct _ShellPieTimer
{
  StDrawingArea parent_instance;
  double angle;
};

G_DEFINE_FINAL_TYPE (ShellPieTimer, pie_timer, ST_TYPE_DRAWING_AREA)

enum { PIE_PROP_0, PIE_PROP_ANGLE };

static void
pie_timer_set_property (GObject *object, guint id, const GValue *value, GParamSpec *pspec)
{
  ShellPieTimer *self = PIE_TIMER (object);

  if (id != PIE_PROP_ANGLE)
    {
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
      return;
    }
  if (self->angle == g_value_get_double (value))
    return;
  self->angle = g_value_get_double (value);
  st_drawing_area_queue_repaint (ST_DRAWING_AREA (self));
}

static void
pie_timer_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  if (id == PIE_PROP_ANGLE)
    g_value_set_double (value, PIE_TIMER (object)->angle);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
pie_timer_repaint (StDrawingArea *area)
{
  ShellPieTimer *self = PIE_TIMER (area);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (area));
  CoglColor background, border;
  double border_width = st_theme_node_get_length (node, "-pie-border-width");
  double start = 3 * G_PI / 2, end = start + self->angle;
  guint width, height;
  double radius;
  cairo_t *cr;

  st_theme_node_lookup_color (node, "-pie-background-color", FALSE, &background);
  st_theme_node_lookup_color (node, "-pie-border-color", FALSE, &border);
  st_drawing_area_get_surface_size (area, &width, &height);
  radius = MIN (width / 2.0, height / 2.0);

  cr = st_drawing_area_get_context (area);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);
  cairo_translate (cr, width / 2.0, height / 2.0);

  if (self->angle < 2 * G_PI)
    cairo_move_to (cr, 0, 0);
  cairo_arc (cr, 0, 0, radius - border_width, start, end);
  if (self->angle < 2 * G_PI)
    cairo_line_to (cr, 0, 0);
  cairo_close_path (cr);

  cairo_set_line_width (cr, 0);
  cairo_set_source_rgba (cr, background.red / 255.0, background.green / 255.0,
                         background.blue / 255.0, background.alpha / 255.0);
  cairo_fill_preserve (cr);

  cairo_set_line_width (cr, border_width);
  cairo_set_source_rgba (cr, border.red / 255.0, border.green / 255.0,
                         border.blue / 255.0, border.alpha / 255.0);
  cairo_stroke (cr);
}

static void
pie_timer_class_init (ShellPieTimerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = pie_timer_set_property;
  object_class->get_property = pie_timer_get_property;
  ST_DRAWING_AREA_CLASS (klass)->repaint = pie_timer_repaint;

  g_object_class_install_property (object_class, PIE_PROP_ANGLE,
                                   g_param_spec_double ("angle", NULL, NULL, 0, 2 * G_PI, 0,
                                                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void
pie_timer_init (ShellPieTimer *self)
{
}

/* The handler */

struct _ShellPointerA11yTimeout
{
  GObject parent_instance;

  ClutterActor *ui_group;
  ClutterActor *pie;   /* weak */
};

G_DEFINE_FINAL_TYPE (ShellPointerA11yTimeout, shell_pointer_a11y_timeout, G_TYPE_OBJECT)

static void
on_zoomed_out (ClutterActor *pie, gboolean finished, gpointer data)
{
  clutter_actor_destroy (pie);
}

static void
on_filled (ClutterActor *pie, gboolean finished, gpointer data)
{
  g_auto (GValue) v = G_VALUE_INIT;

  if (!finished)
    return;

  /* The click happened: zoom out and fade */
  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, 2);
  shell_ease_property (pie, "scale-y", &v, SUCCESS_ZOOM_OUT_DURATION, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_property (pie, "scale-x", &v, SUCCESS_ZOOM_OUT_DURATION, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_opacity (pie, 0, SUCCESS_ZOOM_OUT_DURATION, CLUTTER_EASE_OUT_QUAD, on_zoomed_out, NULL);
}

static void
set_cursor (ClutterPointerA11yTimeoutType type, ClutterCursorType cursor)
{
  if (type == CLUTTER_A11Y_TIMEOUT_TYPE_GESTURE)
    clutter_actor_set_cursor_type (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())), cursor);
}

static void
on_started (ClutterSeat *seat, ClutterPointerA11yTimeoutType type, guint timeout,
            ShellPointerA11yTimeout *self)
{
  g_auto (GValue) v = G_VALUE_INIT;
  ClutterActor *pie;
  ClutterModifierType mods;
  int x, y;

  shell_global_get_pointer (shell_global_get (), &x, &y, &mods);

  if (self->pie)
    clutter_actor_destroy (self->pie);

  pie = g_object_new (PIE_TYPE_TIMER,
                      "style-class", "pie-timer",
                      "opacity", 0,
                      "visible", FALSE,
                      "can-focus", FALSE,
                      "reactive", FALSE,
                      NULL);
  clutter_actor_set_pivot_point (pie, 0.5, 0.5);
  clutter_actor_add_child (self->ui_group, pie);
  clutter_actor_set_child_above_sibling (self->ui_group, pie, NULL);
  self->pie = pie;
  g_object_add_weak_pointer (G_OBJECT (pie), (gpointer *) &self->pie);

  clutter_actor_set_position (pie, x - clutter_actor_get_width (pie) / 2,
                              y - clutter_actor_get_height (pie) / 2);
  clutter_actor_show (pie);
  shell_ease_opacity (pie, 255, timeout / 4, CLUTTER_EASE_IN_QUAD, NULL, NULL);

  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, 2 * G_PI);
  shell_ease_property (pie, "angle", &v, timeout, CLUTTER_LINEAR, on_filled, NULL);

  set_cursor (type, CLUTTER_CURSOR_CROSSHAIR);
}

static void
on_stopped (ClutterSeat *seat, ClutterPointerA11yTimeoutType type, gboolean clicked,
            ShellPointerA11yTimeout *self)
{
  if (!clicked && self->pie)
    clutter_actor_destroy (self->pie);

  set_cursor (type, CLUTTER_CURSOR_DEFAULT);
}

static void
shell_pointer_a11y_timeout_dispose (GObject *object)
{
  ShellPointerA11yTimeout *self = SHELL_POINTER_A11Y_TIMEOUT (object);

  if (self->pie)
    g_object_remove_weak_pointer (G_OBJECT (self->pie), (gpointer *) &self->pie);
  self->pie = NULL;

  G_OBJECT_CLASS (shell_pointer_a11y_timeout_parent_class)->dispose (object);
}

static void
shell_pointer_a11y_timeout_class_init (ShellPointerA11yTimeoutClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_pointer_a11y_timeout_dispose;
}

static void
shell_pointer_a11y_timeout_init (ShellPointerA11yTimeout *self)
{
}

/**
 * shell_pointer_a11y_timeout_new:
 * @ui_group: where the pie goes
 *
 * Returns: (transfer full): the handler, connected to the default seat
 */
ShellPointerA11yTimeout *
shell_pointer_a11y_timeout_new (ClutterActor *ui_group)
{
  ShellPointerA11yTimeout *self = g_object_new (SHELL_TYPE_POINTER_A11Y_TIMEOUT, NULL);
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  ClutterSeat *seat = clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage))));

  self->ui_group = ui_group;
  g_signal_connect_object (seat, "ptr-a11y-timeout-started", G_CALLBACK (on_started), self, 0);
  g_signal_connect_object (seat, "ptr-a11y-timeout-stopped", G_CALLBACK (on_stopped), self, 0);

  return self;
}
