/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * ShellScreenTransition:
 *
 * A snapshot of the screen that fades out, so a change of the whole look
 * (dark style, for one) cross-fades instead of jumping.
 */

#include "config.h"

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-screen-transition.h"

#define TRANSITION_DELAY 250
#define TRANSITION_DURATION 500

struct _ShellScreenTransition
{
  ClutterActor parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellScreenTransition, shell_screen_transition, CLUTTER_TYPE_ACTOR)

static void
shell_screen_transition_hide (ClutterActor *actor)
{
  clutter_actor_set_content (actor, NULL);

  CLUTTER_ACTOR_CLASS (shell_screen_transition_parent_class)->hide (actor);
}

static void
shell_screen_transition_class_init (ShellScreenTransitionClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->hide = shell_screen_transition_hide;
}

static void
shell_screen_transition_init (ShellScreenTransition *self)
{
  clutter_actor_hide (CLUTTER_ACTOR (self));
}

/**
 * shell_screen_transition_get_default:
 *
 * Returns: (transfer none): the screen transition, covering the shell's UI
 *   group
 */
ShellScreenTransition *
shell_screen_transition_get_default (void)
{
  static ShellScreenTransition *instance = NULL;

  if (!instance)
    {
      ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());

      instance = g_object_new (SHELL_TYPE_SCREEN_TRANSITION, NULL);
      g_object_add_weak_pointer (G_OBJECT (instance), (gpointer *) &instance);
      if (ui_group)
        {
          clutter_actor_add_child (ui_group, CLUTTER_ACTOR (instance));
          clutter_actor_add_constraint (CLUTTER_ACTOR (instance),
                                        clutter_bind_constraint_new (ui_group, CLUTTER_BIND_ALL, 0));
        }
    }

  return instance;
}

static void
on_faded (ClutterActor *actor,
          gboolean      finished,
          gpointer      user_data)
{
  clutter_actor_hide (actor);
}

/**
 * shell_screen_transition_run:
 * @self: a #ShellScreenTransition
 *
 * Covers the screen with a snapshot of it and fades that out.
 */
void
shell_screen_transition_run (ShellScreenTransition *self)
{
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *parent = clutter_actor_get_parent (actor);
  g_autoptr (ClutterContent) content = NULL;
  g_autoptr (GError) error = NULL;
  MtkRectangle rect = {
    0, 0,
    shell_global_get_screen_width (global),
    shell_global_get_screen_height (global),
  };
  float scale = 1;
  g_auto (GValue) value = G_VALUE_INIT;

  g_return_if_fail (SHELL_IS_SCREEN_TRANSITION (self));

  if (clutter_actor_is_visible (actor))
    return;

  if (parent)
    clutter_actor_set_child_above_sibling (parent, actor, NULL);

  clutter_stage_get_capture_final_size (stage, &rect, NULL, NULL, &scale);
  content = clutter_stage_paint_to_content (stage, &rect, scale, NULL,
                                            CLUTTER_PAINT_FLAG_NO_CURSORS, &error);
  if (!content)
    {
      g_warning ("Screen transition: %s", error->message);
      return;
    }

  clutter_actor_set_content (actor, content);
  clutter_actor_set_opacity (actor, 255);
  clutter_actor_show (actor);

  g_value_init (&value, G_TYPE_UINT);
  g_value_set_uint (&value, 0);
  shell_ease_property_full (actor, "opacity", &value, TRANSITION_DURATION, TRANSITION_DELAY,
                            FALSE, CLUTTER_EASE_OUT_QUAD, on_faded, NULL);
}
