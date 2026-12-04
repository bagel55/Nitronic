/*
 * Copyright (C) 2026 Nitronic contributors
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 */

/**
 * MetaBackdropEffect:
 *
 * Blurs what is behind an actor, then paints the actor on top.
 *
 * Unlike a blur of the actor itself, this samples the stage as painted so
 * far, so windows moving behind a translucent shell surface (a menu, the
 * panel, a dialog) show through blurred. It uses the same blur and the same
 * redraw-clip expansion as client background blur (ext-background-effect),
 * so partial redraws never sample stale pixels, including the actor's own
 * last frame. It also keeps the last blur it drew whole: a change in the
 * actor's own content alone (a clock's tick) redraws only that change over
 * the kept blur, as nothing beneath has changed.
 *
 * The blurred area is the actor's allocation, inset by a margin and with
 * rounded corners, matching a widget's visible box.
 */

#include "config.h"

#include "meta/meta-backdrop-effect.h"

#include <math.h>

#include "backends/meta-stage-private.h"
#include "clutter/clutter-actor-meta-private.h"
#include "clutter/clutter-mutter.h"
#include "compositor/meta-background-effect.h"

struct _MetaBackdropEffect
{
  ClutterEffect parent_instance;

  ClutterActor *actor;

  float radius;
  float brightness;
  float saturation;
  float noise;
  float corner_radius;
  float margin[4]; /* top, right, bottom, left */

  MtkRegion *region;
  int region_width;
  int region_height;
  gboolean region_dirty;

  MetaBackgroundBlur *tracker;
  float tracker_radius;

  gulong mapped_id;
};

enum
{
  PROP_0,
  PROP_RADIUS,
  PROP_BRIGHTNESS,
  PROP_SATURATION,
  PROP_NOISE,
  PROP_CORNER_RADIUS,
  N_PROPS
};

static GParamSpec *props[N_PROPS] = { NULL, };

G_DEFINE_FINAL_TYPE (MetaBackdropEffect, meta_backdrop_effect,
                     CLUTTER_TYPE_EFFECT)

static void
clear_tracker (MetaBackdropEffect *self)
{
  g_clear_pointer (&self->tracker, meta_background_blur_destroy);
}

static void
invalidate (MetaBackdropEffect *self)
{
  self->region_dirty = TRUE;
  clear_tracker (self);

  if (self->actor)
    clutter_actor_queue_redraw (self->actor);
}

static void
add_row (MtkRegion *region,
         int        x,
         int        y,
         int        width,
         int        height)
{
  MtkRectangle rect = { x, y, width, height };

  if (width > 0 && height > 0)
    mtk_region_union_rectangle (region, &rect);
}

/* A rounded rectangle as rows of pixels; the widget paints its own
 * anti-aliased border over the edge.
 */
static MtkRegion *
build_region (MetaBackdropEffect *self,
              int                 width,
              int                 height)
{
  MtkRegion *region = mtk_region_create ();
  int x = (int) roundf (self->margin[3]);
  int y = (int) roundf (self->margin[0]);
  int w = width - x - (int) roundf (self->margin[1]);
  int h = height - y - (int) roundf (self->margin[2]);
  int r;

  if (w <= 0 || h <= 0)
    return region;

  r = (int) ceilf (MIN (self->corner_radius, MIN (w, h) / 2.0f));
  if (r <= 0)
    {
      add_row (region, x, y, w, h);
      return region;
    }

  add_row (region, x, y + r, w, h - 2 * r);

  for (int i = 0; i < r; i++)
    {
      float dy = r - i - 0.5f;
      int inset = (int) roundf (r - sqrtf (MAX (0.0f, r * r - dy * dy)));

      add_row (region, x + inset, y + i, w - 2 * inset, 1);
      add_row (region, x + inset, y + h - 1 - i, w - 2 * inset, 1);
    }

  return region;
}

static void
ensure_region (MetaBackdropEffect *self,
               int                 width,
               int                 height)
{
  if (!self->region_dirty && self->region &&
      self->region_width == width && self->region_height == height)
    return;

  g_clear_pointer (&self->region, mtk_region_unref);
  self->region = build_region (self, width, height);
  self->region_width = width;
  self->region_height = height;
  self->region_dirty = FALSE;
  clear_tracker (self);
}

static void
ensure_tracker (MetaBackdropEffect *self)
{
  ClutterActor *stage;

  if (self->tracker && self->tracker_radius == self->radius)
    return;

  clear_tracker (self);

  stage = clutter_actor_get_stage (self->actor);
  if (!stage || !META_IS_STAGE (stage) || mtk_region_is_empty (self->region))
    return;

  self->tracker = meta_background_blur_new (self->actor,
                                            self->region,
                                            self->radius);
  self->tracker_radius = self->radius;
  /* What changes over a backdrop is mostly its own content (a panel's
   * clock and indicators): that redraws only itself over the kept blur */
  if (self->tracker)
    meta_background_blur_keep_result (self->tracker);
}

static void
on_mapped_changed (ClutterActor       *actor,
                   GParamSpec         *pspec,
                   MetaBackdropEffect *self)
{
  if (!clutter_actor_is_mapped (actor))
    clear_tracker (self);
}

static void
meta_backdrop_effect_paint_node (ClutterEffect           *effect,
                                 ClutterPaintNode        *node,
                                 ClutterPaintContext     *paint_context,
                                 ClutterEffectPaintFlags  flags)
{
  MetaBackdropEffect *self = META_BACKDROP_EFFECT (effect);
  g_autoptr (ClutterPaintNode) actor_node = NULL;
  float width, height;
  uint8_t opacity;

  clutter_actor_get_size (self->actor, &width, &height);
  opacity = clutter_actor_get_paint_opacity (self->actor);

  if (width >= 1.0f && height >= 1.0f && opacity > 0 &&
      self->radius > 0.0f &&
      !clutter_actor_is_in_clone_paint (self->actor))
    {
      int content_width = (int) ceilf (width);
      int content_height = (int) ceilf (height);
      ClutterActorBox content_box = { 0, 0, content_width, content_height };

      ensure_region (self, content_width, content_height);
      ensure_tracker (self);

      meta_background_effect_paint_blur_region (node,
                                                self->actor,
                                                paint_context,
                                                &content_box,
                                                content_width,
                                                content_height,
                                                self->region,
                                                NULL,
                                                self->radius,
                                                self->saturation,
                                                self->noise,
                                                opacity,
                                                self->tracker);

      if (self->brightness < 1.0f)
        {
          g_autoptr (ClutterPaintNode) shade = NULL;
          CoglColor color;
          float alpha = (1.0f - MAX (self->brightness, 0.0f)) * opacity / 255.0f;
          int n_rects = mtk_region_num_rectangles (self->region);

          cogl_color_init_from_4f (&color, 0.0f, 0.0f, 0.0f, alpha);
          shade = clutter_color_node_new (&color);
          clutter_paint_node_set_static_name (shade, "MetaBackdropEffect (shade)");

          for (int i = 0; i < n_rects; i++)
            {
              MtkRectangle rect = mtk_region_get_rectangle (self->region, i);

              clutter_paint_node_add_rectangle (shade,
                                                &(ClutterActorBox) {
                                                  rect.x, rect.y,
                                                  rect.x + rect.width,
                                                  rect.y + rect.height,
                                                });
            }

          clutter_paint_node_add_child (node, shade);
        }
    }

  actor_node = clutter_actor_node_new (self->actor, -1);
  clutter_paint_node_add_child (node, actor_node);
}

static void
meta_backdrop_effect_set_actor (ClutterActorMeta *meta,
                                ClutterActor     *actor)
{
  MetaBackdropEffect *self = META_BACKDROP_EFFECT (meta);

  clear_tracker (self);
  if (self->actor)
    g_clear_signal_handler (&self->mapped_id, self->actor);

  CLUTTER_ACTOR_META_CLASS (meta_backdrop_effect_parent_class)->set_actor (meta, actor);

  self->actor = clutter_actor_meta_get_actor (meta);
  self->region_dirty = TRUE;

  if (self->actor)
    self->mapped_id = g_signal_connect (self->actor, "notify::mapped",
                                        G_CALLBACK (on_mapped_changed), self);
}

static void
meta_backdrop_effect_set_enabled (ClutterActorMeta *meta,
                                  gboolean          enabled)
{
  MetaBackdropEffect *self = META_BACKDROP_EFFECT (meta);

  if (!enabled)
    clear_tracker (self);

  CLUTTER_ACTOR_META_CLASS (meta_backdrop_effect_parent_class)->set_enabled (meta, enabled);
}

static void
meta_backdrop_effect_dispose (GObject *object)
{
  MetaBackdropEffect *self = META_BACKDROP_EFFECT (object);

  clear_tracker (self);
  if (self->actor)
    g_clear_signal_handler (&self->mapped_id, self->actor);
  g_clear_pointer (&self->region, mtk_region_unref);

  G_OBJECT_CLASS (meta_backdrop_effect_parent_class)->dispose (object);
}

static void
meta_backdrop_effect_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  MetaBackdropEffect *self = META_BACKDROP_EFFECT (object);

  switch (prop_id)
    {
    case PROP_RADIUS:
      g_value_set_float (value, self->radius);
      break;
    case PROP_BRIGHTNESS:
      g_value_set_float (value, self->brightness);
      break;
    case PROP_SATURATION:
      g_value_set_float (value, self->saturation);
      break;
    case PROP_NOISE:
      g_value_set_float (value, self->noise);
      break;
    case PROP_CORNER_RADIUS:
      g_value_set_float (value, self->corner_radius);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_backdrop_effect_set_property (GObject      *object,
                                   guint         prop_id,
                                   const GValue *value,
                                   GParamSpec   *pspec)
{
  MetaBackdropEffect *self = META_BACKDROP_EFFECT (object);

  switch (prop_id)
    {
    case PROP_RADIUS:
      meta_backdrop_effect_set_radius (self, g_value_get_float (value));
      break;
    case PROP_BRIGHTNESS:
      meta_backdrop_effect_set_brightness (self, g_value_get_float (value));
      break;
    case PROP_SATURATION:
      meta_backdrop_effect_set_saturation (self, g_value_get_float (value));
      break;
    case PROP_NOISE:
      meta_backdrop_effect_set_noise (self, g_value_get_float (value));
      break;
    case PROP_CORNER_RADIUS:
      meta_backdrop_effect_set_corner_radius (self, g_value_get_float (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_backdrop_effect_class_init (MetaBackdropEffectClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorMetaClass *meta_class = CLUTTER_ACTOR_META_CLASS (klass);
  ClutterEffectClass *effect_class = CLUTTER_EFFECT_CLASS (klass);

  object_class->dispose = meta_backdrop_effect_dispose;
  object_class->get_property = meta_backdrop_effect_get_property;
  object_class->set_property = meta_backdrop_effect_set_property;

  meta_class->set_actor = meta_backdrop_effect_set_actor;
  meta_class->set_enabled = meta_backdrop_effect_set_enabled;

  effect_class->paint_node = meta_backdrop_effect_paint_node;

  props[PROP_RADIUS] =
    g_param_spec_float ("radius", NULL, NULL,
                        0.0f, 500.0f, 24.0f,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                        G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_BRIGHTNESS] =
    g_param_spec_float ("brightness", NULL, NULL,
                        0.0f, 1.0f, 1.0f,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                        G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_SATURATION] =
    g_param_spec_float ("saturation", NULL, NULL,
                        0.0f, 4.0f, 1.25f,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                        G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_NOISE] =
    g_param_spec_float ("noise", NULL, NULL,
                        0.0f, 1.0f, 0.015f,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                        G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_CORNER_RADIUS] =
    g_param_spec_float ("corner-radius", NULL, NULL,
                        0.0f, 1000.0f, 0.0f,
                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                        G_PARAM_EXPLICIT_NOTIFY);

  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
meta_backdrop_effect_init (MetaBackdropEffect *self)
{
  self->radius = 24.0f;
  self->brightness = 1.0f;
  self->saturation = 1.25f;
  self->noise = 0.015f;
  self->region_dirty = TRUE;

  /* Run outside an offscreen redirect (which has internal high priority),
   * where the stage behind the actor is, not an empty offscreen.
   */
  _clutter_actor_meta_set_priority (CLUTTER_ACTOR_META (self),
                                    CLUTTER_ACTOR_META_PRIORITY_INTERNAL_HIGH + 1);
}

/**
 * meta_backdrop_effect_new:
 *
 * Returns: (transfer full): a new #MetaBackdropEffect
 */
ClutterEffect *
meta_backdrop_effect_new (void)
{
  return g_object_new (META_TYPE_BACKDROP_EFFECT, NULL);
}

#define DEFINE_FLOAT_PROP(name, field, PROP, after) \
void \
meta_backdrop_effect_set_##name (MetaBackdropEffect *self, \
                                 float               value) \
{ \
  g_return_if_fail (META_IS_BACKDROP_EFFECT (self)); \
  if (self->field == value) \
    return; \
  self->field = value; \
  after; \
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP]); \
} \
float \
meta_backdrop_effect_get_##name (MetaBackdropEffect *self) \
{ \
  g_return_val_if_fail (META_IS_BACKDROP_EFFECT (self), 0.0f); \
  return self->field; \
}

#define QUEUE_REDRAW if (self->actor) clutter_actor_queue_redraw (self->actor)

DEFINE_FLOAT_PROP (radius, radius, PROP_RADIUS, invalidate (self))
DEFINE_FLOAT_PROP (brightness, brightness, PROP_BRIGHTNESS, QUEUE_REDRAW)
DEFINE_FLOAT_PROP (saturation, saturation, PROP_SATURATION, QUEUE_REDRAW)
DEFINE_FLOAT_PROP (noise, noise, PROP_NOISE, QUEUE_REDRAW)
DEFINE_FLOAT_PROP (corner_radius, corner_radius, PROP_CORNER_RADIUS, invalidate (self))

/**
 * meta_backdrop_effect_set_margin:
 * @self: a #MetaBackdropEffect
 * @top: inset from the top edge
 * @right: inset from the right edge
 * @bottom: inset from the bottom edge
 * @left: inset from the left edge
 *
 * Insets the blurred area inside the actor's allocation.
 */
void
meta_backdrop_effect_set_margin (MetaBackdropEffect *self,
                                 float               top,
                                 float               right,
                                 float               bottom,
                                 float               left)
{
  g_return_if_fail (META_IS_BACKDROP_EFFECT (self));

  if (self->margin[0] == top && self->margin[1] == right &&
      self->margin[2] == bottom && self->margin[3] == left)
    return;

  self->margin[0] = top;
  self->margin[1] = right;
  self->margin[2] = bottom;
  self->margin[3] = left;
  invalidate (self);
}
