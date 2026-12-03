/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>
#include <st/st.h>

G_BEGIN_DECLS

static inline void
shell_actor_set_visible (ClutterActor *actor, gboolean visible)
{
  if (visible)
    clutter_actor_show (actor);
  else
    clutter_actor_hide (actor);
}

/**
 * ShellEaseDone:
 * @actor: the eased actor
 * @finished: whether the animation ran to the end (not stopped or replaced)
 * @user_data: user data
 */
typedef void (*ShellEaseDone) (ClutterActor *actor,
                               gboolean      finished,
                               gpointer      user_data);

guint    shell_ease_adjust_time (guint msecs);
/* FALSE when the user asked for reduced motion: animate by fading, not
 * moving or scaling (GNOME's checks of St.Settings.reducedMotion) */
gboolean shell_ease_use_motion   (void);

void  shell_ease_property    (ClutterActor         *actor,
                              const char           *property,
                              const GValue         *to,
                              guint                 msecs,
                              ClutterAnimationMode  mode,
                              ShellEaseDone         done,
                              gpointer              user_data);

void  shell_ease_property_full (ClutterActor         *actor,
                                const char           *property,
                                const GValue         *to,
                                guint                 msecs,
                                guint                 delay,
                                gboolean              required,
                                ClutterAnimationMode  mode,
                                ShellEaseDone         done,
                                gpointer              user_data);

void  shell_ease_float       (ClutterActor         *actor,
                              const char           *property,
                              float                 to,
                              guint                 msecs,
                              ClutterAnimationMode  mode,
                              ShellEaseDone         done,
                              gpointer              user_data);

void  shell_ease_opacity     (ClutterActor         *actor,
                              guint8                to,
                              guint                 msecs,
                              ClutterAnimationMode  mode,
                              ShellEaseDone         done,
                              gpointer              user_data);

/* A ShellEaseDone that destroys the actor; an ease stopped early destroys it
 * from an idle, since Clutter may still be removing its transitions */
void  shell_ease_destroy_actor (ClutterActor *actor,
                                gboolean      finished,
                                gpointer      user_data);

/* A ShellEaseDone that hides the actor once the ease finished; one stopped
 * early (the actor is being shown again) leaves it visible */
void  shell_ease_hide_actor    (ClutterActor *actor,
                                gboolean      finished,
                                gpointer      user_data);

void  shell_ease_wiggle      (ClutterActor         *actor);
void  shell_ease_wiggle_full (ClutterActor         *actor,
                              ShellEaseDone         done,
                              gpointer              user_data);

void  shell_ease_adjustment  (StAdjustment         *adjustment,
                              double                value,
                              guint                 msecs,
                              ClutterAnimationMode  mode);

/**
 * ShellEaseAdjustmentDone:
 * @adjustment: the eased adjustment
 * @finished: whether the animation ran to the end
 * @user_data: user data
 */
typedef void (*ShellEaseAdjustmentDone) (StAdjustment *adjustment,
                                         gboolean      finished,
                                         gpointer      user_data);

void  shell_ease_adjustment_full (StAdjustment            *adjustment,
                                  double                   value,
                                  guint                    msecs,
                                  ClutterAnimationMode     mode,
                                  ShellEaseAdjustmentDone  done,
                                  gpointer                 user_data);

void  shell_ensure_actor_visible_in_scroll_view (StScrollView *scroll_view,
                                                 ClutterActor *actor);

G_END_DECLS
