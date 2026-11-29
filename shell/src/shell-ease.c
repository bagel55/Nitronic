/*
 * Animation helpers for C shell code, matching what JS actor.ease() and
 * ease_property() do: durations follow St.Settings (animations off → instant,
 * slow-down factor), unmapped actors jump to the end, unredirect is disabled
 * while animating, and a completion callback runs once, finished or not.
 *
 * Not exported to GObject introspection.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <meta/display.h>
#include <meta/compositor.h>
#include <st/st.h>

#include "shell-ease.h"
#include "shell-global.h"

guint
shell_ease_adjust_time (guint msecs)
{
  StSettings *settings = st_settings_get ();
  gboolean enabled;
  double factor;

  g_object_get (settings, "enable-animations", &enabled, "slow-down-factor", &factor, NULL);
  if (!enabled)
    return 0;
  return (guint) (msecs * factor);
}

/* "@effects.NAME.PROP" etc. → (object, property) */
static GObject *
property_target (ClutterActor *actor, const char *property, const char **prop_out)
{
  g_auto (GStrv) parts = NULL;

  *prop_out = property;
  if (property[0] != '@')
    return G_OBJECT (actor);

  parts = g_strsplit (property, ".", 3);
  if (g_strv_length (parts) < 2)
    return NULL;

  if (g_str_equal (parts[0], "@layout"))
    {
      *prop_out = property + strlen ("@layout.");
      return G_OBJECT (clutter_actor_get_layout_manager (actor));
    }
  if (g_str_equal (parts[0], "@content"))
    {
      *prop_out = property + strlen ("@content.");
      return G_OBJECT (clutter_actor_get_content (actor));
    }
  if (g_strv_length (parts) < 3)
    return NULL;
  *prop_out = strrchr (property, '.') + 1;
  if (g_str_equal (parts[0], "@effects"))
    return G_OBJECT (clutter_actor_get_effect (actor, parts[1]));
  if (g_str_equal (parts[0], "@actions"))
    return G_OBJECT (clutter_actor_get_action (actor, parts[1]));
  if (g_str_equal (parts[0], "@constraints"))
    return G_OBJECT (clutter_actor_get_constraint (actor, parts[1]));
  return NULL;
}

typedef struct
{
  ClutterActor *actor;
  ClutterTransition *transition;
  ShellEaseDone done;
  gpointer user_data;
  gulong stopped_id, removed_id, destroy_id;
  gboolean prepared;
} EaseData;

static void
ease_complete (EaseData *d, gboolean finished)
{
  ClutterActor *actor = d->actor;

  g_clear_signal_handler (&d->stopped_id, d->transition);
  g_clear_signal_handler (&d->removed_id, actor);
  g_clear_signal_handler (&d->destroy_id, actor);

  if (d->prepared)
    {
      ShellGlobal *global = shell_global_get ();
      meta_compositor_enable_unredirect (meta_display_get_compositor (shell_global_get_display (global)));
      shell_global_end_work (global);
    }

  if (d->done)
    d->done (actor, finished, d->user_data);

  g_object_unref (d->transition);
  g_free (d);
}

static void
on_stopped (ClutterTransition *t, gboolean finished, EaseData *d)
{
  ease_complete (d, finished);
}

static void
on_transition_removed (ClutterActor *actor, ClutterTransition *t, gboolean finished, EaseData *d)
{
  if (t == d->transition)
    ease_complete (d, FALSE);
}

static void
on_destroy (ClutterActor *actor, EaseData *d)
{
  ease_complete (d, FALSE);
}

/* As shell_ease_property, after delay ms; required: runs even with
 * animations turned off (JS animationRequired), e.g. locate pointer */
void
shell_ease_property_full (ClutterActor         *actor,
                          const char           *property,
                          const GValue         *to,
                          guint                 msecs,
                          guint                 delay,
                          gboolean              required,
                          ClutterAnimationMode  mode,
                          ShellEaseDone         done,
                          gpointer              user_data)
{
  const char *prop;
  GObject *target = property_target (actor, property, &prop);
  g_auto (GValue) from = G_VALUE_INIT;
  ClutterTransition *t;
  ClutterInterval *interval;
  EaseData *d;
  guint duration;

  g_return_if_fail (target != NULL);

  clutter_actor_remove_transition (actor, property);

  if (!clutter_actor_is_mapped (actor))
    duration = 0;
  else if (required)
    {
      double factor;

      g_object_get (st_settings_get (), "slow-down-factor", &factor, NULL);
      duration = (guint) (msecs * factor);
      delay = (guint) (delay * factor);
    }
  else
    {
      duration = shell_ease_adjust_time (msecs);
      delay = duration ? shell_ease_adjust_time (delay) : 0;
    }
  if (duration == 0)
    {
      g_object_set_property (target, prop, to);
      if (done)
        done (actor, TRUE, user_data);
      return;
    }

  g_value_init (&from, G_VALUE_TYPE (to));
  g_object_get_property (target, prop, &from);

  interval = clutter_interval_new_with_values (G_VALUE_TYPE (to), &from, to);
  t = clutter_property_transition_new (property);
  clutter_transition_set_interval (t, interval);
  clutter_transition_set_remove_on_complete (t, TRUE);
  clutter_timeline_set_duration (CLUTTER_TIMELINE (t), duration);
  clutter_timeline_set_delay (CLUTTER_TIMELINE (t), delay);
  clutter_timeline_set_progress_mode (CLUTTER_TIMELINE (t), mode);

  d = g_new0 (EaseData, 1);
  d->actor = actor;
  d->transition = t;
  d->done = done;
  d->user_data = user_data;

  {
    ShellGlobal *global = shell_global_get ();
    meta_compositor_disable_unredirect (meta_display_get_compositor (shell_global_get_display (global)));
    shell_global_begin_work (global);
    d->prepared = TRUE;
  }

  d->stopped_id = g_signal_connect (t, "stopped", G_CALLBACK (on_stopped), d);
  d->removed_id = g_signal_connect (actor, "transition-removed", G_CALLBACK (on_transition_removed), d);
  d->destroy_id = g_signal_connect (actor, "destroy", G_CALLBACK (on_destroy), d);

  /* "stopped" fires before the transition is removed, so on_stopped runs first */
  clutter_actor_add_transition (actor, property, t);
}

void
shell_ease_property (ClutterActor         *actor,
                     const char           *property,
                     const GValue         *to,
                     guint                 msecs,
                     ClutterAnimationMode  mode,
                     ShellEaseDone         done,
                     gpointer              user_data)
{
  shell_ease_property_full (actor, property, to, msecs, 0, FALSE, mode, done, user_data);
}

void
shell_ease_float (ClutterActor         *actor,
                  const char           *property,
                  float                 to,
                  guint                 msecs,
                  ClutterAnimationMode  mode,
                  ShellEaseDone         done,
                  gpointer              user_data)
{
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, to);
  shell_ease_property (actor, property, &v, msecs, mode, done, user_data);
}

void
shell_ease_opacity (ClutterActor         *actor,
                    guint8                to,
                    guint                 msecs,
                    ClutterAnimationMode  mode,
                    ShellEaseDone         done,
                    gpointer              user_data)
{
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, G_TYPE_UINT);
  g_value_set_uint (&v, to);
  shell_ease_property (actor, "opacity", &v, msecs, mode, done, user_data);
}

/* Wiggle: shake an actor sideways (wrong password) */

static void wiggle_step (ClutterActor *actor, gboolean finished, gpointer data);

static void
wiggle_step_stopped (ClutterTimeline *timeline, gboolean finished, ClutterActor *actor)
{
  wiggle_step (actor, finished, GINT_TO_POINTER (2));
}

#define WIGGLE_OFFSET 6
#define WIGGLE_DURATION 65
#define N_WIGGLES 3

static void
wiggle_step (ClutterActor *actor, gboolean finished, gpointer data)
{
  int step = GPOINTER_TO_INT (data);
  g_auto (GValue) v = G_VALUE_INIT;

  if (!finished)
    return;
  g_value_init (&v, G_TYPE_FLOAT);

  if (step == 1)
    {
      /* Back and forth, auto-reversing; one shake is two legs */
      ClutterTransition *t = clutter_property_transition_new ("translation-x");
      clutter_transition_set_from (t, G_TYPE_FLOAT, (float) -WIGGLE_OFFSET);
      clutter_transition_set_to (t, G_TYPE_FLOAT, (float) WIGGLE_OFFSET);
      clutter_transition_set_remove_on_complete (t, TRUE);
      clutter_timeline_set_duration (CLUTTER_TIMELINE (t), WIGGLE_DURATION);
      clutter_timeline_set_repeat_count (CLUTTER_TIMELINE (t), N_WIGGLES);
      clutter_timeline_set_auto_reverse (CLUTTER_TIMELINE (t), TRUE);
      clutter_timeline_set_progress_mode (CLUTTER_TIMELINE (t), CLUTTER_LINEAR);
      g_signal_connect_object (t, "stopped", G_CALLBACK (wiggle_step_stopped), actor, 0);
      clutter_actor_remove_transition (actor, "translation-x");
      clutter_actor_add_transition (actor, "translation-x", t);
      g_object_unref (t);
    }
  else if (step == 2)
    {
      g_value_set_float (&v, 0);
      shell_ease_property (actor, "translation-x", &v, WIGGLE_DURATION, CLUTTER_EASE_IN_QUAD, NULL, NULL);
    }
}

void
shell_ease_wiggle (ClutterActor *actor)
{
  g_auto (GValue) v = G_VALUE_INIT;

  if (shell_ease_adjust_time (WIGGLE_DURATION) == 0)
    return;
  clutter_actor_set_translation (actor, 0, 0, 0);
  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, -WIGGLE_OFFSET);
  shell_ease_property (actor, "translation-x", &v, WIGGLE_DURATION, CLUTTER_EASE_OUT_QUAD,
                       wiggle_step, GINT_TO_POINTER (1));
}
