#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

/**
 * ShellEaseDone:
 * @actor: the eased actor
 * @finished: whether the animation ran to the end (not stopped or replaced)
 * @user_data: user data
 */
typedef void (*ShellEaseDone) (ClutterActor *actor,
                               gboolean      finished,
                               gpointer      user_data);

guint shell_ease_adjust_time (guint msecs);

void  shell_ease_property    (ClutterActor         *actor,
                              const char           *property,
                              const GValue         *to,
                              guint                 msecs,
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

G_END_DECLS
