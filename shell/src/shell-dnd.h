/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <clutter/clutter.h>
#include <meta/window.h>
#include <st/st.h>

#include "shell-app.h"

G_BEGIN_DECLS

/**
 * ShellDragMotionResult:
 * @SHELL_DRAG_MOTION_RESULT_NO_DROP: the target refuses the drop
 * @SHELL_DRAG_MOTION_RESULT_COPY_DROP: a drop would copy
 * @SHELL_DRAG_MOTION_RESULT_MOVE_DROP: a drop would move
 * @SHELL_DRAG_MOTION_RESULT_CONTINUE: not handled, ask the next one
 */
typedef enum
{
  SHELL_DRAG_MOTION_RESULT_NO_DROP,
  SHELL_DRAG_MOTION_RESULT_COPY_DROP,
  SHELL_DRAG_MOTION_RESULT_MOVE_DROP,
  SHELL_DRAG_MOTION_RESULT_CONTINUE,
} ShellDragMotionResult;

/**
 * ShellDragDropResult:
 * @SHELL_DRAG_DROP_RESULT_FAILURE: the drop failed, stop
 * @SHELL_DRAG_DROP_RESULT_SUCCESS: the drop was handled, stop
 * @SHELL_DRAG_DROP_RESULT_CONTINUE: not handled, ask the next one
 */
typedef enum
{
  SHELL_DRAG_DROP_RESULT_FAILURE,
  SHELL_DRAG_DROP_RESULT_SUCCESS,
  SHELL_DRAG_DROP_RESULT_CONTINUE,
} ShellDragDropResult;

#define SHELL_DND_SCALE_ANIMATION_TIME 250
#define SHELL_DND_SNAP_BACK_ANIMATION_TIME 250
#define SHELL_DND_REVERT_ANIMATION_TIME 750

/* Something actors can be dropped on */
#define SHELL_TYPE_DROP_TARGET (shell_drop_target_get_type ())
G_DECLARE_INTERFACE (ShellDropTarget, shell_drop_target, SHELL, DROP_TARGET, GObject)

/**
 * ShellDropTargetInterface:
 * @handle_drag_over: the drag moved over the target; @x and @y are in the
 *   coordinates of the actor the target is the delegate of
 * @accept_drop: the drag was dropped on the target; return %TRUE if taken
 */
struct _ShellDropTargetInterface
{
  GTypeInterface g_iface;

  ShellDragMotionResult (*handle_drag_over) (ShellDropTarget *self,
                                             GObject         *source,
                                             ClutterActor    *drag_actor,
                                             float            x,
                                             float            y,
                                             guint32          time);
  gboolean              (*accept_drop)      (ShellDropTarget *self,
                                             GObject         *source,
                                             ClutterActor    *drag_actor,
                                             float            x,
                                             float            y,
                                             guint32          time);
};

ShellDragMotionResult shell_drop_target_handle_drag_over (ShellDropTarget *self,
                                                          GObject         *source,
                                                          ClutterActor    *drag_actor,
                                                          float            x,
                                                          float            y,
                                                          guint32          time);
gboolean              shell_drop_target_accept_drop      (ShellDropTarget *self,
                                                          GObject         *source,
                                                          ClutterActor    *drag_actor,
                                                          float            x,
                                                          float            y,
                                                          guint32          time);

/* Something that can be dragged with its own drag actor */
#define SHELL_TYPE_DRAG_SOURCE (shell_drag_source_get_type ())
G_DECLARE_INTERFACE (ShellDragSource, shell_drag_source, SHELL, DRAG_SOURCE, GObject)

/**
 * ShellDragSourceInterface:
 * @get_drag_actor: a new actor to drag instead of the source actor, or %NULL
 *   to drag the source actor itself
 * @get_drag_actor_source: the actor the drag actor represents, to place it
 *   on at the start and snap back to; %NULL for the source actor
 * @get_meta_window: the window the source stands for, if any
 * @get_app: the app the source stands for, if any
 * @animate_launch_at_pos: the source's app is being launched by a drop at
 *   @x, @y (stage coordinates)
 */
struct _ShellDragSourceInterface
{
  GTypeInterface g_iface;

  ClutterActor * (*get_drag_actor)        (ShellDragSource *self);
  ClutterActor * (*get_drag_actor_source) (ShellDragSource *self);
  MetaWindow *   (*get_meta_window)       (ShellDragSource *self);
  ShellApp *     (*get_app)               (ShellDragSource *self);
  void           (*animate_launch_at_pos) (ShellDragSource *self,
                                           float            x,
                                           float            y);
};

ClutterActor *shell_drag_source_get_drag_actor        (ShellDragSource *self);
ClutterActor *shell_drag_source_get_drag_actor_source (ShellDragSource *self);
MetaWindow   *shell_drag_source_get_meta_window       (ShellDragSource *self);
ShellApp     *shell_drag_source_get_app               (ShellDragSource *self);
void          shell_drag_source_animate_launch_at_pos (ShellDragSource *self,
                                                       float            x,
                                                       float            y);

MetaWindow *shell_dnd_source_get_meta_window (GObject *source);
ShellApp   *shell_dnd_source_get_app         (GObject *source);

void     shell_dnd_set_delegate (ClutterActor *actor,
                                 GObject      *delegate);
GObject *shell_dnd_get_delegate (ClutterActor *actor);

/* A drag in motion, as drag monitors see it */
#define SHELL_TYPE_DRAG_EVENT (shell_drag_event_get_type ())
G_DECLARE_FINAL_TYPE (ShellDragEvent, shell_drag_event, SHELL, DRAG_EVENT, GObject)

float         shell_drag_event_get_x            (ShellDragEvent *self);
float         shell_drag_event_get_y            (ShellDragEvent *self);
ClutterActor *shell_drag_event_get_drag_actor   (ShellDragEvent *self);
GObject      *shell_drag_event_get_source       (ShellDragEvent *self);
ClutterActor *shell_drag_event_get_target_actor (ShellDragEvent *self);

/* A drop, as drag monitors see it */
#define SHELL_TYPE_DROP_EVENT (shell_drop_event_get_type ())
G_DECLARE_FINAL_TYPE (ShellDropEvent, shell_drop_event, SHELL, DROP_EVENT, GObject)

ClutterActor       *shell_drop_event_get_drop_actor    (ShellDropEvent *self);
ClutterActor       *shell_drop_event_get_target_actor  (ShellDropEvent *self);
const ClutterEvent *shell_drop_event_get_clutter_event (ShellDropEvent *self);

/* Drag monitors: the "drag-motion" and "drag-drop" signals */
#define SHELL_TYPE_DND (shell_dnd_get_type ())
G_DECLARE_FINAL_TYPE (ShellDnd, shell_dnd, SHELL, DND, GObject)

ShellDnd *shell_dnd_get_default (void);
ShellDragMotionResult shell_dnd_update_hover (ShellDnd     *self,
                                              GObject      *source,
                                              ClutterActor *drag_actor,
                                              ClutterActor *target,
                                              float         x,
                                              float         y,
                                              guint32       time);

/* Dragging an actor */
#define SHELL_TYPE_DRAGGABLE (shell_draggable_get_type ())
G_DECLARE_FINAL_TYPE (ShellDraggable, shell_draggable, SHELL, DRAGGABLE, GObject)

ShellDraggable    *shell_draggable_new               (ClutterActor   *actor);
ClutterActor      *shell_draggable_get_actor         (ShellDraggable *self);
StDndStartGesture *shell_draggable_get_start_gesture (ShellDraggable *self);

/* Drags from other applications (Xdnd / Wayland data devices) */
#define SHELL_TYPE_XDND_HANDLER (shell_xdnd_handler_get_type ())
G_DECLARE_FINAL_TYPE (ShellXdndHandler, shell_xdnd_handler, SHELL, XDND_HANDLER, GObject)

ShellXdndHandler *shell_xdnd_handler_get_default (void);

G_END_DECLS
