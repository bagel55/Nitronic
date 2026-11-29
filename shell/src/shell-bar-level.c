/*
 * ShellBarLevel: a horizontal level bar (volume, brightness), with an optional "overdrive"
 * part past 100% (volume amplification). Styled by the theme: -barlevel-height,
 * -barlevel-background-color, -barlevel-active-background-color, -barlevel-overdrive-color,
 * -barlevel-overdrive-separator-width. Replaces js/ui/barLevel.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>

#include "shell-bar-level.h"

typedef struct
{
  double value;
  double max_value;
  double overdrive_start;

  double bar_height;
  double separator_width;
  CoglColor bar_color;
  CoglColor active_color;
  CoglColor overdrive_color;
} ShellBarLevelPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellBarLevel, shell_bar_level, ST_TYPE_DRAWING_AREA)

enum
{
  PROP_0,
  PROP_VALUE,
  PROP_MAXIMUM_VALUE,
  PROP_OVERDRIVE_START,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

static void
set_source_color (cairo_t *cr, const CoglColor *c)
{
  cairo_set_source_rgba (cr, c->red / 255., c->green / 255., c->blue / 255., c->alpha / 255.);
}

static void
shell_bar_level_repaint (StDrawingArea *area)
{
  ShellBarLevel *self = SHELL_BAR_LEVEL (area);
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (self));
  gboolean rtl = clutter_actor_get_text_direction (CLUTTER_ACTOR (self)) == CLUTTER_TEXT_DIRECTION_RTL;
  const double TAU = M_PI * 2;
  double h = priv->bar_height;
  guint w_i, h_i;
  double width, height, radius, end_x = 0, overdrive_ratio, sep_x, sep_w, arc_start, arc_end, x;
  gboolean overdrive_active;
  CoglColor fg;
  cairo_t *cr;

  st_drawing_area_get_surface_size (area, &w_i, &h_i);
  width = w_i;
  height = h_i;
  radius = MIN (width, h) / 2;
  st_theme_node_get_foreground_color (node, &fg);
  cr = st_drawing_area_get_context (area);

  if (priv->max_value > 0)
    {
      double progress = priv->value / priv->max_value;
      if (rtl)
        progress = 1 - progress;
      end_x = radius + (width - 2 * radius) * progress;
    }

  overdrive_ratio = priv->overdrive_start / priv->max_value;
  if (rtl)
    overdrive_ratio = 1 - overdrive_ratio;
  sep_x = radius + (width - 2 * radius) * overdrive_ratio;

  overdrive_active = priv->overdrive_start != priv->max_value;
  sep_w = overdrive_active ? priv->separator_width : 0;

  arc_start = radius;
  arc_end = width - arc_start;
  if (rtl)
    {
      double t = arc_start;
      arc_start = arc_end;
      arc_end = t;
    }

  /* background bar */
  if (!rtl)
    cairo_arc (cr, arc_end, height / 2, radius, TAU * 3 / 4, TAU / 4);
  else
    cairo_arc_negative (cr, arc_end, height / 2, radius, TAU * 3 / 4, TAU / 4);
  cairo_line_to (cr, end_x, (height + h) / 2);
  cairo_line_to (cr, end_x, (height - h) / 2);
  cairo_line_to (cr, arc_end, (height - h) / 2);
  set_source_color (cr, &priv->bar_color);
  cairo_fill (cr);

  /* normal progress */
  if (!rtl)
    {
      x = MIN (end_x, sep_x - sep_w / 2);
      cairo_arc (cr, arc_start, height / 2, radius, TAU / 4, TAU * 3 / 4);
    }
  else
    {
      x = MAX (end_x, sep_x + sep_w / 2);
      cairo_arc_negative (cr, arc_start, height / 2, radius, TAU / 4, TAU * 3 / 4);
    }
  cairo_line_to (cr, x, (height - h) / 2);
  cairo_line_to (cr, x, (height + h) / 2);
  cairo_line_to (cr, arc_start, (height + h) / 2);
  if (priv->value > 0)
    set_source_color (cr, &priv->active_color);
  cairo_fill (cr);

  /* overdrive progress */
  if (!rtl)
    x = MIN (end_x, sep_x) + sep_w / 2;
  else
    x = MAX (end_x, sep_x) - sep_w / 2;
  if (priv->value > priv->overdrive_start)
    {
      cairo_move_to (cr, x, (height - h) / 2);
      cairo_line_to (cr, end_x, (height - h) / 2);
      cairo_line_to (cr, end_x, (height + h) / 2);
      cairo_line_to (cr, x, (height + h) / 2);
      cairo_line_to (cr, x, (height - h) / 2);
      set_source_color (cr, &priv->overdrive_color);
      cairo_fill (cr);
    }

  /* end of the progress, rounded */
  if (priv->value > 0)
    {
      set_source_color (cr, priv->value <= priv->overdrive_start ? &priv->active_color : &priv->overdrive_color);
      if (!rtl)
        {
          cairo_arc (cr, end_x, height / 2, radius, TAU * 3 / 4, TAU / 4);
          cairo_line_to (cr, floor (end_x), (height + h) / 2);
          cairo_line_to (cr, floor (end_x), (height - h) / 2);
        }
      else
        {
          cairo_arc_negative (cr, end_x, height / 2, radius, TAU * 3 / 4, TAU / 4);
          cairo_line_to (cr, ceil (end_x), (height + h) / 2);
          cairo_line_to (cr, ceil (end_x), (height - h) / 2);
        }
      cairo_line_to (cr, end_x, (height - h) / 2);
      cairo_fill (cr);
    }

  /* overdrive separator */
  if (overdrive_active)
    {
      cairo_rectangle (cr, sep_x - sep_w / 2, (height - h) / 2, sep_w, h);
      if (priv->value <= priv->overdrive_start)
        set_source_color (cr, &fg);
      else
        set_source_color (cr, &priv->bar_color);
      cairo_fill (cr);
    }
}

static void
shell_bar_level_style_changed (StWidget *widget)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (SHELL_BAR_LEVEL (widget));
  StThemeNode *node = st_widget_get_theme_node (widget);

  priv->bar_height = st_theme_node_get_length (node, "-barlevel-height");
  priv->separator_width = st_theme_node_get_length (node, "-barlevel-overdrive-separator-width");
  st_theme_node_get_color (node, "-barlevel-background-color", &priv->bar_color);
  st_theme_node_get_color (node, "-barlevel-active-background-color", &priv->active_color);
  st_theme_node_get_color (node, "-barlevel-overdrive-color", &priv->overdrive_color);

  ST_WIDGET_CLASS (shell_bar_level_parent_class)->style_changed (widget);
}

static void
shell_bar_level_get_preferred_width (ClutterActor *actor, float for_height, float *min, float *nat)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (SHELL_BAR_LEVEL (actor));
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));

  *min = *nat = priv->separator_width;
  st_theme_node_adjust_preferred_width (node, min, nat);
}

static void
shell_bar_level_get_preferred_height (ClutterActor *actor, float for_width, float *min, float *nat)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (SHELL_BAR_LEVEL (actor));
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));

  *min = *nat = priv->bar_height;
  st_theme_node_adjust_preferred_height (node, min, nat);
}

/* Accessibility: a level bar with current/min/max values */
static double
acc_get_current (StGenericAccessible *acc, ShellBarLevel *self)
{
  return shell_bar_level_get_value (self);
}

static double
acc_get_minimum (StGenericAccessible *acc, ShellBarLevel *self)
{
  return 0;
}

static double
acc_get_maximum (StGenericAccessible *acc, ShellBarLevel *self)
{
  return shell_bar_level_get_maximum_value (self);
}

static void
acc_set_current (StGenericAccessible *acc, double value, ShellBarLevel *self)
{
  shell_bar_level_set_value (self, value);
}

static void
shell_bar_level_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellBarLevel *self = SHELL_BAR_LEVEL (object);

  switch (prop_id)
    {
    case PROP_VALUE:
      shell_bar_level_set_value (self, g_value_get_double (value));
      break;
    case PROP_MAXIMUM_VALUE:
      shell_bar_level_set_maximum_value (self, g_value_get_double (value));
      break;
    case PROP_OVERDRIVE_START:
      shell_bar_level_set_overdrive_start (self, g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_bar_level_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellBarLevel *self = SHELL_BAR_LEVEL (object);

  switch (prop_id)
    {
    case PROP_VALUE:
      g_value_set_double (value, shell_bar_level_get_value (self));
      break;
    case PROP_MAXIMUM_VALUE:
      g_value_set_double (value, shell_bar_level_get_maximum_value (self));
      break;
    case PROP_OVERDRIVE_START:
      g_value_set_double (value, shell_bar_level_get_overdrive_start (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_bar_level_constructed (GObject *object)
{
  ShellBarLevel *self = SHELL_BAR_LEVEL (object);
  AtkObject *accessible;

  G_OBJECT_CLASS (shell_bar_level_parent_class)->constructed (object);

  accessible = st_generic_accessible_new_for_actor (CLUTTER_ACTOR (self));
  clutter_actor_set_accessible (CLUTTER_ACTOR (self), accessible);
  g_signal_connect_object (accessible, "get-current-value", G_CALLBACK (acc_get_current), self, 0);
  g_signal_connect_object (accessible, "get-minimum-value", G_CALLBACK (acc_get_minimum), self, 0);
  g_signal_connect_object (accessible, "get-maximum-value", G_CALLBACK (acc_get_maximum), self, 0);
  g_signal_connect_object (accessible, "set-current-value", G_CALLBACK (acc_set_current), self, 0);
  g_object_unref (accessible);
}

static void
shell_bar_level_class_init (ShellBarLevelClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);
  StDrawingAreaClass *area_class = ST_DRAWING_AREA_CLASS (klass);

  object_class->set_property = shell_bar_level_set_property;
  object_class->get_property = shell_bar_level_get_property;
  object_class->constructed = shell_bar_level_constructed;
  actor_class->get_preferred_width = shell_bar_level_get_preferred_width;
  actor_class->get_preferred_height = shell_bar_level_get_preferred_height;
  widget_class->style_changed = shell_bar_level_style_changed;
  area_class->repaint = shell_bar_level_repaint;

  props[PROP_VALUE] = g_param_spec_double ("value", NULL, NULL, 0, 2, 0,
                                           G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
  props[PROP_MAXIMUM_VALUE] = g_param_spec_double ("maximum-value", NULL, NULL, 1, 2, 1,
                                                   G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
  props[PROP_OVERDRIVE_START] = g_param_spec_double ("overdrive-start", NULL, NULL, 1, 2, 1,
                                                     G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_bar_level_init (ShellBarLevel *self)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);

  priv->max_value = 1;
  priv->overdrive_start = 1;
  st_widget_add_style_class_name (ST_WIDGET (self), "barlevel");
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_LEVEL_BAR);
}

ShellBarLevel *
shell_bar_level_new (void)
{
  return g_object_new (SHELL_TYPE_BAR_LEVEL, NULL);
}

double
shell_bar_level_get_value (ShellBarLevel *self)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);
  return priv->value;
}

void
shell_bar_level_set_value (ShellBarLevel *self, double value)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);
  AtkObject *accessible;

  value = CLAMP (value, 0, priv->max_value);
  if (priv->value == value)
    return;

  priv->value = value;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_VALUE]);
  st_drawing_area_queue_repaint (ST_DRAWING_AREA (self));

  accessible = clutter_actor_get_accessible (CLUTTER_ACTOR (self));
  if (accessible)
    g_object_notify (G_OBJECT (accessible), "accessible-value");
}

double
shell_bar_level_get_maximum_value (ShellBarLevel *self)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);
  return priv->max_value;
}

void
shell_bar_level_set_maximum_value (ShellBarLevel *self, double value)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);

  value = MAX (value, 1);
  if (priv->max_value == value)
    return;

  priv->max_value = value;
  priv->overdrive_start = MIN (priv->overdrive_start, priv->max_value);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_MAXIMUM_VALUE]);
  st_drawing_area_queue_repaint (ST_DRAWING_AREA (self));
}

double
shell_bar_level_get_overdrive_start (ShellBarLevel *self)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);
  return priv->overdrive_start;
}

void
shell_bar_level_set_overdrive_start (ShellBarLevel *self, double value)
{
  ShellBarLevelPrivate *priv = shell_bar_level_get_instance_private (self);

  if (priv->overdrive_start == value)
    return;
  if (value > priv->max_value)
    {
      g_warning ("Overdrive start %f is greater than the maximum %f", value, priv->max_value);
      return;
    }

  priv->overdrive_start = value;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_OVERDRIVE_START]);
  st_drawing_area_queue_repaint (ST_DRAWING_AREA (self));
}
