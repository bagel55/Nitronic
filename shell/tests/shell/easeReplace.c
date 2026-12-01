/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Replacing a running ease whose done callback destroys the actor: the
 * callback must run after Clutter has removed the old transition, or it frees
 * the table Clutter is still working on (the dash crashed this way when an
 * icon was animated out twice). */
#include "shell-ease.h"
#include "shell-global.h"
#include "test-util.h"

static int destroyed_count;
static int finished_count;
static gboolean stopped_before_destroy;
static gboolean opacity_stopped;

static void
destroy_always (ClutterActor *actor, gboolean finished, gpointer data)
{
  clutter_actor_destroy (actor);
}

static void
destroy_if_finished (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (finished)
    {
      finished_count++;
      clutter_actor_destroy (actor);
    }
}

static void
on_destroy (void)
{
  destroyed_count++;
  stopped_before_destroy = opacity_stopped;
}

static void
on_opacity_stopped (void)
{
  opacity_stopped = TRUE;
}

static ClutterActor *
add_actor (void)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterActor *actor = clutter_actor_new ();

  clutter_actor_set_size (actor, 32, 32);
  clutter_actor_add_child (stage, actor);
  g_signal_connect (actor, "destroy", G_CALLBACK (on_destroy), NULL);
  return actor;
}

static void
ease_out (ClutterActor *actor, ShellEaseDone done)
{
  g_auto (GValue) to = G_VALUE_INIT;

  g_value_init (&to, G_TYPE_UINT);
  g_value_set_uint (&to, 0);
  /* required: runs even if the session turned animations off */
  shell_ease_property_full (actor, "opacity", &to, 200, 0, TRUE,
                            CLUTTER_EASE_OUT_QUAD, done, NULL);
}

static gboolean
second_finished (gpointer data)
{
  return finished_count == 1;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterActor *actor;

  /* The old ease destroys the actor when it is replaced */
  actor = add_actor ();
  if (!clutter_actor_is_mapped (actor))
    return test_fail (error, "test actor is not mapped");
  g_signal_connect (actor, "transition-stopped::opacity", G_CALLBACK (on_opacity_stopped), NULL);
  ease_out (actor, destroy_always);
  ease_out (actor, destroy_always);
  test_expect_equal (error, destroyed_count, 1, "actors destroyed by a replaced ease");
  /* Destroying inside clutter_actor_remove_transition () comes before
   * Clutter reports the transition stopped */
  if (!stopped_before_destroy)
    return test_fail (error, "the replaced ease destroyed the actor while Clutter was removing it");
  shell_automation_wait_leisure ();

  /* As GNOME: only a finished ease destroys, so the second one runs out */
  actor = add_actor ();
  ease_out (actor, destroy_if_finished);
  ease_out (actor, destroy_if_finished);
  test_expect_equal (error, destroyed_count, 1, "actors destroyed before the ease finished");
  if (!shell_automation_wait_for (second_finished, NULL, 5000))
    return test_fail (error, "the replacing ease never finished");
  test_expect_equal (error, destroyed_count, 2, "actors destroyed once the ease finished");

  return TRUE;
}
