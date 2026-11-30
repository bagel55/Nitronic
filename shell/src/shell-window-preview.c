/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A window in the window picker: a clone of it and its attached dialogs,
 * with the app icon, title and close button shown on hover.
 */
#include "config.h"

#include <math.h>
#include <atk/atk.h>
#include <clutter/clutter-pango.h>
#include <meta/prefs.h>
#include <meta/meta-window-actor.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-monitor-constraint.h"
#include "shell-util.h"
#include "shell-window-preview.h"
#include "shell-window-preview-layout.h"
#include "shell-window-tracker.h"

#define WINDOW_OVERLAY_IDLE_HIDE_TIMEOUT 750
#define WINDOW_OVERLAY_FADE_TIME 200

#define WINDOW_SCALE_TIME 200
#define WINDOW_ACTIVE_SIZE_INC 5 /* in each direction */

#define ICON_SIZE 64
#define ICON_OVERLAP 0.7

#define ICON_TITLE_SPACING 6

struct _ShellWindowPreview
{
  StWidget parent_instance;

  MetaWindow *meta_window;
  ClutterActor *window_actor;
  ShellDropTarget *workspace;   /* weak */
  ShellOverviewAdjustment *overview_adjustment;

  ClutterActor *window_container;
  ShellWindowPreviewLayout *layout;
  graphene_rect_t cached_bounding_box;

  ShellWindowPreview *stack_above;   /* weak */

  ShellDraggable *draggable;
  gboolean in_drag;

  ClutterActor *icon;
  StLabel *title;
  StButton *close_button;
  StSide close_button_side;

  gboolean overlay_enabled;
  gboolean overlay_shown;
  gboolean close_requested;
  gboolean destroyed;
  guint idle_hide_overlay_id;
};

static void shell_window_preview_drop_target_init (ShellDropTargetInterface *iface);
static void shell_window_preview_drag_source_init (ShellDragSourceInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellWindowPreview, shell_window_preview, ST_TYPE_WIDGET,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                      shell_window_preview_drop_target_init)
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DRAG_SOURCE,
                                                      shell_window_preview_drag_source_init))

enum
{
  PROP_0,
  PROP_WINDOW_CONTAINER,
  PROP_META_WINDOW,
  PROP_OVERLAY_ENABLED,
  PROP_LAST
};

static GParamSpec *obj_props[PROP_LAST];

enum
{
  DRAG_BEGIN,
  DRAG_CANCELLED,
  DRAG_END,
  SELECTED,
  SHOW_CHROME,
  SIZE_CHANGED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

static int
scale_factor (void)
{
  return st_theme_context_get_scale_factor (
    st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ())));
}

static gboolean
has_pointer (ClutterActor *actor)
{
  gboolean result = FALSE;

  g_object_get (actor, "has-pointer", &result, NULL);
  return result;
}

static GList *
layout_windows (ShellWindowPreview *self)
{
  return shell_window_preview_layout_get_windows (self->layout);
}

static gboolean
has_attached_dialogs (ShellWindowPreview *self)
{
  GList *windows = layout_windows (self);
  gboolean result = windows && windows->next;

  g_list_free (windows);
  return result;
}

static gboolean
window_can_close (ShellWindowPreview *self)
{
  return meta_window_can_close (self->meta_window) && !has_attached_dialogs (self);
}

static char *
get_caption (ShellWindowPreview *self)
{
  const char *title = meta_window_get_title (self->meta_window);
  g_autoptr (ShellApp) app = NULL;

  if (title && *title)
    return g_strdup (title);

  app = shell_window_tracker_get_window_app (shell_window_tracker_get_default (), self->meta_window);
  return g_strdup (app ? shell_app_get_name (app) : "");
}

static void
activate (ShellWindowPreview *self)
{
  g_signal_emit (self, signals[SELECTED], 0, shell_global_get_current_time (shell_global_get ()));
}

static void
update_icon_scale (ShellWindowPreview *self)
{
  double current;
  int initial, final;
  gboolean visible;
  double scale;

  shell_overview_adjustment_get_state_transition_params (self->overview_adjustment,
                                                         &current, &initial, &final, NULL);
  visible = initial == SHELL_CONTROLS_STATE_WINDOW_PICKER ||
            final == SHELL_CONTROLS_STATE_WINDOW_PICKER;
  scale = visible ? 1 - fabs (SHELL_CONTROLS_STATE_WINDOW_PICKER - current) : 0;

  clutter_actor_set_scale (self->icon, scale, scale);
}

static void
add_window (ShellWindowPreview *self, MetaWindow *window)
{
  ClutterActor *clone = shell_window_preview_layout_add_window (self->layout, window);

  if (!clone)
    return;

  /* The preview is reactive and gets all interaction, not the clone. DND
   * picks all actors though, so it would find the clone: hide it. */
  shell_util_set_hidden_from_pick (clone, TRUE);
}

static gboolean
add_attached_dialog (MetaWindow *window, gpointer data)
{
  ShellWindowPreview *self = data;

  if (!meta_window_get_compositor_private (window))
    return FALSE;
  if (!meta_window_is_attached_dialog (window))
    return FALSE;

  add_window (self, window);
  meta_window_foreach_transient (window, add_attached_dialog, self);
  return TRUE;
}

static void
adjust_overlay_offsets (ShellWindowPreview *self)
{
  /* scale-x and scale-y are always set in lock-step */
  double preview_scale;
  ClutterActorBox box;
  float width, height;
  float height_increase, width_increase;
  int close_align = self->close_button_side == ST_SIDE_LEFT ? -1 : 1;

  clutter_actor_get_scale (self->window_container, &preview_scale, NULL);
  clutter_actor_get_allocation_box (self->window_container, &box);
  clutter_actor_box_get_size (&box, &width, &height);

  height_increase = floorf (height * (preview_scale - 1) / 2);
  width_increase = floorf (width * (preview_scale - 1) / 2);

  clutter_actor_set_translation (self->icon, 0, height_increase, 0);
  clutter_actor_set_translation (CLUTTER_ACTOR (self->title), 0, height_increase, 0);
  clutter_actor_set_translation (CLUTTER_ACTOR (self->close_button),
                                 close_align * width_increase, -height_increase, 0);
}

static void
restack (ShellWindowPreview *self)
{
  /* Without a parent the drop succeeded: we are about to be replaced */
  ClutterActor *parent = clutter_actor_get_parent (CLUTTER_ACTOR (self));
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (!parent)
    return;

  if (self->overlay_shown)
    {
      clutter_actor_set_child_above_sibling (parent, actor, NULL);
    }
  else if (!self->stack_above)
    {
      clutter_actor_set_child_below_sibling (parent, actor, NULL);
    }
  else if (!self->stack_above->overlay_shown)
    {
      clutter_actor_set_child_above_sibling (parent, actor, CLUTTER_ACTOR (self->stack_above));
    }
  else
    {
      /* Still above the window below the one below */
      ShellWindowPreview *above = self->stack_above->stack_above;

      if (!above)
        clutter_actor_set_child_below_sibling (parent, actor, NULL);
      else
        clutter_actor_set_child_above_sibling (parent, actor, CLUTTER_ACTOR (above));
    }
}

static gboolean
transition_heads_to (ClutterActor *actor, guint target)
{
  ClutterTransition *t = clutter_actor_get_transition (actor, "opacity");
  const GValue *final;

  if (!t)
    return FALSE;
  final = clutter_interval_peek_final_value (clutter_transition_get_interval (t));
  return g_value_get_uint (final) == target;
}

void
shell_window_preview_show_overlay (ShellWindowPreview *self,
                                   gboolean            animate)
{
  ClutterActor *to_show[2] = { CLUTTER_ACTOR (self->title), NULL };
  float width, height;
  float active_extra_size, orig_size, scale;

  if (!self->overlay_enabled || self->overlay_shown)
    return;

  self->overlay_shown = TRUE;
  restack (self);

  /* Let an animation in our direction continue */
  if (animate && transition_heads_to (CLUTTER_ACTOR (self->title), 255))
    return;

  if (window_can_close (self))
    to_show[1] = CLUTTER_ACTOR (self->close_button);

  for (guint i = 0; i < G_N_ELEMENTS (to_show) && to_show[i]; i++)
    {
      clutter_actor_set_opacity (to_show[i], 0);
      clutter_actor_show (to_show[i]);
      shell_ease_opacity (to_show[i], 255, animate ? WINDOW_OVERLAY_FADE_TIME : 0,
                          CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    }

  clutter_actor_get_size (self->window_container, &width, &height);
  active_extra_size = WINDOW_ACTIVE_SIZE_INC * 2 * scale_factor ();
  orig_size = MAX (width, height);
  scale = orig_size > 0 ? (orig_size + active_extra_size) / orig_size : 1;

  shell_ease_float (self->window_container, "scale-x", scale,
                    animate ? WINDOW_SCALE_TIME : 0, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (self->window_container, "scale-y", scale,
                    animate ? WINDOW_SCALE_TIME : 0, CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  g_signal_emit (self, signals[SHOW_CHROME], 0);
}

static void
hide_when_faded (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (finished)
    clutter_actor_hide (actor);
}

void
shell_window_preview_hide_overlay (ShellWindowPreview *self,
                                   gboolean            animate)
{
  ClutterActor *to_hide[] = { CLUTTER_ACTOR (self->title), CLUTTER_ACTOR (self->close_button) };

  if (!self->overlay_shown)
    return;

  self->overlay_shown = FALSE;
  restack (self);

  /* Let an animation in our direction continue */
  if (animate && transition_heads_to (CLUTTER_ACTOR (self->title), 0))
    return;

  for (guint i = 0; i < G_N_ELEMENTS (to_hide); i++)
    {
      clutter_actor_set_opacity (to_hide[i], 255);
      shell_ease_opacity (to_hide[i], 0, animate ? WINDOW_OVERLAY_FADE_TIME : 0,
                          CLUTTER_EASE_OUT_QUAD, hide_when_faded, NULL);
    }

  shell_ease_float (self->window_container, "scale-x", 1,
                    animate ? WINDOW_SCALE_TIME : 0, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (self->window_container, "scale-y", 1,
                    animate ? WINDOW_SCALE_TIME : 0, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
delete_all (ShellWindowPreview *self)
{
  GList *windows = layout_windows (self);
  guint32 time = shell_global_get_current_time (shell_global_get ());

  /* Bottom-most (most modal) first */
  for (GList *l = g_list_last (windows); l; l = l->prev)
    meta_window_delete (l->data, time);
  g_list_free (windows);

  self->close_requested = TRUE;
}

/**
 * shell_window_preview_add_dialog:
 * @preview: a #ShellWindowPreview
 * @dialog: a new transient window
 *
 * Shows @dialog if it is attached to the window.
 */
void
shell_window_preview_add_dialog (ShellWindowPreview *self,
                                 MetaWindow         *dialog)
{
  MetaWindow *parent = meta_window_get_transient_for (dialog);

  while (parent && meta_window_is_attached_dialog (parent))
    parent = meta_window_get_transient_for (parent);

  if (meta_window_is_attached_dialog (dialog) && parent == self->meta_window)
    add_window (self, dialog);

  /* After a close request, a dialog is likely a close confirmation:
   * leave the overview */
  if (self->close_requested)
    activate (self);
}

/* The window just below us, following DND reparenting */
static ShellWindowPreview *
get_actual_stack_above (ShellWindowPreview *self)
{
  if (!self->stack_above)
    return NULL;

  if (self->in_drag)
    return self->stack_above->destroyed ? NULL : get_actual_stack_above (self->stack_above);

  return self->stack_above;
}

/**
 * shell_window_preview_set_stack_above:
 * @preview: a #ShellWindowPreview
 * @above: (nullable): the preview to stack directly above
 */
void
shell_window_preview_set_stack_above (ShellWindowPreview *self,
                                      ShellWindowPreview *above)
{
  ClutterActor *parent;
  ShellWindowPreview *actual;

  g_set_weak_pointer (&self->stack_above, above);
  /* Fixed up after the drag */
  if (self->in_drag)
    return;

  parent = clutter_actor_get_parent (CLUTTER_ACTOR (self));
  if (!parent)
    return;

  actual = get_actual_stack_above (self);
  if (!actual)
    clutter_actor_set_child_below_sibling (parent, CLUTTER_ACTOR (self), NULL);
  else
    clutter_actor_set_child_above_sibling (parent, CLUTTER_ACTOR (self), CLUTTER_ACTOR (actual));
}

static gboolean
idle_hide_overlay (gpointer data)
{
  ShellWindowPreview *self = data;

  if (has_pointer (CLUTTER_ACTOR (self->close_button)) ||
      has_pointer (self->icon) ||
      has_pointer (CLUTTER_ACTOR (self->title)))
    return G_SOURCE_CONTINUE;

  if (!has_pointer (CLUTTER_ACTOR (self)))
    shell_window_preview_hide_overlay (self, TRUE);

  self->idle_hide_overlay_id = 0;
  return G_SOURCE_REMOVE;
}

static void
on_enter (ShellWindowPreview *self)
{
  shell_window_preview_show_overlay (self, TRUE);
}

static void
on_leave (ShellWindowPreview *self)
{
  if (self->destroyed)
    return;

  g_clear_handle_id (&self->idle_hide_overlay_id, g_source_remove);
  self->idle_hide_overlay_id = g_timeout_add (WINDOW_OVERLAY_IDLE_HIDE_TIMEOUT, idle_hide_overlay, self);
  g_source_set_name_by_id (self->idle_hide_overlay_id, "[nitronic] window preview idle hide overlay");
}

static void
on_drag_begin (ShellWindowPreview *self)
{
  self->in_drag = TRUE;
  shell_window_preview_hide_overlay (self, FALSE);
  g_signal_emit (self, signals[DRAG_BEGIN], 0);
}

static void
on_drag_cancelled (ShellWindowPreview *self)
{
  g_signal_emit (self, signals[DRAG_CANCELLED], 0);
}

static void
on_drag_end (ShellWindowPreview *self)
{
  self->in_drag = FALSE;

  restack (self);

  if (has_pointer (CLUTTER_ACTOR (self)))
    shell_window_preview_show_overlay (self, TRUE);

  g_signal_emit (self, signals[DRAG_END], 0);
}

static void
on_bounding_box_changed (ShellWindowPreview *self)
{
  ClutterActorBox *box = shell_window_preview_layout_get_bounding_box (self->layout);

  graphene_rect_init (&self->cached_bounding_box, box->x1, box->y1,
                      clutter_actor_box_get_width (box), clutter_actor_box_get_height (box));

  /* 0x0 means all windows were removed */
  if (clutter_actor_box_get_area (box) > 0)
    g_signal_emit (self, signals[SIZE_CHANGED], 0);
}

static void
on_title_changed (ShellWindowPreview *self)
{
  g_autofree char *caption = get_caption (self);

  st_label_set_text (self->title, caption);
}

static void
on_realized (ShellWindowPreview *self)
{
  if (!clutter_actor_is_realized (CLUTTER_ACTOR (self)))
    return;

  st_widget_ensure_style (ST_WIDGET (self->title));
  st_widget_ensure_style (ST_WIDGET (self->icon));
}

static void
on_long_press (ShellWindowPreview *self)
{
  shell_window_preview_show_overlay (self, TRUE);
}

static gboolean
on_activate_binding (GObject             *object,
                     const char          *action_name,
                     guint                key_val,
                     ClutterModifierType  modifiers,
                     gpointer             data)
{
  activate (SHELL_WINDOW_PREVIEW (object));
  return CLUTTER_EVENT_STOP;
}

static ClutterConstraint *
align (ClutterActor *source, ClutterAlignAxis axis, float pivot_x, float pivot_y, float factor)
{
  graphene_point_t pivot = GRAPHENE_POINT_INIT (pivot_x, pivot_y);

  return g_object_new (CLUTTER_TYPE_ALIGN_CONSTRAINT,
                       "source", source,
                       "align-axis", axis,
                       "pivot-point", &pivot,
                       "factor", factor,
                       NULL);
}

static void
setup (ShellWindowPreview *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  g_autoptr (ShellApp) app = NULL;
  g_autofree char *caption = NULL;
  ClutterAction *click, *long_press, *motion;
  MetaButtonLayout button_layout;
  float icon_bottom_overlap = ICON_SIZE * (1 - ICON_OVERLAP);

  self->window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (self->meta_window));

  g_signal_connect_object (self->window_container, "notify::scale-x",
                           G_CALLBACK (adjust_overlay_offsets), self, G_CONNECT_SWAPPED);
  self->layout = g_object_new (SHELL_TYPE_WINDOW_PREVIEW_LAYOUT, NULL);
  clutter_actor_set_layout_manager (self->window_container, CLUTTER_LAYOUT_MANAGER (self->layout));
  clutter_actor_add_child (actor, self->window_container);

  add_window (self, self->meta_window);

  shell_dnd_set_delegate (actor, G_OBJECT (self));

  on_bounding_box_changed (self);
  g_signal_connect_object (self->layout, "notify::bounding-box",
                           G_CALLBACK (on_bounding_box_changed), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (self->window_actor, "destroy",
                           G_CALLBACK (clutter_actor_destroy), self, G_CONNECT_SWAPPED);

  meta_window_foreach_transient (self->meta_window, add_attached_dialog, self);

  self->draggable = g_object_new (SHELL_TYPE_DRAGGABLE,
                                  "actor", actor,
                                  "restore-on-success", TRUE,
                                  "drag-actor-max-size", SHELL_WINDOW_DND_SIZE,
                                  "drag-actor-opacity", SHELL_DRAGGING_WINDOW_OPACITY,
                                  NULL);
  g_signal_connect_object (self->draggable, "drag-begin", G_CALLBACK (on_drag_begin), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->draggable, "drag-cancelled", G_CALLBACK (on_drag_cancelled), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->draggable, "drag-end", G_CALLBACK (on_drag_end), self, G_CONNECT_SWAPPED);

  click = clutter_click_gesture_new ();
  g_signal_connect_object (click, "recognize", G_CALLBACK (activate), self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (actor, click);

  long_press = clutter_long_press_gesture_new ();
  g_signal_connect_object (long_press, "recognize", G_CALLBACK (on_long_press), self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (actor, long_press);
  clutter_gesture_can_not_cancel (CLUTTER_GESTURE (long_press),
                                  CLUTTER_GESTURE (shell_draggable_get_start_gesture (self->draggable)));

  self->overlay_enabled = TRUE;

  app = shell_window_tracker_get_window_app (shell_window_tracker_get_default (), self->meta_window);
  self->icon = app ? shell_app_create_icon_texture (app, ICON_SIZE) : CLUTTER_ACTOR (st_icon_new ());
  st_widget_add_style_class_name (ST_WIDGET (self->icon), "window-icon");
  st_widget_add_style_class_name (ST_WIDGET (self->icon), "icon-dropshadow");
  clutter_actor_set_reactive (self->icon, TRUE);
  clutter_actor_set_pivot_point (self->icon, 0.5f, 0.5f);
  clutter_actor_add_constraint (self->icon,
                                clutter_bind_constraint_new (self->window_container, CLUTTER_BIND_POSITION, 0));
  clutter_actor_add_constraint (self->icon, align (self->window_container, CLUTTER_ALIGN_X_AXIS, 0, 0, 0.5f));
  clutter_actor_add_constraint (self->icon,
                                align (self->window_container, CLUTTER_ALIGN_Y_AXIS, -1, ICON_OVERLAP, 1));

  caption = get_caption (self);
  self->title = g_object_new (ST_TYPE_LABEL,
                              "visible", FALSE,
                              "style-class", "window-caption",
                              "text", caption,
                              "reactive", TRUE,
                              NULL);
  clutter_text_set_single_line_mode (CLUTTER_TEXT (st_label_get_clutter_text (self->title)), TRUE);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->title),
                                clutter_bind_constraint_new (self->window_container, CLUTTER_BIND_X, 0));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->title),
                                clutter_bind_constraint_new (self->window_container, CLUTTER_BIND_Y,
                                                             scale_factor () * (icon_bottom_overlap + ICON_TITLE_SPACING)));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->title),
                                align (self->window_container, CLUTTER_ALIGN_X_AXIS, 0, 0, 0.5f));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->title),
                                align (self->window_container, CLUTTER_ALIGN_Y_AXIS, -1, 0, 1));
  clutter_text_set_ellipsize (CLUTTER_TEXT (st_label_get_clutter_text (self->title)), PANGO_ELLIPSIZE_END);
  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (self->title));
  g_signal_connect_object (self->meta_window, "notify::title",
                           G_CALLBACK (on_title_changed), self, G_CONNECT_SWAPPED);

  meta_prefs_get_button_layout (&button_layout);
  self->close_button_side = ST_SIDE_RIGHT;
  for (int i = 0; i < META_BUTTON_FUNCTION_LAST && button_layout.left_buttons[i] != META_BUTTON_FUNCTION_LAST; i++)
    {
      if (button_layout.left_buttons[i] == META_BUTTON_FUNCTION_CLOSE)
        self->close_button_side = ST_SIDE_LEFT;
    }

  self->close_button = g_object_new (ST_TYPE_BUTTON,
                                     "visible", FALSE,
                                     "style-class", "window-close",
                                     "icon-name", "preview-close-symbolic",
                                     NULL);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->close_button),
                                clutter_bind_constraint_new (self->window_container, CLUTTER_BIND_POSITION, 0));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->close_button),
                                align (self->window_container, CLUTTER_ALIGN_X_AXIS, 0.5f, -1,
                                       self->close_button_side == ST_SIDE_LEFT ? 0 : 1));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->close_button),
                                align (self->window_container, CLUTTER_ALIGN_Y_AXIS, -1, 0.5f, 0));
  g_signal_connect_object (self->close_button, "clicked", G_CALLBACK (delete_all), self, G_CONNECT_SWAPPED);

  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->title));
  clutter_actor_add_child (actor, self->icon);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->close_button));

  g_signal_connect_object (self->overview_adjustment, "notify::value",
                           G_CALLBACK (update_icon_scale), self, G_CONNECT_SWAPPED);
  update_icon_scale (self);

  g_signal_connect (self, "notify::realized", G_CALLBACK (on_realized), NULL);

  motion = clutter_motion_controller_new ();
  g_signal_connect_object (motion, "enter", G_CALLBACK (on_enter), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (motion, "leave", G_CALLBACK (on_leave), self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (actor, motion);

}

static void
shell_window_preview_get_property (GObject      *gobject,
                                   unsigned int  property_id,
                                   GValue       *value,
                                   GParamSpec   *pspec)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (gobject);

  switch (property_id)
    {
    case PROP_WINDOW_CONTAINER:
      g_value_set_object (value, self->window_container);
      break;
    case PROP_META_WINDOW:
      g_value_set_object (value, self->meta_window);
      break;
    case PROP_OVERLAY_ENABLED:
      g_value_set_boolean (value, self->overlay_enabled);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (gobject, property_id, pspec);
    }
}

static void
shell_window_preview_set_property (GObject      *gobject,
                                   unsigned int  property_id,
                                   const GValue *value,
                                   GParamSpec   *pspec)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (gobject);

  switch (property_id)
    {
    case PROP_OVERLAY_ENABLED:
      shell_window_preview_set_overlay_enabled (self, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (gobject, property_id, pspec);
    }
}

static void
shell_window_preview_get_preferred_width (ClutterActor *actor,
                                          float         for_height,
                                          float        *min_width_p,
                                          float        *natural_width_p)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (actor);
  StThemeNode *theme_node = st_widget_get_theme_node (ST_WIDGET (self));
  float min_width, nat_width;

  st_theme_node_adjust_for_height (theme_node, &for_height);

  clutter_actor_get_preferred_width (self->window_container, for_height,
                                     &min_width, &nat_width);

  st_theme_node_adjust_preferred_width (theme_node, &min_width, &nat_width);

  if (min_width_p)
    *min_width_p = min_width;
  if (natural_width_p)
    *natural_width_p = nat_width;
}

static void
shell_window_preview_get_preferred_height (ClutterActor *actor,
                                           float         for_width,
                                           float        *min_height_p,
                                           float        *natural_height_p)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (actor);
  StThemeNode *theme_node = st_widget_get_theme_node (ST_WIDGET (self));
  float min_height, nat_height;

  st_theme_node_adjust_for_width (theme_node, &for_width);

  clutter_actor_get_preferred_height (self->window_container, for_width,
                                      &min_height, &nat_height);

  st_theme_node_adjust_preferred_height (theme_node, &min_height, &nat_height);

  if (min_height_p)
    *min_height_p = min_height;
  if (natural_height_p)
    *natural_height_p = nat_height;
}

static void
shell_window_preview_allocate (ClutterActor          *actor,
                               const ClutterActorBox *box)
{
  StThemeNode *theme_node = st_widget_get_theme_node (ST_WIDGET (actor));
  ClutterActorBox content_box;
  float x, y, max_width, max_height;
  ClutterActorIter iter;
  ClutterActor *child;

  clutter_actor_set_allocation (actor, box);

  st_theme_node_get_content_box (theme_node, box, &content_box);

  clutter_actor_box_get_origin (&content_box, &x, &y);
  clutter_actor_box_get_size (&content_box, &max_width, &max_height);

  clutter_actor_iter_init (&iter, actor);
  while (clutter_actor_iter_next (&iter, &child))
    clutter_actor_allocate_available_size (child, x, y, max_width, max_height);
}

static gboolean
shell_window_preview_has_overlaps (ClutterActor *actor)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (actor);

  return has_attached_dialogs (self) ||
         clutter_actor_is_visible (self->icon) ||
         clutter_actor_is_visible (CLUTTER_ACTOR (self->close_button));
}

static void
shell_window_preview_key_focus_in (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_window_preview_parent_class)->key_focus_in (actor);
  shell_window_preview_show_overlay (SHELL_WINDOW_PREVIEW (actor), TRUE);
}

static void
shell_window_preview_key_focus_out (ClutterActor *actor)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (actor);
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());

  CLUTTER_ACTOR_CLASS (shell_window_preview_parent_class)->key_focus_out (actor);

  if (clutter_stage_get_grab_actor (stage) != CLUTTER_ACTOR (self->close_button))
    shell_window_preview_hide_overlay (self, TRUE);
}

/* JS may keep us alive past destruction */
static void
disconnect_external (ShellWindowPreview *self)
{
  if (self->meta_window)
    g_signal_handlers_disconnect_by_data (self->meta_window, self);
  if (self->overview_adjustment)
    g_signal_handlers_disconnect_by_data (self->overview_adjustment, self);
  if (self->window_actor)
    g_signal_handlers_disconnect_by_data (self->window_actor, self);
}

static void
shell_window_preview_destroy (ClutterActor *actor)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (actor);

  if (!self->destroyed)
    {
      self->destroyed = TRUE;
      shell_dnd_set_delegate (actor, NULL);
      g_clear_handle_id (&self->idle_hide_overlay_id, g_source_remove);

      disconnect_external (self);

      if (self->in_drag)
        {
          g_signal_emit (self, signals[DRAG_END], 0);
          self->in_drag = FALSE;
        }
    }

  CLUTTER_ACTOR_CLASS (shell_window_preview_parent_class)->destroy (actor);
}

static void
shell_window_preview_dispose (GObject *gobject)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (gobject);

  g_clear_handle_id (&self->idle_hide_overlay_id, g_source_remove);
  disconnect_external (self);
  self->window_actor = NULL;
  g_clear_object (&self->draggable);
  g_clear_object (&self->window_container);
  g_clear_object (&self->meta_window);
  g_clear_object (&self->overview_adjustment);
  g_clear_weak_pointer (&self->workspace);
  g_clear_weak_pointer (&self->stack_above);

  G_OBJECT_CLASS (shell_window_preview_parent_class)->dispose (gobject);
}

static void
shell_window_preview_init (ShellWindowPreview *self)
{
  self->window_container = clutter_actor_new ();
  g_object_ref_sink (self->window_container);
  clutter_actor_set_pivot_point (self->window_container, 0.5f, 0.5f);
}

static void
shell_window_preview_class_init (ShellWindowPreviewClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  ClutterBindingPool *pool;
  GType type = G_TYPE_FROM_CLASS (klass);

  actor_class->get_preferred_width = shell_window_preview_get_preferred_width;
  actor_class->get_preferred_height = shell_window_preview_get_preferred_height;
  actor_class->allocate = shell_window_preview_allocate;
  actor_class->has_overlaps = shell_window_preview_has_overlaps;
  actor_class->key_focus_in = shell_window_preview_key_focus_in;
  actor_class->key_focus_out = shell_window_preview_key_focus_out;
  actor_class->destroy = shell_window_preview_destroy;

  gobject_class->dispose = shell_window_preview_dispose;
  gobject_class->get_property = shell_window_preview_get_property;
  gobject_class->set_property = shell_window_preview_set_property;

  obj_props[PROP_WINDOW_CONTAINER] =
    g_param_spec_object ("window-container", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  obj_props[PROP_META_WINDOW] =
    g_param_spec_object ("meta-window", NULL, NULL, META_TYPE_WINDOW,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  obj_props[PROP_OVERLAY_ENABLED] =
    g_param_spec_boolean ("overlay-enabled", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (gobject_class, PROP_LAST, obj_props);

  signals[DRAG_BEGIN] = g_signal_new ("drag-begin", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[DRAG_CANCELLED] = g_signal_new ("drag-cancelled", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[DRAG_END] = g_signal_new ("drag-end", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SELECTED] = g_signal_new ("selected", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                    G_TYPE_NONE, 1, G_TYPE_UINT);
  signals[SHOW_CHROME] = g_signal_new ("show-chrome", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIZE_CHANGED] = g_signal_new ("size-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "activate", CLUTTER_KEY_Return, 0,
                                       G_CALLBACK (on_activate_binding), NULL, NULL);
}

/* Drops on a window go to its workspace */

static ShellDragMotionResult
preview_handle_drag_over (ShellDropTarget *target,
                          GObject         *source,
                          ClutterActor    *drag_actor,
                          float            x,
                          float            y,
                          guint32          time)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (target);

  if (!self->workspace)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;
  return shell_drop_target_handle_drag_over (self->workspace, source, drag_actor, x, y, time);
}

static gboolean
preview_accept_drop (ShellDropTarget *target,
                     GObject         *source,
                     ClutterActor    *drag_actor,
                     float            x,
                     float            y,
                     guint32          time)
{
  ShellWindowPreview *self = SHELL_WINDOW_PREVIEW (target);

  if (!self->workspace)
    return FALSE;
  return shell_drop_target_accept_drop (self->workspace, source, drag_actor, x, y, time);
}

static void
shell_window_preview_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = preview_handle_drag_over;
  iface->accept_drop = preview_accept_drop;
}

static MetaWindow *
preview_get_meta_window (ShellDragSource *source)
{
  return SHELL_WINDOW_PREVIEW (source)->meta_window;
}

static void
shell_window_preview_drag_source_init (ShellDragSourceInterface *iface)
{
  iface->get_meta_window = preview_get_meta_window;
}

/**
 * shell_window_preview_new:
 * @window: the window to show
 * @workspace: (nullable): where drops on the preview go
 * @overview_adjustment: the overview state
 *
 * Returns: (transfer floating): a new #ShellWindowPreview
 */
ShellWindowPreview *
shell_window_preview_new (MetaWindow              *window,
                          ShellDropTarget         *workspace,
                          ShellOverviewAdjustment *overview_adjustment)
{
  ShellWindowPreview *self = g_object_new (SHELL_TYPE_WINDOW_PREVIEW,
                                           "reactive", TRUE,
                                           "can-focus", TRUE,
                                           "accessible-role", ATK_ROLE_PUSH_BUTTON,
                                           "offscreen-redirect", CLUTTER_OFFSCREEN_REDIRECT_AUTOMATIC_FOR_OPACITY,
                                           NULL);

  self->meta_window = g_object_ref (window);
  g_set_weak_pointer (&self->workspace, workspace);
  self->overview_adjustment = g_object_ref (overview_adjustment);
  setup (self);
  return self;
}

/**
 * shell_window_preview_get_window_container:
 * @preview: a #ShellWindowPreview
 *
 * Returns: (transfer none): the actor holding the window clones
 */
ClutterActor *
shell_window_preview_get_window_container (ShellWindowPreview *self)
{
  g_return_val_if_fail (SHELL_IS_WINDOW_PREVIEW (self), NULL);

  return self->window_container;
}

/**
 * shell_window_preview_get_meta_window:
 * @preview: a #ShellWindowPreview
 *
 * Returns: (transfer none): the window
 */
MetaWindow *
shell_window_preview_get_meta_window (ShellWindowPreview *self)
{
  return self->meta_window;
}

gboolean
shell_window_preview_get_in_drag (ShellWindowPreview *self)
{
  return self->in_drag;
}

gboolean
shell_window_preview_get_overlay_enabled (ShellWindowPreview *self)
{
  return self->overlay_enabled;
}

void
shell_window_preview_set_overlay_enabled (ShellWindowPreview *self,
                                          gboolean            enabled)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());

  if (self->overlay_enabled == !!enabled)
    return;

  self->overlay_enabled = !!enabled;
  g_object_notify_by_pspec (G_OBJECT (self), obj_props[PROP_OVERLAY_ENABLED]);

  if (!enabled)
    shell_window_preview_hide_overlay (self, FALSE);
  else if (has_pointer (CLUTTER_ACTOR (self)) ||
           clutter_stage_get_key_focus (stage) == CLUTTER_ACTOR (self))
    shell_window_preview_show_overlay (self, TRUE);
}

/**
 * shell_window_preview_get_bounding_box:
 * @preview: a #ShellWindowPreview
 * @box: (out caller-allocates): the window and its dialogs, in stage coordinates
 */
void
shell_window_preview_get_bounding_box (ShellWindowPreview *self,
                                       graphene_rect_t    *box)
{
  *box = self->cached_bounding_box;
}

/**
 * shell_window_preview_overlap_heights:
 * @preview: a #ShellWindowPreview
 * @top: (out): how far the chrome reaches above the window
 * @bottom: (out): how far below
 */
void
shell_window_preview_overlap_heights (ShellWindowPreview *self,
                                      float              *top,
                                      float              *bottom)
{
  float title_height;

  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->title), -1, NULL, &title_height);

  *top = 0;
  *bottom = ICON_TITLE_SPACING + title_height;
}

/**
 * shell_window_preview_chrome_heights:
 * @preview: a #ShellWindowPreview
 * @top: (out): room the chrome needs above the window
 * @bottom: (out): room below
 */
void
shell_window_preview_chrome_heights (ShellWindowPreview *self,
                                     float              *top,
                                     float              *bottom)
{
  float close_height, icon_height;
  float active_extra_size = WINDOW_ACTIVE_SIZE_INC * scale_factor ();

  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->close_button), -1, NULL, &close_height);
  clutter_actor_get_preferred_height (self->icon, -1, NULL, &icon_height);

  *top = close_height / 2 + active_extra_size;
  *bottom = (1 - ICON_OVERLAP) * icon_height + active_extra_size;
}

/**
 * shell_window_preview_chrome_widths:
 * @preview: a #ShellWindowPreview
 * @left: (out): room the chrome needs left of the window
 * @right: (out): room right of it
 */
void
shell_window_preview_chrome_widths (ShellWindowPreview *self,
                                    float              *left,
                                    float              *right)
{
  float close_width;
  float active_extra_size = WINDOW_ACTIVE_SIZE_INC * scale_factor ();
  gboolean on_left = self->close_button_side == ST_SIDE_LEFT;

  clutter_actor_get_preferred_width (CLUTTER_ACTOR (self->close_button), -1, NULL, &close_width);

  *left = (on_left ? close_width / 2 : 0) + active_extra_size;
  *right = (on_left ? 0 : close_width / 2) + active_extra_size;
}
