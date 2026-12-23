/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Finding actors on the stage, typing into them, and the screen shield's
 * lock state, for the modules that drive the shell by keys. */
#pragma once

#include <clutter/clutter.h>
#include <clutter/clutter-pango.h>

#include "shell-automation.h"
#include "shell-screen-shield.h"
#include "st.h"

/* A virtual key reaches the shell through the backend's input thread: give
 * it time to land (the testing skill → Lessons) */
#define TEST_KEY_LANDING_MS 100

/* One press or release of @keyval */
static inline void
test_stage_key (ClutterVirtualInputDevice *keyboard, guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (TEST_KEY_LANDING_MS);
}

static inline void
test_stage_key_tap (ClutterVirtualInputDevice *keyboard, guint keyval)
{
  guint64 now = g_get_monotonic_time ();

  clutter_virtual_input_device_notify_keyval (keyboard, now, keyval, CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, now + 1, keyval, CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (TEST_KEY_LANDING_MS);
}

static inline ClutterActor *
test_stage_find_type (ClutterActor *root, GType type)
{
  if (G_TYPE_CHECK_INSTANCE_TYPE (root, type))
    return root;
  for (ClutterActor *child = clutter_actor_get_first_child (root); child;
       child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *found = test_stage_find_type (child, type);

      if (found)
        return found;
    }
  return NULL;
}

static inline void
test_stage_collect_style_class (ClutterActor *root, const char *style_class, GPtrArray *found)
{
  if (ST_IS_WIDGET (root) && st_widget_has_style_class_name (ST_WIDGET (root), style_class))
    g_ptr_array_add (found, root);
  for (ClutterActor *child = clutter_actor_get_first_child (root); child;
       child = clutter_actor_get_next_sibling (child))
    test_stage_collect_style_class (child, style_class, found);
}

/* The stage's key focus when it is a mapped, editable text inside @within */
static inline ClutterText *
test_stage_focused_entry (ClutterActor *within)
{
  ClutterActor *stage = clutter_actor_get_stage (within);
  ClutterActor *focus = stage ? clutter_stage_get_key_focus (CLUTTER_STAGE (stage)) : NULL;

  if (!focus || !CLUTTER_IS_TEXT (focus) || !clutter_actor_contains (within, focus) ||
      !clutter_actor_is_mapped (focus) || !clutter_text_get_editable (CLUTTER_TEXT (focus)))
    return NULL;
  return CLUTTER_TEXT (focus);
}

static inline gboolean
test_stage_rect_contains (const MtkRectangle *rect, const graphene_rect_t *extents)
{
  return extents->origin.x >= rect->x && extents->origin.y >= rect->y &&
         extents->origin.x + extents->size.width <= rect->x + rect->width + 0.5 &&
         extents->origin.y + extents->size.height <= rect->y + rect->height + 0.5;
}

/* For shell_automation_wait_for (): the stage has laid out @actor where it
 * stands now. Leisure doesn't mean a frame has run, and an actor shown since
 * the last one keeps the allocation it had (or, never allocated, an infinite
 * one whose transformed extents are NaN) until the next frame lays it out.
 * Walks every ancestor because a relayout queued under a no-layout parent
 * (the UI group's children) is queued on the stage, not propagated up. */
static inline gboolean
test_stage_laid_out (gpointer actor)
{
  ClutterActor *a = actor;

  for (; a && !CLUTTER_IS_STAGE (a); a = clutter_actor_get_parent (a))
    if (!clutter_actor_has_allocation (a))
      return FALSE;
  return a != NULL;
}

/* @actor's on-screen extents are exactly @rect */
static inline gboolean
test_stage_covers (ClutterActor *actor, const MtkRectangle *rect)
{
  graphene_rect_t extents;

  clutter_actor_get_transformed_extents (actor, &extents);
  return (int) extents.origin.x == rect->x && (int) extents.origin.y == rect->y &&
         (int) extents.size.width == rect->width && (int) extents.size.height == rect->height;
}

/* For shell_automation_wait_for (), with the ShellScreenShield as @shield */
static inline gboolean
test_stage_shield_locked (gpointer shield)
{
  gboolean locked;

  g_object_get (shield, "locked", &locked, NULL);
  return locked;
}

static inline gboolean
test_stage_shield_unlocked (gpointer shield)
{
  return !test_stage_shield_locked (shield);
}
