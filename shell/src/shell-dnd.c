/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Drag and drop inside the shell: draggable actors, drop targets, drag
 * monitors, and drags coming from applications (Xdnd).
 */
#include "config.h"

#include <meta/meta-backend.h>
#include <meta/meta-dnd.h>
#include <meta/compositor.h>
#include <meta/window.h>
#include <meta/meta-window-actor.h>

#include "shell-action-modes.h"
#include "shell-dnd.h"
#include "shell-ease.h"
#include "shell-enum-types.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-session-mode.h"
#include "shell-util.h"

static ClutterActor *
ui_group (void)
{
  return shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
}

static ClutterStage *
stage (void)
{
  return shell_global_get_stage (shell_global_get ());
}

/* Interfaces */

G_DEFINE_INTERFACE (ShellDropTarget, shell_drop_target, G_TYPE_OBJECT)

static void
shell_drop_target_default_init (ShellDropTargetInterface *iface)
{
}

/**
 * shell_drop_target_handle_drag_over:
 * @self: a #ShellDropTarget
 * @source: (nullable): the delegate of the dragged actor
 * @drag_actor: the actor being dragged
 * @x: x position, in the target's actor coordinates
 * @y: y position
 * @time: event time
 *
 * Returns: what a drop here would do
 */
ShellDragMotionResult
shell_drop_target_handle_drag_over (ShellDropTarget *self,
                                    GObject         *source,
                                    ClutterActor    *drag_actor,
                                    float            x,
                                    float            y,
                                    guint32          time)
{
  ShellDropTargetInterface *iface = SHELL_DROP_TARGET_GET_IFACE (self);

  if (!iface->handle_drag_over)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;
  return iface->handle_drag_over (self, source, drag_actor, x, y, time);
}

/**
 * shell_drop_target_accept_drop:
 * @self: a #ShellDropTarget
 * @source: (nullable): the delegate of the dragged actor
 * @drag_actor: the actor being dragged
 * @x: x position, in the target's actor coordinates
 * @y: y position
 * @time: event time
 *
 * Returns: whether the drop was taken
 */
gboolean
shell_drop_target_accept_drop (ShellDropTarget *self,
                               GObject         *source,
                               ClutterActor    *drag_actor,
                               float            x,
                               float            y,
                               guint32          time)
{
  ShellDropTargetInterface *iface = SHELL_DROP_TARGET_GET_IFACE (self);

  if (!iface->accept_drop)
    return FALSE;
  return iface->accept_drop (self, source, drag_actor, x, y, time);
}

G_DEFINE_INTERFACE (ShellDragSource, shell_drag_source, G_TYPE_OBJECT)

static void
shell_drag_source_default_init (ShellDragSourceInterface *iface)
{
}

/**
 * shell_drag_source_get_drag_actor:
 * @self: a #ShellDragSource
 *
 * Returns: (transfer full) (nullable): a new actor to drag, or %NULL to
 *   drag the source actor itself
 */
ClutterActor *
shell_drag_source_get_drag_actor (ShellDragSource *self)
{
  ShellDragSourceInterface *iface = SHELL_DRAG_SOURCE_GET_IFACE (self);

  return iface->get_drag_actor ? iface->get_drag_actor (self) : NULL;
}

/**
 * shell_drag_source_get_drag_actor_source:
 * @self: a #ShellDragSource
 *
 * Returns: (transfer none) (nullable): the actor the drag actor stands for
 */
ClutterActor *
shell_drag_source_get_drag_actor_source (ShellDragSource *self)
{
  ShellDragSourceInterface *iface = SHELL_DRAG_SOURCE_GET_IFACE (self);

  return iface->get_drag_actor_source ? iface->get_drag_actor_source (self) : NULL;
}

/**
 * shell_drag_source_get_meta_window:
 * @self: a #ShellDragSource
 *
 * Returns: (transfer none) (nullable): the window the source stands for
 */
MetaWindow *
shell_drag_source_get_meta_window (ShellDragSource *self)
{
  ShellDragSourceInterface *iface = SHELL_DRAG_SOURCE_GET_IFACE (self);

  return iface->get_meta_window ? iface->get_meta_window (self) : NULL;
}

/**
 * shell_drag_source_get_app:
 * @self: a #ShellDragSource
 *
 * Returns: (transfer none) (nullable): the app the source stands for
 */
ShellApp *
shell_drag_source_get_app (ShellDragSource *self)
{
  ShellDragSourceInterface *iface = SHELL_DRAG_SOURCE_GET_IFACE (self);

  return iface->get_app ? iface->get_app (self) : NULL;
}

void
shell_drag_source_animate_launch_at_pos (ShellDragSource *self,
                                         float            x,
                                         float            y)
{
  ShellDragSourceInterface *iface = SHELL_DRAG_SOURCE_GET_IFACE (self);

  if (iface->animate_launch_at_pos)
    iface->animate_launch_at_pos (self, x, y);
}

/**
 * shell_dnd_source_get_meta_window:
 * @source: (nullable): a drag source, as drop targets get it
 *
 * Returns: (transfer none) (nullable): the window @source stands for
 */
MetaWindow *
shell_dnd_source_get_meta_window (GObject *source)
{
  if (!source || !SHELL_IS_DRAG_SOURCE (source))
    return NULL;
  return shell_drag_source_get_meta_window (SHELL_DRAG_SOURCE (source));
}

/**
 * shell_dnd_source_get_app:
 * @source: (nullable): a drag source, as drop targets get it
 *
 * Returns: (transfer none) (nullable): the app @source stands for
 */
ShellApp *
shell_dnd_source_get_app (GObject *source)
{
  if (!source || !SHELL_IS_DRAG_SOURCE (source))
    return NULL;
  return shell_drag_source_get_app (SHELL_DRAG_SOURCE (source));
}

/* Delegates */

static GQuark
delegate_quark (void)
{
  static GQuark q;

  if (!q)
    q = g_quark_from_static_string ("shell-dnd-delegate");
  return q;
}

static void
weak_ref_free (GWeakRef *ref)
{
  g_weak_ref_clear (ref);
  g_free (ref);
}

/**
 * shell_dnd_set_delegate:
 * @actor: an actor
 * @delegate: (nullable): the object that handles drags for @actor
 *
 * Makes @delegate stand for @actor in drag and drop: it is the drop target
 * when something is dragged over @actor, and the source when @actor is
 * dragged. An actor can be its own delegate. Actors without one take no
 * part in drag and drop. The delegate is not kept alive by @actor.
 */
void
shell_dnd_set_delegate (ClutterActor *actor,
                        GObject      *delegate)
{
  GWeakRef *ref = NULL;

  g_return_if_fail (CLUTTER_IS_ACTOR (actor));

  if (delegate)
    {
      ref = g_new0 (GWeakRef, 1);
      g_weak_ref_init (ref, delegate);
    }
  g_object_set_qdata_full (G_OBJECT (actor), delegate_quark (), ref,
                           (GDestroyNotify) weak_ref_free);
}

/* Borrowed delegate */
static GObject *
get_delegate (ClutterActor *actor)
{
  GWeakRef *ref = g_object_get_qdata (G_OBJECT (actor), delegate_quark ());
  GObject *delegate;

  if (!ref)
    return NULL;

  delegate = g_weak_ref_get (ref);
  if (delegate)
    g_object_unref (delegate);
  return delegate;
}

/**
 * shell_dnd_get_delegate:
 * @actor: an actor
 *
 * Returns: (transfer none) (nullable): the object standing for @actor in
 *   drag and drop
 */
GObject *
shell_dnd_get_delegate (ClutterActor *actor)
{
  g_return_val_if_fail (CLUTTER_IS_ACTOR (actor), NULL);

  return get_delegate (actor);
}

/* ShellDragEvent */

struct _ShellDragEvent
{
  GObject parent_instance;

  float x, y;
  ClutterActor *drag_actor;
  GObject *source;
  ClutterActor *target_actor;
};

G_DEFINE_FINAL_TYPE (ShellDragEvent, shell_drag_event, G_TYPE_OBJECT)

enum
{
  DE_PROP_0,
  DE_PROP_X,
  DE_PROP_Y,
  DE_PROP_DRAG_ACTOR,
  DE_PROP_SOURCE,
  DE_PROP_TARGET_ACTOR,
  DE_N_PROPS
};

static GParamSpec *de_props[DE_N_PROPS];

static void
on_target_actor_destroy (ClutterActor *actor, ShellDragEvent *self);

static void
drag_event_set_target (ShellDragEvent *self, ClutterActor *target)
{
  if (self->target_actor)
    g_signal_handlers_disconnect_by_func (self->target_actor, on_target_actor_destroy, self);
  g_set_object (&self->target_actor, target);
  if (target)
    g_signal_connect (target, "destroy", G_CALLBACK (on_target_actor_destroy), self);
}

/* A monitor may destroy the picked actor; pick again */
static void
on_target_actor_destroy (ClutterActor *actor, ShellDragEvent *self)
{
  drag_event_set_target (self, clutter_stage_get_actor_at_pos (stage (), CLUTTER_PICK_ALL,
                                                               self->x, self->y));
}

static void
shell_drag_event_dispose (GObject *object)
{
  ShellDragEvent *self = SHELL_DRAG_EVENT (object);

  drag_event_set_target (self, NULL);
  g_clear_object (&self->drag_actor);
  g_clear_object (&self->source);

  G_OBJECT_CLASS (shell_drag_event_parent_class)->dispose (object);
}

static void
shell_drag_event_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellDragEvent *self = SHELL_DRAG_EVENT (object);

  switch (prop_id)
    {
    case DE_PROP_X:
      g_value_set_float (value, self->x);
      break;
    case DE_PROP_Y:
      g_value_set_float (value, self->y);
      break;
    case DE_PROP_DRAG_ACTOR:
      g_value_set_object (value, self->drag_actor);
      break;
    case DE_PROP_SOURCE:
      g_value_set_object (value, self->source);
      break;
    case DE_PROP_TARGET_ACTOR:
      g_value_set_object (value, self->target_actor);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_drag_event_class_init (ShellDragEventClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_drag_event_dispose;
  object_class->get_property = shell_drag_event_get_property;

  de_props[DE_PROP_X] = g_param_spec_float ("x", NULL, NULL, -G_MAXFLOAT, G_MAXFLOAT, 0,
                                            G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  de_props[DE_PROP_Y] = g_param_spec_float ("y", NULL, NULL, -G_MAXFLOAT, G_MAXFLOAT, 0,
                                            G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  de_props[DE_PROP_DRAG_ACTOR] = g_param_spec_object ("drag-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  de_props[DE_PROP_SOURCE] = g_param_spec_object ("source", NULL, NULL, G_TYPE_OBJECT,
                                                  G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  de_props[DE_PROP_TARGET_ACTOR] = g_param_spec_object ("target-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, DE_N_PROPS, de_props);
}

static void
shell_drag_event_init (ShellDragEvent *self)
{
}

float
shell_drag_event_get_x (ShellDragEvent *self)
{
  return self->x;
}

float
shell_drag_event_get_y (ShellDragEvent *self)
{
  return self->y;
}

/**
 * shell_drag_event_get_drag_actor:
 * @self: a #ShellDragEvent
 *
 * Returns: (transfer none): the actor being dragged
 */
ClutterActor *
shell_drag_event_get_drag_actor (ShellDragEvent *self)
{
  return self->drag_actor;
}

/**
 * shell_drag_event_get_source:
 * @self: a #ShellDragEvent
 *
 * Returns: (transfer none) (nullable): the delegate of the dragged actor,
 *   or the #ShellXdndHandler for drags from applications
 */
GObject *
shell_drag_event_get_source (ShellDragEvent *self)
{
  return self->source;
}

/**
 * shell_drag_event_get_target_actor:
 * @self: a #ShellDragEvent
 *
 * Returns: (transfer none) (nullable): the innermost actor under the drag
 */
ClutterActor *
shell_drag_event_get_target_actor (ShellDragEvent *self)
{
  return self->target_actor;
}

/* ShellDropEvent */

struct _ShellDropEvent
{
  GObject parent_instance;

  ClutterActor *drop_actor;
  ClutterActor *target_actor;
  ClutterEvent *event;
};

G_DEFINE_FINAL_TYPE (ShellDropEvent, shell_drop_event, G_TYPE_OBJECT)

enum
{
  DR_PROP_0,
  DR_PROP_DROP_ACTOR,
  DR_PROP_TARGET_ACTOR,
  DR_PROP_CLUTTER_EVENT,
  DR_N_PROPS
};

static GParamSpec *dr_props[DR_N_PROPS];

static void
shell_drop_event_dispose (GObject *object)
{
  ShellDropEvent *self = SHELL_DROP_EVENT (object);

  g_clear_object (&self->drop_actor);
  g_clear_object (&self->target_actor);
  g_clear_pointer (&self->event, clutter_event_free);

  G_OBJECT_CLASS (shell_drop_event_parent_class)->dispose (object);
}

static void
shell_drop_event_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellDropEvent *self = SHELL_DROP_EVENT (object);

  switch (prop_id)
    {
    case DR_PROP_DROP_ACTOR:
      g_value_set_object (value, self->drop_actor);
      break;
    case DR_PROP_TARGET_ACTOR:
      g_value_set_object (value, self->target_actor);
      break;
    case DR_PROP_CLUTTER_EVENT:
      g_value_set_boxed (value, self->event);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_drop_event_class_init (ShellDropEventClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_drop_event_dispose;
  object_class->get_property = shell_drop_event_get_property;

  dr_props[DR_PROP_DROP_ACTOR] = g_param_spec_object ("drop-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  dr_props[DR_PROP_TARGET_ACTOR] = g_param_spec_object ("target-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  dr_props[DR_PROP_CLUTTER_EVENT] = g_param_spec_boxed ("clutter-event", NULL, NULL, CLUTTER_TYPE_EVENT,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, DR_N_PROPS, dr_props);
}

static void
shell_drop_event_init (ShellDropEvent *self)
{
}

/**
 * shell_drop_event_get_drop_actor:
 * @self: a #ShellDropEvent
 *
 * Returns: (transfer none): the dropped actor
 */
ClutterActor *
shell_drop_event_get_drop_actor (ShellDropEvent *self)
{
  return self->drop_actor;
}

/**
 * shell_drop_event_get_target_actor:
 * @self: a #ShellDropEvent
 *
 * Returns: (transfer none) (nullable): the innermost actor under the drop
 */
ClutterActor *
shell_drop_event_get_target_actor (ShellDropEvent *self)
{
  return self->target_actor;
}

/**
 * shell_drop_event_get_clutter_event:
 * @self: a #ShellDropEvent
 *
 * Returns: (transfer none): the release event
 */
const ClutterEvent *
shell_drop_event_get_clutter_event (ShellDropEvent *self)
{
  return self->event;
}

/* ShellDnd: drag monitors */

struct _ShellDnd
{
  GObject parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellDnd, shell_dnd, G_TYPE_OBJECT)

enum
{
  DRAG_MOTION,
  DRAG_DROP,
  DND_N_SIGNALS
};

static guint dnd_signals[DND_N_SIGNALS];

/* Handlers run in connection order; the first answer other than
 * CONTINUE ends the emission. */
static gboolean
motion_accumulator (GSignalInvocationHint *hint,
                    GValue                *return_accu,
                    const GValue          *handler_return,
                    gpointer               data)
{
  int result = g_value_get_enum (handler_return);

  g_value_set_enum (return_accu, result);
  return result == SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static gboolean
drop_accumulator (GSignalInvocationHint *hint,
                  GValue                *return_accu,
                  const GValue          *handler_return,
                  gpointer               data)
{
  int result = g_value_get_enum (handler_return);

  g_value_set_enum (return_accu, result);
  return result == SHELL_DRAG_DROP_RESULT_CONTINUE;
}

static ShellDragMotionResult
shell_dnd_real_drag_motion (ShellDnd *self, ShellDragEvent *event)
{
  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static ShellDragDropResult
shell_dnd_real_drag_drop (ShellDnd *self, ShellDropEvent *event)
{
  return SHELL_DRAG_DROP_RESULT_CONTINUE;
}

static void
shell_dnd_class_init (ShellDndClass *klass)
{
  /*
   * ShellDnd::drag-motion:
   * @event: the drag
   *
   * A drag moved. Return %SHELL_DRAG_MOTION_RESULT_CONTINUE to let the
   * drop targets under it (and later handlers) see it.
   */
  dnd_signals[DRAG_MOTION] =
    g_signal_new_class_handler ("drag-motion", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                G_CALLBACK (shell_dnd_real_drag_motion),
                                motion_accumulator, NULL, NULL,
                                SHELL_TYPE_DRAG_MOTION_RESULT, 1, SHELL_TYPE_DRAG_EVENT);
  /*
   * ShellDnd::drag-drop:
   * @event: the drop
   *
   * Something was dropped. Return %SHELL_DRAG_DROP_RESULT_CONTINUE to let
   * the drop targets under it (and later handlers) take it.
   */
  dnd_signals[DRAG_DROP] =
    g_signal_new_class_handler ("drag-drop", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                G_CALLBACK (shell_dnd_real_drag_drop),
                                drop_accumulator, NULL, NULL,
                                SHELL_TYPE_DRAG_DROP_RESULT, 1, SHELL_TYPE_DROP_EVENT);
}

static void
shell_dnd_init (ShellDnd *self)
{
}

/**
 * shell_dnd_get_default:
 *
 * Returns: (transfer none): the drag monitor hub
 */
ShellDnd *
shell_dnd_get_default (void)
{
  static ShellDnd *instance;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_DND, NULL);
  return instance;
}

static ShellDragMotionResult
emit_motion (ShellDnd *self, ShellDragEvent *event)
{
  ShellDragMotionResult result = SHELL_DRAG_MOTION_RESULT_CONTINUE;

  g_signal_emit (self, dnd_signals[DRAG_MOTION], 0, event, &result);
  return result;
}

/**
 * shell_dnd_update_hover:
 * @self: the #ShellDnd
 * @source: (nullable): the drag source
 * @drag_actor: the actor being dragged
 * @target: (nullable): the innermost actor under the drag
 * @x: stage x position
 * @y: stage y position
 * @time: event time
 *
 * Tells the drag monitors, then the drop targets from @target outwards,
 * that a drag moved, until one answers something else than
 * %SHELL_DRAG_MOTION_RESULT_CONTINUE.
 *
 * Returns: the answer, %SHELL_DRAG_MOTION_RESULT_CONTINUE if none
 */
ShellDragMotionResult
shell_dnd_update_hover (ShellDnd     *self,
                        GObject      *source,
                        ClutterActor *drag_actor,
                        ClutterActor *target,
                        float         x,
                        float         y,
                        guint32       time)
{
  g_autoptr (ShellDragEvent) event = g_object_new (SHELL_TYPE_DRAG_EVENT, NULL);
  ShellDragMotionResult result;

  event->x = x;
  event->y = y;
  event->drag_actor = g_object_ref (drag_actor);
  event->source = source ? g_object_ref (source) : NULL;
  drag_event_set_target (event, target);

  result = emit_motion (self, event);
  if (result != SHELL_DRAG_MOTION_RESULT_CONTINUE)
    return result;

  /* Monitors may have changed what is picked */
  target = event->target_actor ? g_object_ref (event->target_actor) : NULL;
  drag_event_set_target (event, NULL);

  /* Every ancestor gets asked until one answers */
  while (target)
    {
      GObject *delegate = get_delegate (target);
      ClutterActor *parent;

      if (delegate && SHELL_IS_DROP_TARGET (delegate))
        {
          float tx = 0, ty = 0;

          clutter_actor_transform_stage_point (target, x, y, &tx, &ty);
          result = shell_drop_target_handle_drag_over (SHELL_DROP_TARGET (delegate), source,
                                                       drag_actor, tx, ty, time);
          if (result != SHELL_DRAG_MOTION_RESULT_CONTINUE)
            {
              g_object_unref (target);
              return result;
            }
        }
      parent = clutter_actor_get_parent (target);
      g_set_object (&target, parent);
    }
  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

/* ShellDraggable */

struct _ShellDraggable
{
  GObject parent_instance;

  ClutterActor *actor;   /* weak */
  StDndStartGesture *gesture;

  gboolean manual_mode;
  guint timeout_threshold;
  gboolean restore_on_success;
  int drag_actor_max_size;
  int drag_actor_opacity;

  ClutterGrab *grab;
  ClutterSprite *sprite;

  ClutterActor *drag_actor;
  ClutterActor *drag_actor_source;
  ClutterActor *drag_orig_parent;

  float drag_start_x, drag_start_y;
  float drag_x, drag_y;
  float drag_offset_x, drag_offset_y;
  float snap_back_x, snap_back_y, snap_back_scale;

  gboolean drag_actor_had_fixed_pos;
  gboolean drag_actor_had_nat_width, drag_actor_had_nat_height;
  float drag_orig_x, drag_orig_y;
  float drag_orig_width, drag_orig_height;
  double drag_orig_scale;
  guint8 drag_orig_opacity;

  /* scaling down to the maximum size */
  double orig_scale;
  float orig_drag_offset_x, orig_drag_offset_y;
  float trans_x, trans_y;

  guint update_hover_id;
  gboolean animation_in_progress;
  gboolean drag_cancellable;
  guint32 animation_time;
};

G_DEFINE_FINAL_TYPE (ShellDraggable, shell_draggable, G_TYPE_OBJECT)

enum
{
  DG_PROP_0,
  DG_PROP_ACTOR,
  DG_PROP_MANUAL_MODE,
  DG_PROP_TIMEOUT_THRESHOLD,
  DG_PROP_RESTORE_ON_SUCCESS,
  DG_PROP_DRAG_ACTOR_MAX_SIZE,
  DG_PROP_DRAG_ACTOR_OPACITY,
  DG_PROP_START_GESTURE,
  DG_N_PROPS
};

static GParamSpec *dg_props[DG_N_PROPS];

enum
{
  DRAG_BEGIN,
  DRAG_CANCELLED,
  DRAG_END,
  DG_N_SIGNALS
};

static guint dg_signals[DG_N_SIGNALS];

static ClutterActor *event_handler_actor;
static ShellDraggable *current_draggable;

static void cancel_drag (ShellDraggable *self, guint32 time);
static void drag_complete (ShellDraggable *self);

static void
update_cursor (ClutterCursorType type)
{
  ClutterActor *grab_actor = clutter_stage_get_grab_actor (stage ());

  if (grab_actor)
    clutter_actor_set_cursor_type (grab_actor, type);
}

static ClutterCursorType
cursor_for_result (ShellDragMotionResult result)
{
  switch (result)
    {
    case SHELL_DRAG_MOTION_RESULT_COPY_DROP:
      return CLUTTER_CURSOR_COPY;
    case SHELL_DRAG_MOTION_RESULT_MOVE_DROP:
      return CLUTTER_CURSOR_MOVE;
    default:
      return CLUTTER_CURSOR_NO_DROP;
    }
}

static double
real_actor_scale (ClutterActor *actor)
{
  double scale = 1.0;

  for (; actor; actor = clutter_actor_get_parent (actor))
    {
      double sx;

      clutter_actor_get_scale (actor, &sx, NULL);
      scale *= sx;
    }
  return scale;
}

static GObject *
source_delegate (ShellDraggable *self)
{
  return self->actor ? get_delegate (self->actor) : NULL;
}

static void on_drag_actor_destroy (ClutterActor *actor, ShellDraggable *self);

static void
on_drag_actor_source_destroy (ClutterActor *actor, ShellDraggable *self)
{
  g_signal_handlers_disconnect_by_func (actor, on_drag_actor_source_destroy, self);
  self->drag_actor_source = NULL;
}

static void
on_drag_orig_parent_destroy (ClutterActor *actor, ShellDraggable *self)
{
  g_signal_handlers_disconnect_by_func (actor, on_drag_orig_parent_destroy, self);
  self->drag_orig_parent = NULL;
}

static void
ungrab_events (ShellDraggable *self)
{
  shell_global_pop_modal (shell_global_get (), self->grab);
  self->grab = NULL;
  self->sprite = NULL;
}

static void
finish_animation (ShellDraggable *self)
{
  if (!self->animation_in_progress)
    return;

  self->animation_in_progress = FALSE;
  drag_complete (self);
  update_cursor (CLUTTER_CURSOR_DEFAULT);
}

static void
drag_complete (ShellDraggable *self)
{
  if (self->drag_actor)
    shell_util_set_hidden_from_pick (self->drag_actor, FALSE);

  if (self->grab)
    ungrab_events (self);

  g_clear_handle_id (&self->update_hover_id, g_source_remove);

  if (self->drag_actor)
    {
      g_signal_handlers_disconnect_by_func (self->drag_actor, on_drag_actor_destroy, self);
      self->drag_actor = NULL;
    }
  if (self->drag_orig_parent)
    on_drag_orig_parent_destroy (self->drag_orig_parent, self);
  if (self->drag_actor_source)
    on_drag_actor_source_destroy (self->drag_actor_source, self);

  if (current_draggable == self)
    {
      current_draggable = NULL;
      g_object_unref (self);
    }
}

static void
on_drag_actor_destroy (ClutterActor *actor, ShellDraggable *self)
{
  g_object_ref (self);

  /* Cancel ongoing animation (if any) */
  finish_animation (self);

  if (self->drag_actor)
    g_signal_handlers_disconnect_by_func (self->drag_actor, on_drag_actor_destroy, self);
  self->drag_actor = NULL;

  if (self->drag_cancellable)
    cancel_drag (self, shell_global_get_current_time (shell_global_get ()));

  g_object_unref (self);
}

static void
update_actor_position (ShellDraggable *self)
{
  double sx;
  double current_scale;

  if (!self->drag_actor)
    return;

  clutter_actor_get_scale (self->drag_actor, &sx, NULL);
  current_scale = sx / self->orig_scale;
  self->drag_offset_x = current_scale * self->orig_drag_offset_x - self->trans_x;
  self->drag_offset_y = current_scale * self->orig_drag_offset_y - self->trans_y;
  clutter_actor_set_position (self->drag_actor,
                              self->drag_x + self->drag_offset_x,
                              self->drag_y + self->drag_offset_y);
}

static void
on_scale_new_frame (ClutterTimeline *timeline, int msecs, ShellDraggable *self)
{
  update_actor_position (self);
}

static void
on_scale_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellDraggable *self = data;

  update_actor_position (self);
  g_object_unref (self);
}

static gboolean on_event (ClutterActor *actor, ClutterEvent *event, gpointer data);

static ClutterActor *
get_event_handler_actor (void)
{
  if (!event_handler_actor)
    {
      event_handler_actor = clutter_actor_new ();
      clutter_actor_set_size (event_handler_actor, 0, 0);
      clutter_actor_set_reactive (event_handler_actor, TRUE);
      clutter_actor_add_child (ui_group (), event_handler_actor);
      /* 'event' rather than 'captured-event': there is no capture phase
       * while the pointer is grabbed */
      g_signal_connect (event_handler_actor, "event", G_CALLBACK (on_event), NULL);
      g_object_add_weak_pointer (G_OBJECT (event_handler_actor), (gpointer *) &event_handler_actor);
    }
  return event_handler_actor;
}

static void
gesture_recognized (StDndStartGesture *gesture, ShellDraggable *self)
{
  const ClutterEvent *begin_event = st_dnd_start_gesture_get_point_begin_event (gesture);
  const ClutterEvent *trigger = st_dnd_start_gesture_get_drag_triggering_event (gesture);
  ClutterBackend *backend;
  ClutterSprite *sprite;
  ClutterActor *ui = ui_group ();
  GObject *delegate;
  float stage_x, stage_y;
  float scaled_width, scaled_height;
  float trans_x, trans_y;
  float orig_offset_x, orig_offset_y;
  guint32 time;
  double sx;

  if (!self->actor || current_draggable)
    return;

  clutter_event_get_coords (begin_event, &self->drag_start_x, &self->drag_start_y);
  clutter_event_get_coords (trigger, &stage_x, &stage_y);
  backend = clutter_context_get_backend (clutter_actor_get_context (self->actor));
  time = clutter_event_get_time (trigger);

  /* Before the grab: it cancels the gesture, which frees its events */
  sprite = clutter_backend_get_sprite (backend, stage (), trigger);

  current_draggable = g_object_ref (self);

  self->grab = shell_global_push_modal (shell_global_get (), get_event_handler_actor (),
                                        SHELL_ACTION_MODE_NONE);
  if (!self->grab)
    {
      current_draggable = NULL;
      g_object_unref (self);
      return;
    }
  self->sprite = sprite;

  g_signal_emit (self, dg_signals[DRAG_BEGIN], 0, time);
  update_cursor (CLUTTER_CURSOR_NO_DROP);

  if (!self->actor)
    {
      update_cursor (CLUTTER_CURSOR_DEFAULT);
      drag_complete (self);
      return;
    }

  self->drag_x = stage_x;
  self->drag_y = stage_y;

  delegate = get_delegate (self->actor);
  self->drag_actor = NULL;
  if (delegate && SHELL_IS_DRAG_SOURCE (delegate))
    self->drag_actor = shell_drag_source_get_drag_actor (SHELL_DRAG_SOURCE (delegate));

  if (self->drag_actor)
    {
      ClutterActor *source;

      clutter_actor_add_child (ui, self->drag_actor);
      g_object_unref (self->drag_actor);
      clutter_actor_set_child_above_sibling (ui, self->drag_actor, NULL);
      shell_util_set_hidden_from_pick (self->drag_actor, TRUE);

      /* The drag actor need not be the source actor: it can stand for
       * part of it. To snap back right, know what it stands for. */
      source = shell_drag_source_get_drag_actor_source (SHELL_DRAG_SOURCE (delegate));
      if (source)
        {
          float src_x, src_y, w, h, x, y;

          self->drag_actor_source = source;
          clutter_actor_get_transformed_position (source, &src_x, &src_y);
          w = clutter_actor_get_width (self->drag_actor);
          h = clutter_actor_get_height (self->drag_actor);
          /* Dragged from the source: start over it; else center it on
           * the pointer */
          if (self->drag_start_x > src_x && self->drag_start_x <= src_x + w &&
              self->drag_start_y > src_y && self->drag_start_y <= src_y + h)
            {
              x = src_x;
              y = src_y;
            }
          else
            {
              x = self->drag_start_x - w / 2;
              y = self->drag_start_y - h / 2;
            }
          clutter_actor_set_position (self->drag_actor, x, y);
          g_signal_connect (source, "destroy", G_CALLBACK (on_drag_actor_source_destroy), self);
        }
      else
        {
          self->drag_actor_source = self->actor;
          g_signal_connect (self->actor, "destroy", G_CALLBACK (on_drag_actor_source_destroy), self);
        }
      self->drag_orig_parent = NULL;

      self->drag_offset_x = clutter_actor_get_x (self->drag_actor) - self->drag_start_x;
      self->drag_offset_y = clutter_actor_get_y (self->drag_actor) - self->drag_start_y;

      clutter_actor_get_transformed_size (self->drag_actor, &scaled_width, &scaled_height);
    }
  else
    {
      ClutterActorBox box;
      graphene_rect_t extents;

      self->drag_actor = self->actor;
      self->drag_actor_source = NULL;
      self->drag_orig_parent = clutter_actor_get_parent (self->actor);

      self->drag_actor_had_fixed_pos = clutter_actor_get_fixed_position_set (self->drag_actor);
      clutter_actor_get_allocation_box (self->drag_actor, &box);
      self->drag_orig_x = box.x1;
      self->drag_orig_y = box.y1;
      g_object_get (self->drag_actor,
                    "natural-width-set", &self->drag_actor_had_nat_width,
                    "natural-height-set", &self->drag_actor_had_nat_height,
                    NULL);
      self->drag_orig_width = clutter_actor_box_get_width (&box);
      self->drag_orig_height = clutter_actor_box_get_height (&box);
      clutter_actor_get_scale (self->drag_actor, &self->drag_orig_scale, NULL);

      /* Keep the size of actors allocated smaller than their natural size */
      clutter_actor_set_size (self->drag_actor, self->drag_orig_width, self->drag_orig_height);

      clutter_actor_get_transformed_extents (self->drag_actor, &extents);
      self->drag_offset_x = extents.origin.x - self->drag_start_x;
      self->drag_offset_y = extents.origin.y - self->drag_start_y;
      scaled_width = extents.size.width;
      scaled_height = extents.size.height;

      if (self->drag_orig_width > 0 && self->drag_orig_height > 0)
        clutter_actor_set_scale (self->drag_actor,
                                 scaled_width / self->drag_orig_width,
                                 scaled_height / self->drag_orig_height);

      g_object_ref (self->drag_actor);
      clutter_actor_remove_child (self->drag_orig_parent, self->drag_actor);
      clutter_actor_add_child (ui, self->drag_actor);
      g_object_unref (self->drag_actor);
      clutter_actor_set_child_above_sibling (ui, self->drag_actor, NULL);
      shell_util_set_hidden_from_pick (self->drag_actor, TRUE);

      g_signal_connect (self->drag_orig_parent, "destroy",
                        G_CALLBACK (on_drag_orig_parent_destroy), self);
    }

  g_signal_connect (self->drag_actor, "destroy", G_CALLBACK (on_drag_actor_destroy), self);

  self->drag_orig_opacity = clutter_actor_get_opacity (self->drag_actor);
  if (self->drag_actor_opacity >= 0)
    clutter_actor_set_opacity (self->drag_actor, self->drag_actor_opacity);

  clutter_actor_get_scale (self->drag_actor, &sx, NULL);
  self->snap_back_x = self->drag_start_x + self->drag_offset_x;
  self->snap_back_y = self->drag_start_y + self->drag_offset_y;
  self->snap_back_scale = sx;

  orig_offset_x = self->drag_offset_x;
  orig_offset_y = self->drag_offset_y;
  clutter_actor_get_translation (self->drag_actor, &trans_x, &trans_y, NULL);
  self->drag_offset_x -= trans_x;
  self->drag_offset_y -= trans_y;

  clutter_actor_set_position (self->drag_actor,
                              self->drag_x + self->drag_offset_x,
                              self->drag_y + self->drag_offset_y);

  if (self->drag_actor_max_size >= 0)
    {
      float current_size = MAX (scaled_width, scaled_height);

      if (current_size > self->drag_actor_max_size)
        {
          double scale = self->drag_actor_max_size / current_size;
          ClutterTransition *t;

          self->orig_scale = sx;
          self->orig_drag_offset_x = orig_offset_x;
          self->orig_drag_offset_y = orig_offset_y;
          self->trans_x = trans_x;
          self->trans_y = trans_y;

          /* The position changes as we scale around the drag point; a
           * position tween would fight the pointer, so follow each frame */
          shell_ease_float (self->drag_actor, "scale-x", scale * sx,
                            SHELL_DND_SCALE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                            on_scale_done, g_object_ref (self));
          shell_ease_float (self->drag_actor, "scale-y", scale * sx,
                            SHELL_DND_SCALE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
          t = clutter_actor_get_transition (self->drag_actor, "scale-x");
          if (t)
            g_signal_connect_object (t, "new-frame", G_CALLBACK (on_scale_new_frame), self, 0);
        }
    }
}

static ClutterActor *
pick_target_actor (ShellDraggable *self)
{
  return clutter_stage_get_actor_at_pos (stage (), CLUTTER_PICK_ALL,
                                         self->drag_x, self->drag_y);
}

static void
update_drag_hover (gpointer data)
{
  ShellDraggable *self = data;
  ShellDragMotionResult result;

  self->update_hover_id = 0;
  if (!self->drag_actor)
    return;

  result = shell_dnd_update_hover (shell_dnd_get_default (), source_delegate (self),
                                   self->drag_actor, pick_target_actor (self),
                                   self->drag_x, self->drag_y, 0);
  update_cursor (cursor_for_result (result));
}

static void
queue_update_drag_hover (ShellDraggable *self)
{
  if (self->update_hover_id)
    return;

  self->update_hover_id = g_idle_add_once (update_drag_hover, self);
  g_source_set_name_by_id (self->update_hover_id, "[nitronic] update drag hover");
}

static void
update_drag_position (ShellDraggable *self, const ClutterEvent *event)
{
  float x, y;

  clutter_event_get_coords (event, &x, &y);
  self->drag_x = x;
  self->drag_y = y;
  if (self->drag_actor)
    clutter_actor_set_position (self->drag_actor,
                                x + self->drag_offset_x,
                                y + self->drag_offset_y);
  queue_update_drag_hover (self);
}

static void
get_restore_location (ShellDraggable *self, float *x, float *y, double *scale)
{
  if (self->drag_actor_source && clutter_actor_is_visible (self->drag_actor_source))
    {
      float w;

      /* Snap the clone back to its source */
      clutter_actor_get_transformed_position (self->drag_actor_source, x, y);
      clutter_actor_get_transformed_size (self->drag_actor_source, &w, NULL);
      *scale = w && clutter_actor_get_width (self->drag_actor)
        ? w / clutter_actor_get_width (self->drag_actor) : 0;
    }
  else if (self->drag_orig_parent)
    {
      /* Snap back into the parent, which may have moved or scaled */
      float px, py;
      double parent_scale = real_actor_scale (self->drag_orig_parent);

      clutter_actor_get_transformed_position (self->drag_orig_parent, &px, &py);
      *x = px + parent_scale * self->drag_orig_x;
      *y = py + parent_scale * self->drag_orig_y;
      *scale = self->drag_orig_scale * parent_scale;
    }
  else
    {
      /* Snap back to the original stage position */
      *x = self->snap_back_x;
      *y = self->snap_back_y;
      *scale = self->snap_back_scale;
    }
}

static void
on_animation_complete (ShellDraggable *self, guint32 time)
{
  if (self->drag_orig_parent && self->drag_actor)
    {
      ClutterActor *actor = g_object_ref (self->drag_actor);

      clutter_actor_remove_child (ui_group (), actor);
      clutter_actor_add_child (self->drag_orig_parent, actor);
      clutter_actor_set_scale (actor, self->drag_orig_scale, self->drag_orig_scale);
      if (self->drag_actor_had_fixed_pos)
        clutter_actor_set_position (actor, self->drag_orig_x, self->drag_orig_y);
      else
        clutter_actor_set_fixed_position_set (actor, FALSE);
      if (self->drag_actor_had_nat_width)
        clutter_actor_set_width (actor, -1);
      if (self->drag_actor_had_nat_height)
        clutter_actor_set_height (actor, -1);
      g_object_unref (actor);
    }
  else if (self->drag_actor)
    {
      clutter_actor_destroy (self->drag_actor);
    }

  g_signal_emit (self, dg_signals[DRAG_END], 0, time, FALSE);
  finish_animation (self);
}

static void
on_drag_end_animation_stopped (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellDraggable *self = data;

  if (self->animation_in_progress)
    on_animation_complete (self, self->animation_time);
  g_object_unref (self);
}

static void
animate_drag_end (ShellDraggable *self,
                  guint32         time,
                  gboolean        move,
                  float           x,
                  float           y,
                  double          scale,
                  guint           duration)
{
  self->animation_in_progress = TRUE;
  self->animation_time = time;

  if (move)
    {
      shell_ease_float (self->drag_actor, "x", x, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (self->drag_actor, "y", y, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (self->drag_actor, "scale-x", scale, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (self->drag_actor, "scale-y", scale, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    }
  shell_ease_opacity (self->drag_actor, self->drag_orig_opacity, duration, CLUTTER_EASE_OUT_QUAD,
                      on_drag_end_animation_stopped, g_object_ref (self));
}

static void
restore_drag_actor (ShellDraggable *self, guint32 time)
{
  float x, y;
  double scale;

  get_restore_location (self, &x, &y, &scale);

  /* Fade the actor back in at its original location */
  clutter_actor_set_position (self->drag_actor, x, y);
  clutter_actor_set_scale (self->drag_actor, scale, scale);
  clutter_actor_set_opacity (self->drag_actor, 0);

  animate_drag_end (self, time, FALSE, 0, 0, 0, SHELL_DND_REVERT_ANIMATION_TIME);
}

static void
cancel_drag (ShellDraggable *self, guint32 time)
{
  float x, y;
  double scale;

  g_signal_emit (self, dg_signals[DRAG_CANCELLED], 0, time);

  if (!self->drag_actor)
    {
      update_cursor (CLUTTER_CURSOR_DEFAULT);
      drag_complete (self);
      g_signal_emit (self, dg_signals[DRAG_END], 0, time, FALSE);
      return;
    }

  get_restore_location (self, &x, &y, &scale);
  animate_drag_end (self, time, TRUE, x, y, scale, SHELL_DND_SNAP_BACK_ANIMATION_TIME);
}

static void
drag_actor_dropped (ShellDraggable *self, const ClutterEvent *event)
{
  g_autoptr (ShellDropEvent) drop = NULL;
  ClutterActor *target;
  GObject *source = source_delegate (self);
  float drop_x, drop_y;
  guint32 time = clutter_event_get_time (event);
  ShellDragDropResult result = SHELL_DRAG_DROP_RESULT_CONTINUE;

  /* A drop target may rebuild the view that owns the source (a folder
   * losing an app redisplays the grid): keep it alive through the drop */
  g_autoptr (GObject) source_ref = source ? g_object_ref (source) : NULL;

  if (!self->drag_actor)
    return;

  clutter_event_get_coords (event, &drop_x, &drop_y);
  target = clutter_stage_get_actor_at_pos (stage (), CLUTTER_PICK_ALL, drop_x, drop_y);

  /* Monitors see the drop once, with the innermost target; they can walk
   * the parents themselves */
  drop = g_object_new (SHELL_TYPE_DROP_EVENT, NULL);
  drop->drop_actor = g_object_ref (self->drag_actor);
  drop->target_actor = target ? g_object_ref (target) : NULL;
  drop->event = clutter_event_copy (event);
  g_signal_emit (shell_dnd_get_default (), dnd_signals[DRAG_DROP], 0, drop, &result);
  if (result != SHELL_DRAG_DROP_RESULT_CONTINUE)
    return;

  /* Too late to cancel by destroying the drag actor now: its fate is up
   * to accept_drop and its side effects */
  self->drag_cancellable = FALSE;

  target = drop->target_actor ? g_object_ref (drop->target_actor) : NULL;
  while (target)
    {
      GObject *delegate = get_delegate (target);
      ClutterActor *parent;

      if (delegate && SHELL_IS_DROP_TARGET (delegate))
        {
          float tx = 0, ty = 0;

          clutter_actor_transform_stage_point (target, drop_x, drop_y, &tx, &ty);
          if (shell_drop_target_accept_drop (SHELL_DROP_TARGET (delegate), source,
                                             self->drag_actor, tx, ty, time))
            {
              g_object_unref (target);

              /* Accepted without taking the actor: handle it ourselves */
              if (self->drag_actor &&
                  clutter_actor_get_parent (self->drag_actor) == ui_group ())
                {
                  if (self->restore_on_success)
                    {
                      restore_drag_actor (self, time);
                      return;
                    }
                  clutter_actor_destroy (self->drag_actor);
                }

              update_cursor (CLUTTER_CURSOR_DEFAULT);
              g_signal_emit (self, dg_signals[DRAG_END], 0, time, TRUE);
              drag_complete (self);
              return;
            }
        }
      parent = clutter_actor_get_parent (target);
      g_set_object (&target, parent);
    }

  /* No target: cancel */
  cancel_drag (self, time);
}

static gboolean
on_event (ClutterActor *actor, ClutterEvent *event, gpointer data)
{
  g_autoptr (ShellDraggable) self = NULL;
  ClutterEventType type = clutter_event_type (event);
  ClutterBackend *backend;

  if (!current_draggable)
    return CLUTTER_EVENT_PROPAGATE;

  self = g_object_ref (current_draggable);

  if (type == CLUTTER_KEY_PRESS)
    {
      if (clutter_event_get_key_symbol (event) == CLUTTER_KEY_Escape)
        cancel_drag (self, clutter_event_get_time (event));
      return CLUTTER_EVENT_PROPAGATE;
    }

  backend = clutter_context_get_backend (clutter_actor_get_context (actor));
  if (clutter_backend_get_sprite (backend, stage (), event) != self->sprite)
    return CLUTTER_EVENT_PROPAGATE;

  if (type == CLUTTER_BUTTON_RELEASE || type == CLUTTER_TOUCH_END)
    drag_actor_dropped (self, event);

  if ((type == CLUTTER_MOTION || type == CLUTTER_TOUCH_UPDATE) && current_draggable == self)
    update_drag_position (self, event);

  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_actor_destroy (ClutterActor *actor, ShellDraggable *self)
{
  g_clear_object (&self->gesture);
  g_clear_weak_pointer (&self->actor);
}

static void
shell_draggable_constructed (GObject *object)
{
  ShellDraggable *self = SHELL_DRAGGABLE (object);

  G_OBJECT_CLASS (shell_draggable_parent_class)->constructed (object);

  g_return_if_fail (self->actor != NULL);

  self->gesture = g_object_new (st_dnd_start_gesture_get_type (),
                                "manual-mode", self->manual_mode,
                                "timeout-threshold", self->timeout_threshold,
                                NULL);
  g_object_ref_sink (self->gesture);
  g_signal_connect_object (self->gesture, "recognize", G_CALLBACK (gesture_recognized), self, 0);
  clutter_actor_add_action (self->actor, CLUTTER_ACTION (self->gesture));
  g_signal_connect_object (self->actor, "destroy", G_CALLBACK (on_actor_destroy), self, 0);
}

static void
shell_draggable_dispose (GObject *object)
{
  ShellDraggable *self = SHELL_DRAGGABLE (object);

  g_clear_handle_id (&self->update_hover_id, g_source_remove);
  g_clear_object (&self->gesture);
  g_clear_weak_pointer (&self->actor);

  G_OBJECT_CLASS (shell_draggable_parent_class)->dispose (object);
}

static void
shell_draggable_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellDraggable *self = SHELL_DRAGGABLE (object);

  switch (prop_id)
    {
    case DG_PROP_ACTOR:
      g_set_weak_pointer (&self->actor, g_value_get_object (value));
      break;
    case DG_PROP_MANUAL_MODE:
      self->manual_mode = g_value_get_boolean (value);
      break;
    case DG_PROP_TIMEOUT_THRESHOLD:
      self->timeout_threshold = g_value_get_uint (value);
      break;
    case DG_PROP_RESTORE_ON_SUCCESS:
      self->restore_on_success = g_value_get_boolean (value);
      break;
    case DG_PROP_DRAG_ACTOR_MAX_SIZE:
      self->drag_actor_max_size = g_value_get_int (value);
      break;
    case DG_PROP_DRAG_ACTOR_OPACITY:
      self->drag_actor_opacity = g_value_get_int (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_draggable_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellDraggable *self = SHELL_DRAGGABLE (object);

  switch (prop_id)
    {
    case DG_PROP_ACTOR:
      g_value_set_object (value, self->actor);
      break;
    case DG_PROP_MANUAL_MODE:
      g_value_set_boolean (value, self->manual_mode);
      break;
    case DG_PROP_TIMEOUT_THRESHOLD:
      g_value_set_uint (value, self->timeout_threshold);
      break;
    case DG_PROP_RESTORE_ON_SUCCESS:
      g_value_set_boolean (value, self->restore_on_success);
      break;
    case DG_PROP_DRAG_ACTOR_MAX_SIZE:
      g_value_set_int (value, self->drag_actor_max_size);
      break;
    case DG_PROP_DRAG_ACTOR_OPACITY:
      g_value_set_int (value, self->drag_actor_opacity);
      break;
    case DG_PROP_START_GESTURE:
      g_value_set_object (value, self->gesture);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_draggable_class_init (ShellDraggableClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags flags = G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS;

  object_class->constructed = shell_draggable_constructed;
  object_class->dispose = shell_draggable_dispose;
  object_class->set_property = shell_draggable_set_property;
  object_class->get_property = shell_draggable_get_property;

  dg_props[DG_PROP_ACTOR] =
    g_param_spec_object ("actor", NULL, NULL, CLUTTER_TYPE_ACTOR, flags);
  /* Do not start dragging on click; st_dnd_start_gesture_start_drag() does */
  dg_props[DG_PROP_MANUAL_MODE] =
    g_param_spec_boolean ("manual-mode", NULL, NULL, FALSE, flags);
  dg_props[DG_PROP_TIMEOUT_THRESHOLD] =
    g_param_spec_uint ("timeout-threshold", NULL, NULL, 0, G_MAXUINT, 0, flags);
  /* Put the actor back with an animation after a successful drop that
   * did not take it */
  dg_props[DG_PROP_RESTORE_ON_SUCCESS] =
    g_param_spec_boolean ("restore-on-success", NULL, NULL, FALSE, flags);
  /* Scale the drag actor down to at most this many pixels; -1 for no limit */
  dg_props[DG_PROP_DRAG_ACTOR_MAX_SIZE] =
    g_param_spec_int ("drag-actor-max-size", NULL, NULL, -1, G_MAXINT, -1, flags);
  /* Opacity of the drag actor while dragged; -1 to keep it */
  dg_props[DG_PROP_DRAG_ACTOR_OPACITY] =
    g_param_spec_int ("drag-actor-opacity", NULL, NULL, -1, 255, -1, flags);
  dg_props[DG_PROP_START_GESTURE] =
    g_param_spec_object ("start-gesture", NULL, NULL, st_dnd_start_gesture_get_type (),
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, DG_N_PROPS, dg_props);

  dg_signals[DRAG_BEGIN] =
    g_signal_new ("drag-begin", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
  dg_signals[DRAG_CANCELLED] =
    g_signal_new ("drag-cancelled", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
  /* time, whether the drop succeeded */
  dg_signals[DRAG_END] =
    g_signal_new ("drag-end", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_UINT, G_TYPE_BOOLEAN);
}

static void
shell_draggable_init (ShellDraggable *self)
{
  self->drag_actor_max_size = -1;
  self->drag_actor_opacity = -1;
  self->drag_cancellable = TRUE;
}

/**
 * shell_draggable_new:
 * @actor: the actor to make draggable
 *
 * Makes @actor draggable with default settings; use g_object_new() for the
 * others. A drag uses the #ShellDragSource of @actor's delegate if any.
 * When the drag actor is @actor itself and the drop succeeds, its scale
 * and opacity are not reset: a target reusing it has to.
 *
 * Returns: (transfer full): a new #ShellDraggable
 */
ShellDraggable *
shell_draggable_new (ClutterActor *actor)
{
  return g_object_new (SHELL_TYPE_DRAGGABLE, "actor", actor, NULL);
}

/**
 * shell_draggable_get_actor:
 * @self: a #ShellDraggable
 *
 * Returns: (transfer none) (nullable): the draggable actor
 */
ClutterActor *
shell_draggable_get_actor (ShellDraggable *self)
{
  return self->actor;
}

/**
 * shell_draggable_get_start_gesture:
 * @self: a #ShellDraggable
 *
 * Returns: (transfer none) (nullable): the gesture starting drags
 */
StDndStartGesture *
shell_draggable_get_start_gesture (ShellDraggable *self)
{
  return self->gesture;
}

/* ShellXdndHandler */

struct _ShellXdndHandler
{
  GObject parent_instance;

  /* Shows the window under the cursor (the drag icon) while the window
   * group is hidden, as in the overview */
  ClutterActor *cursor_window_clone;
  /* Drag actor without a cursor window clone */
  ClutterActor *dummy;
  gboolean active;
};

G_DEFINE_FINAL_TYPE (ShellXdndHandler, shell_xdnd_handler, G_TYPE_OBJECT)

enum
{
  XDND_DRAG_BEGIN,
  XDND_DRAG_END,
  XDND_N_SIGNALS
};

static guint xdnd_signals[XDND_N_SIGNALS];

static void
sync_cursor_window_clone (ShellXdndHandler *self)
{
  ShellGlobal *global = shell_global_get ();
  gboolean needs_clone =
    !clutter_actor_is_visible (shell_global_get_window_group (global)) &&
    !shell_session_mode_get_is_locked (shell_session_mode_get_default ());

  if (needs_clone)
    {
      GList *windows;
      ClutterActor *cursor_window;
      ClutterConstraint *constraint;

      if (self->cursor_window_clone)
        return;

      windows = shell_global_get_window_actors (global);
      if (!windows)
        return;
      cursor_window = g_list_last (windows)->data;
      g_list_free (windows);

      /* FIXME: more reliable way? */
      if (!meta_window_is_override_redirect (
            meta_window_actor_get_meta_window (META_WINDOW_ACTOR (cursor_window))))
        return;

      self->cursor_window_clone = clutter_clone_new (cursor_window);
      clutter_actor_add_child (ui_group (), self->cursor_window_clone);
      /* Keep the clone where the source is */
      constraint = clutter_bind_constraint_new (cursor_window, CLUTTER_BIND_POSITION, 0);
      clutter_actor_add_constraint (self->cursor_window_clone, constraint);
    }
  else
    {
      if (self->cursor_window_clone)
        {
          clutter_actor_destroy (self->cursor_window_clone);
          self->cursor_window_clone = NULL;
        }
    }
}

static void
on_session_mode_updated (ShellXdndHandler *self)
{
  ClutterActor *feedback_group;

  sync_cursor_window_clone (self);

  feedback_group = meta_compositor_get_feedback_group (shell_global_get_compositor (shell_global_get ()));
  shell_actor_set_visible (feedback_group,
                           !shell_session_mode_get_is_locked (shell_session_mode_get_default ()));
}

static void
on_dnd_enter (MetaDnd *dnd, ShellXdndHandler *self)
{
  if (!self->active)
    {
      self->active = TRUE;
      g_signal_connect_object (shell_global_get_window_group (shell_global_get ()), "notify::visible",
                               G_CALLBACK (sync_cursor_window_clone), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (shell_session_mode_get_default (), "updated",
                               G_CALLBACK (on_session_mode_updated), self, G_CONNECT_SWAPPED);
    }

  g_signal_emit (self, xdnd_signals[XDND_DRAG_BEGIN], 0,
                 shell_global_get_current_time (shell_global_get ()));
}

/* The user ended the drag (released the button) */
static void
on_dnd_leave (MetaDnd *dnd, ShellXdndHandler *self)
{
  if (self->active)
    {
      self->active = FALSE;
      g_signal_handlers_disconnect_by_func (shell_global_get_window_group (shell_global_get ()),
                                            sync_cursor_window_clone, self);
      g_signal_handlers_disconnect_by_func (shell_session_mode_get_default (),
                                            on_session_mode_updated, self);
    }

  if (self->cursor_window_clone)
    {
      clutter_actor_destroy (self->cursor_window_clone);
      self->cursor_window_clone = NULL;
    }

  clutter_actor_show (meta_compositor_get_feedback_group (shell_global_get_compositor (shell_global_get ())));

  g_signal_emit (self, xdnd_signals[XDND_DRAG_END], 0);
}

static void
on_dnd_position_change (MetaDnd *dnd, int x, int y, ShellXdndHandler *self)
{
  ClutterActor *picked = clutter_stage_get_actor_at_pos (stage (), CLUTTER_PICK_REACTIVE, x, y);

  /* Keep the cursor window on top */
  if (self->cursor_window_clone)
    clutter_actor_set_child_above_sibling (ui_group (), self->cursor_window_clone, NULL);

  shell_dnd_update_hover (shell_dnd_get_default (), G_OBJECT (self),
                          self->cursor_window_clone ? self->cursor_window_clone : self->dummy,
                          picked, x, y,
                          shell_global_get_current_time (shell_global_get ()));
}

static void
shell_xdnd_handler_class_init (ShellXdndHandlerClass *klass)
{
  xdnd_signals[XDND_DRAG_BEGIN] =
    g_signal_new ("drag-begin", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
  xdnd_signals[XDND_DRAG_END] =
    g_signal_new ("drag-end", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_xdnd_handler_init (ShellXdndHandler *self)
{
  MetaDnd *dnd = meta_backend_get_dnd (shell_global_get_backend (shell_global_get ()));

  self->dummy = clutter_actor_new ();
  clutter_actor_set_size (self->dummy, 1, 1);
  clutter_actor_set_opacity (self->dummy, 0);
  clutter_actor_add_child (ui_group (), self->dummy);
  clutter_actor_hide (self->dummy);

  g_signal_connect_object (dnd, "dnd-enter", G_CALLBACK (on_dnd_enter), self, 0);
  g_signal_connect_object (dnd, "dnd-position-change", G_CALLBACK (on_dnd_position_change), self, 0);
  g_signal_connect_object (dnd, "dnd-leave", G_CALLBACK (on_dnd_leave), self, 0);
}

/**
 * shell_xdnd_handler_get_default:
 *
 * Needs the layout manager started.
 *
 * Returns: (transfer none): the handler of drags from applications
 */
ShellXdndHandler *
shell_xdnd_handler_get_default (void)
{
  static ShellXdndHandler *instance;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_XDND_HANDLER, NULL);
  return instance;
}
