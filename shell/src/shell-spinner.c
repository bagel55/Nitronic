/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A busy spinner; with animate it fades in after a second (so quick work
 * shows nothing) and fades out when stopped. Replaces js/ui/animation.js.
 */

#include "config.h"

#include "shell-ease.h"
#include "shell-spinner.h"

#define SPINNER_ANIMATION_TIME 300
#define SPINNER_ANIMATION_DELAY 1000

struct _ShellSpinner
{
  StWidget parent_instance;

  int size;
  gboolean animate;
  gboolean hide_on_stop;
};

G_DEFINE_FINAL_TYPE (ShellSpinner, shell_spinner, ST_TYPE_WIDGET)

static gboolean
is_playing (ShellSpinner *self)
{
  return clutter_actor_is_visible (CLUTTER_ACTOR (self)) &&
         clutter_actor_get_content (CLUTTER_ACTOR (self)) != NULL;
}

void
shell_spinner_play (ShellSpinner *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  g_autoptr (ClutterContent) content = NULL;
  g_auto (GValue) v = G_VALUE_INIT;

  if (is_playing (self))
    return;

  clutter_actor_remove_all_transitions (actor);
  content = st_spinner_content_new ();
  clutter_actor_set_content (actor, content);
  clutter_actor_show (actor);

  if (self->animate)
    {
      g_value_init (&v, G_TYPE_UINT);
      g_value_set_uint (&v, 255);
      shell_ease_property_full (actor, "opacity", &v, SPINNER_ANIMATION_TIME, SPINNER_ANIMATION_DELAY,
                                FALSE, CLUTTER_LINEAR, NULL, NULL);
    }
  else
    {
      clutter_actor_set_opacity (actor, 255);
    }
}

static void
finish_stop (ShellSpinner *self)
{
  clutter_actor_set_content (CLUTTER_ACTOR (self), NULL);
  if (self->hide_on_stop)
    clutter_actor_hide (CLUTTER_ACTOR (self));
}

static void
on_faded (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (finished)
    finish_stop (SHELL_SPINNER (actor));
}

void
shell_spinner_stop (ShellSpinner *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (!is_playing (self))
    return;

  clutter_actor_remove_all_transitions (actor);
  if (self->animate)
    {
      shell_ease_opacity (actor, 0, SPINNER_ANIMATION_TIME, CLUTTER_LINEAR, on_faded, NULL);
    }
  else
    {
      clutter_actor_set_opacity (actor, 0);
      finish_stop (self);
    }
}

static void
shell_spinner_map (ClutterActor *actor)
{
  ShellSpinner *self = SHELL_SPINNER (actor);
  StThemeContext *context = st_theme_context_get_for_stage (CLUTTER_STAGE (clutter_actor_get_stage (actor)));
  int scale = st_theme_context_get_scale_factor (context);

  clutter_actor_set_size (actor, self->size * scale, self->size * scale);
  CLUTTER_ACTOR_CLASS (shell_spinner_parent_class)->map (actor);
}

static void
shell_spinner_class_init (ShellSpinnerClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->map = shell_spinner_map;
}

static void
shell_spinner_init (ShellSpinner *self)
{
  clutter_actor_set_opacity (CLUTTER_ACTOR (self), 0);
}

/**
 * shell_spinner_new:
 * @size: size in logical pixels
 * @animate: fade in (after a delay) and out
 * @hide_on_stop: hidden while not spinning
 *
 * Returns: a new spinner, stopped
 */
ShellSpinner *
shell_spinner_new (int size, gboolean animate, gboolean hide_on_stop)
{
  ShellSpinner *self = g_object_new (SHELL_TYPE_SPINNER, NULL);

  self->size = size;
  self->animate = animate;
  self->hide_on_stop = hide_on_stop;
  shell_actor_set_visible (CLUTTER_ACTOR (self), !hide_on_stop);
  return self;
}
