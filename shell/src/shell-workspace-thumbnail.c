/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The workspace thumbnails of the overview: small live copies of each
 * workspace, to switch to, and to drop windows and apps on. Dropping
 * between two thumbnails creates a workspace there.
 * Replaces js/ui/workspaceThumbnail.js.
 */

#include "config.h"

#include <math.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>

#include "shell-dnd.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "shell-util.h"
#include "shell-window-manager.h"
#include "shell-workspace-thumbnail.h"
#include "shell-schemas.h"

#define NUM_WORKSPACES_THRESHOLD 2

#define RESCALE_ANIMATION_TIME 200
#define SLIDE_ANIMATION_TIME 200

/* Dropping near the edge of a thumbnail creates a workspace there, so the
 * placeholder need not be hit exactly */
#define WORKSPACE_CUT_SIZE 10

#define WORKSPACE_KEEP_ALIVE_TIME 100

/* ThumbnailWindowClone: a window in a thumbnail */

#define SHELL_TYPE_THUMBNAIL_WINDOW_CLONE (shell_thumbnail_window_clone_get_type ())
G_DECLARE_FINAL_TYPE (ShellThumbnailWindowClone, shell_thumbnail_window_clone,
                      SHELL, THUMBNAIL_WINDOW_CLONE, ClutterActor)

struct _ShellThumbnailWindowClone
{
  ClutterActor parent_instance;

  ClutterActor *clone;         /* sizes the actor */
  ClutterActor *real_window;
  MetaWindow *meta_window;
  ShellDraggable *draggable;
  ShellThumbnailWindowClone *stack_above;   /* weak */
  gboolean in_drag;
  gboolean destroyed;
};

static void clone_drag_source_init (ShellDragSourceInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellThumbnailWindowClone, shell_thumbnail_window_clone, CLUTTER_TYPE_ACTOR,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DRAG_SOURCE, clone_drag_source_init))

enum
{
  CLONE_DRAG_BEGIN,
  CLONE_DRAG_CANCELLED,
  CLONE_DRAG_END,
  CLONE_SELECTED,
  CLONE_N_SIGNALS
};

static guint clone_signals[CLONE_N_SIGNALS];

static void
clone_get_preferred_width (ClutterActor *actor, float for_height, float *min, float *nat)
{
  clutter_actor_get_preferred_width (SHELL_THUMBNAIL_WINDOW_CLONE (actor)->clone, for_height, min, nat);
}

static void
clone_get_preferred_height (ClutterActor *actor, float for_width, float *min, float *nat)
{
  clutter_actor_get_preferred_height (SHELL_THUMBNAIL_WINDOW_CLONE (actor)->clone, for_width, min, nat);
}

static void
clone_destroy (ClutterActor *actor)
{
  ShellThumbnailWindowClone *self = SHELL_THUMBNAIL_WINDOW_CLONE (actor);

  if (!self->destroyed)
    {
      self->destroyed = TRUE;
      shell_dnd_set_delegate (actor, NULL);
      g_signal_handlers_disconnect_by_data (self->real_window, self);
      if (self->in_drag)
        {
          g_signal_emit (self, clone_signals[CLONE_DRAG_END], 0);
          self->in_drag = FALSE;
        }
    }

  CLUTTER_ACTOR_CLASS (shell_thumbnail_window_clone_parent_class)->destroy (actor);
}

static void
clone_dispose (GObject *object)
{
  ShellThumbnailWindowClone *self = SHELL_THUMBNAIL_WINDOW_CLONE (object);

  g_clear_object (&self->draggable);
  g_clear_object (&self->meta_window);
  g_clear_weak_pointer (&self->stack_above);

  G_OBJECT_CLASS (shell_thumbnail_window_clone_parent_class)->dispose (object);
}

static void
shell_thumbnail_window_clone_class_init (ShellThumbnailWindowCloneClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->dispose = clone_dispose;
  actor_class->get_preferred_width = clone_get_preferred_width;
  actor_class->get_preferred_height = clone_get_preferred_height;
  actor_class->destroy = clone_destroy;

  clone_signals[CLONE_DRAG_BEGIN] =
    g_signal_new ("drag-begin", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  clone_signals[CLONE_DRAG_CANCELLED] =
    g_signal_new ("drag-cancelled", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  clone_signals[CLONE_DRAG_END] =
    g_signal_new ("drag-end", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  clone_signals[CLONE_SELECTED] =
    g_signal_new ("selected", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
}

static void
shell_thumbnail_window_clone_init (ShellThumbnailWindowClone *self)
{
}

static MetaWindow *
clone_get_meta_window (ShellDragSource *source)
{
  return SHELL_THUMBNAIL_WINDOW_CLONE (source)->meta_window;
}

static void
clone_drag_source_init (ShellDragSourceInterface *iface)
{
  iface->get_meta_window = clone_get_meta_window;
}

static void
clone_on_position_changed (ShellThumbnailWindowClone *self)
{
  clutter_actor_set_position (CLUTTER_ACTOR (self),
                              clutter_actor_get_x (self->real_window),
                              clutter_actor_get_y (self->real_window));
}

static void
clone_on_real_window_destroy (ShellThumbnailWindowClone *self)
{
  /* The clone first, so it never shows a destroyed window */
  clutter_actor_destroy (self->clone);
  clutter_actor_destroy (CLUTTER_ACTOR (self));
}

static void
update_dialog_position (ShellThumbnailWindowClone *self, ClutterActor *real_dialog, ClutterActor *clone)
{
  MetaWindow *dialog = meta_window_actor_get_meta_window (META_WINDOW_ACTOR (real_dialog));
  MtkRectangle dialog_rect, rect;

  meta_window_get_frame_rect (dialog, &dialog_rect);
  meta_window_get_frame_rect (self->meta_window, &rect);
  clutter_actor_set_position (clone, dialog_rect.x - rect.x, dialog_rect.y - rect.y);
}

static void
on_dialog_position_changed (ClutterActor *real_dialog, GParamSpec *pspec, ClutterActor *clone)
{
  ShellThumbnailWindowClone *self = SHELL_THUMBNAIL_WINDOW_CLONE (clutter_actor_get_parent (clone));

  if (self)
    update_dialog_position (self, real_dialog, clone);
}

static void
clone_add_attached_dialog (ShellThumbnailWindowClone *self, MetaWindow *dialog)
{
  ClutterActor *real_dialog = CLUTTER_ACTOR (meta_window_get_compositor_private (dialog));
  ClutterActor *clone;

  if (!real_dialog)
    return;

  clone = clutter_clone_new (real_dialog);
  update_dialog_position (self, real_dialog, clone);
  g_signal_connect_object (real_dialog, "notify::position",
                           G_CALLBACK (on_dialog_position_changed), clone, 0);
  g_signal_connect_object (real_dialog, "destroy",
                           G_CALLBACK (clutter_actor_destroy), clone, G_CONNECT_SWAPPED);
  clutter_actor_add_child (CLUTTER_ACTOR (self), clone);
}

static gboolean
clone_add_dialogs (MetaWindow *window, gpointer data)
{
  ShellThumbnailWindowClone *self = data;

  if (!meta_window_get_compositor_private (window))
    return FALSE;
  if (!meta_window_is_attached_dialog (window))
    return FALSE;

  clone_add_attached_dialog (self, window);
  meta_window_foreach_transient (window, clone_add_dialogs, self);
  return TRUE;
}

/* The clone just below us, following DND reparenting */
static ShellThumbnailWindowClone *
clone_get_actual_stack_above (ShellThumbnailWindowClone *self)
{
  if (!self->stack_above)
    return NULL;

  if (self->in_drag)
    return self->stack_above->destroyed ? NULL : clone_get_actual_stack_above (self->stack_above);

  return self->stack_above;
}

static void
clone_set_stack_above (ShellThumbnailWindowClone *self, ShellThumbnailWindowClone *above)
{
  ClutterActor *parent;
  ShellThumbnailWindowClone *actual;

  g_set_weak_pointer (&self->stack_above, above);

  /* Applied when the drag ends and windows are restacked */
  if (above->in_drag)
    return;

  parent = clutter_actor_get_parent (CLUTTER_ACTOR (self));
  if (!parent)
    return;

  actual = clone_get_actual_stack_above (self);
  if (!actual)
    clutter_actor_set_child_below_sibling (parent, CLUTTER_ACTOR (self), NULL);
  else
    clutter_actor_set_child_above_sibling (parent, CLUTTER_ACTOR (self), CLUTTER_ACTOR (actual));
}

static void
clone_on_drag_begin (ShellThumbnailWindowClone *self)
{
  self->in_drag = TRUE;
  g_signal_emit (self, clone_signals[CLONE_DRAG_BEGIN], 0);
}

static void
clone_on_drag_cancelled (ShellThumbnailWindowClone *self)
{
  g_signal_emit (self, clone_signals[CLONE_DRAG_CANCELLED], 0);
}

static void
clone_on_drag_end (ShellThumbnailWindowClone *self)
{
  /* Without a parent the drop succeeded: a new clone replaces us */
  ClutterActor *parent = clutter_actor_get_parent (CLUTTER_ACTOR (self));

  self->in_drag = FALSE;

  if (parent)
    {
      if (!self->stack_above)
        clutter_actor_set_child_below_sibling (parent, CLUTTER_ACTOR (self), NULL);
      else
        clutter_actor_set_child_above_sibling (parent, CLUTTER_ACTOR (self),
                                               CLUTTER_ACTOR (self->stack_above));
    }

  g_signal_emit (self, clone_signals[CLONE_DRAG_END], 0);
}

static void
clone_on_click (ShellThumbnailWindowClone *self)
{
  g_signal_emit (self, clone_signals[CLONE_SELECTED], 0, clutter_get_current_event_time ());
}

static ShellThumbnailWindowClone *
shell_thumbnail_window_clone_new (ClutterActor *real_window)
{
  ShellThumbnailWindowClone *self = g_object_new (SHELL_TYPE_THUMBNAIL_WINDOW_CLONE,
                                                  "reactive", TRUE,
                                                  NULL);
  ClutterAction *click;

  clutter_actor_set_layout_manager (CLUTTER_ACTOR (self), clutter_fixed_layout_new ());
  shell_dnd_set_delegate (CLUTTER_ACTOR (self), G_OBJECT (self));

  self->clone = clutter_clone_new (real_window);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->clone);
  self->real_window = real_window;
  self->meta_window = g_object_ref (meta_window_actor_get_meta_window (META_WINDOW_ACTOR (real_window)));

  g_signal_connect_object (real_window, "notify::position",
                           G_CALLBACK (clone_on_position_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (real_window, "destroy",
                           G_CALLBACK (clone_on_real_window_destroy), self, G_CONNECT_SWAPPED);
  clone_on_position_changed (self);

  self->draggable = g_object_new (SHELL_TYPE_DRAGGABLE,
                                  "actor", self,
                                  "restore-on-success", TRUE,
                                  NULL);
  g_signal_connect_object (self->draggable, "drag-begin",
                           G_CALLBACK (clone_on_drag_begin), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->draggable, "drag-cancelled",
                           G_CALLBACK (clone_on_drag_cancelled), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->draggable, "drag-end",
                           G_CALLBACK (clone_on_drag_end), self, G_CONNECT_SWAPPED);

  click = clutter_click_gesture_new ();
  g_signal_connect_object (click, "recognize", G_CALLBACK (clone_on_click), self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), click);

  meta_window_foreach_transient (self->meta_window, clone_add_dialogs, self);

  return self;
}

/* ShellWorkspaceThumbnail: one workspace */

typedef enum
{
  THUMBNAIL_STATE_NEW,
  THUMBNAIL_STATE_EXPANDING,
  THUMBNAIL_STATE_EXPANDED,
  THUMBNAIL_STATE_ANIMATING_IN,
  THUMBNAIL_STATE_NORMAL,
  THUMBNAIL_STATE_REMOVING,
  THUMBNAIL_STATE_ANIMATING_OUT,
  THUMBNAIL_STATE_ANIMATED_OUT,
  THUMBNAIL_STATE_COLLAPSING,
  THUMBNAIL_STATE_DESTROYED,
  THUMBNAIL_N_STATES
} ThumbnailState;

#define SHELL_TYPE_WORKSPACE_THUMBNAIL (shell_workspace_thumbnail_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspaceThumbnail, shell_workspace_thumbnail,
                      SHELL, WORKSPACE_THUMBNAIL, StWidget)

struct _ShellWorkspaceThumbnail
{
  StWidget parent_instance;

  MetaWorkspace *meta_workspace;
  int monitor_index;
  ThumbnailState state;
  gboolean removed;
  gboolean untracked;   /* kept while the overview is hidden */

  ClutterActor *viewport;
  ClutterActor *contents;

  GPtrArray *windows;      /* ShellThumbnailWindowClone */
  GPtrArray *all_windows;  /* MetaWindow, watched for minimizing */

  double slide_position;
  double collapse_fraction;
};

G_DEFINE_FINAL_TYPE (ShellWorkspaceThumbnail, shell_workspace_thumbnail, ST_TYPE_WIDGET)

enum
{
  THUMB_PROP_0,
  THUMB_PROP_COLLAPSE_FRACTION,
  THUMB_PROP_SLIDE_POSITION,
  THUMB_N_PROPS
};

static GParamSpec *thumb_props[THUMB_N_PROPS];

static void thumbnail_do_add_window (ShellWorkspaceThumbnail *self, MetaWindow *window);

static void
thumbnail_set_porthole (ShellWorkspaceThumbnail *self, const graphene_rect_t *porthole)
{
  clutter_actor_set_size (self->viewport, porthole->size.width, porthole->size.height);
  clutter_actor_set_position (self->contents, -porthole->origin.x, -porthole->origin.y);
}

static int
thumbnail_lookup_index (ShellWorkspaceThumbnail *self, MetaWindow *window)
{
  for (guint i = 0; i < self->windows->len; i++)
    {
      ShellThumbnailWindowClone *clone = g_ptr_array_index (self->windows, i);

      if (clone->meta_window == window)
        return i;
    }
  return -1;
}

static void
thumbnail_sync_stacking (ShellWorkspaceThumbnail *self, GHashTable *indices)
{
  GPtrArray *w = self->windows;

  /* Insertion sort by stacking index */
  for (guint i = 1; i < w->len; i++)
    {
      ShellThumbnailWindowClone *clone = w->pdata[i];
      int idx = GPOINTER_TO_INT (g_hash_table_lookup (indices,
                                                      GUINT_TO_POINTER (meta_window_get_stable_sequence (clone->meta_window))));
      guint j = i;

      while (j > 0)
        {
          ShellThumbnailWindowClone *prev = w->pdata[j - 1];
          int prev_idx = GPOINTER_TO_INT (g_hash_table_lookup (indices,
                                                               GUINT_TO_POINTER (meta_window_get_stable_sequence (prev->meta_window))));
          if (prev_idx <= idx)
            break;
          w->pdata[j] = w->pdata[j - 1];
          j--;
        }
      w->pdata[j] = clone;
    }

  for (guint i = 1; i < w->len; i++)
    clone_set_stack_above (w->pdata[i], w->pdata[i - 1]);
}

static ShellThumbnailWindowClone *
thumbnail_remove_window_clone (ShellWorkspaceThumbnail *self, MetaWindow *window)
{
  int index = thumbnail_lookup_index (self, window);

  if (index < 0)
    return NULL;
  return g_ptr_array_steal_index (self->windows, index);
}

static void
thumbnail_do_remove_window (ShellWorkspaceThumbnail *self, MetaWindow *window)
{
  ShellThumbnailWindowClone *clone = thumbnail_remove_window_clone (self, window);

  if (clone)
    clutter_actor_destroy (CLUTTER_ACTOR (clone));
}

static gboolean
thumbnail_is_my_window (ShellWorkspaceThumbnail *self, MetaWindow *window)
{
  return meta_window_located_on_workspace (window, self->meta_workspace) &&
         meta_window_get_monitor (window) == self->monitor_index;
}

static gboolean
is_overview_window (MetaWindow *window)
{
  return !meta_window_is_skip_taskbar (window) && meta_window_showing_on_its_workspace (window);
}

static void
thumbnail_activate (ShellWorkspaceThumbnail *self, guint32 time)
{
  if (self->state > THUMBNAIL_STATE_NORMAL)
    return;

  /* A click on the current workspace goes back to the main view */
  if (shell_util_workspace_is_active (self->meta_workspace))
    shell_overview_hide (shell_overview_get_default ());
  else
    meta_workspace_activate (self->meta_workspace, time);
}

static void
on_clone_selected (ShellThumbnailWindowClone *clone, guint time, ShellWorkspaceThumbnail *self)
{
  thumbnail_activate (self, time);
}

static void
on_clone_drag_begin (ShellThumbnailWindowClone *clone)
{
  shell_overview_begin_window_drag (shell_overview_get_default (), clone->meta_window);
}

static void
on_clone_drag_cancelled (ShellThumbnailWindowClone *clone)
{
  shell_overview_cancelled_window_drag (shell_overview_get_default (), clone->meta_window);
}

static void
on_clone_drag_end (ShellThumbnailWindowClone *clone)
{
  shell_overview_end_window_drag (shell_overview_get_default (), clone->meta_window);
}

static void
on_clone_destroyed (ShellThumbnailWindowClone *clone, ShellWorkspaceThumbnail *self)
{
  thumbnail_remove_window_clone (self, clone->meta_window);
}

static void
thumbnail_add_window_clone (ShellWorkspaceThumbnail *self, ClutterActor *real_window)
{
  ShellThumbnailWindowClone *clone = shell_thumbnail_window_clone_new (real_window);

  g_signal_connect_object (clone, "selected", G_CALLBACK (on_clone_selected), self, 0);
  g_signal_connect (clone, "drag-begin", G_CALLBACK (on_clone_drag_begin), NULL);
  g_signal_connect (clone, "drag-cancelled", G_CALLBACK (on_clone_drag_cancelled), NULL);
  g_signal_connect (clone, "drag-end", G_CALLBACK (on_clone_drag_end), NULL);
  g_signal_connect_object (clone, "destroy", G_CALLBACK (on_clone_destroyed), self, 0);
  clutter_actor_add_child (self->contents, CLUTTER_ACTOR (clone));

  if (self->windows->len > 0)
    clone_set_stack_above (clone, g_ptr_array_index (self->windows, self->windows->len - 1));

  g_ptr_array_add (self->windows, clone);
}

static void
on_minimized_changed (MetaWindow *window, GParamSpec *pspec, ShellWorkspaceThumbnail *self)
{
  gboolean minimized;

  g_object_get (window, "minimized", &minimized, NULL);
  if (minimized)
    thumbnail_do_remove_window (self, window);
  else
    thumbnail_do_add_window (self, window);
}

static void
watch_window (ShellWorkspaceThumbnail *self, MetaWindow *window)
{
  if (g_ptr_array_find (self->all_windows, window, NULL))
    return;

  g_signal_connect_object (window, "notify::minimized", G_CALLBACK (on_minimized_changed), self, 0);
  g_ptr_array_add (self->all_windows, g_object_ref (window));
}

typedef struct
{
  GWeakRef thumbnail;
  MetaWindow *window;
} ThumbAddLater;

static void
thumb_add_later_free (ThumbAddLater *later)
{
  g_weak_ref_clear (&later->thumbnail);
  g_object_unref (later->window);
  g_free (later);
}

static gboolean
thumb_add_later (gpointer data)
{
  ThumbAddLater *later = data;
  g_autoptr (ShellWorkspaceThumbnail) self = g_weak_ref_get (&later->thumbnail);

  if (self && !self->removed &&
      meta_window_get_compositor_private (later->window) &&
      meta_window_get_workspace (later->window) == self->meta_workspace)
    thumbnail_do_add_window (self, later->window);
  return G_SOURCE_REMOVE;
}

static void
thumbnail_do_add_window (ShellWorkspaceThumbnail *self, MetaWindow *window)
{
  ClutterActor *real_window;

  if (self->removed)
    return;

  real_window = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  if (!real_window)
    {
      /* New windows join a workspace before the compositor knows them */
      ThumbAddLater *later = g_new0 (ThumbAddLater, 1);
      guint id;

      g_weak_ref_init (&later->thumbnail, self);
      later->window = g_object_ref (window);
      id = g_idle_add_full (G_PRIORITY_DEFAULT, thumb_add_later, later,
                            (GDestroyNotify) thumb_add_later_free);
      g_source_set_name_by_id (id, "[nitronic-shell] thumbnail add window");
      return;
    }

  watch_window (self, window);

  /* Already here: it was on all workspaces and moved to this one */
  if (thumbnail_lookup_index (self, window) >= 0)
    return;

  if (!thumbnail_is_my_window (self, window))
    return;

  if (is_overview_window (window))
    {
      thumbnail_add_window_clone (self, real_window);
    }
  else if (meta_window_is_attached_dialog (window))
    {
      MetaWindow *parent = meta_window_get_transient_for (window);
      int index;

      while (parent && meta_window_is_attached_dialog (parent))
        parent = meta_window_get_transient_for (parent);

      /* A parent not created yet takes care of the dialog when added */
      index = parent ? thumbnail_lookup_index (self, parent) : -1;
      if (index < 0)
        return;

      clone_add_attached_dialog (g_ptr_array_index (self->windows, index), window);
    }
}

static void
on_thumb_window_added (MetaWorkspace *workspace, MetaWindow *window, ShellWorkspaceThumbnail *self)
{
  thumbnail_do_add_window (self, window);
}

static void
on_thumb_window_removed (MetaWorkspace *workspace, MetaWindow *window, ShellWorkspaceThumbnail *self)
{
  guint index;

  if (g_ptr_array_find (self->all_windows, window, &index))
    {
      g_signal_handlers_disconnect_by_func (window, on_minimized_changed, self);
      g_ptr_array_remove_index (self->all_windows, index);
    }

  thumbnail_do_remove_window (self, window);
}

static void
on_thumb_window_entered_monitor (MetaDisplay *display, int monitor, MetaWindow *window,
                                 ShellWorkspaceThumbnail *self)
{
  if (monitor == self->monitor_index)
    thumbnail_do_add_window (self, window);
}

static void
on_thumb_window_left_monitor (MetaDisplay *display, int monitor, MetaWindow *window,
                              ShellWorkspaceThumbnail *self)
{
  if (monitor == self->monitor_index)
    thumbnail_do_remove_window (self, window);
}

static void
thumbnail_workspace_removed (ShellWorkspaceThumbnail *self)
{
  if (self->removed)
    return;

  self->removed = TRUE;

  g_signal_handlers_disconnect_by_data (self->meta_workspace, self);
  g_signal_handlers_disconnect_by_data (shell_global_get_display (shell_global_get ()), self);
  for (guint i = 0; i < self->all_windows->len; i++)
    g_signal_handlers_disconnect_by_func (self->all_windows->pdata[i], on_minimized_changed, self);
  g_ptr_array_set_size (self->all_windows, 0);
}

static void
thumbnail_set_slide_position (ShellWorkspaceThumbnail *self, double position)
{
  double scale;

  if (self->slide_position == position)
    return;

  scale = shell_util_lerp (1, 0.75, position);
  clutter_actor_set_scale (CLUTTER_ACTOR (self), scale, scale);
  clutter_actor_set_opacity (CLUTTER_ACTOR (self), shell_util_lerp (255, 0, position));

  self->slide_position = position;
  g_object_notify_by_pspec (G_OBJECT (self), thumb_props[THUMB_PROP_SLIDE_POSITION]);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
thumbnail_set_collapse_fraction (ShellWorkspaceThumbnail *self, double fraction)
{
  if (self->collapse_fraction == fraction)
    return;
  self->collapse_fraction = fraction;
  g_object_notify_by_pspec (G_OBJECT (self), thumb_props[THUMB_PROP_COLLAPSE_FRACTION]);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
shell_workspace_thumbnail_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellWorkspaceThumbnail *self = SHELL_WORKSPACE_THUMBNAIL (object);

  switch (prop_id)
    {
    case THUMB_PROP_COLLAPSE_FRACTION:
      g_value_set_double (value, self->collapse_fraction);
      break;
    case THUMB_PROP_SLIDE_POSITION:
      g_value_set_double (value, self->slide_position);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_workspace_thumbnail_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellWorkspaceThumbnail *self = SHELL_WORKSPACE_THUMBNAIL (object);

  switch (prop_id)
    {
    case THUMB_PROP_COLLAPSE_FRACTION:
      thumbnail_set_collapse_fraction (self, g_value_get_double (value));
      break;
    case THUMB_PROP_SLIDE_POSITION:
      thumbnail_set_slide_position (self, g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_workspace_thumbnail_destroy (ClutterActor *actor)
{
  ShellWorkspaceThumbnail *self = SHELL_WORKSPACE_THUMBNAIL (actor);

  thumbnail_workspace_removed (self);

  CLUTTER_ACTOR_CLASS (shell_workspace_thumbnail_parent_class)->destroy (actor);
}

static void
shell_workspace_thumbnail_dispose (GObject *object)
{
  ShellWorkspaceThumbnail *self = SHELL_WORKSPACE_THUMBNAIL (object);

  thumbnail_workspace_removed (self);

  G_OBJECT_CLASS (shell_workspace_thumbnail_parent_class)->dispose (object);
}

static void
shell_workspace_thumbnail_finalize (GObject *object)
{
  ShellWorkspaceThumbnail *self = SHELL_WORKSPACE_THUMBNAIL (object);

  g_ptr_array_unref (self->windows);
  g_ptr_array_unref (self->all_windows);
  g_clear_object (&self->meta_workspace);

  G_OBJECT_CLASS (shell_workspace_thumbnail_parent_class)->finalize (object);
}

static void
shell_workspace_thumbnail_class_init (ShellWorkspaceThumbnailClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  GParamFlags rw = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY;

  object_class->dispose = shell_workspace_thumbnail_dispose;
  object_class->finalize = shell_workspace_thumbnail_finalize;
  object_class->get_property = shell_workspace_thumbnail_get_property;
  object_class->set_property = shell_workspace_thumbnail_set_property;
  actor_class->destroy = shell_workspace_thumbnail_destroy;

  thumb_props[THUMB_PROP_COLLAPSE_FRACTION] =
    g_param_spec_double ("collapse-fraction", NULL, NULL, 0, 1, 0, rw);
  thumb_props[THUMB_PROP_SLIDE_POSITION] =
    g_param_spec_double ("slide-position", NULL, NULL, 0, 1, 0, rw);
  g_object_class_install_properties (object_class, THUMB_N_PROPS, thumb_props);
}

static void
shell_workspace_thumbnail_init (ShellWorkspaceThumbnail *self)
{
  self->windows = g_ptr_array_new ();
  self->all_windows = g_ptr_array_new_with_free_func (g_object_unref);
}

/* Clones of the windows the overview shows */
static void
thumbnail_add_windows (ShellWorkspaceThumbnail *self)
{
  GList *actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (!meta_window_located_on_workspace (window, self->meta_workspace))
        continue;

      watch_window (self, window);
      if (thumbnail_is_my_window (self, window) && is_overview_window (window))
        thumbnail_add_window_clone (self, l->data);
    }
  g_list_free (actors);
}

/* A thumbnail kept while the overview is hidden drops its window clones
 * and stops following windows; it clones the windows it has when the
 * overview shows again */
static void
thumbnail_set_tracking (ShellWorkspaceThumbnail *self, gboolean tracking)
{
  gpointer instances[] = {
    shell_global_get_display (shell_global_get ()),
    self->meta_workspace,
  };

  if (self->removed || self->untracked == !tracking)
    return;

  self->untracked = !tracking;
  for (guint i = 0; i < G_N_ELEMENTS (instances); i++)
    {
      if (tracking)
        g_signal_handlers_unblock_matched (instances[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
      else
        g_signal_handlers_block_matched (instances[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
    }

  if (tracking)
    {
      thumbnail_add_windows (self);
      return;
    }

  for (guint i = 0; i < self->all_windows->len; i++)
    g_signal_handlers_disconnect_by_func (self->all_windows->pdata[i], on_minimized_changed, self);
  g_ptr_array_set_size (self->all_windows, 0);

  while (self->windows->len > 0)
    {
      ShellThumbnailWindowClone *clone = g_ptr_array_steal_index (self->windows, self->windows->len - 1);

      g_signal_handlers_disconnect_by_data (clone, self);
      clutter_actor_destroy (CLUTTER_ACTOR (clone));
    }
}

static ShellWorkspaceThumbnail *
shell_workspace_thumbnail_new (MetaWorkspace *meta_workspace, int monitor_index)
{
  ShellWorkspaceThumbnail *self = g_object_new (SHELL_TYPE_WORKSPACE_THUMBNAIL,
                                                "clip-to-allocation", TRUE,
                                                "style-class", "workspace-thumbnail",
                                                NULL);
  ShellGlobal *global = shell_global_get ();
  MtkRectangle work_area;
  graphene_rect_t porthole;

  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self), 0.5f, 0.5f);
  self->meta_workspace = g_object_ref (meta_workspace);
  self->monitor_index = monitor_index;

  self->viewport = clutter_actor_new ();
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->viewport);
  self->contents = clutter_actor_new ();
  clutter_actor_add_child (self->viewport, self->contents);

  shell_layout_manager_get_work_area_for_monitor (shell_layout_manager_get_default (), monitor_index, &work_area);
  graphene_rect_init (&porthole, work_area.x, work_area.y, work_area.width, work_area.height);
  thumbnail_set_porthole (self, &porthole);

  thumbnail_add_windows (self);

  g_signal_connect_object (meta_workspace, "window-added", G_CALLBACK (on_thumb_window_added), self, 0);
  g_signal_connect_object (meta_workspace, "window-removed", G_CALLBACK (on_thumb_window_removed), self, 0);
  g_signal_connect_object (shell_global_get_display (global), "window-entered-monitor",
                           G_CALLBACK (on_thumb_window_entered_monitor), self, 0);
  g_signal_connect_object (shell_global_get_display (global), "window-left-monitor",
                           G_CALLBACK (on_thumb_window_left_monitor), self, 0);

  self->state = THUMBNAIL_STATE_NORMAL;
  return self;
}

static ShellDragMotionResult
thumbnail_handle_drag_over (ShellWorkspaceThumbnail *self, GObject *source, guint32 time)
{
  MetaWindow *window = shell_dnd_source_get_meta_window (source);
  ShellApp *app = shell_dnd_source_get_app (source);

  if (source == G_OBJECT (shell_xdnd_handler_get_default ()))
    {
      meta_workspace_activate (self->meta_workspace, time);
      return SHELL_DRAG_MOTION_RESULT_CONTINUE;
    }

  if (self->state > THUMBNAIL_STATE_NORMAL)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  if (window && !thumbnail_is_my_window (self, window))
    return SHELL_DRAG_MOTION_RESULT_MOVE_DROP;
  if (app && shell_app_can_open_new_window (app))
    return SHELL_DRAG_MOTION_RESULT_COPY_DROP;

  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static gboolean
thumbnail_accept_drop (ShellWorkspaceThumbnail *self, GObject *source, ClutterActor *drag_actor)
{
  MetaWindow *window = shell_dnd_source_get_meta_window (source);
  ShellApp *app = shell_dnd_source_get_app (source);

  if (self->state > THUMBNAIL_STATE_NORMAL)
    return FALSE;

  if (window)
    {
      if (thumbnail_is_my_window (self, window))
        return FALSE;

      shell_move_window_to_monitor_and_workspace (window, self->monitor_index,
                                                  meta_workspace_index (self->meta_workspace), FALSE);
      return TRUE;
    }
  else if (app && shell_app_can_open_new_window (app))
    {
      shell_drag_source_animate_launch_at_pos (SHELL_DRAG_SOURCE (source),
                                               clutter_actor_get_x (drag_actor),
                                               clutter_actor_get_y (drag_actor));
      shell_app_open_new_window (app, meta_workspace_index (self->meta_workspace));
      return TRUE;
    }

  return FALSE;
}

/* ShellThumbnailsBox */

struct _ShellThumbnailsBox
{
  StWidget parent_instance;

  ClutterActor *indicator;
  int monitor_index;

  int drop_workspace;
  int drop_placeholder_pos;
  ClutterActor *drop_placeholder;
  guint drop_placeholder_later;
  int splice_index;

  double max_thumbnail_scale;
  double target_scale;
  double scale;
  double expand_fraction;
  guint update_states_later;
  gboolean pending_scale_update;
  gboolean animating_indicator;
  gboolean should_show;
  gboolean drag_cancelled;
  gulong drag_motion_id;

  int state_counts[THUMBNAIL_N_STATES];
  GPtrArray *thumbnails;   /* ShellWorkspaceThumbnail, owned by the box */

  GSettings *settings;
  graphene_rect_t porthole;
  StAdjustment *scroll_adjustment;

  gboolean have_thumbnails_signals;
};

static void shell_thumbnails_box_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellThumbnailsBox, shell_thumbnails_box, ST_TYPE_WIDGET,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                      shell_thumbnails_box_drop_target_init))

enum
{
  BOX_PROP_0,
  BOX_PROP_EXPAND_FRACTION,
  BOX_PROP_SCALE,
  BOX_PROP_SHOULD_SHOW,
  BOX_N_PROPS
};

static GParamSpec *box_props[BOX_N_PROPS];

static void queue_update_states (ShellThumbnailsBox *self);

static ShellWorkspaceThumbnail *
thumbnail_at (ShellThumbnailsBox *self, guint i)
{
  return g_ptr_array_index (self->thumbnails, i);
}

static void
update_should_show (ShellThumbnailsBox *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  int n_workspaces = meta_workspace_manager_get_n_workspaces (wsm);
  gboolean should_show = g_settings_get_boolean (self->settings, "dynamic-workspaces")
    ? n_workspaces > NUM_WORKSPACES_THRESHOLD
    : n_workspaces > 1;

  if (self->should_show == should_show)
    return;

  self->should_show = should_show;
  g_object_notify_by_pspec (G_OBJECT (self), box_props[BOX_PROP_SHOULD_SHOW]);
}

static void
update_indicator (ShellThumbnailsBox *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  double value = st_adjustment_get_value (self->scroll_adjustment);

  self->animating_indicator = value != meta_workspace_manager_get_active_workspace_index (wsm);

  if (!self->animating_indicator)
    queue_update_states (self);

  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
activate_thumbnail_at_point (ShellThumbnailsBox *self, float x, guint32 time)
{
  for (guint i = 0; i < self->thumbnails->len; i++)
    {
      ClutterActor *t = CLUTTER_ACTOR (thumbnail_at (self, i));
      float tx = clutter_actor_get_x (t);

      if (x >= tx && x <= tx + clutter_actor_get_width (t))
        {
          thumbnail_activate (thumbnail_at (self, i), time);
          return;
        }
    }
}

static void
clear_drag_placeholder (ShellThumbnailsBox *self)
{
  if (self->drop_placeholder_pos == -1)
    return;

  self->drop_placeholder_pos = -1;
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
clear_drop_placeholder_later (ShellThumbnailsBox *self)
{
  if (!self->drop_placeholder_later)
    return;

  meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->drop_placeholder_later);
  self->drop_placeholder_later = 0;
}

static ShellDragMotionResult
on_drag_motion (ShellDnd *dnd, ShellDragEvent *event, ShellThumbnailsBox *self)
{
  ClutterActor *target = shell_drag_event_get_target_actor (event);

  if (!target || !clutter_actor_contains (CLUTTER_ACTOR (self), target))
    clear_drag_placeholder (self);
  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
on_drag_begin (ShellThumbnailsBox *self)
{
  self->drag_cancelled = FALSE;
  if (!self->drag_motion_id)
    self->drag_motion_id = g_signal_connect (shell_dnd_get_default (), "drag-motion",
                                             G_CALLBACK (on_drag_motion), self);
}

static void
end_drag (ShellThumbnailsBox *self)
{
  clear_drag_placeholder (self);
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());
}

static void
on_drag_end (ShellThumbnailsBox *self)
{
  if (self->drag_cancelled)
    return;
  end_drag (self);
}

static void
on_drag_cancelled (ShellThumbnailsBox *self)
{
  self->drag_cancelled = TRUE;
  end_drag (self);
}

static void
get_placeholder_target (ShellThumbnailsBox *self, guint index, float spacing, gboolean rtl,
                        float *x1, float *x2)
{
  ClutterActor *workspace = CLUTTER_ACTOR (thumbnail_at (self, index));
  float wx = clutter_actor_get_x (workspace);

  if (rtl)
    {
      float base_x = wx + clutter_actor_get_width (workspace);

      *x1 = base_x - WORKSPACE_CUT_SIZE;
      *x2 = base_x + spacing + WORKSPACE_CUT_SIZE;
    }
  else
    {
      *x1 = wx - spacing - WORKSPACE_CUT_SIZE;
      *x2 = wx + WORKSPACE_CUT_SIZE;
    }

  if (index == 0)
    {
      if (rtl)
        *x2 -= spacing + WORKSPACE_CUT_SIZE;
      else
        *x1 += spacing + WORKSPACE_CUT_SIZE;
    }

  if ((int) index == self->drop_placeholder_pos)
    {
      float placeholder_width = clutter_actor_get_width (self->drop_placeholder) + spacing;

      if (rtl)
        *x2 += placeholder_width;
      else
        *x1 -= placeholder_width;
    }
}

static gboolean
within_workspace (ShellThumbnailsBox *self, float x, guint index, gboolean rtl)
{
  ClutterActor *workspace = CLUTTER_ACTOR (thumbnail_at (self, index));
  float wx = clutter_actor_get_x (workspace);
  float x1 = wx + WORKSPACE_CUT_SIZE;
  float x2 = wx + clutter_actor_get_width (workspace) - WORKSPACE_CUT_SIZE;

  if (index == self->thumbnails->len - 1)
    {
      if (rtl)
        x1 -= WORKSPACE_CUT_SIZE;
      else
        x2 += WORKSPACE_CUT_SIZE;
    }

  return x > x1 && x <= x2;
}

static void
set_thumbnail_state (ShellThumbnailsBox *self, ShellWorkspaceThumbnail *thumbnail, ThumbnailState state)
{
  self->state_counts[thumbnail->state]--;
  thumbnail->state = state;
  self->state_counts[thumbnail->state]++;
}

static void
add_thumbnails (ShellThumbnailsBox *self, int start, int count)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());

  for (int k = start; k < start + count; k++)
    {
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wsm, k);
      ShellWorkspaceThumbnail *thumbnail = shell_workspace_thumbnail_new (ws, self->monitor_index);

      thumbnail_set_porthole (thumbnail, &self->porthole);
      g_ptr_array_add (self->thumbnails, thumbnail);
      clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (thumbnail));

      if (self->should_show && start > 0 && self->splice_index == -1)
        {
          /* Not the initial fill, and not splicing via DND */
          thumbnail->state = THUMBNAIL_STATE_NEW;
          thumbnail_set_slide_position (thumbnail, 1);    /* slid out */
          thumbnail_set_collapse_fraction (thumbnail, 1); /* collapsed */
        }
      else
        {
          thumbnail->state = THUMBNAIL_STATE_NORMAL;
        }

      self->state_counts[thumbnail->state]++;
    }

  queue_update_states (self);

  /* The indicator goes on top of the thumbnails */
  clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (self), self->indicator, NULL);

  /* Splicing done */
  self->splice_index = -1;
}

static void
remove_thumbnails (ShellThumbnailsBox *self, int start, int count)
{
  int current_pos = 0;

  for (guint k = 0; k < self->thumbnails->len; k++)
    {
      ShellWorkspaceThumbnail *thumbnail = thumbnail_at (self, k);

      if (thumbnail->state > THUMBNAIL_STATE_NORMAL)
        continue;

      if (current_pos >= start && current_pos < start + count)
        {
          thumbnail_workspace_removed (thumbnail);
          set_thumbnail_state (self, thumbnail, THUMBNAIL_STATE_REMOVING);
        }

      current_pos++;
    }

  queue_update_states (self);
}

static void
workspaces_changed (ShellThumbnailsBox *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  int old_num = 0, new_num = meta_workspace_manager_get_n_workspaces (wsm);
  g_autoptr (GPtrArray) valid = g_ptr_array_new ();

  for (guint i = 0; i < self->thumbnails->len; i++)
    {
      if (thumbnail_at (self, i)->state <= THUMBNAIL_STATE_NORMAL)
        g_ptr_array_add (valid, thumbnail_at (self, i));
    }
  old_num = valid->len;

  if (new_num > old_num)
    {
      add_thumbnails (self, old_num, new_num - old_num);
    }
  else
    {
      int removed_index = 0;

      for (int w = 0; w < old_num; w++)
        {
          MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wsm, w);

          if (thumbnail_at (self, w)->meta_workspace != ws)
            {
              removed_index = w;
              break;
            }
        }

      remove_thumbnails (self, removed_index, old_num - new_num);
    }

  update_should_show (self);
}

static int
compare_thumbnail_index (gconstpointer a, gconstpointer b)
{
  const ShellWorkspaceThumbnail *ta = *(ShellWorkspaceThumbnail **) a;
  const ShellWorkspaceThumbnail *tb = *(ShellWorkspaceThumbnail **) b;

  return meta_workspace_index (ta->meta_workspace) - meta_workspace_index (tb->meta_workspace);
}

static void
workspaces_reordered (ShellThumbnailsBox *self)
{
  g_ptr_array_sort (self->thumbnails, compare_thumbnail_index);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
sync_stacking (ShellOverview *overview, GHashTable *indices, ShellThumbnailsBox *self)
{
  for (guint i = 0; i < self->thumbnails->len; i++)
    thumbnail_sync_stacking (thumbnail_at (self, i), indices);
}

static void
unqueue_update_states (ShellThumbnailsBox *self)
{
  if (self->update_states_later)
    meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->update_states_later);
  self->update_states_later = 0;
}

static void destroy_thumbnails (ShellThumbnailsBox *self);

/* Whether the kept thumbnails are the manager's workspaces, in its order,
 * none of them easing in or out */
static gboolean
thumbnails_current (ShellThumbnailsBox *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());

  if (self->thumbnails->len != (guint) meta_workspace_manager_get_n_workspaces (wsm))
    return FALSE;
  for (guint w = 0; w < self->thumbnails->len; w++)
    {
      ShellWorkspaceThumbnail *thumbnail = thumbnail_at (self, w);

      if (thumbnail->state != THUMBNAIL_STATE_NORMAL ||
          thumbnail->meta_workspace != meta_workspace_manager_get_workspace_by_index (wsm, w))
        return FALSE;
    }
  return TRUE;
}

static void
create_thumbnails (ShellThumbnailsBox *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  gboolean kept;

  if (self->have_thumbnails_signals)
    return;

  /* Thumbnails kept from the last open catch up, unless the workspaces
   * changed meanwhile */
  if (self->thumbnails->len > 0 && !thumbnails_current (self))
    destroy_thumbnails (self);
  kept = self->thumbnails->len > 0;

  g_signal_connect_object (wsm, "notify::n-workspaces", G_CALLBACK (workspaces_changed),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (wsm, "active-workspace-changed", G_CALLBACK (update_indicator),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (wsm, "workspaces-reordered", G_CALLBACK (workspaces_reordered),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_overview_get_default (), "windows-restacked",
                           G_CALLBACK (sync_stacking), self, 0);
  self->have_thumbnails_signals = TRUE;

  self->target_scale = 0;
  self->scale = 0;
  self->pending_scale_update = FALSE;
  unqueue_update_states (self);

  if (kept)
    {
      for (guint w = 0; w < self->thumbnails->len; w++)
        thumbnail_set_tracking (thumbnail_at (self, w), TRUE);
      update_indicator (self);
    }
  else
    {
      memset (self->state_counts, 0, sizeof (self->state_counts));
      add_thumbnails (self, 0, meta_workspace_manager_get_n_workspaces (wsm));
    }
  clutter_actor_show (self->indicator);

  update_should_show (self);
}

static void
disconnect_thumbnails_signals (ShellThumbnailsBox *self)
{
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());

  if (!self->have_thumbnails_signals)
    return;

  g_signal_handlers_disconnect_by_func (wsm, workspaces_changed, self);
  g_signal_handlers_disconnect_by_func (wsm, update_indicator, self);
  g_signal_handlers_disconnect_by_func (wsm, workspaces_reordered, self);
  g_signal_handlers_disconnect_by_func (shell_overview_get_default (), sync_stacking, self);
  self->have_thumbnails_signals = FALSE;
}

/* The overview hid: the thumbnails stay for its next open, following
 * nothing meanwhile */
static void
keep_thumbnails (ShellThumbnailsBox *self)
{
  disconnect_thumbnails_signals (self);
  unqueue_update_states (self);
  for (guint w = 0; w < self->thumbnails->len; w++)
    thumbnail_set_tracking (thumbnail_at (self, w), FALSE);
  clutter_actor_hide (self->indicator);
}

static void
destroy_thumbnails (ShellThumbnailsBox *self)
{
  disconnect_thumbnails_signals (self);

  if (self->thumbnails->len == 0)
    return;

  for (guint w = 0; w < self->thumbnails->len; w++)
    clutter_actor_destroy (CLUTTER_ACTOR (thumbnail_at (self, w)));
  g_ptr_array_set_size (self->thumbnails, 0);
  clutter_actor_hide (self->indicator);
}

typedef struct
{
  ShellThumbnailsBox *box;
  ShellWorkspaceThumbnail *thumbnail;
} StateDone;

static void
ease_thumbnail (ShellThumbnailsBox *self, ShellWorkspaceThumbnail *thumbnail,
                const char *property, double to, guint duration, ShellEaseDone done)
{
  g_auto (GValue) v = G_VALUE_INIT;
  StateDone *d = g_new0 (StateDone, 1);

  d->box = g_object_ref (self);
  d->thumbnail = g_object_ref (thumbnail);
  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, to);
  shell_ease_property (CLUTTER_ACTOR (thumbnail), property, &v, duration,
                       CLUTTER_EASE_OUT_QUAD, done, d);
}

static void
state_done_free (StateDone *d)
{
  g_object_unref (d->box);
  g_object_unref (d->thumbnail);
  g_free (d);
}

static void
slid_out (ClutterActor *actor, gboolean finished, gpointer data)
{
  StateDone *d = data;

  if (finished)
    {
      set_thumbnail_state (d->box, d->thumbnail, THUMBNAIL_STATE_ANIMATED_OUT);
      queue_update_states (d->box);
    }
  state_done_free (d);
}

static void
collapsed (ClutterActor *actor, gboolean finished, gpointer data)
{
  StateDone *d = data;

  if (finished)
    {
      d->box->state_counts[d->thumbnail->state]--;
      d->thumbnail->state = THUMBNAIL_STATE_DESTROYED;

      g_ptr_array_remove (d->box->thumbnails, d->thumbnail);
      clutter_actor_destroy (CLUTTER_ACTOR (d->thumbnail));

      queue_update_states (d->box);
    }
  state_done_free (d);
}

static void
expanded (ClutterActor *actor, gboolean finished, gpointer data)
{
  StateDone *d = data;

  if (finished)
    {
      set_thumbnail_state (d->box, d->thumbnail, THUMBNAIL_STATE_EXPANDED);
      queue_update_states (d->box);
    }
  state_done_free (d);
}

static void
slid_in (ClutterActor *actor, gboolean finished, gpointer data)
{
  StateDone *d = data;

  if (finished)
    set_thumbnail_state (d->box, d->thumbnail, THUMBNAIL_STATE_NORMAL);
  state_done_free (d);
}

static void
scaled (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellThumbnailsBox *self = data;

  if (finished)
    queue_update_states (self);
  g_object_unref (self);
}

static void
update_states (ShellThumbnailsBox *self)
{
  g_autoptr (GPtrArray) snapshot = NULL;

  self->update_states_later = 0;

  /* Wait for the indicator animation */
  if (self->animating_indicator)
    return;

  /* Likewise while hiding */
  if (!self->should_show && clutter_actor_is_visible (CLUTTER_ACTOR (self)))
    return;

  snapshot = g_ptr_array_copy (self->thumbnails, (GCopyFunc) g_object_ref, NULL);
  g_ptr_array_set_free_func (snapshot, g_object_unref);

  /* First slide out removed thumbnails */
  for (guint i = 0; i < snapshot->len; i++)
    {
      ShellWorkspaceThumbnail *t = snapshot->pdata[i];

      if (t->state != THUMBNAIL_STATE_REMOVING)
        continue;
      set_thumbnail_state (self, t, THUMBNAIL_STATE_ANIMATING_OUT);
      ease_thumbnail (self, t, "slide-position", 1, SLIDE_ANIMATION_TIME, slid_out);
    }

  /* Wait while things slide out */
  if (self->state_counts[THUMBNAIL_STATE_ANIMATING_OUT] > 0)
    return;

  /* Then scale to the new size, collapse removed and expand added ones */
  for (guint i = 0; i < snapshot->len; i++)
    {
      ShellWorkspaceThumbnail *t = snapshot->pdata[i];

      if (t->state != THUMBNAIL_STATE_ANIMATED_OUT)
        continue;
      set_thumbnail_state (self, t, THUMBNAIL_STATE_COLLAPSING);
      ease_thumbnail (self, t, "collapse-fraction", 1, RESCALE_ANIMATION_TIME, collapsed);
    }

  for (guint i = 0; i < snapshot->len; i++)
    {
      ShellWorkspaceThumbnail *t = snapshot->pdata[i];

      if (t->state != THUMBNAIL_STATE_NEW)
        continue;
      set_thumbnail_state (self, t, THUMBNAIL_STATE_EXPANDING);
      ease_thumbnail (self, t, "collapse-fraction", 0, SLIDE_ANIMATION_TIME, expanded);
    }

  if (self->pending_scale_update)
    {
      g_auto (GValue) v = G_VALUE_INIT;

      g_value_init (&v, G_TYPE_DOUBLE);
      g_value_set_double (&v, self->target_scale);
      shell_ease_property (CLUTTER_ACTOR (self), "scale", &v, RESCALE_ANIMATION_TIME,
                           CLUTTER_EASE_OUT_QUAD, scaled, g_object_ref (self));
      self->pending_scale_update = FALSE;
    }

  /* Wait until that is done */
  if (self->scale != self->target_scale ||
      self->state_counts[THUMBNAIL_STATE_COLLAPSING] > 0 ||
      self->state_counts[THUMBNAIL_STATE_EXPANDING] > 0)
    return;

  /* Then slide in new thumbnails */
  for (guint i = 0; i < snapshot->len; i++)
    {
      ShellWorkspaceThumbnail *t = snapshot->pdata[i];

      if (t->state != THUMBNAIL_STATE_EXPANDED)
        continue;
      set_thumbnail_state (self, t, THUMBNAIL_STATE_ANIMATING_IN);
      ease_thumbnail (self, t, "slide-position", 0, SLIDE_ANIMATION_TIME, slid_in);
    }
}

static gboolean
update_states_later (gpointer data)
{
  update_states (data);
  return G_SOURCE_REMOVE;
}

static void
queue_update_states (ShellThumbnailsBox *self)
{
  if (self->update_states_later)
    return;

  self->update_states_later = meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                                               update_states_later, self, NULL);
}

static void
update_porthole (ShellThumbnailsBox *self)
{
  ShellLayoutManager *layout = shell_layout_manager_get_default ();

  if (!shell_layout_manager_get_monitor (layout, self->monitor_index))
    {
      ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));

      graphene_rect_init (&self->porthole, clutter_actor_get_x (stage), clutter_actor_get_y (stage),
                          clutter_actor_get_width (stage), clutter_actor_get_height (stage));
    }
  else
    {
      MtkRectangle area;

      shell_layout_manager_get_work_area_for_monitor (layout, self->monitor_index, &area);
      graphene_rect_init (&self->porthole, area.x, area.y, area.width, area.height);
    }

  /* Kept thumbnails show the new work area too */
  for (guint w = 0; w < self->thumbnails->len; w++)
    thumbnail_set_porthole (thumbnail_at (self, w), &self->porthole);

  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
on_monitors_changed (ShellThumbnailsBox *self)
{
  destroy_thumbnails (self);
  if (shell_overview_get_visible (shell_overview_get_default ()))
    create_thumbnails (self);
}

static void
on_visible_changed (ShellThumbnailsBox *self)
{
  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self)))
    queue_update_states (self);
}

static void
on_click (ClutterClickGesture *gesture, ShellThumbnailsBox *self)
{
  graphene_point_t coords;

  clutter_press_gesture_get_coords (CLUTTER_PRESS_GESTURE (gesture), &coords);
  activate_thumbnail_at_point (self, coords.x, clutter_get_current_event_time ());
}

static void
shell_thumbnails_box_get_preferred_height (ClutterActor *actor, float for_width, float *min, float *nat)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float spacing, total_spacing, avail, height;
  double scale;
  guint n = self->thumbnails->len;

  st_theme_node_adjust_for_width (node, &for_width);

  spacing = st_theme_node_get_length (node, "spacing");
  total_spacing = n > 0 ? (n - 1) * spacing : 0;
  avail = for_width - total_spacing;

  scale = n > 0 && self->porthole.size.width > 0
    ? (avail / n) / self->porthole.size.width : 0;
  scale = MIN (scale, self->max_thumbnail_scale);

  height = roundf (self->porthole.size.height * scale);
  *min = height;
  *nat = height;
  st_theme_node_adjust_preferred_height (node, min, nat);
}

static void
shell_thumbnails_box_get_preferred_width (ClutterActor *actor, float for_height, float *min, float *nat)
{
  /* Cheat: skip asking the children, we know their sizes */
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float spacing = st_theme_node_get_length (node, "spacing");
  guint n = self->thumbnails->len;
  float total_spacing = n > 0 ? (n - 1) * spacing : 0;
  float natural = 0;

  for (guint i = 0; i < n; i++)
    {
      float ws_spacing = 0;
      double progress = 1 - thumbnail_at (self, i)->collapse_fraction;

      if (i > 0)
        ws_spacing += spacing / 2;
      if (i < n - 1)
        ws_spacing += spacing / 2;

      natural += (self->porthole.size.width * self->max_thumbnail_scale + ws_spacing) * progress;
    }

  *min = total_spacing;
  *nat = natural;
  st_theme_node_adjust_preferred_width (node, min, nat);
}

static gboolean
placeholder_later_show (gpointer data)
{
  ShellThumbnailsBox *self = data;

  clutter_actor_show (self->drop_placeholder);
  self->drop_placeholder_later = 0;
  return G_SOURCE_REMOVE;
}

static gboolean
placeholder_later_hide (gpointer data)
{
  ShellThumbnailsBox *self = data;

  clutter_actor_hide (self->drop_placeholder);
  self->drop_placeholder_later = 0;
  return G_SOURCE_REMOVE;
}

static float
full_border (StThemeNode *node, StSide side)
{
  return st_theme_node_get_padding (node, side) + st_theme_node_get_border_width (node, side);
}

static void
shell_thumbnails_box_allocate (ClutterActor *actor, const ClutterActorBox *alloc)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (actor);
  gboolean rtl = shell_util_is_rtl (NULL);
  StThemeNode *node, *indicator_node;
  ClutterActorBox box, child_box;
  float porthole_width, porthole_height, spacing;
  guint n;
  double ratio;
  float thumbnail_full_height, thumbnail_width, thumbnail_height, rounded_vscale, extra_width;
  double indicator_value;
  int indicator_upper_ws, indicator_lower_ws;
  float lower_x1 = 0, lower_x2 = 0, upper_x1 = 0, upper_x2 = 0;
  float x, indicator_x1, indicator_x2;
  double frac;

  clutter_actor_set_allocation (actor, alloc);

  n = self->thumbnails->len;
  if (n == 0) /* not visible */
    return;

  node = st_widget_get_theme_node (ST_WIDGET (actor));
  st_theme_node_get_content_box (node, alloc, &box);

  porthole_width = self->porthole.size.width;
  porthole_height = self->porthole.size.height;
  spacing = st_theme_node_get_length (node, "spacing");

  /* The scale once everything is updated, unless transitioning */
  if (self->expand_fraction == 0 || self->expand_fraction == 1)
    {
      float nat_width, nat_height, total_spacing, available_width, available_height;
      double hscale, vscale, new_scale;

      clutter_actor_get_preferred_width (actor, -1, NULL, &nat_width);
      clutter_actor_get_preferred_height (actor, nat_width, NULL, &nat_height);
      total_spacing = (n - 1) * spacing;
      available_width = (clutter_actor_box_get_width (&box) - total_spacing) / n;
      available_height = MIN (nat_height, porthole_height * self->max_thumbnail_scale) -
                         st_theme_node_get_vertical_padding (node) -
                         st_theme_node_get_border_width (node, ST_SIDE_TOP) -
                         st_theme_node_get_border_width (node, ST_SIDE_BOTTOM);

      hscale = available_width / porthole_width;
      vscale = available_height / porthole_height;
      new_scale = MIN (hscale, vscale);

      if (new_scale != self->target_scale)
        {
          if (self->target_scale > 0)
            {
              /* Removed workspaces slide out first: no ease yet, the
               * state updates keep the order */
              self->target_scale = new_scale;
              self->pending_scale_update = TRUE;
            }
          else
            {
              self->target_scale = self->scale = new_scale;
            }

          queue_update_states (self);
        }
    }

  ratio = porthole_width / porthole_height;
  thumbnail_full_height = roundf (porthole_height * self->scale);
  thumbnail_width = roundf (thumbnail_full_height * ratio);
  thumbnail_height = thumbnail_full_height * self->expand_fraction;
  rounded_vscale = thumbnail_height / porthole_height;

  /* Size is requested for the maximum scale: spread smaller thumbnails */
  extra_width = (self->max_thumbnail_scale * porthole_width - thumbnail_width) * n;
  box.x1 += roundf (extra_width / 2);
  box.x2 -= roundf (extra_width / 2);

  indicator_value = st_adjustment_get_value (self->scroll_adjustment);
  indicator_upper_ws = (int) ceil (indicator_value);
  indicator_lower_ws = (int) floor (indicator_value);

  indicator_node = st_widget_get_theme_node (ST_WIDGET (self->indicator));

  x = rtl ? 0 : box.x1;

  if (self->drop_placeholder_pos == -1)
    {
      float px, py;

      clutter_actor_get_position (self->drop_placeholder, &px, &py);
      clutter_actor_allocate_preferred_size (self->drop_placeholder, px, py);

      clear_drop_placeholder_later (self);
      if (clutter_actor_is_visible (self->drop_placeholder))
        self->drop_placeholder_later = meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                                                        placeholder_later_hide, self, NULL);
    }

  for (guint i = 0; i < n; i++)
    {
      ShellWorkspaceThumbnail *thumbnail = thumbnail_at (self, i);
      float y1, x1, x2;
      float rounded_hscale;

      if (i > 0)
        x += spacing - roundf (thumbnail->collapse_fraction * spacing);

      y1 = box.y1;

      if ((int) i == self->drop_placeholder_pos)
        {
          float placeholder_width;

          clutter_actor_get_preferred_width (self->drop_placeholder, -1, NULL, &placeholder_width);
          child_box.y1 = y1;
          child_box.y2 = y1 + thumbnail_height;

          if (rtl)
            {
              child_box.x2 = box.x2 - roundf (x);
              child_box.x1 = box.x2 - roundf (x + placeholder_width);
            }
          else
            {
              child_box.x1 = roundf (x);
              child_box.x2 = roundf (x + placeholder_width);
            }

          clutter_actor_allocate (self->drop_placeholder, &child_box);

          clear_drop_placeholder_later (self);
          if (!clutter_actor_is_visible (self->drop_placeholder))
            self->drop_placeholder_later = meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                                                            placeholder_later_show, self, NULL);
          x += placeholder_width + spacing;
        }

      /* A width like 99.33 needs some thumbnails 99 and some 100 pixels
       * wide to leave no gap: each gets its own scale */
      x1 = roundf (x);
      x2 = roundf (x + thumbnail_width);
      rounded_hscale = (x2 - x1) / porthole_width;

      /* Scaled actors: x1/y1 are the origin, x2/y2 add the unscaled size */
      if (rtl)
        {
          child_box.x2 = box.x2 - x1;
          child_box.x1 = box.x2 - (x1 + thumbnail_width);
        }
      else
        {
          child_box.x1 = x1;
          child_box.x2 = x1 + thumbnail_width;
        }
      child_box.y1 = y1;
      child_box.y2 = y1 + thumbnail_height;

      clutter_actor_set_scale (thumbnail->viewport, rounded_hscale, rounded_vscale);
      clutter_actor_allocate (CLUTTER_ACTOR (thumbnail), &child_box);

      if ((int) i == indicator_upper_ws)
        {
          upper_x1 = child_box.x1;
          upper_x2 = child_box.x2;
        }
      if ((int) i == indicator_lower_ws)
        {
          lower_x1 = child_box.x1;
          lower_x2 = child_box.x2;
        }

      /* Round the collapsing part so thumbnails do not resize during the
       * animation; the rest stays exact for the right total */
      x += thumbnail_width - roundf (thumbnail_width * thumbnail->collapse_fraction);
    }

  child_box.y1 = box.y1;
  child_box.y2 = box.y1 + thumbnail_height;

  frac = fmod (indicator_value, 1);
  indicator_x1 = lower_x1 + (upper_x1 - lower_x1) * frac;
  indicator_x2 = lower_x2 + (upper_x2 - lower_x2) * frac;

  child_box.x1 = indicator_x1 - full_border (indicator_node, ST_SIDE_LEFT);
  child_box.x2 = indicator_x2 + full_border (indicator_node, ST_SIDE_RIGHT);
  child_box.y1 -= full_border (indicator_node, ST_SIDE_TOP);
  child_box.y2 += full_border (indicator_node, ST_SIDE_BOTTOM);
  clutter_actor_allocate (self->indicator, &child_box);
}

static void
set_scale (ShellThumbnailsBox *self, double scale)
{
  if (self->scale == scale)
    return;

  self->scale = scale;
  g_object_notify_by_pspec (G_OBJECT (self), box_props[BOX_PROP_SCALE]);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
shell_thumbnails_box_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (object);

  switch (prop_id)
    {
    case BOX_PROP_EXPAND_FRACTION:
      g_value_set_double (value, self->expand_fraction);
      break;
    case BOX_PROP_SCALE:
      g_value_set_double (value, self->scale);
      break;
    case BOX_PROP_SHOULD_SHOW:
      g_value_set_boolean (value, self->should_show);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_thumbnails_box_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (object);

  switch (prop_id)
    {
    case BOX_PROP_EXPAND_FRACTION:
      shell_thumbnails_box_set_expand_fraction (self, g_value_get_double (value));
      break;
    case BOX_PROP_SCALE:
      set_scale (self, g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_thumbnails_box_destroy (ClutterActor *actor)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (actor);

  destroy_thumbnails (self);
  unqueue_update_states (self);
  g_signal_handlers_disconnect_by_data (shell_overview_get_default (), self);
  g_signal_handlers_disconnect_by_data (shell_layout_manager_get_default (), self);
  g_signal_handlers_disconnect_by_data (shell_global_get_display (shell_global_get ()), self);
  if (self->scroll_adjustment)
    g_signal_handlers_disconnect_by_data (self->scroll_adjustment, self);
  clear_drop_placeholder_later (self);
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());
  g_clear_object (&self->settings);

  CLUTTER_ACTOR_CLASS (shell_thumbnails_box_parent_class)->destroy (actor);
}

static void
shell_thumbnails_box_dispose (GObject *object)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (object);

  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_thumbnails_box_parent_class)->dispose (object);
}

static void
shell_thumbnails_box_finalize (GObject *object)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (object);

  g_ptr_array_unref (self->thumbnails);
  g_clear_object (&self->scroll_adjustment);

  G_OBJECT_CLASS (shell_thumbnails_box_parent_class)->finalize (object);
}

static void
shell_thumbnails_box_class_init (ShellThumbnailsBoxClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->dispose = shell_thumbnails_box_dispose;
  object_class->finalize = shell_thumbnails_box_finalize;
  object_class->get_property = shell_thumbnails_box_get_property;
  object_class->set_property = shell_thumbnails_box_set_property;
  actor_class->destroy = shell_thumbnails_box_destroy;
  actor_class->get_preferred_width = shell_thumbnails_box_get_preferred_width;
  actor_class->get_preferred_height = shell_thumbnails_box_get_preferred_height;
  actor_class->allocate = shell_thumbnails_box_allocate;

  box_props[BOX_PROP_EXPAND_FRACTION] =
    g_param_spec_double ("expand-fraction", NULL, NULL, 0, 1, 1,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  box_props[BOX_PROP_SCALE] =
    g_param_spec_double ("scale", NULL, NULL, 0, G_MAXDOUBLE, 0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  box_props[BOX_PROP_SHOULD_SHOW] =
    g_param_spec_boolean ("should-show", NULL, NULL, TRUE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, BOX_N_PROPS, box_props);
}

static void
shell_thumbnails_box_init (ShellThumbnailsBox *self)
{
  self->thumbnails = g_ptr_array_new ();
  self->drop_workspace = -1;
  self->drop_placeholder_pos = -1;
  self->splice_index = -1;
  self->max_thumbnail_scale = SHELL_MAX_THUMBNAIL_SCALE;
  self->expand_fraction = 1;
  self->should_show = TRUE;
}

/**
 * shell_thumbnails_box_new:
 * @scroll_adjustment: the workspace scroll position
 * @monitor_index: the monitor whose workspaces to show
 *
 * Returns: (transfer floating): a new #ShellThumbnailsBox
 */
ShellThumbnailsBox *
shell_thumbnails_box_new (StAdjustment *scroll_adjustment,
                          int           monitor_index)
{
  ShellThumbnailsBox *self = g_object_new (SHELL_TYPE_THUMBNAILS_BOX,
                                           "style-class", "workspace-thumbnails",
                                           "reactive", TRUE,
                                           "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                           NULL);
  ShellOverview *overview = shell_overview_get_default ();
  ClutterAction *click;

  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self), 0.5f, 0.5f);
  shell_dnd_set_delegate (CLUTTER_ACTOR (self), G_OBJECT (self));

  self->indicator = g_object_new (ST_TYPE_BIN,
                                  "style-class", "workspace-thumbnail-indicator",
                                  "visible", FALSE,
                                  NULL);
  /* No effect on drag and drop */
  shell_util_set_hidden_from_pick (self->indicator, TRUE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->indicator);

  self->monitor_index = monitor_index;

  self->drop_placeholder = g_object_new (ST_TYPE_BIN, "style-class", "placeholder", "visible", FALSE, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->drop_placeholder);

  click = clutter_click_gesture_new ();
  g_signal_connect_object (click, "recognize", G_CALLBACK (on_click), self, 0);
  clutter_actor_add_action (CLUTTER_ACTOR (self), click);

  g_signal_connect_object (overview, "showing", G_CALLBACK (create_thumbnails), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "hidden", G_CALLBACK (keep_thumbnails), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "item-drag-begin", G_CALLBACK (on_drag_begin), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "item-drag-end", G_CALLBACK (on_drag_end), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "item-drag-cancelled", G_CALLBACK (on_drag_cancelled), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "window-drag-begin", G_CALLBACK (on_drag_begin), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "window-drag-end", G_CALLBACK (on_drag_end), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "window-drag-cancelled", G_CALLBACK (on_drag_cancelled), self, G_CONNECT_SWAPPED);

  self->settings = g_settings_new (COMPOSITOR_SCHEMA);
  g_signal_connect_object (self->settings, "changed::dynamic-workspaces",
                           G_CALLBACK (update_should_show), self, G_CONNECT_SWAPPED);
  update_should_show (self);

  g_signal_connect_object (shell_layout_manager_get_default (), "monitors-changed",
                           G_CALLBACK (on_monitors_changed), self, G_CONNECT_SWAPPED);

  /* The porthole is the part of the screen the thumbnails show */
  g_signal_connect_object (shell_global_get_display (shell_global_get ()), "workareas-changed",
                           G_CALLBACK (update_porthole), self, G_CONNECT_SWAPPED);
  update_porthole (self);

  g_signal_connect (self, "notify::visible", G_CALLBACK (on_visible_changed), NULL);

  self->scroll_adjustment = g_object_ref (scroll_adjustment);
  g_signal_connect_object (scroll_adjustment, "notify::value",
                           G_CALLBACK (update_indicator), self, G_CONNECT_SWAPPED);

  return self;
}

void
shell_thumbnails_box_set_monitor_index (ShellThumbnailsBox *self,
                                        int                 monitor_index)
{
  self->monitor_index = monitor_index;
}

double
shell_thumbnails_box_get_max_thumbnail_scale (ShellThumbnailsBox *self)
{
  return self->max_thumbnail_scale;
}

gboolean
shell_thumbnails_box_get_should_show (ShellThumbnailsBox *self)
{
  return self->should_show;
}

double
shell_thumbnails_box_get_expand_fraction (ShellThumbnailsBox *self)
{
  return self->expand_fraction;
}

void
shell_thumbnails_box_set_expand_fraction (ShellThumbnailsBox *self,
                                          double              fraction)
{
  if (self->expand_fraction == fraction)
    return;
  self->expand_fraction = fraction;
  g_object_notify_by_pspec (G_OBJECT (self), box_props[BOX_PROP_EXPAND_FRACTION]);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

/* Drops on a thumbnail, or between two to make a new workspace */

static gboolean
source_is_droppable (GObject *source)
{
  ShellApp *app = shell_dnd_source_get_app (source);

  return shell_dnd_source_get_meta_window (source) ||
         (app && shell_app_can_open_new_window (app));
}

static ShellDragMotionResult
box_handle_drag_over (ShellDropTarget *target,
                      GObject         *source,
                      ClutterActor    *drag_actor,
                      float            x,
                      float            y,
                      guint32          time)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (target);
  gboolean is_xdnd = source == G_OBJECT (shell_xdnd_handler_get_default ());
  gboolean rtl = shell_util_is_rtl (NULL);
  gboolean can_create_workspaces = meta_prefs_get_dynamic_workspaces ();
  float spacing = st_theme_node_get_length (st_widget_get_theme_node (ST_WIDGET (self)), "spacing");
  int placeholder_pos = -1;
  guint length = self->thumbnails->len;

  if (!source_is_droppable (source) && !is_xdnd)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  self->drop_workspace = -1;
  for (guint i = 0; i < length; i++)
    {
      guint index = rtl ? length - i - 1 : i;

      if (can_create_workspaces && !is_xdnd)
        {
          float start, end;

          get_placeholder_target (self, index, spacing, rtl, &start, &end);
          if (x > start && x <= end)
            {
              placeholder_pos = index;
              break;
            }
        }

      if (within_workspace (self, x, index, rtl))
        {
          self->drop_workspace = index;
          break;
        }
    }

  if (self->drop_placeholder_pos != placeholder_pos)
    {
      self->drop_placeholder_pos = placeholder_pos;
      clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
    }

  if (self->drop_workspace != -1)
    return thumbnail_handle_drag_over (thumbnail_at (self, self->drop_workspace), source, time);
  else if (self->drop_placeholder_pos != -1)
    return shell_dnd_source_get_meta_window (source)
      ? SHELL_DRAG_MOTION_RESULT_MOVE_DROP : SHELL_DRAG_MOTION_RESULT_COPY_DROP;
  else
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static gboolean
box_accept_drop (ShellDropTarget *target,
                 GObject         *source,
                 ClutterActor    *drag_actor,
                 float            x,
                 float            y,
                 guint32          time)
{
  ShellThumbnailsBox *self = SHELL_THUMBNAILS_BOX (target);
  ShellWindowManager *wm = shell_window_manager_get_default ();
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  MetaWindow *window = shell_dnd_source_get_meta_window (source);
  ShellApp *app = shell_dnd_source_get_app (source);
  ShellWorkspaceThumbnail *thumbnail;
  int new_index;

  if (self->drop_workspace != -1)
    return thumbnail_accept_drop (thumbnail_at (self, self->drop_workspace), source, drag_actor);

  if (self->drop_placeholder_pos == -1)
    return FALSE;

  if (!source_is_droppable (source))
    return FALSE;

  new_index = self->drop_placeholder_pos;
  self->drop_placeholder_pos = -1;
  self->splice_index = new_index;

  shell_window_manager_insert_workspace (wm, new_index);

  if (window)
    {
      /* Move the window to our monitor first if necessary */
      shell_move_window_to_monitor_and_workspace (window, thumbnail_at (self, new_index)->monitor_index,
                                                  new_index, TRUE);
    }
  else if (app && shell_app_can_open_new_window (app))
    {
      shell_drag_source_animate_launch_at_pos (SHELL_DRAG_SOURCE (source),
                                               clutter_actor_get_x (drag_actor),
                                               clutter_actor_get_y (drag_actor));
      shell_app_open_new_window (app, new_index);
    }

  if (app)
    {
      /* The window tracker removes the workspace if the app fails to open
       * its first window in time; this only avoids removing it at once
       * while the startup sequence loads */
      shell_window_manager_keep_workspace_alive (wm,
                                                 meta_workspace_manager_get_workspace_by_index (wsm, new_index),
                                                 WORKSPACE_KEEP_ALIVE_TIME);
    }

  /* Animate the workspace (an old one that just became empty) */
  thumbnail = thumbnail_at (self, new_index);
  set_thumbnail_state (self, thumbnail, THUMBNAIL_STATE_NEW);
  thumbnail_set_slide_position (thumbnail, 1);
  thumbnail_set_collapse_fraction (thumbnail, 1);

  queue_update_states (self);

  return TRUE;
}

static void
shell_thumbnails_box_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = box_handle_drag_over;
  iface->accept_drop = box_accept_drop;
}
