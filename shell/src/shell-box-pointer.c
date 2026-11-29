/*
 * The box with an arrow that popup menus (and the input method's candidate
 * popup) are drawn in: placed next to its source actor and kept inside the
 * work area, flipping to the other side when there is no room, with the
 * arrow moved along the edge to point at the source. Replaces
 * js/ui/boxpointer.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>
#include <meta/display.h>
#include <meta/compositor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/workspace.h>

#include "shell-box-pointer.h"
#define ST_H_INSIDE
#include "st/st-enum-types.h"
#undef ST_H_INSIDE
#include "shell-ease.h"
#include "shell-global.h"

#define POPUP_ANIMATION_TIME 150

typedef struct
{
  StSide arrow_side;
  StSide user_arrow_side;
  float arrow_origin;
  ClutterActor *arrow_actor;    /* weak */
  ClutterActor *source_actor;   /* weak */
  float arrow_alignment;
  float source_alignment;

  StBin *bin;
  StDrawingArea *border;
  ClutterAction *mute_keys;
  ClutterAction *mute_input;

  graphene_rect_t source_extents;
  MtkRectangle work_area;
  gboolean unredirect_disabled;
} ShellBoxPointerPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellBoxPointer, shell_box_pointer, ST_TYPE_WIDGET)

enum { PROP_0, PROP_ARROW_SIDE, PROP_BIN, N_PROPS };
static GParamSpec *props[N_PROPS];

enum { ARROW_SIDE_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

static float
theme_length (ShellBoxPointer *self, const char *name)
{
  return st_theme_node_get_length (st_widget_get_theme_node (ST_WIDGET (self)), name);
}

static MetaCompositor *
compositor (void)
{
  return meta_display_get_compositor (shell_global_get_display (shell_global_get ()));
}

static void
set_unredirect_disabled (ShellBoxPointer *self, gboolean disabled)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  if (priv->unredirect_disabled == disabled)
    return;
  priv->unredirect_disabled = disabled;
  if (disabled)
    meta_compositor_disable_unredirect (compositor ());
  else
    meta_compositor_enable_unredirect (compositor ());
}

/* Opening and closing */

typedef struct
{
  ShellBoxPointer *self;
  gboolean closing;
  ShellBoxPointerDone done;
  gpointer user_data;
} AnimData;

static void
on_anim_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  AnimData *d = data;
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (d->self);

  if (finished)
    {
      if (d->closing)
        {
          clutter_actor_hide (actor);
          clutter_actor_set_opacity (actor, 0);
          clutter_actor_set_translation (actor, 0, 0, 0);
        }
      else
        {
          clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->mute_input), FALSE);
        }
      if (d->done)
        d->done (d->user_data);
    }
  g_free (d);
}

/* Where the box slides from: towards its source, by the arrow's rise */
static void
slide_origin (ShellBoxPointer *self, float rise, float *tx, float *ty)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  *tx = *ty = 0;
  switch (priv->arrow_side)
    {
    case ST_SIDE_TOP:
      *ty = -rise;
      clutter_actor_set_pivot_point (actor, 0.5, 0);
      break;
    case ST_SIDE_BOTTOM:
      *ty = rise;
      clutter_actor_set_pivot_point (actor, 0.5, 1);
      break;
    case ST_SIDE_LEFT:
      *tx = -rise;
      clutter_actor_set_pivot_point (actor, 0, 0.5);
      break;
    case ST_SIDE_RIGHT:
      *tx = rise;
      clutter_actor_set_pivot_point (actor, 1, 0.5);
      break;
    }
}

static void
ease_to (ShellBoxPointer *self, guint8 opacity, float tx, float ty, double scale, guint duration,
         AnimData *d)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  shell_ease_float (actor, "translation-x", tx, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "translation-y", ty, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  {
    g_auto (GValue) v = G_VALUE_INIT;

    g_value_init (&v, G_TYPE_DOUBLE);
    g_value_set_double (&v, scale);
    shell_ease_property (actor, "scale-x", &v, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    shell_ease_property (actor, "scale-y", &v, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  }
  shell_ease_opacity (actor, opacity, duration, CLUTTER_EASE_OUT_QUAD, on_anim_done, d);
}

static gboolean
use_motion (void)
{
  return st_settings_get_reduced_motion (st_settings_get ()) != ST_REDUCED_MOTION_REDUCE;
}

/**
 * shell_box_pointer_open:
 * @animate: how to animate
 * @done: (scope async) (nullable) (closure user_data): called when open
 * @user_data: data for @done
 */
void
shell_box_pointer_open (ShellBoxPointer *self, ShellPopupAnimation animate,
                        ShellBoxPointerDone done, gpointer user_data)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  float rise = theme_length (self, "-arrow-rise");
  guint duration = (animate & SHELL_POPUP_ANIMATION_FULL) ? POPUP_ANIMATION_TIME : 0;
  AnimData *d = g_new0 (AnimData, 1);

  clutter_actor_set_opacity (actor, (animate & SHELL_POPUP_ANIMATION_FADE) ? 0 : 255);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->mute_keys), FALSE);
  clutter_actor_show (actor);

  if (use_motion () && (animate & SHELL_POPUP_ANIMATION_SLIDE))
    {
      float tx, ty;

      clutter_actor_set_scale (actor, 0.96, 0.96);
      slide_origin (self, rise, &tx, &ty);
      clutter_actor_set_translation (actor, tx, ty, 0);
    }

  d->self = self;
  d->done = done;
  d->user_data = user_data;
  ease_to (self, 255, 0, 0, 1, duration, d);
}

/**
 * shell_box_pointer_close:
 * @animate: how to animate
 * @done: (scope async) (nullable) (closure user_data): called when closed
 * @user_data: data for @done
 */
void
shell_box_pointer_close (ShellBoxPointer *self, ShellPopupAnimation animate,
                         ShellBoxPointerDone done, gpointer user_data)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  float rise = theme_length (self, "-arrow-rise");
  guint duration = (animate & SHELL_POPUP_ANIMATION_FULL) ? POPUP_ANIMATION_TIME : 0;
  float tx = 0, ty = 0;
  double scale = 1;
  AnimData *d;

  if (!clutter_actor_is_visible (actor))
    return;

  if (use_motion () && (animate & SHELL_POPUP_ANIMATION_SLIDE))
    {
      scale = 0.96;
      slide_origin (self, rise, &tx, &ty);
    }

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->mute_input), TRUE);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->mute_keys), TRUE);

  clutter_actor_remove_all_transitions (actor);
  d = g_new0 (AnimData, 1);
  d->self = self;
  d->closing = TRUE;
  d->done = done;
  d->user_data = user_data;
  ease_to (self, (animate & SHELL_POPUP_ANIMATION_FADE) ? 0 : 255, tx, ty, scale, duration, d);
}

/* Size and allocation */

static void
adjust_for_arrow (ShellBoxPointer *self, gboolean is_width, float *min, float *nat)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  float border = theme_length (self, "-arrow-border-width");
  gboolean vertical_arrow = priv->arrow_side == ST_SIDE_TOP || priv->arrow_side == ST_SIDE_BOTTOM;

  *min += border * 2;
  *nat += border * 2;
  if ((!is_width && vertical_arrow) || (is_width && !vertical_arrow))
    {
      float rise = theme_length (self, "-arrow-rise");
      *min += rise;
      *nat += rise;
    }
}

static void
shell_box_pointer_get_preferred_width (ClutterActor *actor, float for_height, float *min, float *nat)
{
  ShellBoxPointer *self = SHELL_BOX_POINTER (actor);
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));

  st_theme_node_adjust_for_height (node, &for_height);
  clutter_actor_get_preferred_width (CLUTTER_ACTOR (priv->bin), for_height, min, nat);
  adjust_for_arrow (self, TRUE, min, nat);
  st_theme_node_adjust_preferred_width (node, min, nat);
}

static void
shell_box_pointer_get_preferred_height (ClutterActor *actor, float for_width, float *min, float *nat)
{
  ShellBoxPointer *self = SHELL_BOX_POINTER (actor);
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float border = theme_length (self, "-arrow-border-width");

  st_theme_node_adjust_for_width (node, &for_width);
  clutter_actor_get_preferred_height (CLUTTER_ACTOR (priv->bin),
                                      for_width < 0 ? for_width : for_width - 2 * border, min, nat);
  adjust_for_arrow (self, FALSE, min, nat);
  st_theme_node_adjust_preferred_height (node, min, nat);
}

static void calculate_position (ShellBoxPointer *self, ClutterActorBox *box);

static StSide
flipped_side (ShellBoxPointer *self, StSide side)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  graphene_rect_t *src = &priv->source_extents;
  MtkRectangle *wa = &priv->work_area;
  float top = src->origin.y, left = src->origin.x;
  float bottom = top + src->size.height, right = left + src->size.width;
  float w, h;

  clutter_actor_get_preferred_size (CLUTTER_ACTOR (self), NULL, NULL, &w, &h);

  switch (side)
    {
    case ST_SIDE_TOP:
      if (bottom + h > wa->y + wa->height && h < top - wa->y)
        return ST_SIDE_BOTTOM;
      break;
    case ST_SIDE_BOTTOM:
      if (top - h < wa->y && h < wa->y + wa->height - bottom)
        return ST_SIDE_TOP;
      break;
    case ST_SIDE_LEFT:
      if (right + w > wa->x + wa->width && w < left - wa->x)
        return ST_SIDE_RIGHT;
      break;
    case ST_SIDE_RIGHT:
      if (left - w < wa->x && w < wa->x + wa->width - right)
        return ST_SIDE_LEFT;
      break;
    }
  return side;
}

static void
shell_box_pointer_allocate (ClutterActor *actor, const ClutterActorBox *in_box)
{
  ShellBoxPointer *self = SHELL_BOX_POINTER (actor);
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  ClutterActorBox box = *in_box, content, child;
  float border, rise;

  if (priv->source_actor && clutter_actor_is_mapped (priv->source_actor))
    {
      StSide side;

      calculate_position (self, &box);
      side = flipped_side (self, priv->user_arrow_side);
      if (side != priv->arrow_side)
        {
          priv->arrow_side = side;
          calculate_position (self, &box);
          g_signal_emit (self, signals[ARROW_SIDE_CHANGED], 0);
        }
    }

  clutter_actor_set_allocation (actor, &box);

  border = theme_length (self, "-arrow-border-width");
  rise = theme_length (self, "-arrow-rise");
  st_theme_node_get_content_box (node, &box, &content);

  child = (ClutterActorBox) { 0, 0, content.x2 - content.x1, content.y2 - content.y1 };
  clutter_actor_allocate (CLUTTER_ACTOR (priv->border), &child);

  child.x1 = border;
  child.y1 = border;
  child.x2 -= border;
  child.y2 -= border;
  switch (priv->arrow_side)
    {
    case ST_SIDE_TOP: child.y1 += rise; break;
    case ST_SIDE_BOTTOM: child.y2 -= rise; break;
    case ST_SIDE_LEFT: child.x1 += rise; break;
    case ST_SIDE_RIGHT: child.x2 -= rise; break;
    }
  clutter_actor_allocate (CLUTTER_ACTOR (priv->bin), &child);
}

/* Drawing: the box with rounded corners and the arrow; an arrow at a
 * corner replaces the rounded corner with a right angle */

static void
draw_border (StDrawingArea *area, ShellBoxPointer *self)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (self));
  float border = st_theme_node_get_length (node, "-arrow-border-width");
  float base = st_theme_node_get_length (node, "-arrow-base");
  float rise = st_theme_node_get_length (node, "-arrow-rise");
  float radius = st_theme_node_get_length (node, "-arrow-border-radius");
  float half_border = border / 2, half_base = floorf (base / 2);
  gboolean skip_tl = FALSE, skip_tr = FALSE, skip_bl = FALSE, skip_br = FALSE;
  StSide side = priv->arrow_side;
  float origin, x1, y1, x2, y2;
  guint width, height;
  float box_w, box_h;
  CoglColor color;
  cairo_t *cr;

  if (priv->arrow_actor)
    {
      float sx, sy, sw, sh, ax, ay;

      clutter_actor_get_transformed_position (priv->arrow_actor, &sx, &sy);
      clutter_actor_get_transformed_size (priv->arrow_actor, &sw, &sh);
      clutter_actor_get_transformed_position (CLUTTER_ACTOR (self), &ax, &ay);
      priv->arrow_origin = (side == ST_SIDE_TOP || side == ST_SIDE_BOTTOM)
        ? sx - ax + sw / 2 : sy - ay + sh / 2;
    }
  origin = priv->arrow_origin;

  st_drawing_area_get_surface_size (area, &width, &height);
  box_w = width;
  box_h = height;
  if (side == ST_SIDE_TOP || side == ST_SIDE_BOTTOM)
    box_h -= rise;
  else
    box_w -= rise;

  cr = st_drawing_area_get_context (area);
  if (side == ST_SIDE_TOP)
    cairo_translate (cr, 0, rise);
  else if (side == ST_SIDE_LEFT)
    cairo_translate (cr, rise, 0);

  x1 = half_border;
  y1 = half_border;
  x2 = box_w - half_border;
  y2 = box_h - half_border;

  if (rise)
    {
      switch (side)
        {
        case ST_SIDE_TOP:
          skip_tl = origin == x1;
          skip_tr = !skip_tl && origin == x2;
          break;
        case ST_SIDE_RIGHT:
          skip_tr = origin == y1;
          skip_br = !skip_tr && origin == y2;
          break;
        case ST_SIDE_BOTTOM:
          skip_bl = origin == x1;
          skip_br = !skip_bl && origin == x2;
          break;
        case ST_SIDE_LEFT:
          skip_tl = origin == y1;
          skip_bl = !skip_tl && origin == y2;
          break;
        }
    }

  cairo_move_to (cr, x1 + radius, y1);
  if (side == ST_SIDE_TOP && rise)
    {
      if (skip_tl)
        {
          cairo_move_to (cr, x1, y2 - radius);
          cairo_line_to (cr, x1, y1 - rise);
          cairo_line_to (cr, x1 + half_base, y1);
        }
      else if (skip_tr)
        {
          cairo_line_to (cr, x2 - half_base, y1);
          cairo_line_to (cr, x2, y1 - rise);
          cairo_line_to (cr, x2, y1 + radius);
        }
      else
        {
          cairo_line_to (cr, origin - half_base, y1);
          cairo_line_to (cr, origin, y1 - rise);
          cairo_line_to (cr, origin + half_base, y1);
        }
    }

  if (!skip_tr)
    {
      cairo_line_to (cr, x2 - radius, y1);
      cairo_arc (cr, x2 - radius, y1 + radius, radius, 3 * G_PI / 2, 2 * G_PI);
    }

  if (side == ST_SIDE_RIGHT && rise)
    {
      if (skip_tr)
        {
          cairo_line_to (cr, x2 + rise, y1);
          cairo_line_to (cr, x2 + rise, y1 + half_base);
        }
      else if (skip_br)
        {
          cairo_line_to (cr, x2, y2 - half_base);
          cairo_line_to (cr, x2 + rise, y2);
          cairo_line_to (cr, x2 - radius, y2);
        }
      else
        {
          cairo_line_to (cr, x2, origin - half_base);
          cairo_line_to (cr, x2 + rise, origin);
          cairo_line_to (cr, x2, origin + half_base);
        }
    }

  if (!skip_br)
    {
      cairo_line_to (cr, x2, y2 - radius);
      cairo_arc (cr, x2 - radius, y2 - radius, radius, 0, G_PI / 2);
    }

  if (side == ST_SIDE_BOTTOM && rise)
    {
      if (skip_bl)
        {
          cairo_line_to (cr, x1 + half_base, y2);
          cairo_line_to (cr, x1, y2 + rise);
          cairo_line_to (cr, x1, y2 - radius);
        }
      else if (skip_br)
        {
          cairo_line_to (cr, x2, y2 + rise);
          cairo_line_to (cr, x2 - half_base, y2);
        }
      else
        {
          cairo_line_to (cr, origin + half_base, y2);
          cairo_line_to (cr, origin, y2 + rise);
          cairo_line_to (cr, origin - half_base, y2);
        }
    }

  if (!skip_bl)
    {
      cairo_line_to (cr, x1 + radius, y2);
      cairo_arc (cr, x1 + radius, y2 - radius, radius, G_PI / 2, G_PI);
    }

  if (side == ST_SIDE_LEFT && rise)
    {
      if (skip_tl)
        {
          cairo_line_to (cr, x1, y1 + half_base);
          cairo_line_to (cr, x1 - rise, y1);
          cairo_line_to (cr, x1 + radius, y1);
        }
      else if (skip_bl)
        {
          cairo_line_to (cr, x1 - rise, y2);
          cairo_line_to (cr, x1 - rise, y2 - half_base);
        }
      else
        {
          cairo_line_to (cr, x1, origin + half_base);
          cairo_line_to (cr, x1 - rise, origin);
          cairo_line_to (cr, x1, origin - half_base);
        }
    }

  if (!skip_tl)
    {
      cairo_line_to (cr, x1, y1 + radius);
      cairo_arc (cr, x1 + radius, y1 + radius, radius, G_PI, 3 * G_PI / 2);
    }

  if (st_theme_node_lookup_color (node, "-arrow-background-color", FALSE, &color))
    {
      cairo_set_source_rgba (cr, color.red / 255.0, color.green / 255.0, color.blue / 255.0, color.alpha / 255.0);
      cairo_fill_preserve (cr);
    }

  if (border > 0)
    {
      st_theme_node_get_color (node, "-arrow-border-color", &color);
      cairo_set_source_rgba (cr, color.red / 255.0, color.green / 255.0, color.blue / 255.0, color.alpha / 255.0);
      cairo_set_line_width (cr, border);
      cairo_stroke (cr);
    }
}

/* Positioning */

static void
calculate_position (ShellBoxPointer *self, ClutterActorBox *box)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (shell_global_get_workspace_manager (global));
  ClutterActor *source = priv->source_actor;
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (self));
  float alignment = priv->arrow_alignment;
  ClutterActorBox source_alloc, source_content;
  float tx, ty, tw, th, nat_w, nat_h;
  float center_x, center_y, res_x = 0, res_y = 0, arrow_origin = 0;
  float border, arrow_base, radius, margin, gap, padding, half_base, half_border, half_margin;
  float x1, y1, x2, y2, x, y;
  graphene_point_t top_left, bottom_right;
  MtkRectangle rect;
  ClutterActor *parent;
  int monitor;

  /* The source's monitor and its work area */
  clutter_actor_get_transformed_position (source, &tx, &ty);
  clutter_actor_get_transformed_size (source, &tw, &th);
  rect = (MtkRectangle) { (int) tx, (int) ty, (int) tw, (int) th };
  monitor = meta_display_get_monitor_index_for_rect (display, &rect);
  meta_workspace_get_work_area_for_monitor (ws, monitor, &priv->work_area);

  clutter_actor_get_transformed_extents (source, &priv->source_extents);
  top_left = priv->source_extents.origin;
  bottom_right = GRAPHENE_POINT_INIT (top_left.x + priv->source_extents.size.width,
                                      top_left.y + priv->source_extents.size.height);

  clutter_actor_get_allocation_box (source, &source_alloc);
  if (ST_IS_WIDGET (source))
    st_theme_node_get_content_box (st_widget_get_theme_node (ST_WIDGET (source)), &source_alloc, &source_content);
  else
    source_content = (ClutterActorBox) { 0, 0, source_alloc.x2 - source_alloc.x1, source_alloc.y2 - source_alloc.y1 };

  center_x = top_left.x + source_content.x1 + (source_content.x2 - source_content.x1) * priv->source_alignment;
  center_y = top_left.y + source_content.y1 + (source_content.y2 - source_content.y1) * priv->source_alignment;
  clutter_actor_get_preferred_size (CLUTTER_ACTOR (self), NULL, NULL, &nat_w, &nat_h);

  /* Keep it on screen, as far from the edge as the box is from its source */
  border = st_theme_node_get_length (node, "-arrow-border-width");
  arrow_base = st_theme_node_get_length (node, "-arrow-base");
  radius = st_theme_node_get_length (node, "-arrow-border-radius");
  margin = 4 * radius + border + arrow_base;
  gap = st_theme_node_get_length (node, "-boxpointer-gap");
  padding = st_theme_node_get_length (node, "-arrow-rise");

  switch (priv->arrow_side)
    {
    case ST_SIDE_TOP: res_y = bottom_right.y + gap; break;
    case ST_SIDE_BOTTOM: res_y = top_left.y - nat_h - gap; break;
    case ST_SIDE_LEFT: res_x = bottom_right.x + gap; break;
    case ST_SIDE_RIGHT: res_x = top_left.x - nat_w - gap; break;
    }

  /* Align along the pointing axis. An arrow too close to an edge to be
   * isosceles becomes right angled at the corner; one that would be acute
   * moves the box instead. */
  half_base = floorf (arrow_base / 2);
  half_border = border / 2;
  half_margin = margin / 2;
  x1 = half_border;
  y1 = half_border;
  x2 = nat_w - half_border;
  y2 = nat_h - half_border;

  switch (priv->arrow_side)
    {
    case ST_SIDE_TOP:
    case ST_SIDE_BOTTOM:
      if (clutter_actor_get_text_direction (CLUTTER_ACTOR (self)) == CLUTTER_TEXT_DIRECTION_RTL)
        alignment = 1.0 - alignment;

      res_x = center_x - (half_margin + (nat_w - margin) * alignment);
      res_x = MAX (res_x, priv->work_area.x + padding);
      res_x = MIN (res_x, priv->work_area.x + priv->work_area.width - (padding + nat_w));

      arrow_origin = center_x - res_x;
      if (arrow_origin <= x1 + radius + half_base)
        {
          if (arrow_origin > x1)
            res_x += arrow_origin - x1;
          arrow_origin = x1;
        }
      else if (arrow_origin >= x2 - (radius + half_base))
        {
          if (arrow_origin < x2)
            res_x -= x2 - arrow_origin;
          arrow_origin = x2;
        }
      break;

    case ST_SIDE_LEFT:
    case ST_SIDE_RIGHT:
      res_y = center_y - (half_margin + (nat_h - margin) * alignment);
      res_y = MAX (res_y, priv->work_area.y + padding);
      res_y = MIN (res_y, priv->work_area.y + priv->work_area.height - (padding + nat_h));

      arrow_origin = center_y - res_y;
      if (arrow_origin <= y1 + radius + half_base)
        {
          if (arrow_origin > y1)
            res_y += arrow_origin - y1;
          arrow_origin = y1;
        }
      else if (arrow_origin >= y2 - (radius + half_base))
        {
          if (arrow_origin < y2)
            res_y -= y2 - arrow_origin;
          arrow_origin = y2;
        }
      break;
    }

  shell_box_pointer_set_arrow_origin (self, arrow_origin);

  x = res_x;
  y = res_y;
  for (parent = clutter_actor_get_parent (CLUTTER_ACTOR (self)); parent; parent = clutter_actor_get_parent (parent))
    if (clutter_actor_transform_stage_point (parent, res_x, res_y, &x, &y))
      break;

  clutter_actor_box_set_origin (box, floorf (x), floorf (y));
}

/**
 * shell_box_pointer_set_source_actor:
 * @source: (nullable): the actor to point at
 * @alignment: where along the source's edge the box goes, 0 to 1
 */
void
shell_box_pointer_set_source_actor (ShellBoxPointer *self, ClutterActor *source, float alignment)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  g_set_weak_pointer (&priv->source_actor, source);
  priv->arrow_alignment = CLAMP (alignment, 0.0, 1.0);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

/**
 * shell_box_pointer_set_source_alignment:
 * @alignment: which point of the source the arrow points at, 0 to 1
 */
void
shell_box_pointer_set_source_alignment (ShellBoxPointer *self, float alignment)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  priv->source_alignment = CLAMP (alignment, 0.0, 1.0);
  if (priv->source_actor)
    clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

/**
 * shell_box_pointer_set_arrow_origin:
 * @origin: the middle of the arrow, from the left (arrow on top or bottom)
 *   or the top (arrow on the left or right)
 */
void
shell_box_pointer_set_arrow_origin (ShellBoxPointer *self, float origin)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  if (priv->arrow_origin == origin)
    return;
  priv->arrow_origin = origin;
  st_drawing_area_queue_repaint (priv->border);
}

/**
 * shell_box_pointer_set_arrow_actor:
 * @actor: (nullable): an actor the arrow points at (the box doesn't move)
 */
void
shell_box_pointer_set_arrow_actor (ShellBoxPointer *self, ClutterActor *actor)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  if (priv->arrow_actor == actor)
    return;
  g_set_weak_pointer (&priv->arrow_actor, actor);
  st_drawing_area_queue_repaint (priv->border);
}

StSide
shell_box_pointer_get_arrow_side (ShellBoxPointer *self)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  return priv->arrow_side;
}

/**
 * shell_box_pointer_set_arrow_side:
 * @side: the side the arrow is on (it may still flip to fit)
 */
void
shell_box_pointer_set_arrow_side (ShellBoxPointer *self, StSide side)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  priv->arrow_side = priv->user_arrow_side = side;
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ARROW_SIDE]);
  g_signal_emit (self, signals[ARROW_SIDE_CHANGED], 0);
}

/**
 * shell_box_pointer_get_bin:
 *
 * Returns: (transfer none): the container for the content
 */
StBin *
shell_box_pointer_get_bin (ShellBoxPointer *self)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  return priv->bin;
}

double
shell_box_pointer_get_padding (ShellBoxPointer *self, StSide side)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  return st_theme_node_get_padding (st_widget_get_theme_node (ST_WIDGET (priv->bin)), side);
}

float
shell_box_pointer_get_arrow_height (ShellBoxPointer *self)
{
  return theme_length (self, "-arrow-rise");
}

/* Object */

static gboolean
on_muted_key (ClutterAction *action, gpointer data)
{
  return CLUTTER_EVENT_STOP;
}

static void
on_mapped (ShellBoxPointer *self)
{
  set_unredirect_disabled (self, clutter_actor_is_mapped (CLUTTER_ACTOR (self)));
}

static void
shell_box_pointer_destroy (ClutterActor *actor)
{
  /* No notify::mapped during destroy */
  set_unredirect_disabled (SHELL_BOX_POINTER (actor), FALSE);

  if (CLUTTER_ACTOR_CLASS (shell_box_pointer_parent_class)->destroy)
    CLUTTER_ACTOR_CLASS (shell_box_pointer_parent_class)->destroy (actor);
}

static void
shell_box_pointer_dispose (GObject *object)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (SHELL_BOX_POINTER (object));

  g_clear_weak_pointer (&priv->source_actor);
  g_clear_weak_pointer (&priv->arrow_actor);

  G_OBJECT_CLASS (shell_box_pointer_parent_class)->dispose (object);
}

static void
shell_box_pointer_set_property (GObject *object, guint id, const GValue *value, GParamSpec *pspec)
{
  ShellBoxPointer *self = SHELL_BOX_POINTER (object);
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  switch (id)
    {
    case PROP_ARROW_SIDE:
      if (priv->bin)
        shell_box_pointer_set_arrow_side (self, g_value_get_enum (value));
      else
        priv->arrow_side = priv->user_arrow_side = g_value_get_enum (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
    }
}

static void
shell_box_pointer_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  ShellBoxPointer *self = SHELL_BOX_POINTER (object);
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);

  switch (id)
    {
    case PROP_ARROW_SIDE:
      g_value_set_enum (value, priv->arrow_side);
      break;
    case PROP_BIN:
      g_value_set_object (value, priv->bin);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
    }
}

static void
shell_box_pointer_class_init (ShellBoxPointerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->dispose = shell_box_pointer_dispose;
  object_class->set_property = shell_box_pointer_set_property;
  object_class->get_property = shell_box_pointer_get_property;
  actor_class->get_preferred_width = shell_box_pointer_get_preferred_width;
  actor_class->get_preferred_height = shell_box_pointer_get_preferred_height;
  actor_class->allocate = shell_box_pointer_allocate;
  actor_class->destroy = shell_box_pointer_destroy;

  props[PROP_ARROW_SIDE] = g_param_spec_enum ("arrow-side", NULL, NULL, ST_TYPE_SIDE, ST_SIDE_TOP,
                                              G_PARAM_READWRITE | G_PARAM_CONSTRUCT | G_PARAM_STATIC_STRINGS |
                                              G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_BIN] = g_param_spec_object ("bin", NULL, NULL, ST_TYPE_BIN,
                                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellBoxPointer::arrow-side-changed:
   *
   * The arrow moved to another side (set, or flipped to fit).
   */
  signals[ARROW_SIDE_CHANGED] = g_signal_new ("arrow-side-changed", G_TYPE_FROM_CLASS (klass),
                                              G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_box_pointer_init (ShellBoxPointer *self)
{
  ShellBoxPointerPrivate *priv = shell_box_pointer_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  priv->source_alignment = 0.5;
  clutter_actor_set_offscreen_redirect (actor, CLUTTER_OFFSCREEN_REDIRECT_ALWAYS);

  priv->bin = g_object_new (ST_TYPE_BIN, NULL);
  priv->border = g_object_new (ST_TYPE_DRAWING_AREA, NULL);
  g_signal_connect (priv->border, "repaint", G_CALLBACK (draw_border), self);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->border));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->bin));

  g_signal_connect (self, "notify::mapped", G_CALLBACK (on_mapped), NULL);

  /* While closing, keys and clicks go nowhere */
  priv->mute_keys = clutter_key_controller_new (NULL);
  g_signal_connect (priv->mute_keys, "key-press", G_CALLBACK (on_muted_key), NULL);
  clutter_actor_add_action_full (actor, "key-muting", CLUTTER_PHASE_CAPTURE, priv->mute_keys);

  priv->mute_input = clutter_click_gesture_new ();
  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (priv->mute_input), TRUE);
  clutter_actor_add_action_full (actor, "click-muting", CLUTTER_PHASE_CAPTURE, priv->mute_input);
}

/**
 * shell_box_pointer_new:
 * @arrow_side: the side the arrow is on
 *
 * Returns: (transfer none): a new box pointer
 */
ShellBoxPointer *
shell_box_pointer_new (StSide arrow_side)
{
  return g_object_new (SHELL_TYPE_BOX_POINTER, "arrow-side", arrow_side, NULL);
}
