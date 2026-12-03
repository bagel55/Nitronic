/*
 * Three concentric ripples expanding from a point and fading: the hot corner
 * (anchored at the corner) and locate pointer (centred on the pointer).
 * Replaces js/ui/ripples.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>
#include <st/st.h>

#include "shell-ease.h"
#include "shell-ripples.h"

#define N_RIPPLES 3

struct _ShellRipples
{
  GObject parent_instance;

  float px, py;              /* anchor, as a fraction of the ripple's size */
  float x, y;
  gboolean animation_required;
  ClutterActor *parent;
  ClutterActor *ripples[N_RIPPLES];
};

G_DEFINE_FINAL_TYPE (ShellRipples, shell_ripples, G_TYPE_OBJECT)

static void
on_scaled (ClutterActor *ripple, gboolean finished, gpointer data)
{
  /* A new ripple restarting the animation cuts this one short */
  if (finished)
    clutter_actor_hide (ripple);
}

/* A ripple moves outwards linearly, but fades on a curve so it stays visible
 * through the middle of the animation */
static void
anim_ripple (ShellRipples *self, ClutterActor *ripple, guint delay, guint duration,
             float start_scale, float start_opacity, float final_scale)
{
  g_auto (GValue) v = G_VALUE_INIT;

  clutter_actor_set_position (ripple, self->x, self->y);
  clutter_actor_show (ripple);
  clutter_actor_set_opacity (ripple, (guint8) (255 * sqrtf (start_opacity)));
  clutter_actor_set_scale (ripple, start_scale, start_scale);
  clutter_actor_set_translation (ripple,
                                 -self->px * clutter_actor_get_width (ripple),
                                 -self->py * clutter_actor_get_height (ripple), 0);

  g_value_init (&v, G_TYPE_UINT);
  g_value_set_uint (&v, 0);
  shell_ease_property_full (ripple, "opacity", &v, duration, delay, self->animation_required,
                            CLUTTER_EASE_IN_QUAD, NULL, NULL);
  g_value_unset (&v);

  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, final_scale);
  shell_ease_property_full (ripple, "scale-y", &v, duration, delay, self->animation_required,
                            CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_property_full (ripple, "scale-x", &v, duration, delay, self->animation_required,
                            CLUTTER_EASE_OUT_QUAD, on_scaled, NULL);
}

void
shell_ripples_add_to (ShellRipples *self, ClutterActor *parent)
{
  g_return_if_fail (self->parent == NULL);

  self->parent = parent;
  for (int i = 0; i < N_RIPPLES; i++)
    clutter_actor_add_child (parent, self->ripples[i]);
}

void
shell_ripples_play_animation (ShellRipples *self, float x, float y)
{
  g_return_if_fail (self->parent != NULL);

  self->x = x;
  self->y = y;

  clutter_actor_set_child_above_sibling (self->parent, self->ripples[0], NULL);
  clutter_actor_set_child_above_sibling (self->parent, self->ripples[1], self->ripples[0]);
  clutter_actor_set_child_above_sibling (self->parent, self->ripples[2], self->ripples[1]);

  /* found by trial and error:   delay  time  scale opacity => scale */
  anim_ripple (self, self->ripples[0],   0,  830,  0.25, 1.0,     1.5);
  anim_ripple (self, self->ripples[1],  50, 1000,  0.0,  0.7,     1.25);
  anim_ripple (self, self->ripples[2], 350, 1000,  0.0,  0.3,     1);
}

/**
 * shell_ripples_destroy:
 *
 * Removes the ripples from the stage.
 */
void
shell_ripples_destroy (ShellRipples *self)
{
  for (int i = 0; i < N_RIPPLES; i++)
    if (self->ripples[i])
      {
        clutter_actor_destroy (self->ripples[i]);
        g_clear_object (&self->ripples[i]);
      }
  self->parent = NULL;
}

static void
shell_ripples_dispose (GObject *object)
{
  shell_ripples_destroy (SHELL_RIPPLES (object));

  G_OBJECT_CLASS (shell_ripples_parent_class)->dispose (object);
}

static void
shell_ripples_class_init (ShellRipplesClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_ripples_dispose;
}

static void
shell_ripples_init (ShellRipples *self)
{
}

/**
 * shell_ripples_new:
 * @px: horizontal anchor, 0 (left) to 1 (right) of the ripple
 * @py: vertical anchor
 * @style_class: the ripples' style class
 * @animation_required: animate even when animations are turned off
 *
 * Returns: (transfer full): the ripples, not yet on the stage
 */
ShellRipples *
shell_ripples_new (float px, float py, const char *style_class, gboolean animation_required)
{
  ShellRipples *self = g_object_new (SHELL_TYPE_RIPPLES, NULL);

  self->px = px;
  self->py = py;
  self->animation_required = animation_required;

  for (int i = 0; i < N_RIPPLES; i++)
    {
      self->ripples[i] = g_object_ref_sink (g_object_new (ST_TYPE_BOX_LAYOUT,
                                                          "style-class", style_class,
                                                          "opacity", 0,
                                                          "can-focus", FALSE,
                                                          "reactive", FALSE,
                                                          "visible", FALSE,
                                                          NULL));
      clutter_actor_set_pivot_point (self->ripples[i], px, py);
    }

  return self;
}
