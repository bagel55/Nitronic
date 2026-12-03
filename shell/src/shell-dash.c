/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The dash: the favorite and running apps at the bottom of the overview,
 * a drop target to pin and reorder apps, and the button showing the app
 * grid, which unpins apps dropped on it.
 */

#include "config.h"

#include <math.h>
#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-app-display.h"
#include "shell-app-favorites.h"
#include "shell-app-system.h"
#include "shell-dash.h"
#include "shell-deferred-work.h"
#include "shell-dnd.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-icon-grid.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "shell-switcher-popup.h"

#define DASH_ANIMATION_TIME 200
#define DASH_ITEM_LABEL_SHOW_TIME 150
#define DASH_ITEM_LABEL_HIDE_TIME 100
#define DASH_ITEM_HOVER_TIMEOUT 300

static const int base_icon_sizes[] = { 16, 22, 24, 32, 48, 64 };

static ShellOverview *
overview (void)
{
  return shell_overview_get_default ();
}

static MetaLaters *
laters (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  return meta_compositor_get_laters (meta_display_get_compositor (display));
}

static gboolean
favorites_writable (void)
{
  return g_settings_is_writable (shell_global_get_settings (shell_global_get ()), "favorite-apps");
}

static ShellApp *
get_app_from_source (GObject *source)
{
  if (SHELL_IS_APP_ICON (source))
    return shell_app_icon_get_app (SHELL_APP_ICON (source));
  return NULL;
}

/* DashIcon: an app icon that takes no drops and stays put when dragged */

typedef ShellAppIcon ShellDashIcon;
typedef ShellAppIconClass ShellDashIconClass;

static GType shell_dash_icon_get_type (void);
G_DEFINE_TYPE (ShellDashIcon, shell_dash_icon, SHELL_TYPE_APP_ICON)

static void
shell_dash_icon_scale_and_fade (ShellAppViewItem *item)
{
}

static ShellDragMotionResult
shell_dash_icon_handle_drag_over (ShellAppViewItem *item,
                                  GObject          *source,
                                  ClutterActor     *actor,
                                  float             x,
                                  float             y,
                                  guint32           time)
{
  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static gboolean
shell_dash_icon_accept_drop (ShellAppViewItem *item,
                             GObject          *source,
                             ClutterActor     *actor,
                             float             x,
                             float             y,
                             guint32           time)
{
  return FALSE;
}

static void
shell_dash_icon_class_init (ShellDashIconClass *klass)
{
  ShellAppViewItemClass *item_class = SHELL_APP_VIEW_ITEM_CLASS (klass);

  item_class->scale_and_fade = shell_dash_icon_scale_and_fade;
  item_class->undo_scale_and_fade = shell_dash_icon_scale_and_fade;
  item_class->handle_drag_over = shell_dash_icon_handle_drag_over;
  item_class->accept_drop = shell_dash_icon_accept_drop;
}

static void
shell_dash_icon_init (ShellDashIcon *self)
{
}

static ShellAppIcon *
shell_dash_icon_new (ShellApp *app)
{
  return g_object_new (shell_dash_icon_get_type (),
                       "app", app,
                       "show-label", FALSE,
                       "popup-menu-side", ST_SIDE_BOTTOM,
                       NULL);
}

/* DashItemContainer: like StBin, taking the child's scale into account
 * when requesting a size */

#define SHELL_TYPE_DASH_ITEM_CONTAINER (shell_dash_item_container_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellDashItemContainer, shell_dash_item_container,
                          SHELL, DASH_ITEM_CONTAINER, StWidget)

struct _ShellDashItemContainerClass
{
  StWidgetClass parent_class;
};

typedef struct
{
  char *label_text;
  StLabel *label;          /* weak */
  ClutterActor *child;
  gboolean animating_out;
} ShellDashItemContainerPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellDashItemContainer, shell_dash_item_container, ST_TYPE_WIDGET)

#define CONTAINER_PRIV(o) ((ShellDashItemContainerPrivate *) shell_dash_item_container_get_instance_private (SHELL_DASH_ITEM_CONTAINER (o)))

static void
shell_dash_item_container_get_preferred_width (ClutterActor *actor,
                                               float         for_height,
                                               float        *min_width,
                                               float        *nat_width)
{
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float min, nat;
  double scale_x;

  st_theme_node_adjust_for_height (node, &for_height);
  CLUTTER_ACTOR_CLASS (shell_dash_item_container_parent_class)->get_preferred_width (actor, for_height,
                                                                                    &min, &nat);
  clutter_actor_get_scale (actor, &scale_x, NULL);
  min *= scale_x;
  nat *= scale_x;
  st_theme_node_adjust_preferred_width (node, &min, &nat);

  if (min_width)
    *min_width = min;
  if (nat_width)
    *nat_width = nat;
}

static void
shell_dash_item_container_get_preferred_height (ClutterActor *actor,
                                                float         for_width,
                                                float        *min_height,
                                                float        *nat_height)
{
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float min, nat;
  double scale_y;

  st_theme_node_adjust_for_width (node, &for_width);
  CLUTTER_ACTOR_CLASS (shell_dash_item_container_parent_class)->get_preferred_height (actor, for_width,
                                                                                     &min, &nat);
  clutter_actor_get_scale (actor, NULL, &scale_y);
  min *= scale_y;
  nat *= scale_y;
  st_theme_node_adjust_preferred_height (node, &min, &nat);

  if (min_height)
    *min_height = min;
  if (nat_height)
    *nat_height = nat;
}

static void
shell_dash_item_container_destroy (ClutterActor *actor)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (actor);

  if (priv->child)
    clutter_actor_destroy (priv->child);
  priv->child = NULL;
  if (priv->label)
    clutter_actor_destroy (CLUTTER_ACTOR (priv->label));
  g_clear_weak_pointer (&priv->label);

  CLUTTER_ACTOR_CLASS (shell_dash_item_container_parent_class)->destroy (actor);
}

static void
shell_dash_item_container_finalize (GObject *object)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (object);

  g_free (priv->label_text);
  g_clear_weak_pointer (&priv->label);

  G_OBJECT_CLASS (shell_dash_item_container_parent_class)->finalize (object);
}

static void
shell_dash_item_container_class_init (ShellDashItemContainerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->finalize = shell_dash_item_container_finalize;
  actor_class->get_preferred_width = shell_dash_item_container_get_preferred_width;
  actor_class->get_preferred_height = shell_dash_item_container_get_preferred_height;
  actor_class->destroy = shell_dash_item_container_destroy;
}

static void
shell_dash_item_container_init (ShellDashItemContainer *self)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  StLabel *label;

  st_widget_set_style_class_name (ST_WIDGET (self), "dash-item-container");
  clutter_actor_set_pivot_point (actor, .5, .5);
  clutter_actor_set_layout_manager (actor, clutter_bin_layout_new ());
  clutter_actor_set_scale (actor, 0, 0);
  clutter_actor_set_opacity (actor, 0);
  clutter_actor_set_x_expand (actor, TRUE);
  clutter_actor_set_x_align (actor, CLUTTER_ACTOR_ALIGN_CENTER);

  label = g_object_new (ST_TYPE_LABEL, "style-class", "dash-label", NULL);
  clutter_actor_hide (CLUTTER_ACTOR (label));
  shell_layout_manager_add_chrome (shell_layout_manager_get_default (),
                                   CLUTTER_ACTOR (label), SHELL_CHROME_NONE);
  g_set_weak_pointer (&priv->label, label);

  g_signal_connect (self, "notify::scale-x", G_CALLBACK (clutter_actor_queue_relayout), NULL);
  g_signal_connect (self, "notify::scale-y", G_CALLBACK (clutter_actor_queue_relayout), NULL);
}

static ClutterActor *
container_get_child (ShellDashItemContainer *self)
{
  return CONTAINER_PRIV (self)->child;
}

static void
container_set_child (ShellDashItemContainer *self,
                     ClutterActor           *actor)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (self);

  if (priv->child == actor)
    return;

  clutter_actor_destroy_all_children (CLUTTER_ACTOR (self));

  priv->child = actor;
  clutter_actor_set_y_expand (actor, TRUE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), actor);
}

static void
container_set_label_text (ShellDashItemContainer *self,
                          const char             *text)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (self);

  g_free (priv->label_text);
  priv->label_text = g_strdup (text);
  if (priv->child)
    clutter_actor_set_accessible_name (priv->child, text);
}

static void
container_show_label (ShellDashItemContainer *self)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (self);
  ClutterActor *label = CLUTTER_ACTOR (priv->label);
  ClutterActorBox allocation;
  float stage_x, stage_y, item_width, label_width, x, y, stage_width;
  double y_offset;

  if (!priv->label_text || !*priv->label_text || !label)
    return;

  st_label_set_text (priv->label, priv->label_text);
  clutter_actor_set_opacity (label, 0);
  clutter_actor_show (label);

  clutter_actor_get_transformed_position (CLUTTER_ACTOR (self), &stage_x, &stage_y);
  clutter_actor_get_allocation_box (CLUTTER_ACTOR (self), &allocation);
  item_width = clutter_actor_box_get_width (&allocation);

  label_width = clutter_actor_get_width (label);
  stage_width = clutter_actor_get_width (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
  x = floorf ((item_width - label_width) / 2);
  x = CLAMP (stage_x + x, 0, stage_width - label_width);

  y_offset = st_theme_node_get_length (st_widget_get_theme_node (ST_WIDGET (label)), "-y-offset");
  y = stage_y - clutter_actor_get_height (label) - y_offset;

  clutter_actor_set_position (label, x, y);
  shell_ease_opacity (label, 255, DASH_ITEM_LABEL_SHOW_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
hide_label_done (ClutterActor *label,
                 gboolean      finished,
                 gpointer      data)
{
  /* Showing the label again cuts the fade-out short */
  if (finished)
    clutter_actor_hide (label);
}

static void
container_hide_label (ShellDashItemContainer *self)
{
  ClutterActor *label = CLUTTER_ACTOR (CONTAINER_PRIV (self)->label);

  if (label)
    shell_ease_opacity (label, 0, DASH_ITEM_LABEL_HIDE_TIME, CLUTTER_EASE_OUT_QUAD,
                        hide_label_done, NULL);
}

static void
container_show (ShellDashItemContainer *self,
                gboolean                animate)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  guint time = animate ? DASH_ANIMATION_TIME : 0;

  if (!CONTAINER_PRIV (self)->child)
    return;

  shell_ease_float (actor, "scale-x", 1, time, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "scale-y", 1, time, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_opacity (actor, 255, time, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
animate_out_done (ClutterActor *actor,
                  gboolean      finished,
                  gpointer      data)
{
  /* Only a finished animation destroys: a later redisplay can animate the
   * same item out again, replacing this one */
  if (finished)
    clutter_actor_destroy (actor);
}

static void
container_animate_out_and_destroy (ShellDashItemContainer *self)
{
  ShellDashItemContainerPrivate *priv = CONTAINER_PRIV (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (priv->label)
    clutter_actor_hide (CLUTTER_ACTOR (priv->label));

  if (!priv->child)
    {
      clutter_actor_destroy (actor);
      return;
    }

  priv->animating_out = TRUE;
  shell_ease_float (actor, "scale-x", 0, DASH_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "scale-y", 0, DASH_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_opacity (actor, 0, DASH_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, animate_out_done, NULL);
}

static ShellDashItemContainer *
container_new_with_child (ClutterActor *child)
{
  ShellDashItemContainer *self = g_object_new (SHELL_TYPE_DASH_ITEM_CONTAINER, NULL);

  container_set_child (self, child);
  return self;
}

/* ShowAppsIcon */

#define SHELL_TYPE_SHOW_APPS_ICON (shell_show_apps_icon_get_type ())
G_DECLARE_FINAL_TYPE (ShellShowAppsIcon, shell_show_apps_icon, SHELL, SHOW_APPS_ICON,
                      ShellDashItemContainer)

struct _ShellShowAppsIcon
{
  ShellDashItemContainer parent_instance;

  StButton *toggle_button;
  ShellBaseIcon *icon;
  StIcon *icon_actor;   /* weak */
};

static void shell_show_apps_icon_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellShowAppsIcon, shell_show_apps_icon, SHELL_TYPE_DASH_ITEM_CONTAINER,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                      shell_show_apps_icon_drop_target_init))

static gboolean
can_remove_app (ShellApp *app)
{
  if (!app || !favorites_writable ())
    return FALSE;

  return shell_app_favorites_is_favorite (shell_app_favorites_get_default (), shell_app_get_id (app));
}

static void
show_apps_icon_set_drag_app (ShellShowAppsIcon *self,
                             ShellApp          *app)
{
  gboolean can_remove = can_remove_app (app);

  st_widget_set_hover (ST_WIDGET (self->toggle_button), can_remove);
  if (self->icon_actor)
    st_widget_set_hover (ST_WIDGET (self->icon_actor), can_remove);

  container_set_label_text (SHELL_DASH_ITEM_CONTAINER (self),
                            can_remove ? _("Unpin") : _("Show Apps"));
}

static ShellDragMotionResult
show_apps_handle_drag_over (ShellDropTarget *target,
                            GObject         *source,
                            ClutterActor    *actor,
                            float            x,
                            float            y,
                            guint32          time)
{
  return can_remove_app (get_app_from_source (source))
         ? SHELL_DRAG_MOTION_RESULT_MOVE_DROP
         : SHELL_DRAG_MOTION_RESULT_NO_DROP;
}

static gboolean
remove_favorite_later (gpointer data)
{
  shell_app_favorites_remove_favorite (shell_app_favorites_get_default (), data);
  return G_SOURCE_REMOVE;
}

static gboolean
show_apps_accept_drop (ShellDropTarget *target,
                       GObject         *source,
                       ClutterActor    *actor,
                       float            x,
                       float            y,
                       guint32          time)
{
  ShellApp *app = get_app_from_source (source);

  if (!can_remove_app (app))
    return FALSE;

  meta_laters_add (laters (), META_LATER_BEFORE_REDRAW, remove_favorite_later,
                   g_strdup (shell_app_get_id (app)), g_free);
  return TRUE;
}

static void
shell_show_apps_icon_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = show_apps_handle_drag_over;
  iface->accept_drop = show_apps_accept_drop;
}

static ClutterActor *
show_apps_create_icon (int      size,
                       gpointer data)
{
  ShellShowAppsIcon *self = data;
  StIcon *icon = g_object_new (ST_TYPE_ICON,
                               "icon-name", "view-app-grid-symbolic",
                               "icon-size", size,
                               "style-class", "show-apps-icon",
                               "track-hover", TRUE,
                               NULL);

  g_set_weak_pointer (&self->icon_actor, icon);
  return CLUTTER_ACTOR (icon);
}

static void
shell_show_apps_icon_finalize (GObject *object)
{
  ShellShowAppsIcon *self = SHELL_SHOW_APPS_ICON (object);

  g_clear_weak_pointer (&self->icon_actor);

  G_OBJECT_CLASS (shell_show_apps_icon_parent_class)->finalize (object);
}

static void
shell_show_apps_icon_class_init (ShellShowAppsIconClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_show_apps_icon_finalize;
}

static void
shell_show_apps_icon_init (ShellShowAppsIcon *self)
{
  self->toggle_button = g_object_new (ST_TYPE_BUTTON,
                                      "style-class", "show-apps",
                                      "track-hover", TRUE,
                                      "can-focus", TRUE,
                                      "toggle-mode", TRUE,
                                      NULL);
  self->icon = shell_base_icon_new (_("Show Apps"), FALSE, TRUE, show_apps_create_icon, self, NULL);
  clutter_actor_set_y_align (CLUTTER_ACTOR (self->icon), CLUTTER_ACTOR_ALIGN_CENTER);

  st_bin_set_child (ST_BIN (self->toggle_button), CLUTTER_ACTOR (self->icon));
  shell_dnd_set_delegate (CLUTTER_ACTOR (self->toggle_button), G_OBJECT (self));

  container_set_child (SHELL_DASH_ITEM_CONTAINER (self), CLUTTER_ACTOR (self->toggle_button));
  show_apps_icon_set_drag_app (self, NULL);
}

/* ShellDash */

struct _ShellDash
{
  StWidget parent_instance;

  int max_width;
  int max_height;
  int icon_size;
  gboolean shown_initially;

  ClutterActor *dash_container;
  ClutterActor *box;
  ShellShowAppsIcon *show_apps_icon;
  ClutterActor *background;

  ClutterActor *separator;
  ShellDashItemContainer *drag_placeholder;
  int drag_placeholder_pos;
  int animating_placeholders_count;
  ShellDashItemContainer *empty_drop_target;

  guint show_label_timeout_id;
  guint reset_hover_timeout_id;
  gboolean label_showing;

  gboolean drag_cancelled;
  gulong drag_motion_id;

  guint work_id;
};

enum
{
  PROP_0,
  PROP_SHOW_APPS_BUTTON,
  PROP_ICON_SIZE,
  N_PROPS,
};

static GParamSpec *props[N_PROPS];

enum
{
  ICON_SIZE_CHANGED,
  N_SIGNALS,
};

static guint signals[N_SIGNALS];

static void shell_dash_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellDash, shell_dash, ST_TYPE_WIDGET,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                      shell_dash_drop_target_init))

/* A box layout asking for no minimum width, so the dash can shrink */

typedef ClutterBoxLayout ShellDashIconsLayout;
typedef ClutterBoxLayoutClass ShellDashIconsLayoutClass;

static GType shell_dash_icons_layout_get_type (void);
G_DEFINE_TYPE (ShellDashIconsLayout, shell_dash_icons_layout, CLUTTER_TYPE_BOX_LAYOUT)

static void
shell_dash_icons_layout_get_preferred_width (ClutterLayoutManager *manager,
                                             ClutterActor         *container,
                                             float                 for_height,
                                             float                *min_width,
                                             float                *nat_width)
{
  CLUTTER_LAYOUT_MANAGER_CLASS (shell_dash_icons_layout_parent_class)->get_preferred_width (manager, container,
                                                                                          for_height,
                                                                                          NULL, nat_width);
  if (min_width)
    *min_width = 0;
}

static void
shell_dash_icons_layout_class_init (ShellDashIconsLayoutClass *klass)
{
  CLUTTER_LAYOUT_MANAGER_CLASS (klass)->get_preferred_width = shell_dash_icons_layout_get_preferred_width;
}

static void
shell_dash_icons_layout_init (ShellDashIconsLayout *self)
{
  clutter_box_layout_set_orientation (CLUTTER_BOX_LAYOUT (self), CLUTTER_ORIENTATION_HORIZONTAL);
}

static void
queue_redisplay (ShellDash *self)
{
  shell_deferred_work_queue (self->work_id);
}

static void
clear_drag_placeholder (ShellDash *self);

static void
on_placeholder_destroyed (ShellDash *self)
{
  self->animating_placeholders_count--;
}

static void
clear_drag_placeholder (ShellDash *self)
{
  if (self->drag_placeholder)
    {
      self->animating_placeholders_count++;
      g_signal_connect_object (self->drag_placeholder, "destroy",
                               G_CALLBACK (on_placeholder_destroyed), self, G_CONNECT_SWAPPED);
      container_animate_out_and_destroy (self->drag_placeholder);
      self->drag_placeholder = NULL;
    }
  self->drag_placeholder_pos = -1;
}

static void
clear_empty_drop_target (ShellDash *self)
{
  if (self->empty_drop_target)
    {
      container_animate_out_and_destroy (self->empty_drop_target);
      self->empty_drop_target = NULL;
    }
}

static ShellDragMotionResult
on_item_drag_motion (ShellDnd       *dnd,
                     ShellDragEvent *event,
                     ShellDash      *self)
{
  ShellApp *app = get_app_from_source (shell_drag_event_get_source (event));
  ClutterActor *target = shell_drag_event_get_target_actor (event);
  gboolean show_apps_hovered;

  if (!app)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  show_apps_hovered = target && clutter_actor_contains (CLUTTER_ACTOR (self->show_apps_icon), target);

  if (!target || !clutter_actor_contains (self->box, target) || show_apps_hovered)
    clear_drag_placeholder (self);

  show_apps_icon_set_drag_app (self->show_apps_icon, show_apps_hovered ? app : NULL);

  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
on_item_drag_begin (ShellDash *self)
{
  self->drag_cancelled = FALSE;
  if (!self->drag_motion_id)
    self->drag_motion_id = g_signal_connect (shell_dnd_get_default (), "drag-motion",
                                             G_CALLBACK (on_item_drag_motion), self);

  if (clutter_actor_get_n_children (self->box) == 0)
    {
      self->empty_drop_target =
        container_new_with_child (g_object_new (ST_TYPE_BIN, "style-class", "empty-dash-drop-target", NULL));
      clutter_actor_insert_child_at_index (self->box, CLUTTER_ACTOR (self->empty_drop_target), 0);
      container_show (self->empty_drop_target, TRUE);
    }
}

static void
end_item_drag (ShellDash *self)
{
  clear_drag_placeholder (self);
  clear_empty_drop_target (self);
  show_apps_icon_set_drag_app (self->show_apps_icon, NULL);
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());
}

static void
on_item_drag_cancelled (ShellDash *self)
{
  self->drag_cancelled = TRUE;
  end_item_drag (self);
}

static void
on_item_drag_end (ShellDash *self)
{
  if (self->drag_cancelled)
    return;

  end_item_drag (self);
}

static void
on_window_drag_begin (ShellDash *self)
{
  shell_ease_opacity (CLUTTER_ACTOR (self), 128, SHELL_OVERVIEW_ANIMATION_TIME / 2,
                      CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_window_drag_end (ShellDash *self)
{
  shell_ease_opacity (CLUTTER_ACTOR (self), 255, SHELL_OVERVIEW_ANIMATION_TIME / 2,
                      CLUTTER_EASE_IN_QUAD, NULL, NULL);
}

/* Labels */

typedef struct
{
  ShellDash *dash;
  ShellDashItemContainer *item;
} LabelData;

static gboolean
on_show_label_timeout (gpointer data)
{
  LabelData *label_data = data;

  label_data->dash->label_showing = TRUE;
  label_data->dash->show_label_timeout_id = 0;
  container_show_label (label_data->item);
  return G_SOURCE_REMOVE;
}

static void
label_data_free (gpointer data)
{
  LabelData *label_data = data;

  g_object_unref (label_data->item);
  g_free (label_data);
}

static void
on_reset_hover_timeout (gpointer data)
{
  ShellDash *self = data;

  self->label_showing = FALSE;
  self->reset_hover_timeout_id = 0;
}

static void
sync_label (ShellDash              *self,
            ShellDashItemContainer *item,
            ShellAppIcon           *app_icon)
{
  gboolean should_show = app_icon
                         ? shell_app_icon_should_show_tooltip (app_icon)
                         : st_widget_get_hover (ST_WIDGET (container_get_child (item)));

  if (should_show)
    {
      if (self->show_label_timeout_id == 0)
        {
          LabelData *data = g_new0 (LabelData, 1);

          data->dash = self;
          data->item = g_object_ref (item);
          self->show_label_timeout_id =
            g_timeout_add_full (G_PRIORITY_DEFAULT,
                                self->label_showing ? 0 : DASH_ITEM_HOVER_TIMEOUT,
                                on_show_label_timeout,
                                data, label_data_free);
          g_source_set_name_by_id (self->show_label_timeout_id, "[nitronic] item.showLabel");
          g_clear_handle_id (&self->reset_hover_timeout_id, g_source_remove);
        }
    }
  else
    {
      g_clear_handle_id (&self->show_label_timeout_id, g_source_remove);
      container_hide_label (item);
      if (self->label_showing)
        {
          g_clear_handle_id (&self->reset_hover_timeout_id, g_source_remove);
          self->reset_hover_timeout_id = g_timeout_add_once (DASH_ITEM_HOVER_TIMEOUT,
                                                             on_reset_hover_timeout, self);
          g_source_set_name_by_id (self->reset_hover_timeout_id, "[nitronic] this._labelShowing");
        }
    }
}

static void
on_item_hover (ClutterActor *child,
               GParamSpec   *pspec,
               ShellDash    *self)
{
  ShellDashItemContainer *item = SHELL_DASH_ITEM_CONTAINER (clutter_actor_get_parent (child));

  sync_label (self, item, SHELL_IS_APP_ICON (child) ? SHELL_APP_ICON (child) : NULL);
}

static void
on_item_clicked (ClutterActor *child,
                 int           button,
                 ShellDash    *self)
{
  self->label_showing = FALSE;
  container_hide_label (SHELL_DASH_ITEM_CONTAINER (clutter_actor_get_parent (child)));
}

static void
on_overview_hiding_label (ClutterActor *child)
{
  ShellDash *self;
  ClutterActor *item = clutter_actor_get_parent (child);

  if (!item)
    return;

  self = g_object_get_data (G_OBJECT (child), "shell-dash");
  if (self)
    self->label_showing = FALSE;
  container_hide_label (SHELL_DASH_ITEM_CONTAINER (item));
}

static void
on_sync_tooltip (ShellAppIcon *app_icon,
                 ShellDash    *self)
{
  ClutterActor *item = clutter_actor_get_parent (CLUTTER_ACTOR (app_icon));

  if (item)
    sync_label (self, SHELL_DASH_ITEM_CONTAINER (item), app_icon);
}

static void
hook_up_label (ShellDash              *self,
               ShellDashItemContainer *item)
{
  ClutterActor *child = container_get_child (item);

  g_object_set_data (G_OBJECT (child), "shell-dash", self);
  g_signal_connect_object (child, "notify::hover", G_CALLBACK (on_item_hover), self, 0);
  g_signal_connect_object (child, "clicked", G_CALLBACK (on_item_clicked), self, 0);
  g_signal_connect_object (overview (), "hiding", G_CALLBACK (on_overview_hiding_label),
                           child, G_CONNECT_SWAPPED);

  if (SHELL_IS_APP_ICON (child))
    g_signal_connect_object (child, "sync-tooltip", G_CALLBACK (on_sync_tooltip), self, 0);
}

static void
on_item_menu_state_changed (ShellAppIcon *app_icon,
                            gboolean      opened,
                            ShellDash    *self)
{
  /* When the menu closes, it calls sync_hover, which means that the
   * notify::hover handler does everything we need to */
  if (opened)
    {
      ClutterActor *item = clutter_actor_get_parent (CLUTTER_ACTOR (app_icon));

      g_clear_handle_id (&self->show_label_timeout_id, g_source_remove);
      if (item)
        container_hide_label (SHELL_DASH_ITEM_CONTAINER (item));
    }
}

static ShellDashItemContainer *
create_app_item (ShellDash *self,
                 ShellApp  *app)
{
  ShellAppIcon *app_icon = shell_dash_icon_new (app);
  ShellDashItemContainer *item = g_object_new (SHELL_TYPE_DASH_ITEM_CONTAINER, NULL);

  g_signal_connect_object (app_icon, "menu-state-changed",
                           G_CALLBACK (on_item_menu_state_changed), self, 0);

  container_set_child (item, CLUTTER_ACTOR (app_icon));

  /* Override the default label actor, the accessible name is set by
   * container_set_label_text() */
  st_widget_set_label_actor (ST_WIDGET (app_icon), NULL);
  container_set_label_text (item, shell_app_get_name (app));

  shell_base_icon_set_icon_size (shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (app_icon)),
                                 self->icon_size);
  hook_up_label (self, item);

  return item;
}

static ShellBaseIcon *
item_base_icon (ClutterActor *child)
{
  ClutterActor *button;

  if (SHELL_IS_SHOW_APPS_ICON (child))
    return SHELL_SHOW_APPS_ICON (child)->icon;

  if (!SHELL_IS_DASH_ITEM_CONTAINER (child))
    return NULL;

  button = container_get_child (SHELL_DASH_ITEM_CONTAINER (child));
  if (button && SHELL_IS_APP_VIEW_ITEM (button))
    return shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (button));
  return NULL;
}

static ShellApp *
item_app (ClutterActor *child)
{
  ClutterActor *button;

  if (!SHELL_IS_DASH_ITEM_CONTAINER (child))
    return NULL;

  button = container_get_child (SHELL_DASH_ITEM_CONTAINER (child));
  if (button && SHELL_IS_APP_ICON (button))
    return shell_app_icon_get_app (SHELL_APP_ICON (button));
  return NULL;
}

static void
adjust_icon_size (ShellDash *self)
{
  g_autoptr (GPtrArray) icon_children = g_ptr_array_new ();
  StThemeNode *node;
  ClutterActorBox max_allocation, max_content;
  ClutterActor *child, *first_button;
  ShellBaseIcon *first_icon;
  ClutterActor *first_texture;
  float avail_width, avail_height, spacing, icon_width, icon_height, button_width, button_height;
  float max_icon_size;
  int scale_factor, new_icon_size, old_icon_size;
  double scale;

  /* For the icon size, we only consider children which are "proper" icons
   * (i.e. ignoring drag placeholders) and which are not animating out
   * (which means they will be destroyed at the end of the animation) */
  for (child = clutter_actor_get_first_child (self->box);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (item_base_icon (child) && !CONTAINER_PRIV (child)->animating_out)
        g_ptr_array_add (icon_children, child);
    }
  g_ptr_array_add (icon_children, self->show_apps_icon);

  if (self->max_width == -1 || self->max_height == -1)
    return;

  node = st_widget_get_theme_node (ST_WIDGET (self));
  clutter_actor_box_init (&max_allocation, 0, 0, self->max_width, 42 /* whatever */);
  st_theme_node_get_content_box (node, &max_allocation, &max_content);
  avail_width = max_content.x2 - max_content.x1;
  spacing = st_theme_node_get_length (node, "spacing");

  first_button = container_get_child (icon_children->pdata[0]);
  first_icon = item_base_icon (icon_children->pdata[0]);
  first_texture = shell_base_icon_get_icon (first_icon);
  if (!first_texture)
    return;

  /* Enforce valid spacings during the size request */
  if (ST_IS_WIDGET (first_texture))
    st_widget_ensure_style (ST_WIDGET (first_texture));
  clutter_actor_get_preferred_size (first_texture, NULL, NULL, &icon_width, &icon_height);
  clutter_actor_get_preferred_size (first_button, NULL, NULL, &button_width, &button_height);

  /* Subtract icon padding and box spacing from the available width */
  avail_width -= icon_children->len * (button_width - icon_width) +
                 (icon_children->len - 1) * spacing;

  avail_height = self->max_height;
  avail_height -= clutter_actor_get_margin_top (CLUTTER_ACTOR (self)) +
                  clutter_actor_get_margin_bottom (CLUTTER_ACTOR (self));
  avail_height -= st_theme_node_get_vertical_padding (st_widget_get_theme_node (ST_WIDGET (self->background)));
  avail_height -= st_theme_node_get_vertical_padding (node);
  avail_height -= button_height - icon_height;

  max_icon_size = MIN (avail_width / icon_children->len, avail_height);

  scale_factor = st_theme_context_get_scale_factor (
    st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ())));

  new_icon_size = base_icon_sizes[0];
  for (guint i = 0; i < G_N_ELEMENTS (base_icon_sizes); i++)
    {
      if (base_icon_sizes[i] * scale_factor <= max_icon_size)
        new_icon_size = base_icon_sizes[i];
    }

  if (new_icon_size == self->icon_size)
    return;

  old_icon_size = self->icon_size;
  self->icon_size = new_icon_size;
  g_signal_emit (self, signals[ICON_SIZE_CHANGED], 0);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ICON_SIZE]);

  scale = (double) old_icon_size / new_icon_size;
  for (guint i = 0; i < icon_children->len; i++)
    {
      ShellBaseIcon *icon = item_base_icon (icon_children->pdata[i]);
      ClutterActor *texture;
      float target_width, target_height;

      /* Set the new size immediately, to keep the icons' sizes in sync
       * with the dash's icon size */
      shell_base_icon_set_icon_size (icon, self->icon_size);

      /* Don't animate the icon size change when the overview is
       * transitioning, not visible or when initially filling the dash */
      if (!shell_overview_get_visible (overview ()) ||
          shell_overview_get_animation_in_progress (overview ()) ||
          !self->shown_initially)
        continue;

      texture = shell_base_icon_get_icon (icon);
      if (!texture)
        continue;

      clutter_actor_get_size (texture, &target_width, &target_height);

      /* Scale the icon's texture to the previous size and tween to the
       * new size */
      clutter_actor_set_size (texture, clutter_actor_get_width (texture) * scale,
                              clutter_actor_get_height (texture) * scale);
      shell_ease_float (texture, "width", target_width, DASH_ANIMATION_TIME,
                        CLUTTER_EASE_OUT_QUAD, NULL, NULL);
      shell_ease_float (texture, "height", target_height, DASH_ANIMATION_TIME,
                        CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    }

  if (self->separator)
    shell_ease_float (self->separator, "height", self->icon_size, DASH_ANIMATION_TIME,
                      CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

typedef struct
{
  ShellDashItemContainer *item;
  int pos;
} AddedItem;

static gboolean
actors_have_app (GPtrArray *actors,
                 ShellApp  *app)
{
  for (guint i = 0; i < actors->len; i++)
    {
      if (item_app (actors->pdata[i]) == app)
        return TRUE;
    }
  return FALSE;
}

static void
redisplay (gpointer data)
{
  ShellDash *self = data;
  ShellAppFavorites *app_favorites = shell_app_favorites_get_default ();
  g_autolist (ShellApp) favorites = shell_app_favorites_get_favorites (app_favorites);
  g_autoptr (GSList) running = shell_app_system_get_running (shell_app_system_get_default ());
  g_autoptr (GPtrArray) children = g_ptr_array_new ();
  g_autoptr (GPtrArray) old_apps = g_ptr_array_new ();
  g_autoptr (GPtrArray) new_apps = g_ptr_array_new ();
  g_autoptr (GArray) added = g_array_new (FALSE, FALSE, sizeof (AddedItem));
  g_autoptr (GPtrArray) removed = g_ptr_array_new ();
  ClutterActor *child;
  guint new_index = 0, old_index = 0, n_favorites, n_icons;
  gboolean animate;

  /* g_autolist would unref; the favorites list is transfer container */
  for (GList *l = favorites; l; l = l->next)
    g_object_ref (l->data);

  for (child = clutter_actor_get_first_child (self->box);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      ShellApp *app = item_app (child);

      if (app)
        {
          g_ptr_array_add (children, child);
          g_ptr_array_add (old_apps, app);
        }
    }

  /* Apps supposed to be in the dash */
  for (GList *l = favorites; l; l = l->next)
    g_ptr_array_add (new_apps, l->data);
  for (GSList *l = running; l; l = l->next)
    {
      if (!g_ptr_array_find (new_apps, l->data, NULL))
        g_ptr_array_add (new_apps, l->data);
    }

  /* Figure out the actual changes to the list of items; we iterate over
   * both the list of items currently in the dash and the list of items
   * expected there, and collect additions and removals. Moves are both an
   * addition and a removal, where the order of the operations depends on
   * whether we encounter the position where the item has been added first
   * or the one from where it was removed. There is an assumption that
   * only one item is moved at a given time; when moving several items at
   * once, everything will still end up at the right position, but there
   * might be additional additions/removals (e.g. it might remove all the
   * launchers and add them back in the new order even if a smaller set of
   * additions and removals is possible). */
  while (new_index < new_apps->len || old_index < old_apps->len)
    {
      ShellApp *old_app = old_index < old_apps->len ? old_apps->pdata[old_index] : NULL;
      ShellApp *new_app = new_index < new_apps->len ? new_apps->pdata[new_index] : NULL;
      ShellApp *next_app;
      gboolean insert_here, already_removed;

      /* No change at old_index/new_index */
      if (old_app == new_app)
        {
          old_index++;
          new_index++;
          continue;
        }

      /* App removed at old_index */
      if (old_app && !g_ptr_array_find (new_apps, old_app, NULL))
        {
          g_ptr_array_add (removed, children->pdata[old_index]);
          old_index++;
          continue;
        }

      /* App added at new_index */
      if (new_app && !g_ptr_array_find (old_apps, new_app, NULL))
        {
          AddedItem item = { create_app_item (self, new_app), new_index };

          g_array_append_val (added, item);
          new_index++;
          continue;
        }

      /* App moved */
      next_app = new_index + 1 < new_apps->len ? new_apps->pdata[new_index + 1] : NULL;
      insert_here = next_app && next_app == old_app;
      already_removed = actors_have_app (removed, new_app);

      if (insert_here || already_removed)
        {
          AddedItem item = { create_app_item (self, new_app), new_index + removed->len };

          g_array_append_val (added, item);
          new_index++;
        }
      else
        {
          g_ptr_array_add (removed, children->pdata[old_index]);
          old_index++;
        }
    }

  for (guint i = 0; i < added->len; i++)
    {
      AddedItem *item = &g_array_index (added, AddedItem, i);

      clutter_actor_insert_child_at_index (self->box, CLUTTER_ACTOR (item->item), item->pos);
    }

  for (guint i = 0; i < removed->len; i++)
    {
      ShellDashItemContainer *item = removed->pdata[i];

      /* Don't animate item removal when the overview is transitioning or hidden */
      if (shell_overview_get_visible (overview ()) &&
          !shell_overview_get_animation_in_progress (overview ()))
        container_animate_out_and_destroy (item);
      else
        clutter_actor_destroy (CLUTTER_ACTOR (item));
    }

  adjust_icon_size (self);

  /* Skip animations on first run when adding the initial set of items,
   * to avoid all items zooming in at once */
  animate = self->shown_initially &&
            shell_overview_get_visible (overview ()) &&
            !shell_overview_get_animation_in_progress (overview ());
  self->shown_initially = TRUE;

  for (guint i = 0; i < added->len; i++)
    container_show (g_array_index (added, AddedItem, i).item, animate);

  /* Update separator */
  n_favorites = shell_app_favorites_get_n_favorites (app_favorites);
  n_icons = children->len + added->len - removed->len;
  if (n_favorites > 0 && n_favorites < n_icons)
    {
      guint pos = n_favorites, items_before_separator = 0;

      if (!self->separator)
        {
          self->separator = g_object_new (ST_TYPE_WIDGET,
                                          "style-class", "dash-separator",
                                          "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                          "height", (float) self->icon_size,
                                          NULL);
          clutter_actor_add_child (self->box, self->separator);
        }

      for (child = clutter_actor_get_first_child (self->box);
           child;
           child = clutter_actor_get_next_sibling (child))
        {
          if (SHELL_IS_DASH_ITEM_CONTAINER (child) && CONTAINER_PRIV (child)->animating_out)
            pos++;
          items_before_separator++;
          /* Assuming only one icon is moved at a time, or else we need to
           * track removed favorite items */
          if (items_before_separator > n_favorites)
            break;
        }
      if (self->drag_placeholder)
        pos++;
      clutter_actor_set_child_at_index (self->box, self->separator, pos);
    }
  else if (self->separator)
    {
      clutter_actor_destroy (self->separator);
      self->separator = NULL;
    }

  /* Without it, StBoxLayout may use a stale size cache */
  clutter_actor_queue_relayout (self->box);
}

static ShellDragMotionResult
dash_handle_drag_over (ShellDropTarget *target,
                       GObject         *source,
                       ClutterActor    *actor,
                       float            x,
                       float            y,
                       guint32          time)
{
  ShellDash *self = SHELL_DASH (target);
  ShellApp *app = get_app_from_source (source);
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();
  int num_favorites, fav_pos, num_children, pos;
  float box_width;

  /* Don't allow favoriting of transient apps */
  if (!app || shell_app_is_window_backed (app))
    return SHELL_DRAG_MOTION_RESULT_NO_DROP;

  if (!favorites_writable ())
    return SHELL_DRAG_MOTION_RESULT_NO_DROP;

  num_favorites = shell_app_favorites_get_n_favorites (favorites);
  fav_pos = shell_app_favorites_get_position (favorites, app);

  num_children = clutter_actor_get_n_children (self->box);
  box_width = clutter_actor_get_width (self->box);

  /* Keep the placeholder out of the index calculation; assuming that the
   * remove target has the same size as "normal" items, we don't need to
   * do the same adjustment there. */
  if (self->drag_placeholder)
    {
      box_width -= clutter_actor_get_width (CLUTTER_ACTOR (self->drag_placeholder));
      num_children--;
    }

  /* Same with the separator */
  if (self->separator)
    {
      box_width -= clutter_actor_get_width (self->separator);
      num_children--;
    }

  if (self->empty_drop_target || box_width <= 0)
    pos = 0; /* always insert at the start when dash is empty */
  else if (clutter_actor_get_text_direction (CLUTTER_ACTOR (self)) == CLUTTER_TEXT_DIRECTION_RTL)
    pos = num_children - (int) floorf (x * num_children / box_width);
  else
    pos = (int) floorf (x * num_children / box_width);

  /* Put the placeholder after the last favorite if we are not in the
   * favorites zone */
  if (pos > num_favorites)
    pos = num_favorites;

  if (pos != self->drag_placeholder_pos && self->animating_placeholders_count == 0)
    {
      gboolean fade_in;

      self->drag_placeholder_pos = pos;

      /* Don't allow positioning before or after self */
      if (fav_pos != -1 && (pos == fav_pos || pos == fav_pos + 1))
        {
          clear_drag_placeholder (self);
          return SHELL_DRAG_MOTION_RESULT_CONTINUE;
        }

      /* If the placeholder already exists, we just move it, but if we are
       * adding it, expand its size in an animation */
      if (self->drag_placeholder)
        {
          clutter_actor_destroy (CLUTTER_ACTOR (self->drag_placeholder));
          fade_in = FALSE;
        }
      else
        {
          fade_in = TRUE;
        }

      self->drag_placeholder =
        container_new_with_child (g_object_new (ST_TYPE_BIN, "style-class", "placeholder", NULL));
      clutter_actor_set_width (container_get_child (self->drag_placeholder), self->icon_size);
      clutter_actor_set_height (container_get_child (self->drag_placeholder), self->icon_size / 2.0);
      clutter_actor_insert_child_at_index (self->box, CLUTTER_ACTOR (self->drag_placeholder),
                                           self->drag_placeholder_pos);
      container_show (self->drag_placeholder, fade_in);
    }

  if (!self->drag_placeholder)
    return SHELL_DRAG_MOTION_RESULT_NO_DROP;

  return SHELL_DRAG_MOTION_RESULT_MOVE_DROP;
}

typedef struct
{
  char *id;
  int pos;
  gboolean is_favorite;
} FavoriteChange;

static void
favorite_change_free (gpointer data)
{
  FavoriteChange *change = data;

  g_free (change->id);
  g_free (change);
}

static gboolean
apply_favorite_change (gpointer data)
{
  FavoriteChange *change = data;
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();

  if (change->is_favorite)
    shell_app_favorites_move_favorite_to_pos (favorites, change->id, change->pos);
  else
    shell_app_favorites_add_favorite_at_pos (favorites, change->id, change->pos);
  return G_SOURCE_REMOVE;
}

static gboolean
dash_accept_drop (ShellDropTarget *target,
                  GObject         *source,
                  ClutterActor    *actor,
                  float            x,
                  float            y,
                  guint32          time)
{
  ShellDash *self = SHELL_DASH (target);
  ShellApp *app = get_app_from_source (source);
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();
  FavoriteChange *change;
  const char *id;
  int fav_pos = 0, i = 0;
  ClutterActor *child;

  /* Don't allow favoriting of transient apps */
  if (!app || shell_app_is_window_backed (app))
    return FALSE;

  if (!favorites_writable ())
    return FALSE;

  id = shell_app_get_id (app);

  for (child = clutter_actor_get_first_child (self->box);
       child && i < self->drag_placeholder_pos;
       child = clutter_actor_get_next_sibling (child), i++)
    {
      ShellApp *child_app;

      if (self->drag_placeholder && child == CLUTTER_ACTOR (self->drag_placeholder))
        continue;

      child_app = item_app (child);
      if (!child_app || g_str_equal (shell_app_get_id (child_app), id))
        continue;
      if (shell_app_favorites_is_favorite (favorites, shell_app_get_id (child_app)))
        fav_pos++;
    }

  /* No drag placeholder means we don't want to favorite the app and we
   * are dragging it to its original position */
  if (!self->drag_placeholder)
    return TRUE;

  change = g_new0 (FavoriteChange, 1);
  change->id = g_strdup (id);
  change->pos = fav_pos;
  change->is_favorite = shell_app_favorites_is_favorite (favorites, id);
  meta_laters_add (laters (), META_LATER_BEFORE_REDRAW, apply_favorite_change,
                   change, favorite_change_free);

  return TRUE;
}

static void
shell_dash_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = dash_handle_drag_over;
  iface->accept_drop = dash_accept_drop;
}

static void
shell_dash_get_property (GObject    *object,
                         guint       prop_id,
                         GValue     *value,
                         GParamSpec *pspec)
{
  ShellDash *self = SHELL_DASH (object);

  switch (prop_id)
    {
    case PROP_SHOW_APPS_BUTTON:
      g_value_set_object (value, self->show_apps_icon->toggle_button);
      break;
    case PROP_ICON_SIZE:
      g_value_set_int (value, self->icon_size);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_dash_destroy (ClutterActor *actor)
{
  ShellDash *self = SHELL_DASH (actor);

  g_clear_handle_id (&self->show_label_timeout_id, g_source_remove);
  g_clear_handle_id (&self->reset_hover_timeout_id, g_source_remove);
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());

  CLUTTER_ACTOR_CLASS (shell_dash_parent_class)->destroy (actor);
}

static void
shell_dash_class_init (ShellDashClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->get_property = shell_dash_get_property;
  actor_class->destroy = shell_dash_destroy;

  props[PROP_SHOW_APPS_BUTTON] =
    g_param_spec_object ("show-apps-button", NULL, NULL, ST_TYPE_BUTTON,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_ICON_SIZE] =
    g_param_spec_int ("icon-size", NULL, NULL, 0, G_MAXINT, 64,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[ICON_SIZE_CHANGED] =
    g_signal_new ("icon-size-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_dash_init (ShellDash *self)
{
  self->max_width = -1;
  self->max_height = -1;
  self->icon_size = 64;
  self->drag_placeholder_pos = -1;
}

/**
 * shell_dash_new:
 *
 * Returns: a new dash
 */
ShellDash *
shell_dash_new (void)
{
  ShellDash *self = g_object_new (SHELL_TYPE_DASH,
                                  "name", "dash",
                                  "offscreen-redirect", CLUTTER_OFFSCREEN_REDIRECT_ALWAYS,
                                  "layout-manager", clutter_bin_layout_new (),
                                  "reactive", TRUE,
                                  NULL);
  ClutterActor *sizer_box;
  ShellOverview *ov = overview ();

  self->dash_container = g_object_new (ST_TYPE_BOX_LAYOUT,
                                       "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                       "y-expand", TRUE,
                                       NULL);

  self->box = g_object_new (ST_TYPE_WIDGET,
                            "clip-to-allocation", TRUE,
                            "layout-manager", g_object_new (shell_dash_icons_layout_get_type (), NULL),
                            "y-expand", TRUE,
                            NULL);
  shell_dnd_set_delegate (self->box, G_OBJECT (self));
  clutter_actor_add_child (self->dash_container, self->box);

  self->show_apps_icon = g_object_new (SHELL_TYPE_SHOW_APPS_ICON, NULL);
  container_show (SHELL_DASH_ITEM_CONTAINER (self->show_apps_icon), FALSE);
  shell_base_icon_set_icon_size (self->show_apps_icon->icon, self->icon_size);
  hook_up_label (self, SHELL_DASH_ITEM_CONTAINER (self->show_apps_icon));
  clutter_actor_add_child (self->dash_container, CLUTTER_ACTOR (self->show_apps_icon));

  self->background = g_object_new (ST_TYPE_WIDGET, "style-class", "dash-background", NULL);

  sizer_box = clutter_actor_new ();
  clutter_actor_add_constraint (sizer_box,
                                clutter_bind_constraint_new (CLUTTER_ACTOR (self->show_apps_icon->icon),
                                                             CLUTTER_BIND_HEIGHT, 0));
  clutter_actor_add_constraint (sizer_box,
                                clutter_bind_constraint_new (self->dash_container,
                                                             CLUTTER_BIND_WIDTH, 0));
  clutter_actor_add_child (self->background, sizer_box);

  clutter_actor_add_child (CLUTTER_ACTOR (self), self->background);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->dash_container);

  self->work_id = shell_deferred_work_add (self->box, redisplay, self);

  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (queue_redisplay), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_app_system_get_default (), "app-state-changed",
                           G_CALLBACK (queue_redisplay), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_app_favorites_get_default (), "changed",
                           G_CALLBACK (queue_redisplay), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (ov, "item-drag-begin", G_CALLBACK (on_item_drag_begin),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (ov, "item-drag-end", G_CALLBACK (on_item_drag_end),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (ov, "item-drag-cancelled", G_CALLBACK (on_item_drag_cancelled),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (ov, "window-drag-begin", G_CALLBACK (on_window_drag_begin),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (ov, "window-drag-cancelled", G_CALLBACK (on_window_drag_end),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (ov, "window-drag-end", G_CALLBACK (on_window_drag_end),
                           self, G_CONNECT_SWAPPED);

  /* Translators: this is the name of the dock/favorites area on the
   * bottom of the overview */
  shell_ctrl_alt_tab_manager_add_group (shell_ctrl_alt_tab_manager_get_default (),
                                        CLUTTER_ACTOR (self), _("Dash"),
                                        "shell-focus-dash-symbolic",
                                        SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE);

  return self;
}

StButton *
shell_dash_get_show_apps_button (ShellDash *self)
{
  return self->show_apps_icon->toggle_button;
}

int
shell_dash_get_icon_size (ShellDash *self)
{
  return self->icon_size;
}

void
shell_dash_set_max_size (ShellDash *self,
                         int        max_width,
                         int        max_height)
{
  if (self->max_width == max_width && self->max_height == max_height)
    return;

  self->max_width = max_width;
  self->max_height = max_height;
  queue_redisplay (self);
}
