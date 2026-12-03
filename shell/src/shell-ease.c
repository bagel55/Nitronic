/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Animation helpers, matching what GNOME's actor.ease() and ease_property()
 * did: durations follow St.Settings (animations off → instant,
 * slow-down factor), unmapped actors jump to the end, unredirect is disabled
 * while animating, and a completion callback runs once, finished or not.
 * Replaces actor.ease () and ease_property () in js/ui/environment.js.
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

gboolean
shell_ease_use_motion (void)
{
  return st_settings_get_reduced_motion (st_settings_get ()) != ST_REDUCED_MOTION_REDUCE;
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

static gboolean
release_in_idle (gpointer actor)
{
  /* The source's destroy notify drops the ref */
  return G_SOURCE_REMOVE;
}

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
      meta_compositor_enable_unredirect (shell_global_get_compositor (global));
      shell_global_end_work (global);
    }

  g_object_set_data (G_OBJECT (d->transition), "shell-ease-data", NULL);

  /* Clutter calls this from inside its transitions table; a callback that
   * destroys the actor must not finalize it before Clutter is done */
  if (d->done)
    {
      g_object_ref (actor);
      d->done (actor, finished, d->user_data);
      g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, release_in_idle, actor, g_object_unref),
                               "[nitronic-shell] ease release actor");
    }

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

static gboolean
destroy_in_idle (gpointer actor)
{
  clutter_actor_destroy (actor);
  return G_SOURCE_REMOVE;
}

void
shell_ease_destroy_actor (ClutterActor *actor,
                          gboolean      finished,
                          gpointer      user_data)
{
  if (finished)
    clutter_actor_destroy (actor);
  else
    g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, destroy_in_idle, g_object_ref (actor), g_object_unref),
                             "[nitronic-shell] ease destroy actor");
}

void
shell_ease_hide_actor (ClutterActor *actor,
                       gboolean      finished,
                       gpointer      user_data)
{
  if (finished)
    clutter_actor_hide (actor);
}

static void
set_flag (gboolean *flag)
{
  *flag = TRUE;
}

/* Removes the running transition on @property. Its done callback runs only
 * after Clutter has finished removing it: a callback that destroys the actor
 * from inside clutter_actor_remove_transition () frees the transitions table
 * Clutter is still working on. Returns FALSE if the callback destroyed the
 * actor, so the caller must not touch it. */
static gboolean
replace_transition (ClutterActor *actor,
                    const char   *property)
{
  ClutterTransition *old = clutter_actor_get_transition (actor, property);
  EaseData *old_d = old ? g_object_get_data (G_OBJECT (old), "shell-ease-data") : NULL;
  g_autoptr (ClutterActor) hold = NULL;
  gboolean destroyed = FALSE;
  gulong id;

  if (old_d)
    {
      g_clear_signal_handler (&old_d->stopped_id, old_d->transition);
      g_clear_signal_handler (&old_d->removed_id, actor);
      g_clear_signal_handler (&old_d->destroy_id, actor);
    }

  clutter_actor_remove_transition (actor, property);

  if (!old_d)
    return TRUE;

  hold = g_object_ref (actor);
  id = g_signal_connect_swapped (actor, "destroy", G_CALLBACK (set_flag), &destroyed);
  ease_complete (old_d, FALSE);
  if (destroyed)
    return FALSE;
  g_signal_handler_disconnect (actor, id);

  /* The callback may have started a new ease on the same property */
  if (clutter_actor_get_transition (actor, property))
    return replace_transition (actor, property);
  return TRUE;
}

/* As shell_ease_property, after delay ms; required: runs even with
 * animations turned off (GNOME's animationRequired), e.g. locate pointer */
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

  if (!replace_transition (actor, property))
    {
      /* The replaced ease's callback destroyed the actor: finish this one
       * at once, as for an unmapped actor, so its callback still runs */
      if (done)
        done (actor, TRUE, user_data);
      return;
    }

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
    meta_compositor_disable_unredirect (shell_global_get_compositor (global));
    shell_global_begin_work (global);
    d->prepared = TRUE;
  }

  g_object_set_data (G_OBJECT (t), "shell-ease-data", d);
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

typedef struct
{
  ShellEaseDone done;
  gpointer user_data;
} WiggleDone;

static void
wiggle_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  WiggleDone *wd = data;

  wd->done (actor, finished, wd->user_data);
  g_free (wd);
}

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
    {
      WiggleDone *wd = g_object_steal_data (G_OBJECT (actor), "shell-wiggle-done");

      if (wd)
        wiggle_done (actor, FALSE, wd);
      return;
    }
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
      WiggleDone *wd = g_object_steal_data (G_OBJECT (actor), "shell-wiggle-done");

      g_value_set_float (&v, 0);
      shell_ease_property (actor, "translation-x", &v, WIGGLE_DURATION, CLUTTER_EASE_IN_QUAD,
                           wd ? wiggle_done : NULL, wd);
    }
}

/**
 * shell_ease_wiggle_full:
 * @actor: the actor
 * @done: (scope async): called when the wiggle is over (at once without animations)
 * @user_data: data for @done
 *
 * Like shell_ease_wiggle(), with a completion callback.
 */
void
shell_ease_wiggle_full (ClutterActor  *actor,
                        ShellEaseDone  done,
                        gpointer       user_data)
{
  WiggleDone *wd;
  WiggleDone *old;

  if (shell_ease_adjust_time (WIGGLE_DURATION) == 0)
    {
      done (actor, TRUE, user_data);
      return;
    }

  /* A wiggle that is cut short still completes its caller */
  old = g_object_steal_data (G_OBJECT (actor), "shell-wiggle-done");
  if (old)
    wiggle_done (actor, FALSE, old);

  wd = g_new0 (WiggleDone, 1);
  wd->done = done;
  wd->user_data = user_data;
  g_object_set_data (G_OBJECT (actor), "shell-wiggle-done", wd);
  shell_ease_wiggle (actor);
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

typedef struct
{
  ShellEaseAdjustmentDone done;
  gpointer user_data;
} AdjustmentDone;

static void
on_adjustment_transition_stopped (ClutterTransition *t, gboolean finished, AdjustmentDone *d)
{
  StAdjustment *adjustment = ST_ADJUSTMENT (clutter_transition_get_animatable (t));

  d->done (adjustment, finished, d->user_data);
}

/**
 * shell_ease_adjustment_full: (skip)
 * @adjustment: an adjustment
 * @value: the value to go to
 * @msecs: duration
 * @mode: easing mode
 * @done: (nullable): called when the animation ended
 * @user_data: data for @done
 *
 * Like shell_ease_adjustment(), with a completion callback (called at once
 * if there is no animation).
 */
void
shell_ease_adjustment_full (StAdjustment            *adjustment,
                            double                   value,
                            guint                    msecs,
                            ClutterAnimationMode     mode,
                            ShellEaseAdjustmentDone  done,
                            gpointer                 user_data)
{
  ClutterActor *actor = st_adjustment_get_actor (adjustment);
  ClutterTransition *t;
  guint duration = shell_ease_adjust_time (msecs);

  st_adjustment_remove_transition (adjustment, "value");

  if (!actor || !clutter_actor_is_mapped (actor) || duration == 0)
    {
      st_adjustment_set_value (adjustment, value);
      if (done)
        done (adjustment, TRUE, user_data);
      return;
    }

  t = clutter_property_transition_new_for_actor (actor, "value");
  clutter_transition_set_animatable (t, CLUTTER_ANIMATABLE (adjustment));
  clutter_transition_set_from (t, G_TYPE_DOUBLE, st_adjustment_get_value (adjustment));
  clutter_transition_set_to (t, G_TYPE_DOUBLE, value);
  clutter_transition_set_remove_on_complete (t, TRUE);
  clutter_timeline_set_duration (CLUTTER_TIMELINE (t), duration);
  clutter_timeline_set_progress_mode (CLUTTER_TIMELINE (t), mode);
  if (done)
    {
      AdjustmentDone *d = g_new0 (AdjustmentDone, 1);

      d->done = done;
      d->user_data = user_data;
      g_signal_connect_data (t, "stopped", G_CALLBACK (on_adjustment_transition_stopped), d,
                             (GClosureNotify) g_free, 0);
    }
  st_adjustment_add_transition (adjustment, "value", t);
  g_object_unref (t);
}

/**
 * shell_ease_adjustment:
 * @adjustment: an adjustment
 * @value: the value to go to
 * @msecs: duration
 * @mode: easing mode
 *
 * Animates the value, or sets it at once without animations or when the
 * adjustment's actor isn't mapped.
 */
void
shell_ease_adjustment (StAdjustment         *adjustment,
                       double                value,
                       guint                 msecs,
                       ClutterAnimationMode  mode)
{
  shell_ease_adjustment_full (adjustment, value, msecs, mode, NULL, NULL);
}

#define SCROLL_TIME 100

/**
 * shell_ensure_actor_visible_in_scroll_view:
 * @scroll_view: a scroll view
 * @actor: a descendant of @scroll_view
 *
 * Scrolls @scroll_view, animated, so that @actor is fully visible.
 */
void
shell_ensure_actor_visible_in_scroll_view (StScrollView *scroll_view,
                                           ClutterActor *actor)
{
  StAdjustment *adjustment = st_scroll_view_get_vadjustment (scroll_view);
  ClutterEffect *vfade = clutter_actor_get_effect (CLUTTER_ACTOR (scroll_view), "fade");
  double value, upper, page_size;
  float offset = 0, y1, y2;
  ClutterActorBox box;
  ClutterActor *parent;

  st_adjustment_get_values (adjustment, &value, NULL, &upper, NULL, NULL, &page_size);

  if (vfade)
    {
      ClutterMargin *margins = NULL;

      g_object_get (vfade, "fade-margins", &margins, NULL);
      if (margins)
        offset = margins->top;
      g_clear_pointer (&margins, clutter_margin_free);
    }

  clutter_actor_get_allocation_box (actor, &box);
  y1 = box.y1;
  y2 = box.y2;

  for (parent = clutter_actor_get_parent (actor);
       parent && parent != CLUTTER_ACTOR (scroll_view);
       parent = clutter_actor_get_parent (parent))
    {
      clutter_actor_get_allocation_box (parent, &box);
      y1 += box.y1;
      y2 += box.y1;
    }
  if (!parent)
    {
      g_warning ("Animation: actor not in scroll view");
      return;
    }

  if (y1 < value + offset)
    value = MAX (0, y1 - offset);
  else if (y2 > value + page_size - offset)
    value = MIN (upper, y2 + offset - page_size);
  else
    return;

  shell_ease_adjustment (adjustment, value, SCROLL_TIME, CLUTTER_EASE_OUT_QUAD);
}
