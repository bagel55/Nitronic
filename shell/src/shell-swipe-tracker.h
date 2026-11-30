/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <clutter/clutter.h>

#include "shell-action-modes.h"

G_BEGIN_DECLS

#define SHELL_TYPE_SWIPE_TRACKER (shell_swipe_tracker_get_type ())
G_DECLARE_FINAL_TYPE (ShellSwipeTracker, shell_swipe_tracker,
                      SHELL, SWIPE_TRACKER, GObject)

ShellSwipeTracker *shell_swipe_tracker_new                    (ClutterActor       *actor,
                                                               ClutterOrientation  orientation,
                                                               guint               allowed_modes,
                                                               gboolean            allow_drag,
                                                               gboolean            allow_scroll,
                                                               ClutterEventPhase   phase,
                                                               const char         *name);
void               shell_swipe_tracker_confirm_swipe          (ShellSwipeTracker  *self,
                                                               double              distance,
                                                               const double       *snap_points,
                                                               guint               n_snap_points,
                                                               double              current_progress,
                                                               double              cancel_progress);
gboolean           shell_swipe_tracker_can_handle_scroll_event (ShellSwipeTracker *self,
                                                                const ClutterEvent *event);
gboolean           shell_swipe_tracker_get_enabled            (ShellSwipeTracker  *self);
void               shell_swipe_tracker_set_enabled            (ShellSwipeTracker  *self,
                                                               gboolean            enabled);
ClutterOrientation shell_swipe_tracker_get_orientation        (ShellSwipeTracker  *self);
void               shell_swipe_tracker_set_orientation        (ShellSwipeTracker  *self,
                                                               ClutterOrientation  orientation);
void               shell_swipe_tracker_destroy                (ShellSwipeTracker  *self);

G_END_DECLS
