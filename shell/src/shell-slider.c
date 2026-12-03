/*
 * ShellSlider: the slider of quick settings (volume, brightness): a ShellBarLevel with a
 * handle, dragged with pointer or touch, scrolled, or moved with the arrow keys. Snaps to
 * marks (e.g. 100% volume). Emits drag-begin/drag-end around a drag. Replaces js/ui/slider.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>

#include "shell-global.h"
#include "shell-slider.h"
#include "shell-util.h"

#define SCROLL_STEP 0.02    /* per scroll step, as a fraction */
#define SNAP_THRESHOLD 0.04 /* snap to marks within 4% */
#define KEY_STEP 0.1

struct _ShellSlider
{
  ShellBarLevel parent_instance;

  double handle_radius;
  GArray *marks;            /* double */
  double unsnapped_value;   /* NAN when unset */
  gboolean has_unsnapped;

  ClutterPanGesture *pan;
  ClutterGrab *grab;
};

G_DEFINE_FINAL_TYPE (ShellSlider, shell_slider, SHELL_TYPE_BAR_LEVEL)

enum
{
  DRAG_BEGIN,
  DRAG_END,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

static double
snap_to_mark (ShellSlider *self, double value)
{
  for (guint i = 0; i < self->marks->len; i++)
    {
      double mark = g_array_index (self->marks, double, i);
      if (fabs (value - mark) < SNAP_THRESHOLD)
        return mark;
    }
  return value;
}

/* Keeps the unsnapped value so scrolling or arrow keys can leave a snap zone */
static gboolean
apply_delta (ShellSlider *self, double delta)
{
  ShellBarLevel *bar = SHELL_BAR_LEVEL (self);
  double old_value = shell_bar_level_get_value (bar);
  double base = self->has_unsnapped ? self->unsnapped_value : old_value;

  self->unsnapped_value = CLAMP (base + delta, 0, shell_bar_level_get_maximum_value (bar));
  self->has_unsnapped = TRUE;
  shell_bar_level_set_value (bar, snap_to_mark (self, self->unsnapped_value));
  return shell_bar_level_get_value (bar) != old_value;
}

static void
move_handle (ShellSlider *self, double x)
{
  ShellBarLevel *bar = SHELL_BAR_LEVEL (self);
  double width = clutter_actor_get_width (CLUTTER_ACTOR (self));
  double rel_x = shell_util_is_rtl (CLUTTER_ACTOR (self)) ? width - x : x;
  double value;

  if (rel_x < self->handle_radius)
    value = 0;
  else if (rel_x > width - self->handle_radius)
    value = 1;
  else
    value = (rel_x - self->handle_radius) / (width - 2 * self->handle_radius);

  self->unsnapped_value = value * shell_bar_level_get_maximum_value (bar);
  self->has_unsnapped = TRUE;
  shell_bar_level_set_value (bar, snap_to_mark (self, self->unsnapped_value));
}

static void
on_pan_recognize (ClutterPanGesture *pan, ShellSlider *self)
{
  graphene_point_t centroid;
  ClutterStage *stage = CLUTTER_STAGE (clutter_actor_get_stage (CLUTTER_ACTOR (self)));

  if (stage)
    self->grab = clutter_stage_grab (stage, CLUTTER_ACTOR (self));

  /* drag-begin goes out before any notify::value from the drag */
  g_signal_emit (self, signals[DRAG_BEGIN], 0);

  clutter_pan_gesture_get_centroid (pan, &centroid);
  move_handle (self, centroid.x);
}

static void
on_pan_update (ClutterPanGesture *pan, ShellSlider *self)
{
  graphene_point_t centroid;

  clutter_pan_gesture_get_centroid (pan, &centroid);
  move_handle (self, centroid.x);
}

static void
on_pan_end (ClutterPanGesture *pan, ShellSlider *self)
{
  if (self->grab)
    {
      clutter_grab_dismiss (self->grab);
      g_clear_object (&self->grab);
    }
  g_signal_emit (self, signals[DRAG_END], 0);
}

static void
on_smooth_scroll (ClutterScrollController *controller, ClutterSprite *sprite, ClutterScrollSource source,
                  double dx, double dy, ShellSlider *self)
{
  shell_slider_step (self, shell_util_is_rtl (CLUTTER_ACTOR (self)) ? -dx : dx);
}

static void
on_discrete_scroll (ClutterScrollController *controller, ClutterSprite *sprite, ClutterScrollSource source,
                    double dx, double dy, ShellSlider *self)
{
  shell_slider_step (self, -dy);
}

static gboolean
on_key_left (GObject *object, const char *action, guint keyval, ClutterModifierType mods, gpointer data)
{
  ShellSlider *self = SHELL_SLIDER (object);
  apply_delta (self, shell_util_is_rtl (CLUTTER_ACTOR (self)) ? KEY_STEP : -KEY_STEP);
  return CLUTTER_EVENT_STOP;
}

static gboolean
on_key_right (GObject *object, const char *action, guint keyval, ClutterModifierType mods, gpointer data)
{
  ShellSlider *self = SHELL_SLIDER (object);
  apply_delta (self, shell_util_is_rtl (CLUTTER_ACTOR (self)) ? -KEY_STEP : KEY_STEP);
  return CLUTTER_EVENT_STOP;
}

static double
acc_get_minimum_increment (StGenericAccessible *acc, ShellSlider *self)
{
  return KEY_STEP;
}

static void
set_source_color (cairo_t *cr, const CoglColor *c)
{
  cairo_set_source_rgba (cr, c->red / 255., c->green / 255., c->blue / 255., c->alpha / 255.);
}

static void
shell_slider_repaint (StDrawingArea *area)
{
  ShellSlider *self = SHELL_SLIDER (area);
  ShellBarLevel *bar = SHELL_BAR_LEVEL (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (self));
  guint width, height;
  double handle_x;
  CoglColor color;
  cairo_t *cr;

  ST_DRAWING_AREA_CLASS (shell_slider_parent_class)->repaint (area);

  st_drawing_area_get_surface_size (area, &width, &height);
  handle_x = self->handle_radius + (width - 2 * self->handle_radius) * shell_bar_level_get_value (bar) /
                                   shell_bar_level_get_maximum_value (bar);
  if (shell_util_is_rtl (CLUTTER_ACTOR (self)))
    handle_x = width - handle_x;

  cr = st_drawing_area_get_context (area);
  st_theme_node_get_foreground_color (node, &color);
  set_source_color (cr, &color);
  cairo_arc (cr, handle_x, height / 2., self->handle_radius, 0, 2 * M_PI);
  cairo_fill (cr);
}

static void
shell_slider_style_changed (StWidget *widget)
{
  ShellSlider *self = SHELL_SLIDER (widget);

  ST_WIDGET_CLASS (shell_slider_parent_class)->style_changed (widget);

  self->handle_radius =
    round (2 * st_theme_node_get_length (st_widget_get_theme_node (widget), "-slider-handle-radius")) / 2;
}

/* At least as large as the handle */
static void
shell_slider_get_preferred_width (ClutterActor *actor, float for_height, float *min, float *nat)
{
  ShellSlider *self = SHELL_SLIDER (actor);
  float handle_min = 2 * self->handle_radius, handle_nat = 2 * self->handle_radius;

  CLUTTER_ACTOR_CLASS (shell_slider_parent_class)->get_preferred_width (actor, for_height, min, nat);
  st_theme_node_adjust_preferred_width (st_widget_get_theme_node (ST_WIDGET (actor)), &handle_min, &handle_nat);
  *min = MAX (*min, handle_min);
  *nat = MAX (*nat, handle_nat);
}

static void
shell_slider_get_preferred_height (ClutterActor *actor, float for_width, float *min, float *nat)
{
  ShellSlider *self = SHELL_SLIDER (actor);
  float handle_min = 2 * self->handle_radius, handle_nat = 2 * self->handle_radius;

  CLUTTER_ACTOR_CLASS (shell_slider_parent_class)->get_preferred_height (actor, for_width, min, nat);
  st_theme_node_adjust_preferred_height (st_widget_get_theme_node (ST_WIDGET (actor)), &handle_min, &handle_nat);
  *min = MAX (*min, handle_min);
  *nat = MAX (*nat, handle_nat);
}

static void
shell_slider_constructed (GObject *object)
{
  ShellSlider *self = SHELL_SLIDER (object);
  AtkObject *accessible;

  G_OBJECT_CLASS (shell_slider_parent_class)->constructed (object);

  accessible = clutter_actor_get_accessible (CLUTTER_ACTOR (self));
  if (ST_IS_GENERIC_ACCESSIBLE (accessible))
    g_signal_connect_object (accessible, "get-minimum-increment", G_CALLBACK (acc_get_minimum_increment), self, 0);
}

static void
shell_slider_dispose (GObject *object)
{
  ShellSlider *self = SHELL_SLIDER (object);

  if (self->grab)
    {
      clutter_grab_dismiss (self->grab);
      g_clear_object (&self->grab);
    }

  G_OBJECT_CLASS (shell_slider_parent_class)->dispose (object);
}

static void
shell_slider_finalize (GObject *object)
{
  g_array_unref (SHELL_SLIDER (object)->marks);

  G_OBJECT_CLASS (shell_slider_parent_class)->finalize (object);
}

static void
shell_slider_class_init (ShellSliderClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);
  StDrawingAreaClass *area_class = ST_DRAWING_AREA_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->constructed = shell_slider_constructed;
  object_class->dispose = shell_slider_dispose;
  object_class->finalize = shell_slider_finalize;
  actor_class->get_preferred_width = shell_slider_get_preferred_width;
  actor_class->get_preferred_height = shell_slider_get_preferred_height;
  widget_class->style_changed = shell_slider_style_changed;
  area_class->repaint = shell_slider_repaint;

  signals[DRAG_BEGIN] = g_signal_new ("drag-begin", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0,
                                      NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[DRAG_END] = g_signal_new ("drag-end", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0,
                                    NULL, NULL, NULL, G_TYPE_NONE, 0);

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "left", CLUTTER_KEY_Left, 0, G_CALLBACK (on_key_left), NULL, NULL);
  clutter_binding_pool_install_action (pool, "right", CLUTTER_KEY_Right, 0, G_CALLBACK (on_key_right), NULL, NULL);
}

static void
shell_slider_init (ShellSlider *self)
{
  ClutterAction *smooth, *discrete;

  self->marks = g_array_new (FALSE, FALSE, sizeof (double));

  st_widget_set_style_class_name (ST_WIDGET (self), "slider");
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);
  st_widget_set_track_hover (ST_WIDGET (self), TRUE);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), TRUE);
  clutter_actor_set_x_expand (CLUTTER_ACTOR (self), TRUE);
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_SLIDER);

  self->pan = CLUTTER_PAN_GESTURE (clutter_pan_gesture_new ());
  clutter_pan_gesture_set_begin_threshold (self->pan, 0);
  g_signal_connect (self->pan, "recognize", G_CALLBACK (on_pan_recognize), self);
  g_signal_connect (self->pan, "pan-update", G_CALLBACK (on_pan_update), self);
  g_signal_connect (self->pan, "end", G_CALLBACK (on_pan_end), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), CLUTTER_ACTION (self->pan));

  smooth = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_PHYSICAL_DIRECTION |
                                          CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_HORIZONTAL);
  g_signal_connect (smooth, "scroll", G_CALLBACK (on_smooth_scroll), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), smooth);

  discrete = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_DISCRETE |
                                            CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_VERTICAL);
  g_signal_connect (discrete, "scroll", G_CALLBACK (on_discrete_scroll), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), discrete);
}

/**
 * shell_slider_new:
 * @value: the initial value
 *
 * Returns: (transfer floating): a new slider
 */
ShellSlider *
shell_slider_new (double value)
{
  return g_object_new (SHELL_TYPE_SLIDER, "value", value, NULL);
}

void
shell_slider_add_mark (ShellSlider *self, double value)
{
  for (guint i = 0; i < self->marks->len; i++)
    if (g_array_index (self->marks, double, i) == value)
      return;
  g_array_append_val (self->marks, value);
}

void
shell_slider_clear_marks (ShellSlider *self)
{
  g_array_set_size (self->marks, 0);
}

/**
 * shell_slider_step:
 * @self: a slider
 * @n_steps: steps of 2% to move by (negative to decrease)
 *
 * Returns: whether the value changed
 */
gboolean
shell_slider_step (ShellSlider *self, double n_steps)
{
  return apply_delta (self, n_steps * SCROLL_STEP);
}
