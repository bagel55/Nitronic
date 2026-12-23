/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The app grid: app icons and folders, paged, with drag and drop to
 * rearrange them, make folders and move apps between folders.
 * Replaces js/ui/appDisplay.js.
 */

#include "config.h"

#include <math.h>
#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-action-modes.h"
#include "shell-app-display.h"
#include "shell-app-favorites.h"
#include "shell-app-menu.h"
#include "shell-app-system.h"
#include "shell-blur-manager.h"
#include "shell-deferred-work.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-monitor-constraint.h"
#include "shell-overview.h"
#include "shell-page-indicators.h"
#include "shell-parental-controls.h"
#include "shell-popup-menu.h"
#include "shell-stack.h"
#include "shell-swipe-tracker.h"
#include "shell-switcher-popup.h"
#include "shell-util.h"

#define ST_H_INSIDE
#include "st/st-enum-types.h"
#undef ST_H_INSIDE

#define POPDOWN_DIALOG_TIMEOUT 500

#define FOLDER_SUBICON_FRACTION .4

#define SCROLL_TIMEOUT_TIME 150

#define APP_ICON_SCALE_IN_TIME 500
#define APP_ICON_SCALE_IN_DELAY 700

#define APP_ICON_TITLE_EXPAND_TIME 200
#define APP_ICON_TITLE_COLLAPSE_TIME 100

#define FOLDER_DIALOG_ANIMATION_TIME 200

#define PAGE_PREVIEW_ANIMATION_TIME 150
#define PAGE_INDICATOR_FADE_TIME 200
#define PAGE_PREVIEW_RATIO 0.20

#define DRAG_PAGE_SWITCH_INITIAL_TIMEOUT 1000
#define DRAG_PAGE_SWITCH_IMMEDIATELY_THRESHOLD_PX 20
#define DRAG_PAGE_SWITCH_REPEAT_TIMEOUT 1000

#define DELAYED_MOVE_TIMEOUT 200

#define FOLDER_PREVIEW_TIMEOUT 500

/* The clutter defaults for actor.ease() without a duration or mode */
#define DEFAULT_EASE_TIME 250
#define DEFAULT_EASE_MODE CLUTTER_EASE_OUT_CUBIC

#define APP_FOLDERS_SCHEMA "org.gnome.desktop.app-folders"
#define APP_FOLDER_SCHEMA "org.gnome.desktop.app-folders.folder"

static const CoglColor dialog_shade_normal = { 0, 0, 0, 204 };
static const CoglColor dialog_shade_highlight = { 0, 0, 0, 85 };
static const CoglColor dialog_shade_none = { 0, 0, 0, 0 };

typedef struct
{
  const char *id;
  const char *name;
  const char *apps;          /* GVariant string array, or NULL */
  const char *category;      /* or NULL */
} DefaultFolder;

static const DefaultFolder default_folders[] = {
  { "System", "X-GNOME-Shell-System.directory", SYSTEM_FOLDER_APPS, NULL },
  { "Utilities", "X-GNOME-Shell-Utilities.directory", UTILITIES_FOLDER_APPS, NULL },
  { "YaST", "suse-yast.directory", NULL, "X-SuSE-YaST" },
  { "Pardus", "X-Pardus-Apps.directory", NULL, "X-Pardus-Apps" },
};

typedef struct _ShellBaseAppView ShellBaseAppView;
typedef struct _ShellFolderView ShellFolderView;
typedef struct _ShellFolderIcon ShellFolderIcon;
typedef struct _ShellAppFolderDialog ShellAppFolderDialog;

static GType shell_base_app_view_get_type (void);
static GType shell_folder_view_get_type (void);
static GType shell_folder_icon_get_type (void);
static GType shell_app_folder_dialog_get_type (void);

#define SHELL_TYPE_BASE_APP_VIEW (shell_base_app_view_get_type ())
#define SHELL_BASE_APP_VIEW(o) (G_TYPE_CHECK_INSTANCE_CAST ((o), SHELL_TYPE_BASE_APP_VIEW, ShellBaseAppView))
#define SHELL_IS_BASE_APP_VIEW(o) (G_TYPE_CHECK_INSTANCE_TYPE ((o), SHELL_TYPE_BASE_APP_VIEW))
#define SHELL_BASE_APP_VIEW_GET_CLASS(o) (G_TYPE_INSTANCE_GET_CLASS ((o), SHELL_TYPE_BASE_APP_VIEW, ShellBaseAppViewClass))
#define SHELL_BASE_APP_VIEW_CLASS(k) ((ShellBaseAppViewClass *) (k))
#define SHELL_TYPE_FOLDER_VIEW (shell_folder_view_get_type ())
#define SHELL_FOLDER_VIEW(o) (G_TYPE_CHECK_INSTANCE_CAST ((o), SHELL_TYPE_FOLDER_VIEW, ShellFolderView))
#define SHELL_IS_FOLDER_VIEW(o) (G_TYPE_CHECK_INSTANCE_TYPE ((o), SHELL_TYPE_FOLDER_VIEW))
#define SHELL_TYPE_FOLDER_ICON (shell_folder_icon_get_type ())
#define SHELL_FOLDER_ICON(o) (G_TYPE_CHECK_INSTANCE_CAST ((o), SHELL_TYPE_FOLDER_ICON, ShellFolderIcon))
#define SHELL_IS_FOLDER_ICON(o) (G_TYPE_CHECK_INSTANCE_TYPE ((o), SHELL_TYPE_FOLDER_ICON))
#define SHELL_TYPE_APP_FOLDER_DIALOG (shell_app_folder_dialog_get_type ())
#define SHELL_APP_FOLDER_DIALOG(o) (G_TYPE_CHECK_INSTANCE_CAST ((o), SHELL_TYPE_APP_FOLDER_DIALOG, ShellAppFolderDialog))

static ShellFolderView *shell_folder_view_new (GSettings       *folder,
                                               const char      *id,
                                               ShellAppDisplay *parent_view);
static GPtrArray *shell_app_display_get_app_infos (ShellAppDisplay *self);
static gboolean shell_app_display_create_folder (ShellAppDisplay *self,
                                                 const char      *first_id,
                                                 const char      *second_id);
static void shell_app_display_add_folder_dialog (ShellAppDisplay      *self,
                                                 ShellAppFolderDialog *dialog);
static void shell_folder_view_add_app (ShellFolderView *self,
                                       ShellApp        *app);
static void shell_folder_view_remove_app (ShellFolderView *self,
                                          ShellApp        *app);
static ClutterActor *shell_folder_view_create_folder_icon (ShellFolderView *self,
                                                           int              size);
static void shell_app_folder_dialog_popup (ShellAppFolderDialog *self);
typedef void (*PopdownCallback) (gpointer data);
static void shell_app_folder_dialog_popdown (ShellAppFolderDialog *self,
                                             PopdownCallback       callback,
                                             gpointer              data,
                                             GDestroyNotify        destroy);
static ShellAppFolderDialog *shell_app_folder_dialog_new (ShellFolderIcon *source,
                                                          GSettings       *folder,
                                                          ShellAppDisplay *app_display);

static gboolean
is_draggable_in_grid (void)
{
  /* Allow dragging of the icon only if the Dash would accept a drop to
   * change favorite-apps, or the grid can be rearranged. There are no
   * other possible drop targets from the app picker, so there's no other
   * need for a drag to start, at least on single-monitor setups. This also
   * disables drag-to-launch on multi-monitor setups, but we hope that is
   * not used much. */
  return g_settings_is_writable (shell_global_get_settings (shell_global_get ()), "favorite-apps") ||
         g_settings_is_writable (shell_global_get_settings (shell_global_get ()), "app-picker-layout");
}

static char **
get_categories (GDesktopAppInfo *info)
{
  const char *categories = g_desktop_app_info_get_categories (info);

  if (!categories)
    return g_new0 (char *, 1);
  return g_strsplit (categories, ";", -1);
}

static char *
get_folder_name (GSettings *folder)
{
  g_autofree char *name = g_settings_get_string (folder, "name");

  if (g_settings_get_boolean (folder, "translate"))
    {
      char *translated = shell_util_get_translated_folder_name (name);

      if (translated)
        return translated;
    }

  return g_steal_pointer (&name);
}

static ShellBaseAppView *
get_view_from_icon (ClutterActor *icon)
{
  ClutterActor *parent;

  for (parent = clutter_actor_get_parent (icon); parent; parent = clutter_actor_get_parent (parent))
    {
      if (SHELL_IS_BASE_APP_VIEW (parent))
        return SHELL_BASE_APP_VIEW (parent);
    }
  return NULL;
}

static char *
find_best_folder_name (ShellApp *first,
                       ShellApp *second)
{
  ShellApp *apps[] = { first, second };
  g_autoptr (GHashTable) counter = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr (GPtrArray) common = g_ptr_array_new_with_free_func (g_free);

  for (guint a = 0; a < G_N_ELEMENTS (apps); a++)
    {
      GDesktopAppInfo *info = shell_app_get_app_info (apps[a]);
      g_auto (GStrv) categories = NULL;

      if (!info)
        continue;

      categories = get_categories (info);
      for (int i = 0; categories[i]; i++)
        {
          guint count = GPOINTER_TO_UINT (g_hash_table_lookup (counter, categories[i])) + 1;

          g_hash_table_insert (counter, g_strdup (categories[i]), GUINT_TO_POINTER (count));
          /* A category present in all apps reaches the number of apps */
          if (*categories[i] && count == G_N_ELEMENTS (apps))
            g_ptr_array_add (common, g_strdup (categories[i]));
        }
    }

  for (guint i = 0; i < common->len; i++)
    {
      g_autofree char *directory = g_strdup_printf ("%s.directory", (char *) common->pdata[i]);
      char *translated = shell_util_get_translated_folder_name (directory);

      if (translated)
        return translated;
    }

  return NULL;
}

/* ShellAppViewItem */

typedef struct
{
  ShellBaseIcon *icon;
  char *id;
  char *name;

  ShellDraggable *draggable;
  gboolean dragging;
  gboolean is_draggable;
  gboolean expand_title_on_hover;
  gboolean expand;
  gboolean forced_highlight;

  gboolean other_icon_is_hovering;
  gulong hover_motion_id;
} ShellAppViewItemPrivate;

enum
{
  ITEM_PROP_0,
  ITEM_PROP_IS_DRAGGABLE,
  ITEM_PROP_EXPAND_TITLE_ON_HOVER,
  N_ITEM_PROPS,
};

static GParamSpec *item_props[N_ITEM_PROPS];

static void shell_app_view_item_drop_target_init (ShellDropTargetInterface *iface);
static void shell_app_view_item_drag_source_init (ShellDragSourceInterface *iface);

G_DEFINE_TYPE_WITH_CODE (ShellAppViewItem, shell_app_view_item, ST_TYPE_BUTTON,
                         G_ADD_PRIVATE (ShellAppViewItem)
                         G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                shell_app_view_item_drop_target_init)
                         G_IMPLEMENT_INTERFACE (SHELL_TYPE_DRAG_SOURCE,
                                                shell_app_view_item_drag_source_init))

#define ITEM_PRIV(o) ((ShellAppViewItemPrivate *) shell_app_view_item_get_instance_private (SHELL_APP_VIEW_ITEM (o)))

static void
item_set_icon (ShellAppViewItem *self,
               ShellBaseIcon    *icon)
{
  ITEM_PRIV (self)->icon = icon;
}

static void
item_set_id_and_name (ShellAppViewItem *self,
                      const char       *id,
                      const char       *name)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (self);
  char *new_id = g_strdup (id);
  char *new_name = g_strdup (name);

  /* id or name may be the current ones */
  g_free (priv->id);
  priv->id = new_id;
  g_free (priv->name);
  priv->name = new_name;
}

static void
on_layout_allocation_done (ClutterActor *leader,
                           GParamSpec   *pspec,
                           gpointer      data)
{
  /* Each connection has its own data: disconnect only this one. Hovering in,
   * out and in within one frame saves two easing states, and dropping both
   * handlers here would leave one never restored */
  clutter_actor_restore_easing_state (leader);
  g_signal_handlers_disconnect_by_func (leader, on_layout_allocation_done, data);
}

static void
update_multiline (ShellAppViewItem *self)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (self);
  StLabel *label;
  ClutterText *text;
  PangoLayout *layout;
  ClutterActor *leader;
  gboolean expand;

  if (!priv->expand_title_on_hover || !priv->icon ||
      !(label = shell_base_icon_get_label (priv->icon)))
    return;

  text = (st_label_get_clutter_text (label));
  layout = clutter_text_get_layout (text);
  if (!pango_layout_is_wrapped (layout) && !pango_layout_is_ellipsized (layout))
    return;

  expand = priv->forced_highlight ||
           st_widget_get_hover (ST_WIDGET (self)) ||
           clutter_actor_has_key_focus (CLUTTER_ACTOR (self));
  if (priv->expand == expand)
    return;
  priv->expand = expand;

  leader = expand ? CLUTTER_ACTOR (self) : CLUTTER_ACTOR (label);
  clutter_actor_remove_transition (leader, "allocation");

  g_signal_connect_data (leader, "notify::allocation", G_CALLBACK (on_layout_allocation_done),
                         g_new0 (char, 1), (GClosureNotify) g_free, 0);

  clutter_actor_set_clip_to_allocation (CLUTTER_ACTOR (priv->icon), expand);
  clutter_actor_save_easing_state (leader);
  clutter_actor_set_easing_duration (leader, expand
                                     ? APP_ICON_TITLE_EXPAND_TIME
                                     : APP_ICON_TITLE_COLLAPSE_TIME);
  g_object_set (text,
                "line-wrap", expand,
                "line-wrap-mode", PANGO_WRAP_WORD_CHAR,
                "ellipsize", expand ? PANGO_ELLIPSIZE_NONE : PANGO_ELLIPSIZE_END,
                NULL);
}

static void
on_drag_begin (ShellAppViewItem *self)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (self);

  priv->dragging = TRUE;
  shell_app_view_item_scale_and_fade (self);
  shell_overview_begin_item_drag (shell_overview_get_default (), G_OBJECT (self));
}

static void
on_drag_cancelled (ShellAppViewItem *self)
{
  ITEM_PRIV (self)->dragging = FALSE;
  shell_overview_cancelled_item_drag (shell_overview_get_default (), G_OBJECT (self));
}

static void
on_drag_end (ShellAppViewItem *self)
{
  ITEM_PRIV (self)->dragging = FALSE;
  shell_app_view_item_undo_scale_and_fade (self);
  shell_overview_end_item_drag (shell_overview_get_default (), G_OBJECT (self));
}

static ShellDragMotionResult
on_hover_drag_motion (ShellDnd         *dnd,
                      ShellDragEvent   *event,
                      ShellAppViewItem *self)
{
  SHELL_APP_VIEW_ITEM_GET_CLASS (self)->hover_drag_motion (self, event);
  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
shell_app_view_item_real_set_hovering_by_dnd (ShellAppViewItem *self,
                                              gboolean          hovering)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (self);

  if (priv->other_icon_is_hovering == hovering)
    return;

  priv->other_icon_is_hovering = hovering;

  if (hovering)
    priv->hover_motion_id = g_signal_connect (shell_dnd_get_default (), "drag-motion",
                                              G_CALLBACK (on_hover_drag_motion), self);
  else
    g_clear_signal_handler (&priv->hover_motion_id, shell_dnd_get_default ());
}

static void
set_hovering_by_dnd (ShellAppViewItem *self,
                     gboolean          hovering)
{
  SHELL_APP_VIEW_ITEM_GET_CLASS (self)->set_hovering_by_dnd (self, hovering);
}

static void
shell_app_view_item_real_hover_drag_motion (ShellAppViewItem *self,
                                            ShellDragEvent   *event)
{
  ClutterActor *target = shell_drag_event_get_target_actor (event);

  if (!target || !clutter_actor_contains (CLUTTER_ACTOR (self), target))
    set_hovering_by_dnd (self, FALSE);
}

static gboolean
shell_app_view_item_real_can_accept (ShellAppViewItem *self,
                                     GObject          *source)
{
  return source != G_OBJECT (self);
}

static gboolean
within_leeways (ShellAppViewItem *self,
                float             x)
{
  return x < SHELL_ICON_GRID_LEFT_DIVIDER_LEEWAY ||
         x > clutter_actor_get_width (CLUTTER_ACTOR (self)) - SHELL_ICON_GRID_RIGHT_DIVIDER_LEEWAY;
}

static ShellDragMotionResult
shell_app_view_item_real_handle_drag_over (ShellAppViewItem *self,
                                           GObject          *source,
                                           ClutterActor     *actor,
                                           float             x,
                                           float             y,
                                           guint32           time)
{
  if (source == G_OBJECT (self))
    return SHELL_DRAG_MOTION_RESULT_NO_DROP;

  if (!SHELL_APP_VIEW_ITEM_GET_CLASS (self)->can_accept (self, source))
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  if (within_leeways (self, x))
    {
      set_hovering_by_dnd (self, FALSE);
      return SHELL_DRAG_MOTION_RESULT_CONTINUE;
    }

  set_hovering_by_dnd (self, TRUE);
  return SHELL_DRAG_MOTION_RESULT_MOVE_DROP;
}

static gboolean
shell_app_view_item_real_accept_drop (ShellAppViewItem *self,
                                      GObject          *source,
                                      ClutterActor     *actor,
                                      float             x,
                                      float             y,
                                      guint32           time)
{
  set_hovering_by_dnd (self, FALSE);

  if (!SHELL_APP_VIEW_ITEM_GET_CLASS (self)->can_accept (self, source))
    return FALSE;

  if (within_leeways (self, x))
    return FALSE;

  return TRUE;
}

static void
shell_app_view_item_real_scale_and_fade (ShellAppViewItem *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  clutter_actor_set_reactive (actor, FALSE);
  shell_ease_float (actor, "scale-x", 0.5, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
  shell_ease_float (actor, "scale-y", 0.5, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
  shell_ease_opacity (actor, 0, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
}

static void
shell_app_view_item_real_undo_scale_and_fade (ShellAppViewItem *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  clutter_actor_set_reactive (actor, TRUE);
  shell_ease_float (actor, "scale-x", 1.0, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
  shell_ease_float (actor, "scale-y", 1.0, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
  shell_ease_opacity (actor, 255, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
}

static ClutterActor *
shell_app_view_item_real_get_drag_actor (ShellAppViewItem *self)
{
  return NULL;
}

static ClutterActor *
shell_app_view_item_real_get_drag_actor_source (ShellAppViewItem *self)
{
  return NULL;
}

static ShellDragMotionResult
item_handle_drag_over (ShellDropTarget *target,
                       GObject         *source,
                       ClutterActor    *actor,
                       float            x,
                       float            y,
                       guint32          time)
{
  ShellAppViewItem *self = SHELL_APP_VIEW_ITEM (target);

  return SHELL_APP_VIEW_ITEM_GET_CLASS (self)->handle_drag_over (self, source, actor, x, y, time);
}

static gboolean
item_accept_drop (ShellDropTarget *target,
                  GObject         *source,
                  ClutterActor    *actor,
                  float            x,
                  float            y,
                  guint32          time)
{
  ShellAppViewItem *self = SHELL_APP_VIEW_ITEM (target);

  return SHELL_APP_VIEW_ITEM_GET_CLASS (self)->accept_drop (self, source, actor, x, y, time);
}

static void
shell_app_view_item_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = item_handle_drag_over;
  iface->accept_drop = item_accept_drop;
}

static ClutterActor *
item_get_drag_actor (ShellDragSource *source)
{
  ShellAppViewItem *self = SHELL_APP_VIEW_ITEM (source);

  return SHELL_APP_VIEW_ITEM_GET_CLASS (self)->get_drag_actor (self);
}

static ClutterActor *
item_get_drag_actor_source (ShellDragSource *source)
{
  ShellAppViewItem *self = SHELL_APP_VIEW_ITEM (source);

  return SHELL_APP_VIEW_ITEM_GET_CLASS (self)->get_drag_actor_source (self);
}

static ShellApp *
item_get_app (ShellDragSource *source)
{
  if (SHELL_IS_APP_ICON (source))
    return shell_app_icon_get_app (SHELL_APP_ICON (source));
  return NULL;
}

static void
item_animate_launch_at_pos (ShellDragSource *source,
                            float            x,
                            float            y)
{
  ShellBaseIcon *icon = ITEM_PRIV (source)->icon;

  if (SHELL_IS_APP_ICON (source) && icon)
    shell_base_icon_animate_zoom_out_at_pos (icon, x, y);
}

static void
shell_app_view_item_drag_source_init (ShellDragSourceInterface *iface)
{
  iface->get_drag_actor = item_get_drag_actor;
  iface->get_drag_actor_source = item_get_drag_actor_source;
  iface->get_app = item_get_app;
  iface->animate_launch_at_pos = item_animate_launch_at_pos;
}

static void
shell_app_view_item_constructed (GObject *object)
{
  ShellAppViewItem *self = SHELL_APP_VIEW_ITEM (object);
  ShellAppViewItemPrivate *priv = ITEM_PRIV (self);

  G_OBJECT_CLASS (shell_app_view_item_parent_class)->constructed (object);

  shell_dnd_set_delegate (CLUTTER_ACTOR (self), G_OBJECT (self));

  if (priv->is_draggable)
    {
      priv->draggable = g_object_new (SHELL_TYPE_DRAGGABLE,
                                      "actor", self,
                                      "timeout-threshold", 200,
                                      NULL);
      g_signal_connect_object (priv->draggable, "drag-begin",
                               G_CALLBACK (on_drag_begin), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (priv->draggable, "drag-cancelled",
                               G_CALLBACK (on_drag_cancelled), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (priv->draggable, "drag-end",
                               G_CALLBACK (on_drag_end), self, G_CONNECT_SWAPPED);
    }

  if (priv->expand_title_on_hover)
    g_signal_connect (self, "notify::hover", G_CALLBACK (update_multiline), NULL);
}

static void
shell_app_view_item_destroy (ClutterActor *actor)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (actor);

  if (priv->other_icon_is_hovering)
    {
      g_clear_signal_handler (&priv->hover_motion_id, shell_dnd_get_default ());
      priv->other_icon_is_hovering = FALSE;
    }

  if (priv->draggable)
    {
      if (priv->dragging)
        shell_overview_end_item_drag (shell_overview_get_default (), G_OBJECT (actor));
      priv->dragging = FALSE;
      g_clear_object (&priv->draggable);
    }

  CLUTTER_ACTOR_CLASS (shell_app_view_item_parent_class)->destroy (actor);
}

static void
shell_app_view_item_key_focus_in (ClutterActor *actor)
{
  update_multiline (SHELL_APP_VIEW_ITEM (actor));
  CLUTTER_ACTOR_CLASS (shell_app_view_item_parent_class)->key_focus_in (actor);
}

static void
shell_app_view_item_key_focus_out (ClutterActor *actor)
{
  update_multiline (SHELL_APP_VIEW_ITEM (actor));
  CLUTTER_ACTOR_CLASS (shell_app_view_item_parent_class)->key_focus_out (actor);
}

static void
shell_app_view_item_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (object);

  switch (prop_id)
    {
    case ITEM_PROP_IS_DRAGGABLE:
      priv->is_draggable = g_value_get_boolean (value);
      break;
    case ITEM_PROP_EXPAND_TITLE_ON_HOVER:
      priv->expand_title_on_hover = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_app_view_item_finalize (GObject *object)
{
  ShellAppViewItemPrivate *priv = ITEM_PRIV (object);

  g_free (priv->id);
  g_free (priv->name);

  G_OBJECT_CLASS (shell_app_view_item_parent_class)->finalize (object);
}

static void
shell_app_view_item_class_init (ShellAppViewItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->constructed = shell_app_view_item_constructed;
  object_class->set_property = shell_app_view_item_set_property;
  object_class->finalize = shell_app_view_item_finalize;

  actor_class->destroy = shell_app_view_item_destroy;
  actor_class->key_focus_in = shell_app_view_item_key_focus_in;
  actor_class->key_focus_out = shell_app_view_item_key_focus_out;

  klass->can_accept = shell_app_view_item_real_can_accept;
  klass->set_hovering_by_dnd = shell_app_view_item_real_set_hovering_by_dnd;
  klass->handle_drag_over = shell_app_view_item_real_handle_drag_over;
  klass->accept_drop = shell_app_view_item_real_accept_drop;
  klass->get_drag_actor = shell_app_view_item_real_get_drag_actor;
  klass->get_drag_actor_source = shell_app_view_item_real_get_drag_actor_source;
  klass->scale_and_fade = shell_app_view_item_real_scale_and_fade;
  klass->undo_scale_and_fade = shell_app_view_item_real_undo_scale_and_fade;
  klass->hover_drag_motion = shell_app_view_item_real_hover_drag_motion;

  item_props[ITEM_PROP_IS_DRAGGABLE] =
    g_param_spec_boolean ("is-draggable", NULL, NULL, TRUE,
                          G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  item_props[ITEM_PROP_EXPAND_TITLE_ON_HOVER] =
    g_param_spec_boolean ("expand-title-on-hover", NULL, NULL, TRUE,
                          G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_ITEM_PROPS, item_props);
}

static void
shell_app_view_item_init (ShellAppViewItem *self)
{
  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self), 0.5, 0.5);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), TRUE);
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);
  st_button_set_button_mask (ST_BUTTON (self), ST_BUTTON_PRIMARY | ST_BUTTON_MIDDLE);
}

ShellBaseIcon *
shell_app_view_item_get_icon (ShellAppViewItem *self)
{
  g_return_val_if_fail (SHELL_IS_APP_VIEW_ITEM (self), NULL);

  return ITEM_PRIV (self)->icon;
}

const char *
shell_app_view_item_get_id (ShellAppViewItem *self)
{
  return ITEM_PRIV (self)->id;
}

const char *
shell_app_view_item_get_name (ShellAppViewItem *self)
{
  return ITEM_PRIV (self)->name;
}

void
shell_app_view_item_set_forced_highlight (ShellAppViewItem *self,
                                          gboolean          highlighted)
{
  ITEM_PRIV (self)->forced_highlight = highlighted;
  st_widget_set_track_hover (ST_WIDGET (self), !highlighted);
  st_widget_set_hover (ST_WIDGET (self), highlighted);
}

void
shell_app_view_item_scale_and_fade (ShellAppViewItem *self)
{
  SHELL_APP_VIEW_ITEM_GET_CLASS (self)->scale_and_fade (self);
}

void
shell_app_view_item_undo_scale_and_fade (ShellAppViewItem *self)
{
  SHELL_APP_VIEW_ITEM_GET_CLASS (self)->undo_scale_and_fade (self);
}

/* ShellAppIcon */

typedef struct
{
  ShellApp *app;
  StSide popup_menu_side;
  gboolean show_label;

  ClutterActor *icon_container;
  ClutterActor *dot;

  ShellAppMenu *menu;
  ShellPopupMenuManager *menu_manager;

  guint folder_preview_id;
} ShellAppIconPrivate;

enum
{
  ICON_PROP_0,
  ICON_PROP_APP,
  ICON_PROP_SHOW_LABEL,
  ICON_PROP_POPUP_MENU_SIDE,
  N_ICON_PROPS,
};

static GParamSpec *icon_props[N_ICON_PROPS];

enum
{
  MENU_STATE_CHANGED,
  SYNC_TOOLTIP,
  N_ICON_SIGNALS,
};

static guint icon_signals[N_ICON_SIGNALS];

G_DEFINE_TYPE_WITH_PRIVATE (ShellAppIcon, shell_app_icon, SHELL_TYPE_APP_VIEW_ITEM)

#define ICON_PRIV(o) ((ShellAppIconPrivate *) shell_app_icon_get_instance_private (SHELL_APP_ICON (o)))

static ClutterActor *
app_icon_create_icon (int      size,
                      gpointer data)
{
  return shell_app_create_icon_texture (SHELL_APP (data), size);
}

static void
update_dot_style (ClutterActor *dot)
{
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (dot));

  clutter_actor_set_translation (dot, 0, st_theme_node_get_length (node, "offset-y"), 0);
}

static void
update_running_style (ShellAppIcon *self)
{
  ShellAppIconPrivate *priv = ICON_PRIV (self);

  shell_actor_set_visible (priv->dot, shell_app_get_state (priv->app) != SHELL_APP_STATE_STOPPED);
}

static void
on_menu_open_state_changed (ShellPopupMenuBase *menu,
                            gboolean            open,
                            ShellAppIcon       *self)
{
  if (!open)
    {
      shell_app_view_item_set_forced_highlight (SHELL_APP_VIEW_ITEM (self), FALSE);
      g_signal_emit (self, icon_signals[MENU_STATE_CHANGED], 0, FALSE);
    }
}

static void
close_menu_on_hiding (ShellAppIcon *self)
{
  ShellAppIconPrivate *priv = ICON_PRIV (self);

  if (priv->menu)
    shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (priv->menu), SHELL_POPUP_ANIMATION_NONE);
}

static void
menu_animate_launch (gpointer data)
{
  shell_app_icon_animate_launch (data);
}

/**
 * shell_app_icon_popup_menu:
 * @self: an app icon
 *
 * Opens the icon's menu.
 */
void
shell_app_icon_popup_menu (ShellAppIcon *self)
{
  ShellAppIconPrivate *priv = ICON_PRIV (self);

  shell_app_view_item_set_forced_highlight (SHELL_APP_VIEW_ITEM (self), TRUE);

  if (!priv->menu)
    {
      ClutterActor *menu_actor;

      priv->menu = g_object_ref_sink (shell_app_menu_new (CLUTTER_ACTOR (self),
                                                          priv->popup_menu_side,
                                                          TRUE, TRUE,
                                                          menu_animate_launch, self));
      shell_app_menu_set_app (priv->menu, priv->app);
      g_signal_connect_object (priv->menu, "open-state-changed",
                               G_CALLBACK (on_menu_open_state_changed), self, 0);
      g_signal_connect_object (shell_overview_get_default (), "hiding",
                               G_CALLBACK (close_menu_on_hiding), self, G_CONNECT_SWAPPED);

      menu_actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (priv->menu));
      clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), menu_actor);
      shell_popup_menu_manager_add_menu (priv->menu_manager, SHELL_POPUP_MENU_BASE (priv->menu), -1);
    }

  g_signal_emit (self, icon_signals[MENU_STATE_CHANGED], 0, TRUE);

  shell_popup_menu_base_open (SHELL_POPUP_MENU_BASE (priv->menu), SHELL_POPUP_ANIMATION_FULL);
  g_signal_emit (self, icon_signals[SYNC_TOOLTIP], 0);
}

static void
on_popup_menu_signal (ShellAppIcon *self)
{
  ShellAppIconPrivate *priv = ICON_PRIV (self);

  shell_app_icon_popup_menu (self);
  st_widget_navigate_focus (ST_WIDGET (shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (priv->menu))),
                            NULL, ST_DIR_TAB_FORWARD, FALSE);
}

static void
show_folder_preview (ShellAppIcon *self)
{
  ShellBaseIcon *icon = shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (self));
  ClutterActor *texture = shell_base_icon_get_icon (icon);
  StLabel *label = shell_base_icon_get_label (icon);

  if (label)
    clutter_actor_set_opacity (CLUTTER_ACTOR (label), 0);
  if (texture)
    {
      shell_ease_float (texture, "scale-x", FOLDER_SUBICON_FRACTION, DEFAULT_EASE_TIME,
                        DEFAULT_EASE_MODE, NULL, NULL);
      shell_ease_float (texture, "scale-y", FOLDER_SUBICON_FRACTION, DEFAULT_EASE_TIME,
                        DEFAULT_EASE_MODE, NULL, NULL);
    }
}

static void
hide_folder_preview (ShellAppIcon *self)
{
  ShellBaseIcon *icon = shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (self));
  ClutterActor *texture = shell_base_icon_get_icon (icon);
  StLabel *label = shell_base_icon_get_label (icon);

  if (label)
    clutter_actor_set_opacity (CLUTTER_ACTOR (label), 255);
  if (texture)
    {
      shell_ease_float (texture, "scale-x", 1.0, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
      shell_ease_float (texture, "scale-y", 1.0, DEFAULT_EASE_TIME, DEFAULT_EASE_MODE, NULL, NULL);
    }
}

static void
on_folder_preview_timeout (gpointer data)
{
  ShellAppIcon *self = data;

  ICON_PRIV (self)->folder_preview_id = 0;
  st_widget_add_style_pseudo_class (ST_WIDGET (self), "drop");
  show_folder_preview (self);
}

static void
shell_app_icon_set_hovering_by_dnd (ShellAppViewItem *item,
                                    gboolean          hovering)
{
  ShellAppIconPrivate *priv = ICON_PRIV (item);

  if (ITEM_PRIV (item)->other_icon_is_hovering == hovering)
    return;

  SHELL_APP_VIEW_ITEM_CLASS (shell_app_icon_parent_class)->set_hovering_by_dnd (item, hovering);

  if (hovering)
    {
      if (priv->folder_preview_id > 0)
        return;
      priv->folder_preview_id = g_timeout_add_once (FOLDER_PREVIEW_TIMEOUT,
                                                    on_folder_preview_timeout, item);
      g_source_set_name_by_id (priv->folder_preview_id, "[nitronic-shell] app folder preview");
    }
  else
    {
      g_clear_handle_id (&priv->folder_preview_id, g_source_remove);
      hide_folder_preview (SHELL_APP_ICON (item));
      st_widget_remove_style_pseudo_class (ST_WIDGET (item), "drop");
    }
}

static gboolean
shell_app_icon_can_accept (ShellAppViewItem *item,
                           GObject          *source)
{
  ShellBaseAppView *view;

  if (source == G_OBJECT (item) ||
      !g_type_is_a (G_OBJECT_TYPE (source), G_OBJECT_TYPE (item)))
    return FALSE;

  view = get_view_from_icon (CLUTTER_ACTOR (source));
  return view && SHELL_IS_APP_DISPLAY (view);
}

static gboolean
shell_app_icon_accept_drop (ShellAppViewItem *item,
                            GObject          *source,
                            ClutterActor     *actor,
                            float             x,
                            float             y,
                            guint32           time)
{
  ShellBaseAppView *view;

  if (!SHELL_APP_VIEW_ITEM_CLASS (shell_app_icon_parent_class)->accept_drop (item, source, actor,
                                                                            x, y, time))
    return FALSE;

  view = get_view_from_icon (CLUTTER_ACTOR (item));
  if (!view || !SHELL_IS_APP_DISPLAY (view))
    return FALSE;

  return shell_app_display_create_folder (SHELL_APP_DISPLAY (view),
                                          shell_app_view_item_get_id (item),
                                          shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (source)));
}

static ClutterActor *
shell_app_icon_get_drag_actor (ShellAppViewItem *item)
{
  ShellOverviewControls *controls = shell_overview_get_controls (shell_overview_get_default ());
  int size = SHELL_ICON_GRID_ICON_SIZE;

  if (controls)
    size = shell_overview_controls_get_dash_icon_size (controls);
  return g_object_ref_sink (shell_app_create_icon_texture (ICON_PRIV (item)->app, size));
}

static ClutterActor *
shell_app_icon_get_drag_actor_source (ShellAppViewItem *item)
{
  /* The actor the drag actor aligns with */
  return shell_base_icon_get_icon (shell_app_view_item_get_icon (item));
}

static void
shell_app_icon_clicked (StButton *button,
                        int       clicked_button)
{
  shell_app_icon_activate (SHELL_APP_ICON (button), clicked_button);
}

static void
on_long_press (ShellAppIcon *self)
{
  shell_app_icon_popup_menu (self);
}

static void
shell_app_icon_constructed (GObject *object)
{
  ShellAppIcon *self = SHELL_APP_ICON (object);
  ShellAppIconPrivate *priv = ICON_PRIV (self);
  ShellBaseIcon *icon;
  ClutterAction *long_press, *right_click;

  G_OBJECT_CLASS (shell_app_icon_parent_class)->constructed (object);

  st_widget_set_style_class_name (ST_WIDGET (self), "overview-tile");
  item_set_id_and_name (SHELL_APP_VIEW_ITEM (self), shell_app_get_id (priv->app),
                        shell_app_get_name (priv->app));

  priv->icon_container = g_object_new (ST_TYPE_WIDGET,
                                       "layout-manager", clutter_bin_layout_new (),
                                       "x-expand", TRUE,
                                       "y-expand", TRUE,
                                       NULL);
  st_bin_set_child (ST_BIN (self), priv->icon_container);

  icon = shell_base_icon_new (shell_app_get_name (priv->app), priv->show_label, TRUE,
                              app_icon_create_icon, g_object_ref (priv->app), g_object_unref);
  item_set_icon (SHELL_APP_VIEW_ITEM (self), icon);
  clutter_actor_add_child (priv->icon_container, CLUTTER_ACTOR (icon));

  priv->dot = g_object_new (ST_TYPE_WIDGET,
                            "style-class", "app-grid-running-dot",
                            "layout-manager", clutter_bin_layout_new (),
                            "x-expand", TRUE,
                            "y-expand", TRUE,
                            "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            "y-align", CLUTTER_ACTOR_ALIGN_END,
                            NULL);
  g_signal_connect (priv->dot, "style-changed", G_CALLBACK (update_dot_style), NULL);
  clutter_actor_add_child (priv->icon_container, priv->dot);

  if (shell_base_icon_get_label (icon))
    st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (shell_base_icon_get_label (icon)));

  g_signal_connect (self, "popup-menu", G_CALLBACK (on_popup_menu_signal), NULL);

  priv->menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);

  g_signal_connect_object (priv->app, "notify::state",
                           G_CALLBACK (update_running_style), self, G_CONNECT_SWAPPED);
  update_running_style (self);

  long_press = clutter_long_press_gesture_new ();
  g_signal_connect_object (long_press, "recognize", G_CALLBACK (on_long_press),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), long_press);

  right_click = g_object_new (CLUTTER_TYPE_CLICK_GESTURE,
                              "required-button", CLUTTER_BUTTON_SECONDARY,
                              "recognize-on-press", TRUE,
                              NULL);
  g_signal_connect_object (right_click, "recognize", G_CALLBACK (on_long_press),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), right_click);
}

static void
shell_app_icon_destroy (ClutterActor *actor)
{
  ShellAppIconPrivate *priv = ICON_PRIV (actor);

  g_clear_handle_id (&priv->folder_preview_id, g_source_remove);

  if (priv->menu)
    {
      shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (priv->menu));
      g_clear_object (&priv->menu);
    }
  g_clear_object (&priv->menu_manager);

  CLUTTER_ACTOR_CLASS (shell_app_icon_parent_class)->destroy (actor);
}

static void
shell_app_icon_set_property (GObject      *object,
                             guint         prop_id,
                             const GValue *value,
                             GParamSpec   *pspec)
{
  ShellAppIconPrivate *priv = ICON_PRIV (object);

  switch (prop_id)
    {
    case ICON_PROP_APP:
      priv->app = g_value_dup_object (value);
      break;
    case ICON_PROP_SHOW_LABEL:
      priv->show_label = g_value_get_boolean (value);
      break;
    case ICON_PROP_POPUP_MENU_SIDE:
      priv->popup_menu_side = g_value_get_enum (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_app_icon_get_property (GObject    *object,
                             guint       prop_id,
                             GValue     *value,
                             GParamSpec *pspec)
{
  ShellAppIconPrivate *priv = ICON_PRIV (object);

  switch (prop_id)
    {
    case ICON_PROP_APP:
      g_value_set_object (value, priv->app);
      break;
    case ICON_PROP_SHOW_LABEL:
      g_value_set_boolean (value, priv->show_label);
      break;
    case ICON_PROP_POPUP_MENU_SIDE:
      g_value_set_enum (value, priv->popup_menu_side);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_app_icon_finalize (GObject *object)
{
  ShellAppIconPrivate *priv = ICON_PRIV (object);

  g_clear_object (&priv->app);

  G_OBJECT_CLASS (shell_app_icon_parent_class)->finalize (object);
}

static void
shell_app_icon_class_init (ShellAppIconClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StButtonClass *button_class = ST_BUTTON_CLASS (klass);
  ShellAppViewItemClass *item_class = SHELL_APP_VIEW_ITEM_CLASS (klass);

  object_class->constructed = shell_app_icon_constructed;
  object_class->set_property = shell_app_icon_set_property;
  object_class->get_property = shell_app_icon_get_property;
  object_class->finalize = shell_app_icon_finalize;

  actor_class->destroy = shell_app_icon_destroy;
  button_class->clicked = shell_app_icon_clicked;

  item_class->set_hovering_by_dnd = shell_app_icon_set_hovering_by_dnd;
  item_class->can_accept = shell_app_icon_can_accept;
  item_class->accept_drop = shell_app_icon_accept_drop;
  item_class->get_drag_actor = shell_app_icon_get_drag_actor;
  item_class->get_drag_actor_source = shell_app_icon_get_drag_actor_source;

  icon_props[ICON_PROP_APP] =
    g_param_spec_object ("app", NULL, NULL, SHELL_TYPE_APP,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  icon_props[ICON_PROP_SHOW_LABEL] =
    g_param_spec_boolean ("show-label", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  icon_props[ICON_PROP_POPUP_MENU_SIDE] =
    g_param_spec_enum ("popup-menu-side", NULL, NULL, ST_TYPE_SIDE, ST_SIDE_LEFT,
                       G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_ICON_PROPS, icon_props);

  icon_signals[MENU_STATE_CHANGED] =
    g_signal_new ("menu-state-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
  icon_signals[SYNC_TOOLTIP] =
    g_signal_new ("sync-tooltip", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_app_icon_init (ShellAppIcon *self)
{
}

/**
 * shell_app_icon_new:
 * @app: the app
 * @is_draggable: whether the icon can be dragged
 * @expand_title_on_hover: whether a long name unfolds on hover
 *
 * Returns: a new app icon
 */
ShellAppIcon *
shell_app_icon_new (ShellApp *app,
                    gboolean  is_draggable,
                    gboolean  expand_title_on_hover)
{
  return g_object_new (SHELL_TYPE_APP_ICON,
                       "app", app,
                       "is-draggable", is_draggable,
                       "expand-title-on-hover", expand_title_on_hover,
                       NULL);
}

ShellApp *
shell_app_icon_get_app (ShellAppIcon *self)
{
  return ICON_PRIV (self)->app;
}

gboolean
shell_app_icon_should_show_tooltip (ShellAppIcon *self)
{
  ShellAppIconPrivate *priv = ICON_PRIV (self);

  return st_widget_get_hover (ST_WIDGET (self)) &&
         (!priv->menu || !shell_popup_menu_base_get_is_open (SHELL_POPUP_MENU_BASE (priv->menu)));
}

void
shell_app_icon_animate_launch (ShellAppIcon *self)
{
  shell_base_icon_animate_zoom_out (shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (self)));
}

/**
 * shell_app_icon_activate:
 * @self: an app icon
 * @button: the mouse button that clicked, or 0
 *
 * Launches or switches to the app, with a new window on middle or
 * Ctrl-click, and hides the overview.
 */
void
shell_app_icon_activate (ShellAppIcon *self,
                         guint         button)
{
  ShellAppIconPrivate *priv = ICON_PRIV (self);
  const ClutterEvent *event = clutter_get_current_event ();
  ClutterModifierType modifiers = event ? clutter_event_get_state (event) : 0;
  gboolean is_middle = button == CLUTTER_BUTTON_MIDDLE;
  gboolean is_ctrl = (modifiers & CLUTTER_CONTROL_MASK) != 0;
  ShellAppState state = shell_app_get_state (priv->app);
  gboolean open_new_window = shell_app_can_open_new_window (priv->app) &&
                             state == SHELL_APP_STATE_RUNNING &&
                             (is_ctrl || is_middle);

  if (state == SHELL_APP_STATE_STOPPED || open_new_window)
    shell_app_icon_animate_launch (self);

  if (open_new_window)
    shell_app_open_new_window (priv->app, -1);
  else
    shell_app_activate (priv->app);

  shell_overview_hide (shell_overview_get_default ());
}

/* ShellIconGrid helpers for views */

static GPtrArray *
visible_items_at_page (ShellIconGrid *grid,
                       int            page)
{
  return shell_icon_grid_get_items_at_page (grid, page, TRUE);
}

/* The layout of the grid, its page previews and arrows */

#define SHELL_TYPE_APP_VIEW_GRID_LAYOUT (shell_app_view_grid_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellAppViewGridLayout, shell_app_view_grid_layout,
                      SHELL, APP_VIEW_GRID_LAYOUT, ClutterBinLayout)

struct _ShellAppViewGridLayout
{
  ClutterBinLayout parent_instance;

  ClutterActor *container;   /* weak */
  ShellIconGrid *grid;       /* weak */
  ClutterActor *scroll_view;
  ClutterActor *previous_page_indicator;
  ClutterActor *previous_page_arrow;
  ClutterActor *next_page_indicator;
  ClutterActor *next_page_arrow;

  StAdjustment *page_indicators_adjustment;
  gboolean show_indicators;
  int current_page;
  float page_width;
};

G_DEFINE_FINAL_TYPE (ShellAppViewGridLayout, shell_app_view_grid_layout, CLUTTER_TYPE_BIN_LAYOUT)

static float
get_indicators_width (ShellAppViewGridLayout *self,
                      const ClutterActorBox  *box)
{
  float width = clutter_actor_box_get_width (box);
  float height = clutter_actor_box_get_height (box);
  float min_next, min_prev;

  clutter_actor_get_preferred_width (self->next_page_arrow, height, &min_next, NULL);
  clutter_actor_get_preferred_width (self->previous_page_arrow, height, &min_prev, NULL);

  return MAX ((width * PAGE_PREVIEW_RATIO) / 2, MAX (min_next, min_prev));
}

static void
hide_when_faded (ClutterActor *actor,
                 gboolean      finished,
                 gpointer      data)
{
  if (clutter_actor_get_opacity (actor) == 0)
    clutter_actor_hide (actor);
}

static void
fade_actor (ClutterActor *actor,
            gboolean      visible,
            gboolean      animate)
{
  if (visible)
    clutter_actor_show (actor);

  shell_ease_opacity (actor, visible ? 255 : 0,
                      animate ? PAGE_INDICATOR_FADE_TIME : 0,
                      DEFAULT_EASE_MODE, hide_when_faded, NULL);
}

static void
sync_page_indicators_visibility (ShellAppViewGridLayout *self,
                                 gboolean                animate)
{
  int n_pages;

  if (!self->grid)
    return;
  n_pages = shell_icon_grid_get_n_pages (self->grid);
  gboolean previous_indicators_visible, previous_arrow_visible;
  gboolean next_indicators_visible, next_arrow_visible;

  previous_indicators_visible = self->current_page > 0 && self->show_indicators;
  previous_arrow_visible = self->current_page > 0 && !previous_indicators_visible;

  fade_actor (self->previous_page_indicator, previous_indicators_visible, animate);
  fade_actor (self->previous_page_arrow, previous_arrow_visible, animate);

  /* Always show the next page indicator to allow dropping icons into new pages */
  next_indicators_visible = self->show_indicators &&
                            (shell_icon_grid_get_allow_incomplete_pages (self->grid) ||
                             self->current_page < n_pages - 1);
  next_arrow_visible = self->current_page < n_pages - 1 && !next_indicators_visible;

  fade_actor (self->next_page_indicator, next_indicators_visible, animate);
  fade_actor (self->next_page_arrow, next_arrow_visible, animate);
}

static void
translate_page_icons (ShellAppViewGridLayout *self,
                      int                     page,
                      gboolean                previous,
                      double                  value,
                      gboolean                ltr)
{
  g_autoptr (GPtrArray) icons = visible_items_at_page (self->grid, page);
  float left, right, offset;
  int column_spacing = shell_icon_grid_get_column_spacing (self->grid);
  int n_pages = shell_icon_grid_get_n_pages (self->grid);
  ClutterActorBox box;

  if (icons->len == 0)
    return;

  shell_icon_grid_get_indicators_padding (self->grid, &left, &right);

  if (previous)
    {
      int columns = shell_icon_grid_get_columns_per_page (self->grid);
      int index = MIN ((int) icons->len, columns);
      ClutterActor *end_icon = icons->pdata[MAX (index - 1, 0)];

      clutter_actor_get_allocation_box (end_icon, &box);
      if (ltr)
        offset = self->page_width * self->current_page - box.x2 + left - column_spacing;
      else
        offset = self->page_width * (n_pages - page - 1) - box.x1 - right + column_spacing;
    }
  else
    {
      clutter_actor_get_allocation_box (icons->pdata[0], &box);
      if (ltr)
        offset = self->page_width * page - box.x1 - right + column_spacing;
      else
        offset = self->page_width * (n_pages - self->current_page - 1) - box.x2 + left - column_spacing;
    }

  for (guint i = 0; i < icons->len; i++)
    clutter_actor_set_translation (icons->pdata[i], offset * value, 0, 0);
}

static void
sync_page_indicators (ShellAppViewGridLayout *self)
{
  double value;
  gboolean ltr;
  float left, right;
  float left_indicator_offset, right_indicator_offset, left_arrow_offset, right_arrow_offset;
  int n_pages;

  if (!self->container || !self->grid)
    return;

  value = st_adjustment_get_value (self->page_indicators_adjustment);
  ltr = !shell_util_is_rtl (self->container);
  shell_icon_grid_get_indicators_padding (self->grid, &left, &right);

  left_indicator_offset = -left * (1 - value);
  right_indicator_offset = right * (1 - value);
  clutter_actor_set_translation (self->previous_page_indicator,
                                 ltr ? left_indicator_offset : right_indicator_offset, 0, 0);
  clutter_actor_set_translation (self->next_page_indicator,
                                 ltr ? right_indicator_offset : left_indicator_offset, 0, 0);

  left_arrow_offset = -left * value;
  right_arrow_offset = right * value;
  clutter_actor_set_translation (self->previous_page_arrow,
                                 ltr ? left_arrow_offset : right_arrow_offset, 0, 0);
  clutter_actor_set_translation (self->next_page_arrow,
                                 ltr ? right_arrow_offset : left_arrow_offset, 0, 0);

  /* Page icons */
  n_pages = shell_icon_grid_get_n_pages (self->grid);
  if (self->current_page > 0)
    translate_page_icons (self, self->current_page - 1, TRUE, value, ltr);
  if (self->current_page < n_pages - 1)
    translate_page_icons (self, self->current_page + 1, FALSE, value, ltr);

  if (n_pages > 0)
    {
      g_autoptr (GPtrArray) icons =
        shell_icon_grid_get_items_at_page (self->grid, self->current_page, FALSE);

      for (guint i = 0; i < icons->len; i++)
        clutter_actor_set_translation (icons->pdata[i], 0, 0, 0);
    }
}

static void
shell_app_view_grid_layout_set_container (ClutterLayoutManager *manager,
                                          ClutterActor         *container)
{
  ShellAppViewGridLayout *self = SHELL_APP_VIEW_GRID_LAYOUT (manager);

  g_set_weak_pointer (&self->container, container);
  if (self->page_indicators_adjustment)
    g_object_set (self->page_indicators_adjustment, "actor", container, NULL);
  sync_page_indicators (self);

  CLUTTER_LAYOUT_MANAGER_CLASS (shell_app_view_grid_layout_parent_class)->set_container (manager, container);
}

static void
shell_app_view_grid_layout_allocate (ClutterLayoutManager  *manager,
                                     ClutterActor          *container,
                                     const ClutterActorBox *box)
{
  ShellAppViewGridLayout *self = SHELL_APP_VIEW_GRID_LAYOUT (manager);
  gboolean ltr = !shell_util_is_rtl (container);
  float indicators_width = get_indicators_width (self, box);
  ClutterActorBox left_box = *box, right_box = *box;

  if (!self->grid)
    return;

  shell_icon_grid_set_indicators_padding (self->grid, indicators_width, indicators_width);

  clutter_actor_allocate (self->scroll_view, box);

  left_box.x2 = left_box.x1 + indicators_width;
  right_box.x1 = right_box.x2 - indicators_width;

  clutter_actor_allocate (self->previous_page_indicator, ltr ? &left_box : &right_box);
  clutter_actor_allocate_align_fill (self->previous_page_arrow, ltr ? &left_box : &right_box,
                                     0.5, 0.5, FALSE, FALSE);
  clutter_actor_allocate (self->next_page_indicator, ltr ? &right_box : &left_box);
  clutter_actor_allocate_align_fill (self->next_page_arrow, ltr ? &right_box : &left_box,
                                     0.5, 0.5, FALSE, FALSE);

  self->page_width = clutter_actor_box_get_width (box);
}

static void
shell_app_view_grid_layout_dispose (GObject *object)
{
  ShellAppViewGridLayout *self = SHELL_APP_VIEW_GRID_LAYOUT (object);

  g_clear_weak_pointer (&self->grid);
  g_clear_object (&self->page_indicators_adjustment);
  g_clear_weak_pointer (&self->container);

  G_OBJECT_CLASS (shell_app_view_grid_layout_parent_class)->dispose (object);
}

static void
shell_app_view_grid_layout_class_init (ShellAppViewGridLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  object_class->dispose = shell_app_view_grid_layout_dispose;
  layout_class->set_container = shell_app_view_grid_layout_set_container;
  layout_class->allocate = shell_app_view_grid_layout_allocate;
}

static void
shell_app_view_grid_layout_init (ShellAppViewGridLayout *self)
{
}

static void
on_grid_pages_changed_layout (ShellIconGrid          *grid,
                              ShellAppViewGridLayout *self)
{
  sync_page_indicators_visibility (self, TRUE);
}

static ShellAppViewGridLayout *
shell_app_view_grid_layout_new (ShellIconGrid *grid,
                                ClutterActor  *scroll_view,
                                ClutterActor  *next_page_indicator,
                                ClutterActor  *next_page_arrow,
                                ClutterActor  *previous_page_indicator,
                                ClutterActor  *previous_page_arrow)
{
  ShellAppViewGridLayout *self = g_object_new (SHELL_TYPE_APP_VIEW_GRID_LAYOUT, NULL);

  g_set_weak_pointer (&self->grid, grid);
  self->scroll_view = scroll_view;
  self->next_page_indicator = next_page_indicator;
  self->next_page_arrow = next_page_arrow;
  self->previous_page_indicator = previous_page_indicator;
  self->previous_page_arrow = previous_page_arrow;

  g_signal_connect_object (grid, "pages-changed", G_CALLBACK (on_grid_pages_changed_layout), self, 0);

  self->page_indicators_adjustment = g_object_new (ST_TYPE_ADJUSTMENT,
                                                   "lower", 0.0,
                                                   "upper", 1.0,
                                                   NULL);
  g_signal_connect_swapped (self->page_indicators_adjustment, "notify::value",
                            G_CALLBACK (sync_page_indicators), self);

  return self;
}

static void
grid_layout_go_to_page (ShellAppViewGridLayout *self,
                        int                     page,
                        gboolean                animate)
{
  if (self->current_page == page)
    return;

  self->current_page = page;
  sync_page_indicators_visibility (self, animate);
  sync_page_indicators (self);
}

static void
grid_layout_show_page_indicators (ShellAppViewGridLayout *self)
{
  if (self->show_indicators)
    return;

  shell_ease_adjustment (self->page_indicators_adjustment, 1,
                         PAGE_PREVIEW_ANIMATION_TIME, CLUTTER_EASE_OUT_CUBIC);

  st_viewport_set_clip_to_view (ST_VIEWPORT (self->grid), FALSE);
  self->show_indicators = TRUE;
  sync_page_indicators_visibility (self, TRUE);
}

static void
on_hide_indicators_done (StAdjustment *adjustment,
                         gboolean      finished,
                         gpointer      data)
{
  ShellAppViewGridLayout *self = data;

  if (self->grid)
    st_viewport_set_clip_to_view (ST_VIEWPORT (self->grid), TRUE);
  g_object_unref (self);
}

static void
grid_layout_hide_page_indicators (ShellAppViewGridLayout *self)
{
  if (!self->show_indicators)
    return;

  shell_ease_adjustment_full (self->page_indicators_adjustment, 0,
                              PAGE_PREVIEW_ANIMATION_TIME, CLUTTER_EASE_OUT_CUBIC,
                              on_hide_indicators_done, g_object_ref (self));

  self->show_indicators = FALSE;
  sync_page_indicators_visibility (self, TRUE);
}

/* ShellBaseAppView */

typedef struct
{
  int page;
  int position;
  ClutterActor *source;
  gulong destroy_id;
  guint timeout_id;
} DelayedMove;

struct _ShellBaseAppView
{
  StWidget parent_instance;

  ShellIconGrid *grid;
  ClutterActor *scroll_view;
  StAdjustment *adjustment;
  ShellPageIndicators *page_indicators;
  ClutterActor *next_page_indicator;
  ClutterActor *prev_page_indicator;
  ClutterActor *next_page_arrow;
  ClutterActor *prev_page_arrow;
  ClutterActor *box;
  ShellAppViewGridLayout *app_grid_layout;
  ShellSwipeTracker *swipe_tracker;

  ClutterOrientation orientation;
  gboolean can_scroll;
  guint scroll_timeout_id;

  GHashTable *items;          /* id → ShellAppViewItem (ref) */
  GPtrArray *ordered_items;   /* ShellAppViewItem */

  int last_overshoot_coord;
  DelayedMove *delayed_move;
  guint drag_page_switch_initial_timeout_id;
  guint drag_page_switch_repeat_timeout_id;
  ClutterActor *drag_page_switch_target;

  gulong drag_begin_id, drag_end_id, drag_cancelled_id;
  gulong drag_motion_id, drag_drop_id;
  ClutterActor *drop_target;   /* weak */

  gulong view_loaded_select_id;
  char *pending_select_id;
};

typedef struct
{
  StWidgetClass parent_class;

  ShellIconGrid *       (*create_grid)       (ShellBaseAppView *self);
  GPtrArray *           (*load_apps)         (ShellBaseAppView *self);
  int                   (*compare_items)     (ShellBaseAppView *self,
                                              ShellAppViewItem *a,
                                              ShellAppViewItem *b);
  void                  (*get_item_position) (ShellBaseAppView *self,
                                              ShellAppViewItem *item,
                                              int              *page,
                                              int              *position);
  void                  (*redisplay)         (ShellBaseAppView *self);
  void                  (*go_to_page)        (ShellBaseAppView *self,
                                              int               page,
                                              gboolean          animate);
  gboolean              (*on_scroll)         (ShellBaseAppView *self,
                                              double            dx,
                                              double            dy);
  void                  (*maybe_move_item)   (ShellBaseAppView *self,
                                              ShellDragEvent   *event);
  void                  (*drag_begin)        (ShellBaseAppView *self,
                                              GObject          *source);
  ShellDragMotionResult (*drag_motion)       (ShellBaseAppView *self,
                                              ShellDragEvent   *event);
  void                  (*drag_end)          (ShellBaseAppView *self);
  void                  (*drag_cancelled)    (ShellBaseAppView *self,
                                              GObject          *source);
  gboolean              (*accept_drop)       (ShellBaseAppView *self,
                                              GObject          *source);
} ShellBaseAppViewClass;

enum
{
  VIEW_LOADED,
  N_VIEW_SIGNALS,
};

static guint view_signals[N_VIEW_SIGNALS];

static void shell_base_app_view_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_ABSTRACT_TYPE_WITH_CODE (ShellBaseAppView, shell_base_app_view, ST_TYPE_WIDGET,
                                  G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                         shell_base_app_view_drop_target_init))

static void
view_go_to_page (ShellBaseAppView *self,
                 int               page,
                 gboolean          animate)
{
  SHELL_BASE_APP_VIEW_GET_CLASS (self)->go_to_page (self, page, animate);
}

static void
view_redisplay (ShellBaseAppView *self)
{
  SHELL_BASE_APP_VIEW_GET_CLASS (self)->redisplay (self);
}

static void
on_scroll_timeout (gpointer data)
{
  ShellBaseAppView *self = data;

  self->can_scroll = TRUE;
  self->scroll_timeout_id = 0;
}

static gboolean
shell_base_app_view_real_on_scroll (ShellBaseAppView *self,
                                    double            dx,
                                    double            dy)
{
  gboolean rtl = shell_util_is_rtl (CLUTTER_ACTOR (self));
  gboolean vertical = self->orientation == CLUTTER_ORIENTATION_VERTICAL;
  int next_page = shell_icon_grid_get_current_page (self->grid);

  if (!self->can_scroll)
    return CLUTTER_EVENT_STOP;

  if (dy < 0)
    next_page -= 1;
  else if (dy > 0)
    next_page += 1;
  else if (dx < 0 && !vertical)
    next_page += rtl ? 1 : -1;
  else if (dx > 0 && !vertical)
    next_page += rtl ? -1 : 1;
  else
    return CLUTTER_EVENT_STOP;

  view_go_to_page (self, next_page, TRUE);

  self->can_scroll = FALSE;
  self->scroll_timeout_id = g_timeout_add_once (SCROLL_TIMEOUT_TIME, on_scroll_timeout, self);
  g_source_set_name_by_id (self->scroll_timeout_id, "[nitronic-shell] app grid scroll");
  return CLUTTER_EVENT_STOP;
}

static void
on_scroll (ClutterAction    *controller,
           ClutterSprite    *sprite,
           ClutterScrollSource source,
           double            dx,
           double            dy,
           ShellBaseAppView *self)
{
  SHELL_BASE_APP_VIEW_GET_CLASS (self)->on_scroll (self, dx, dy);
}

static void
on_swipe_begin (ShellSwipeTracker *tracker,
                guint              monitor,
                ShellBaseAppView  *self)
{
  int n_pages = shell_icon_grid_get_n_pages (self->grid);
  g_autofree double *points = g_new (double, MAX (n_pages, 1));
  double progress;
  ClutterActorBox box;
  float size;

  if ((int) monitor != shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    return;

  st_adjustment_remove_transition (self->adjustment, "value");

  progress = st_adjustment_get_value (self->adjustment) /
             st_adjustment_get_page_size (self->adjustment);
  for (int i = 0; i < n_pages; i++)
    points[i] = i;

  clutter_actor_get_allocation_box (CLUTTER_ACTOR (self->grid), &box);
  size = shell_swipe_tracker_get_orientation (tracker) == CLUTTER_ORIENTATION_VERTICAL
         ? clutter_actor_box_get_height (&box)
         : clutter_actor_box_get_width (&box);

  shell_swipe_tracker_confirm_swipe (tracker, size, points, n_pages, progress, round (progress));
}

static void
on_swipe_update (ShellSwipeTracker *tracker,
                 double             progress,
                 ShellBaseAppView  *self)
{
  st_adjustment_set_value (self->adjustment,
                           progress * st_adjustment_get_page_size (self->adjustment));
}

typedef struct
{
  ShellBaseAppView *view;
  int page;
} SwipeEndData;

static void
on_swipe_end_done (StAdjustment *adjustment,
                   gboolean      finished,
                   gpointer      user_data)
{
  SwipeEndData *data = user_data;

  /* A new swipe stopping the ease takes the grid over */
  if (finished)
    view_go_to_page (data->view, data->page, FALSE);
  g_object_unref (data->view);
  g_free (data);
}

static void
on_swipe_end (ShellSwipeTracker *tracker,
              guint64            duration,
              double             end_progress,
              ShellBaseAppView  *self)
{
  SwipeEndData *data = g_new0 (SwipeEndData, 1);

  data->view = g_object_ref (self);
  data->page = (int) round (end_progress);
  shell_ease_adjustment_full (self->adjustment,
                              end_progress * st_adjustment_get_page_size (self->adjustment),
                              duration, CLUTTER_EASE_OUT_CUBIC, on_swipe_end_done, data);
}

static void
remove_delayed_move (ShellBaseAppView *self)
{
  DelayedMove *move = self->delayed_move;

  if (!move)
    return;

  g_clear_handle_id (&move->timeout_id, g_source_remove);
  g_clear_signal_handler (&move->destroy_id, move->source);
  g_free (move);
  self->delayed_move = NULL;
}

static int
get_linear_position (ShellBaseAppView *self,
                     ClutterActor     *item)
{
  int page, position, index = 0;

  shell_icon_grid_get_item_position (self->grid, item, &page, &position);
  if (page == -1 || position == -1)
    {
      g_warning ("App grid: item not found in grid");
      return self->ordered_items->len;
    }

  for (int i = 0; i < page; i++)
    {
      g_autoptr (GPtrArray) items = visible_items_at_page (self->grid, i);

      index += items->len;
    }

  return MIN (index + position, (int) self->ordered_items->len);
}

static void
view_move_item (ShellBaseAppView *self,
                ClutterActor     *item,
                int               page,
                int               position)
{
  /* Never list an icon the grid doesn't hold (a folder app or dash
   * favourite dragged in is in the grid only as its placeholder) */
  if (!g_ptr_array_find (self->ordered_items, item, NULL))
    return;

  shell_icon_grid_move_item (self->grid, item, page, position);

  /* Update the ordered items */
  g_ptr_array_remove (self->ordered_items, item);
  g_ptr_array_insert (self->ordered_items, get_linear_position (self, item), item);
}

static void
on_delayed_move_timeout (gpointer data)
{
  ShellBaseAppView *self = data;
  DelayedMove *move = self->delayed_move;

  move->timeout_id = 0;
  view_move_item (self, move->source, move->page, move->position);
  remove_delayed_move (self);
}

static void
on_delayed_move_source_destroy (ShellBaseAppView *self)
{
  remove_delayed_move (self);
}

static void
get_drop_target (ShellBaseAppView  *self,
                 float              x,
                 float              y,
                 ClutterActor      *source,
                 int               *target_page,
                 int               *target_position,
                 ShellDragLocation *location)
{
  int source_page, source_position, n_columns, target_column;
  int reflow;   /* -1, or START or END */

  shell_icon_grid_get_item_position (self->grid, source, &source_page, &source_position);
  shell_icon_grid_get_drop_target (self->grid, x, y, target_page, target_position, location);

  reflow = CLUTTER_ACTOR_ALIGN_END;
  if (source_position == *target_position)
    reflow = -1;
  if (source_page == *target_page && source_position < *target_position)
    reflow = CLUTTER_ACTOR_ALIGN_START;
  if (!shell_icon_grid_get_allow_incomplete_pages (self->grid) && source_page < *target_page)
    reflow = CLUTTER_ACTOR_ALIGN_START;

  /* In case we're hovering over the edge of an item but the reflow will
   * happen in the opposite direction (the drag can't "naturally push the
   * item away"), we instead set the drop target to the adjacent item that
   * can be pushed away in the reflow direction. We must avoid doing that
   * if we're hovering over the first or last column though, in that case
   * there is no adjacent icon we could push away. */
  n_columns = shell_icon_grid_get_columns_per_page (self->grid);
  target_column = *target_position % n_columns;

  if (*location == SHELL_DRAG_LOCATION_START_EDGE && reflow == CLUTTER_ACTOR_ALIGN_START)
    {
      if (target_column > 0)
        {
          *target_position -= 1;
          *location = SHELL_DRAG_LOCATION_END_EDGE;
        }
    }
  else if (*location == SHELL_DRAG_LOCATION_END_EDGE && reflow == CLUTTER_ACTOR_ALIGN_END)
    {
      if (target_column < n_columns - 1)
        {
          *target_position += 1;
          *location = SHELL_DRAG_LOCATION_START_EDGE;
        }
    }
}

static void
maybe_move_item_with_source (ShellBaseAppView *self,
                             ShellDragEvent   *event,
                             ClutterActor     *source)
{
  int page, position;
  ShellDragLocation location;
  ClutterActor *item;
  float x, y;

  if (!clutter_actor_transform_stage_point (CLUTTER_ACTOR (self->grid),
                                            shell_drag_event_get_x (event),
                                            shell_drag_event_get_y (event),
                                            &x, &y))
    return;

  get_drop_target (self, x, y, source, &page, &position, &location);
  item = position != -1 ? shell_icon_grid_get_item_at (self->grid, page, position) : NULL;

  /* Dragging over invalid parts of the grid cancels the timeout */
  if (item == source ||
      st_adjustment_get_transition (self->adjustment, "value") != NULL ||
      page != shell_icon_grid_get_current_page (self->grid) ||
      location == SHELL_DRAG_LOCATION_INVALID ||
      location == SHELL_DRAG_LOCATION_ON_ICON)
    {
      remove_delayed_move (self);
      return;
    }

  if (!self->delayed_move ||
      self->delayed_move->page != page ||
      self->delayed_move->position != position)
    {
      /* Update the item with a small delay */
      remove_delayed_move (self);
      self->delayed_move = g_new0 (DelayedMove, 1);
      self->delayed_move->page = page;
      self->delayed_move->position = position;
      self->delayed_move->source = source;
      self->delayed_move->destroy_id =
        g_signal_connect_swapped (source, "destroy",
                                  G_CALLBACK (on_delayed_move_source_destroy), self);
      self->delayed_move->timeout_id =
        g_timeout_add_once (DELAYED_MOVE_TIMEOUT, on_delayed_move_timeout, self);
      g_source_set_name_by_id (self->delayed_move->timeout_id, "[nitronic-shell] app grid delayed move");
    }
}

static void
shell_base_app_view_real_maybe_move_item (ShellBaseAppView *self,
                                          ShellDragEvent   *event)
{
  GObject *source = shell_drag_event_get_source (event);

  if (CLUTTER_IS_ACTOR (source))
    maybe_move_item_with_source (self, event, CLUTTER_ACTOR (source));
}

static void
reset_drag_page_switch (ShellBaseAppView *self)
{
  g_clear_handle_id (&self->drag_page_switch_initial_timeout_id, g_source_remove);
  g_clear_handle_id (&self->drag_page_switch_repeat_timeout_id, g_source_remove);
  self->last_overshoot_coord = -1;
}

typedef struct
{
  ShellBaseAppView *view;
  int direction;
} PageSwitchData;

static gboolean
on_drag_page_switch_repeat (gpointer data)
{
  PageSwitchData *switch_data = data;
  ShellBaseAppView *self = switch_data->view;

  view_go_to_page (self, shell_icon_grid_get_current_page (self->grid) + switch_data->direction, TRUE);
  return G_SOURCE_CONTINUE;
}

static void
setup_drag_page_switch_repeat (ShellBaseAppView *self,
                               int               direction)
{
  PageSwitchData *data;

  reset_drag_page_switch (self);

  data = g_new0 (PageSwitchData, 1);
  data->view = self;
  data->direction = direction;
  self->drag_page_switch_repeat_timeout_id =
    g_timeout_add_full (G_PRIORITY_DEFAULT, DRAG_PAGE_SWITCH_REPEAT_TIMEOUT,
                        on_drag_page_switch_repeat, data, g_free);
  g_source_set_name_by_id (self->drag_page_switch_repeat_timeout_id,
                           "[nitronic-shell] drag page switch repeat");
}

static gboolean
drag_maybe_switch_page_immediately (ShellBaseAppView *self,
                                    ShellDragEvent   *event)
{
  float grid_x, grid_y, grid_width, grid_height, grid_start, grid_end, drag_coord;
  gboolean vertical = self->orientation == CLUTTER_ORIENTATION_VERTICAL;
  int direction;

  /* When there's an adjacent monitor, this gesture conflicts with dragging
   * to the adjacent monitor, so disable in multi-monitor setups */
  if (shell_layout_manager_get_n_monitors (shell_layout_manager_get_default ()) > 1)
    return FALSE;

  /* Already animating */
  if (st_adjustment_get_transition (self->adjustment, "value") != NULL)
    return FALSE;

  clutter_actor_get_transformed_position (CLUTTER_ACTOR (self), &grid_x, &grid_y);
  clutter_actor_get_transformed_size (CLUTTER_ACTOR (self), &grid_width, &grid_height);

  grid_start = (vertical ? grid_y : grid_x) + DRAG_PAGE_SWITCH_IMMEDIATELY_THRESHOLD_PX;
  grid_end = vertical
             ? grid_y + grid_height - DRAG_PAGE_SWITCH_IMMEDIATELY_THRESHOLD_PX
             : grid_x + grid_width - DRAG_PAGE_SWITCH_IMMEDIATELY_THRESHOLD_PX;

  drag_coord = vertical ? shell_drag_event_get_y (event) : shell_drag_event_get_x (event);
  if (drag_coord > grid_start && drag_coord < grid_end)
    {
      float move_delta = fabsf (self->last_overshoot_coord - drag_coord);

      /* We moved back out of the overshoot region into the grid. If the
       * move was sufficiently large, reset the overshoot so that it's
       * possible to repeatedly bump against the edge and quickly switch
       * pages. */
      if (self->last_overshoot_coord >= 0 &&
          move_delta > DRAG_PAGE_SWITCH_IMMEDIATELY_THRESHOLD_PX)
        reset_drag_page_switch (self);

      return FALSE;
    }

  /* Still in the area of the previous overshoot */
  if (self->last_overshoot_coord >= 0)
    return FALSE;

  direction = drag_coord <= grid_start ? -1 : 1;
  if (shell_util_is_rtl (CLUTTER_ACTOR (self)))
    direction *= -1;

  view_go_to_page (self, shell_icon_grid_get_current_page (self->grid) + direction, TRUE);
  setup_drag_page_switch_repeat (self, direction);

  self->last_overshoot_coord = drag_coord;
  return TRUE;
}

static void
on_drag_page_switch_initial (gpointer data)
{
  ShellBaseAppView *self = data;
  int direction = self->drag_page_switch_target == self->prev_page_indicator ? -1 : 1;

  self->drag_page_switch_initial_timeout_id = 0;
  view_go_to_page (self, shell_icon_grid_get_current_page (self->grid) + direction, TRUE);
  setup_drag_page_switch_repeat (self, direction);
}

static void
maybe_setup_drag_page_switch_initial_timeout (ShellBaseAppView *self,
                                              ShellDragEvent   *event)
{
  if (self->drag_page_switch_initial_timeout_id || self->drag_page_switch_repeat_timeout_id)
    return;

  self->drag_page_switch_target = shell_drag_event_get_target_actor (event);
  self->drag_page_switch_initial_timeout_id =
    g_timeout_add_once (DRAG_PAGE_SWITCH_INITIAL_TIMEOUT, on_drag_page_switch_initial, self);
  g_source_set_name_by_id (self->drag_page_switch_initial_timeout_id, "[nitronic-shell] app grid drag page switch");
}

static ShellDragMotionResult
on_dnd_drag_motion (ShellDnd         *dnd,
                    ShellDragEvent   *event,
                    ShellBaseAppView *self)
{
  return SHELL_BASE_APP_VIEW_GET_CLASS (self)->drag_motion (self, event);
}

static ShellDragDropResult
on_dnd_drag_drop (ShellDnd         *dnd,
                  ShellDropEvent   *event,
                  ShellBaseAppView *self)
{
  /* accept_drop does not receive the target actor, so store it here */
  g_set_weak_pointer (&self->drop_target, shell_drop_event_get_target_actor (event));
  return SHELL_DRAG_DROP_RESULT_CONTINUE;
}

static void
disconnect_dnd_monitor (ShellBaseAppView *self)
{
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());
  g_clear_signal_handler (&self->drag_drop_id, shell_dnd_get_default ());
}

static void
shell_base_app_view_real_drag_begin (ShellBaseAppView *self,
                                     GObject          *source)
{
  if (!self->drag_motion_id)
    {
      self->drag_motion_id = g_signal_connect (shell_dnd_get_default (), "drag-motion",
                                               G_CALLBACK (on_dnd_drag_motion), self);
      self->drag_drop_id = g_signal_connect (shell_dnd_get_default (), "drag-drop",
                                             G_CALLBACK (on_dnd_drag_drop), self);
    }
  grid_layout_show_page_indicators (self->app_grid_layout);
}

static ShellDragMotionResult
shell_base_app_view_real_drag_motion (ShellBaseAppView *self,
                                      ShellDragEvent   *event)
{
  GObject *source = shell_drag_event_get_source (event);

  if (!SHELL_IS_APP_VIEW_ITEM (source))
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  /* Two ways of switching pages during DND:
   * 1) When "bumping" the cursor against the monitor edge, we switch
   *    page immediately.
   * 2) When hovering over the next-page indicator for a certain time,
   *    we also switch page. */
  if (!drag_maybe_switch_page_immediately (self, event))
    {
      ClutterActor *target = shell_drag_event_get_target_actor (event);

      if (target == self->prev_page_indicator || target == self->next_page_indicator)
        maybe_setup_drag_page_switch_initial_timeout (self, event);
      else
        reset_drag_page_switch (self);
    }

  SHELL_BASE_APP_VIEW_GET_CLASS (self)->maybe_move_item (self, event);

  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
shell_base_app_view_real_drag_end (ShellBaseAppView *self)
{
  disconnect_dnd_monitor (self);
  reset_drag_page_switch (self);
  grid_layout_hide_page_indicators (self->app_grid_layout);
}

static void
shell_base_app_view_real_drag_cancelled (ShellBaseAppView *self,
                                         GObject          *source)
{
  /* At this point, the positions aren't stored yet, thus redisplaying
   * moves all items to their original positions */
  view_redisplay (self);
  grid_layout_hide_page_indicators (self->app_grid_layout);
}

static void
on_overview_item_drag_begin (ShellOverview    *overview,
                             GObject          *source,
                             ShellBaseAppView *self)
{
  SHELL_BASE_APP_VIEW_GET_CLASS (self)->drag_begin (self, source);
}

static void
on_overview_item_drag_end (ShellOverview    *overview,
                           GObject          *source,
                           ShellBaseAppView *self)
{
  SHELL_BASE_APP_VIEW_GET_CLASS (self)->drag_end (self);
}

static void
on_overview_item_drag_cancelled (ShellOverview    *overview,
                                 GObject          *source,
                                 ShellBaseAppView *self)
{
  SHELL_BASE_APP_VIEW_GET_CLASS (self)->drag_cancelled (self, source);
}

static void
connect_dnd (ShellBaseAppView *self)
{
  if (self->drag_begin_id)
    return;

  self->drag_begin_id = g_signal_connect (shell_overview_get_default (), "item-drag-begin",
                                          G_CALLBACK (on_overview_item_drag_begin), self);
  self->drag_end_id = g_signal_connect (shell_overview_get_default (), "item-drag-end",
                                        G_CALLBACK (on_overview_item_drag_end), self);
  self->drag_cancelled_id = g_signal_connect (shell_overview_get_default (), "item-drag-cancelled",
                                              G_CALLBACK (on_overview_item_drag_cancelled), self);
}

static void
disconnect_dnd (ShellBaseAppView *self)
{
  g_clear_signal_handler (&self->drag_begin_id, shell_overview_get_default ());
  g_clear_signal_handler (&self->drag_end_id, shell_overview_get_default ());
  g_clear_signal_handler (&self->drag_cancelled_id, shell_overview_get_default ());
  disconnect_dnd_monitor (self);
}

static gboolean
can_accept (GObject *source)
{
  return SHELL_IS_APP_VIEW_ITEM (source);
}

static ShellDragMotionResult
view_handle_drag_over (ShellDropTarget *target,
                       GObject         *source,
                       ClutterActor    *actor,
                       float            x,
                       float            y,
                       guint32          time)
{
  return can_accept (source) ? SHELL_DRAG_MOTION_RESULT_MOVE_DROP : SHELL_DRAG_MOTION_RESULT_NO_DROP;
}

static gboolean
shell_base_app_view_real_accept_drop (ShellBaseAppView *self,
                                      GObject          *source)
{
  ClutterActor *drop_target = self->drop_target;

  g_clear_weak_pointer (&self->drop_target);

  if (!can_accept (source))
    return FALSE;

  if (drop_target && (drop_target == self->prev_page_indicator ||
                      drop_target == self->next_page_indicator))
    {
      int increment = drop_target == self->prev_page_indicator ? -1 : 1;
      int n_pages = shell_icon_grid_get_n_pages (self->grid);
      int page = MIN (shell_icon_grid_get_current_page (self->grid) + increment, n_pages);
      int position = page < n_pages ? -1 : 0;

      int moved_to;

      view_move_item (self, CLUTTER_ACTOR (source), page, position);
      /* Could be the next page, if the requested one was full; none if the
       * source isn't in this grid */
      moved_to = shell_icon_grid_get_item_page (self->grid, CLUTTER_ACTOR (source));
      if (moved_to >= 0)
        view_go_to_page (self, moved_to, TRUE);
    }
  else if (self->delayed_move)
    {
      /* Dropped before the icon was moved */
      view_move_item (self, CLUTTER_ACTOR (source), self->delayed_move->page,
                      self->delayed_move->position);
      remove_delayed_move (self);
    }

  return TRUE;
}

static gboolean
view_accept_drop (ShellDropTarget *target,
                  GObject         *source,
                  ClutterActor    *actor,
                  float            x,
                  float            y,
                  guint32          time)
{
  ShellBaseAppView *self = SHELL_BASE_APP_VIEW (target);

  return SHELL_BASE_APP_VIEW_GET_CLASS (self)->accept_drop (self, source);
}

static void
shell_base_app_view_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = view_handle_drag_over;
  iface->accept_drop = view_accept_drop;
}

static void
view_add_item (ShellBaseAppView *self,
               ShellAppViewItem *item,
               int               page,
               int               position)
{
  g_hash_table_insert (self->items, g_strdup (shell_app_view_item_get_id (item)),
                       g_object_ref (item));
  shell_icon_grid_add_item (self->grid, CLUTTER_ACTOR (item), page, position);
  g_ptr_array_insert (self->ordered_items, get_linear_position (self, CLUTTER_ACTOR (item)), item);
}

static void
view_remove_item (ShellBaseAppView *self,
                  ShellAppViewItem *item)
{
  g_autoptr (ShellAppViewItem) ref = g_object_ref (item);

  g_ptr_array_remove (self->ordered_items, item);
  g_hash_table_remove (self->items, shell_app_view_item_get_id (item));
  if (clutter_actor_get_parent (CLUTTER_ACTOR (item)) == CLUTTER_ACTOR (self->grid))
    shell_icon_grid_remove_item (self->grid, CLUTTER_ACTOR (item));
}

static void
shell_base_app_view_real_get_item_position (ShellBaseAppView *self,
                                            ShellAppViewItem *item,
                                            int              *page,
                                            int              *position)
{
  int items_per_page = shell_icon_grid_get_items_per_page (self->grid);
  guint index;
  int icon_index;

  if (g_ptr_array_find (self->ordered_items, item, &index))
    icon_index = index;
  else
    icon_index = (int) self->ordered_items->len - 1;

  *page = icon_index / items_per_page;
  *position = icon_index % items_per_page;
}

static int
shell_base_app_view_real_compare_items (ShellBaseAppView *self,
                                        ShellAppViewItem *a,
                                        ShellAppViewItem *b)
{
  return g_utf8_collate (shell_app_view_item_get_name (a), shell_app_view_item_get_name (b));
}

static int
compare_items_func (gconstpointer a,
                    gconstpointer b,
                    gpointer      data)
{
  ShellBaseAppView *self = data;

  return SHELL_BASE_APP_VIEW_GET_CLASS (self)->compare_items (self,
                                                              *(ShellAppViewItem **) a,
                                                              *(ShellAppViewItem **) b);
}

static void
shell_base_app_view_real_redisplay (ShellBaseAppView *self)
{
  g_autoptr (GPtrArray) old_apps = g_ptr_array_copy (self->ordered_items,
                                                     (GCopyFunc) g_object_ref, NULL);
  g_autoptr (GPtrArray) new_apps = SHELL_BASE_APP_VIEW_GET_CLASS (self)->load_apps (self);
  g_autoptr (GHashTable) new_ids = g_hash_table_new (g_str_hash, g_str_equal);
  g_autoptr (GHashTable) added = g_hash_table_new (NULL, NULL);

  g_ptr_array_set_free_func (old_apps, g_object_unref);
  g_ptr_array_sort_with_data (new_apps, compare_items_func, self);

  for (guint i = 0; i < new_apps->len; i++)
    {
      const char *id = shell_app_view_item_get_id (new_apps->pdata[i]);

      g_hash_table_add (new_ids, (char *) id);
      if (g_hash_table_lookup (self->items, id) != new_apps->pdata[i])
        g_hash_table_add (added, new_apps->pdata[i]);
    }

  /* Remove old app icons */
  for (guint i = 0; i < old_apps->len; i++)
    {
      ShellAppViewItem *icon = old_apps->pdata[i];

      if (g_hash_table_contains (new_ids, shell_app_view_item_get_id (icon)))
        continue;
      view_remove_item (self, icon);
      clutter_actor_destroy (CLUTTER_ACTOR (icon));
    }

  /* Add new app icons, or move existing ones */
  for (guint i = 0; i < new_apps->len; i++)
    {
      ShellAppViewItem *icon = new_apps->pdata[i];
      int page, position;

      SHELL_BASE_APP_VIEW_GET_CLASS (self)->get_item_position (self, icon, &page, &position);
      if (g_hash_table_contains (added, icon))
        {
          /* If there's two pages, newly installed apps should not appear on page 0 */
          if (page == -1 && position == -1 && shell_icon_grid_get_n_pages (self->grid) > 1)
            view_add_item (self, icon, 1, -1);
          else
            view_add_item (self, icon, page, position);
        }
      else if (page != -1 && position != -1)
        {
          view_move_item (self, CLUTTER_ACTOR (icon), page, position);
        }
      /* Otherwise the app is part of a folder */
    }

  g_signal_emit (self, view_signals[VIEW_LOADED], 0);
}

static void
shell_base_app_view_real_go_to_page (ShellBaseAppView *self,
                                     int               page,
                                     gboolean          animate)
{
  page = CLAMP (page, 0, MAX (shell_icon_grid_get_n_pages (self->grid) - 1, 0));

  if (shell_icon_grid_get_current_page (self->grid) == page)
    return;

  grid_layout_go_to_page (self->app_grid_layout, page, animate);
  shell_icon_grid_go_to_page (self->grid, page, animate);
}

static void
on_grid_pages_changed (ShellIconGrid    *grid,
                       ShellBaseAppView *self)
{
  int current = shell_icon_grid_get_current_page (grid);

  view_go_to_page (self, current, TRUE);
  shell_page_indicators_set_n_pages (self->page_indicators, shell_icon_grid_get_n_pages (grid));
  shell_page_indicators_set_current_position (self->page_indicators,
                                              shell_icon_grid_get_current_page (grid));
}

static void
on_adjustment_value (StAdjustment     *adjustment,
                     GParamSpec       *pspec,
                     ShellBaseAppView *self)
{
  double page_size = st_adjustment_get_page_size (adjustment);

  if (page_size > 0)
    shell_page_indicators_set_current_position (self->page_indicators,
                                                st_adjustment_get_value (adjustment) / page_size);
}

static void
on_page_activated (ShellPageIndicators *indicators,
                   int                  page,
                   ShellBaseAppView    *self)
{
  view_go_to_page (self, page, TRUE);
}

static void
on_next_page_clicked (ShellBaseAppView *self)
{
  view_go_to_page (self, shell_icon_grid_get_current_page (self->grid) + 1, TRUE);
}

static void
on_prev_page_clicked (ShellBaseAppView *self)
{
  view_go_to_page (self, shell_icon_grid_get_current_page (self->grid) - 1, TRUE);
}

static ClutterActor *
make_navigation_hint (const char *style_class)
{
  return g_object_new (ST_TYPE_WIDGET,
                       "style-class", style_class,
                       "opacity", 0,
                       "visible", FALSE,
                       "reactive", FALSE,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       "x-align", CLUTTER_ACTOR_ALIGN_FILL,
                       "y-align", CLUTTER_ACTOR_ALIGN_FILL,
                       NULL);
}

static ClutterAction *
make_scroll_controller (ShellBaseAppView *self)
{
  ClutterAction *controller =
    clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_DISCRETE |
                                   CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_VERTICAL);

  g_signal_connect_object (controller, "scroll", G_CALLBACK (on_scroll), self, 0);
  return controller;
}

static void
shell_base_app_view_constructed (GObject *object)
{
  ShellBaseAppView *self = SHELL_BASE_APP_VIEW (object);
  gboolean rtl;
  ClutterActor *scroll_container;
  StAdjustment *hadjustment;

  G_OBJECT_CLASS (shell_base_app_view_parent_class)->constructed (object);

  self->grid = SHELL_BASE_APP_VIEW_GET_CLASS (self)->create_grid (self);
  shell_dnd_set_delegate (CLUTTER_ACTOR (self->grid), G_OBJECT (self));
  /* Standard hack for ClutterBinLayout */
  clutter_actor_set_x_expand (CLUTTER_ACTOR (self->grid), TRUE);
  g_signal_connect_object (self->grid, "pages-changed", G_CALLBACK (on_grid_pages_changed), self, 0);

  /* Scroll view */
  self->scroll_view = g_object_new (ST_TYPE_SCROLL_VIEW,
                                    "style-class", "apps-scroll-view",
                                    "clip-to-allocation", TRUE,
                                    "x-expand", TRUE,
                                    "y-expand", TRUE,
                                    "reactive", TRUE,
                                    "enable-mouse-scrolling", FALSE,
                                    "enable-touch-scrolling", FALSE,
                                    "hscrollbar-policy", ST_POLICY_EXTERNAL,
                                    "vscrollbar-policy", ST_POLICY_NEVER,
                                    "child", self->grid,
                                    NULL);
  self->can_scroll = TRUE;
  clutter_actor_add_action (self->scroll_view, make_scroll_controller (self));

  hadjustment = st_scroll_view_get_hadjustment (ST_SCROLL_VIEW (self->scroll_view));
  self->adjustment = g_object_ref (hadjustment);
  g_signal_connect_object (self->adjustment, "notify::value",
                           G_CALLBACK (on_adjustment_value), self, 0);

  /* Page indicators */
  self->page_indicators = shell_page_indicators_new (CLUTTER_ORIENTATION_HORIZONTAL);
  clutter_actor_set_y_expand (CLUTTER_ACTOR (self->page_indicators), FALSE);
  g_signal_connect_object (self->page_indicators, "page-activated",
                           G_CALLBACK (on_page_activated), self, 0);
  clutter_actor_add_action (CLUTTER_ACTOR (self->page_indicators), make_scroll_controller (self));

  /* Navigation indicators */
  self->next_page_indicator = make_navigation_hint ("page-navigation-hint next");
  self->prev_page_indicator = make_navigation_hint ("page-navigation-hint previous");

  /* Next/prev page arrows */
  rtl = shell_util_is_rtl (CLUTTER_ACTOR (self));
  self->next_page_arrow = g_object_new (ST_TYPE_BUTTON,
                                        "style-class", "page-navigation-arrow",
                                        "icon-name", rtl ? "carousel-arrow-previous-symbolic"
                                                         : "carousel-arrow-next-symbolic",
                                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                        NULL);
  g_signal_connect_object (self->next_page_arrow, "clicked",
                           G_CALLBACK (on_next_page_clicked), self, G_CONNECT_SWAPPED);

  self->prev_page_arrow = g_object_new (ST_TYPE_BUTTON,
                                        "style-class", "page-navigation-arrow",
                                        "icon-name", rtl ? "carousel-arrow-next-symbolic"
                                                         : "carousel-arrow-previous-symbolic",
                                        "opacity", 0,
                                        "visible", FALSE,
                                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                        NULL);
  g_signal_connect_object (self->prev_page_arrow, "clicked",
                           G_CALLBACK (on_prev_page_clicked), self, G_CONNECT_SWAPPED);

  scroll_container = g_object_new (ST_TYPE_WIDGET,
                                   "clip-to-allocation", TRUE,
                                   "y-expand", TRUE,
                                   NULL);
  clutter_actor_add_child (scroll_container, self->scroll_view);
  clutter_actor_add_child (scroll_container, self->prev_page_indicator);
  clutter_actor_add_child (scroll_container, self->next_page_indicator);
  clutter_actor_add_child (scroll_container, self->next_page_arrow);
  clutter_actor_add_child (scroll_container, self->prev_page_arrow);
  self->app_grid_layout = shell_app_view_grid_layout_new (self->grid,
                                                          self->scroll_view,
                                                          self->next_page_indicator,
                                                          self->next_page_arrow,
                                                          self->prev_page_indicator,
                                                          self->prev_page_arrow);
  clutter_actor_set_layout_manager (scroll_container, CLUTTER_LAYOUT_MANAGER (self->app_grid_layout));
  shell_dnd_set_delegate (scroll_container, G_OBJECT (self));

  self->box = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            "x-expand", TRUE,
                            "y-expand", TRUE,
                            NULL);
  clutter_actor_add_child (self->box, scroll_container);
  clutter_actor_add_child (self->box, CLUTTER_ACTOR (self->page_indicators));

  /* Swipe */
  self->swipe_tracker = shell_swipe_tracker_new (self->scroll_view,
                                                 CLUTTER_ORIENTATION_HORIZONTAL,
                                                 SHELL_ACTION_MODE_ALL,
                                                 TRUE, TRUE, CLUTTER_PHASE_BUBBLE,
                                                 "AppDisplay swipe tracker");
  shell_swipe_tracker_set_orientation (self->swipe_tracker, CLUTTER_ORIENTATION_HORIZONTAL);
  g_signal_connect_object (self->swipe_tracker, "begin", G_CALLBACK (on_swipe_begin), self, 0);
  g_signal_connect_object (self->swipe_tracker, "update", G_CALLBACK (on_swipe_update), self, 0);
  g_signal_connect_object (self->swipe_tracker, "end", G_CALLBACK (on_swipe_end), self, 0);

  self->orientation = CLUTTER_ORIENTATION_HORIZONTAL;

  self->last_overshoot_coord = -1;
}

static void
shell_base_app_view_map (ClutterActor *actor)
{
  ShellBaseAppView *self = SHELL_BASE_APP_VIEW (actor);

  if (self->swipe_tracker)
    shell_swipe_tracker_set_enabled (self->swipe_tracker, TRUE);
  connect_dnd (self);

  CLUTTER_ACTOR_CLASS (shell_base_app_view_parent_class)->map (actor);
}

static void
shell_base_app_view_unmap (ClutterActor *actor)
{
  ShellBaseAppView *self = SHELL_BASE_APP_VIEW (actor);

  if (self->swipe_tracker)
    shell_swipe_tracker_set_enabled (self->swipe_tracker, FALSE);
  disconnect_dnd (self);

  CLUTTER_ACTOR_CLASS (shell_base_app_view_parent_class)->unmap (actor);
}

static void
shell_base_app_view_destroy (ClutterActor *actor)
{
  ShellBaseAppView *self = SHELL_BASE_APP_VIEW (actor);

  if (self->swipe_tracker)
    {
      shell_swipe_tracker_destroy (self->swipe_tracker);
      g_clear_object (&self->swipe_tracker);
    }

  remove_delayed_move (self);
  reset_drag_page_switch (self);
  disconnect_dnd (self);
  g_clear_handle_id (&self->scroll_timeout_id, g_source_remove);
  g_clear_signal_handler (&self->view_loaded_select_id, self);
  g_clear_weak_pointer (&self->drop_target);

  if (self->items)
    g_hash_table_remove_all (self->items);
  if (self->ordered_items)
    g_ptr_array_set_size (self->ordered_items, 0);

  CLUTTER_ACTOR_CLASS (shell_base_app_view_parent_class)->destroy (actor);
}

static void
shell_base_app_view_finalize (GObject *object)
{
  ShellBaseAppView *self = SHELL_BASE_APP_VIEW (object);

  g_clear_object (&self->adjustment);
  g_clear_pointer (&self->items, g_hash_table_unref);
  g_clear_pointer (&self->ordered_items, g_ptr_array_unref);
  g_free (self->pending_select_id);

  G_OBJECT_CLASS (shell_base_app_view_parent_class)->finalize (object);
}

static ShellIconGrid *
shell_base_app_view_real_create_grid (ShellBaseAppView *self)
{
  return shell_icon_grid_new (TRUE, 6, 4, CLUTTER_ACTOR_ALIGN_FILL, CLUTTER_ACTOR_ALIGN_FILL);
}

static void
shell_base_app_view_class_init (ShellBaseAppViewClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->constructed = shell_base_app_view_constructed;
  object_class->finalize = shell_base_app_view_finalize;

  actor_class->map = shell_base_app_view_map;
  actor_class->unmap = shell_base_app_view_unmap;
  actor_class->destroy = shell_base_app_view_destroy;

  klass->create_grid = shell_base_app_view_real_create_grid;
  klass->compare_items = shell_base_app_view_real_compare_items;
  klass->get_item_position = shell_base_app_view_real_get_item_position;
  klass->redisplay = shell_base_app_view_real_redisplay;
  klass->go_to_page = shell_base_app_view_real_go_to_page;
  klass->on_scroll = shell_base_app_view_real_on_scroll;
  klass->maybe_move_item = shell_base_app_view_real_maybe_move_item;
  klass->drag_begin = shell_base_app_view_real_drag_begin;
  klass->drag_motion = shell_base_app_view_real_drag_motion;
  klass->drag_end = shell_base_app_view_real_drag_end;
  klass->drag_cancelled = shell_base_app_view_real_drag_cancelled;
  klass->accept_drop = shell_base_app_view_real_accept_drop;

  view_signals[VIEW_LOADED] =
    g_signal_new ("view-loaded", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_base_app_view_init (ShellBaseAppView *self)
{
  self->items = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->ordered_items = g_ptr_array_new ();
}

static GPtrArray *
view_get_all_items (ShellBaseAppView *self)
{
  return self->ordered_items;
}

static void
select_app_internal (ShellBaseAppView *self,
                     const char       *id)
{
  ShellAppViewItem *item = g_hash_table_lookup (self->items, id);

  if (item)
    st_widget_navigate_focus (ST_WIDGET (item), NULL, ST_DIR_TAB_FORWARD, FALSE);
  else
    g_message ("App grid: no such app %s", id);
}

static void
on_item_mapped_select (ClutterActor     *item,
                       GParamSpec       *pspec,
                       ShellBaseAppView *self)
{
  if (!clutter_actor_is_mapped (item))
    return;

  g_signal_handlers_disconnect_by_func (item, on_item_mapped_select, self);
  select_app_internal (self, shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (item)));
}

static void view_select_app (ShellBaseAppView *self,
                             const char       *id);

static void
on_view_loaded_select (ShellBaseAppView *self)
{
  g_autofree char *id = g_steal_pointer (&self->pending_select_id);

  g_clear_signal_handler (&self->view_loaded_select_id, self);
  if (id)
    view_select_app (self, id);
}

static void
view_select_app (ShellBaseAppView *self,
                 const char       *id)
{
  ShellAppViewItem *item = g_hash_table_lookup (self->items, id);

  if (item)
    {
      if (clutter_actor_is_mapped (CLUTTER_ACTOR (item)))
        select_app_internal (self, id);
      else
        /* Need to wait until the view is mapped */
        g_signal_connect_object (item, "notify::mapped",
                                 G_CALLBACK (on_item_mapped_select), self, 0);
    }
  else
    {
      /* Need to wait until the view is built */
      g_free (self->pending_select_id);
      self->pending_select_id = g_strdup (id);
      if (!self->view_loaded_select_id)
        self->view_loaded_select_id = g_signal_connect (self, "view-loaded",
                                                        G_CALLBACK (on_view_loaded_select), NULL);
    }
}

/* ShellFolderView */

struct _ShellFolderView
{
  ShellBaseAppView parent_instance;

  GSettings *folder;
  char *id;
  ShellAppDisplay *parent_view;   /* weak */
  GPtrArray *apps;                /* ShellApp (ref) */
  ShellApp *tile_apps[4];         /* (ref) the apps the folder's tile shows */
  gboolean deleting_folder;
};

typedef ShellBaseAppViewClass ShellFolderViewClass;

G_DEFINE_TYPE (ShellFolderView, shell_folder_view, SHELL_TYPE_BASE_APP_VIEW)

static ShellIconGrid *
shell_folder_view_create_grid (ShellBaseAppView *view)
{
  static const ShellIconGridMode mode = { 3, 3 };
  ShellIconGrid *grid = shell_icon_grid_new (FALSE, 3, 3,
                                             CLUTTER_ACTOR_ALIGN_CENTER,
                                             CLUTTER_ACTOR_ALIGN_CENTER);

  shell_icon_grid_set_grid_modes (grid, &mode, 1);
  return grid;
}

static int
folder_app_index (ShellFolderView  *self,
                  ShellAppViewItem *item)
{
  guint index;

  if (!SHELL_IS_APP_ICON (item) ||
      !g_ptr_array_find (self->apps, shell_app_icon_get_app (SHELL_APP_ICON (item)), &index))
    return -1;
  return index;
}

static void
shell_folder_view_get_item_position (ShellBaseAppView *view,
                                     ShellAppViewItem *item,
                                     int              *page,
                                     int              *position)
{
  ShellFolderView *self = SHELL_FOLDER_VIEW (view);
  int index = folder_app_index (self, item);
  int items_per_page = shell_icon_grid_get_items_per_page (view->grid);

  if (index == -1)
    {
      *page = *position = -1;
      return;
    }

  *page = index / items_per_page;
  *position = index % items_per_page;
}

static int
shell_folder_view_compare_items (ShellBaseAppView *view,
                                 ShellAppViewItem *a,
                                 ShellAppViewItem *b)
{
  ShellFolderView *self = SHELL_FOLDER_VIEW (view);
  int a_position = folder_app_index (self, a);
  int b_position = folder_app_index (self, b);

  if (a_position == -1 && b_position == -1)
    return g_utf8_collate (shell_app_view_item_get_name (a), shell_app_view_item_get_name (b));
  if (a_position == -1)
    return 1;
  if (b_position == -1)
    return -1;
  return a_position - b_position;
}

static void
folder_add_app_id (ShellFolderView *self,
                   const char      *app_id,
                   char           **excluded)
{
  ShellApp *app;
  GDesktopAppInfo *info;

  if (g_strv_contains ((const char * const *) excluded, app_id))
    return;
  if (shell_app_favorites_is_favorite (shell_app_favorites_get_default (), app_id))
    return;

  app = shell_app_system_lookup_app (shell_app_system_get_default (), app_id);
  if (!app)
    return;

  info = shell_app_get_app_info (app);
  if (!info || !shell_parental_controls_should_show_app (shell_parental_controls_get_default (),
                                                         G_APP_INFO (info)))
    return;

  if (g_ptr_array_find (self->apps, app, NULL))
    return;

  g_ptr_array_add (self->apps, g_object_ref (app));
}

static gboolean
lists_intersect (char **a,
                 char **b)
{
  for (int i = 0; a[i]; i++)
    {
      if (g_strv_contains ((const char * const *) b, a[i]))
        return TRUE;
    }
  return FALSE;
}

static GPtrArray *
shell_folder_view_load_apps (ShellBaseAppView *view)
{
  ShellFolderView *self = SHELL_FOLDER_VIEW (view);
  g_auto (GStrv) excluded = g_settings_get_strv (self->folder, "excluded-apps");
  g_auto (GStrv) folder_apps = g_settings_get_strv (self->folder, "apps");
  g_auto (GStrv) folder_categories = g_settings_get_strv (self->folder, "categories");
  GPtrArray *items = g_ptr_array_new_with_free_func (g_object_unref);

  g_ptr_array_set_size (self->apps, 0);

  for (int i = 0; folder_apps[i]; i++)
    folder_add_app_id (self, folder_apps[i], excluded);

  if (self->parent_view && folder_categories[0])
    {
      GPtrArray *infos = shell_app_display_get_app_infos (self->parent_view);

      for (guint i = 0; infos && i < infos->len; i++)
        {
          GDesktopAppInfo *info = infos->pdata[i];
          g_auto (GStrv) categories = get_categories (info);

          if (!lists_intersect (folder_categories, categories))
            continue;
          folder_add_app_id (self, g_app_info_get_id (G_APP_INFO (info)), excluded);
        }
    }

  for (guint i = 0; i < self->apps->len; i++)
    {
      ShellApp *app = self->apps->pdata[i];
      ShellAppViewItem *icon = g_hash_table_lookup (view->items, shell_app_get_id (app));

      if (icon)
        g_ptr_array_add (items, g_object_ref (icon));
      else
        g_ptr_array_add (items, g_object_ref_sink (shell_app_icon_new (app, TRUE, TRUE)));
    }

  return items;
}

static gboolean
shell_folder_view_accept_drop (ShellBaseAppView *view,
                               GObject          *source)
{
  ShellFolderView *self = SHELL_FOLDER_VIEW (view);
  g_autoptr (GPtrArray) ids = NULL;

  if (!SHELL_BASE_APP_VIEW_CLASS (shell_folder_view_parent_class)->accept_drop (view, source))
    return FALSE;

  ids = g_ptr_array_new ();
  for (guint i = 0; i < view->ordered_items->len; i++)
    g_ptr_array_add (ids, (gpointer) shell_app_view_item_get_id (view->ordered_items->pdata[i]));
  g_ptr_array_add (ids, NULL);
  g_settings_set_strv (self->folder, "apps", (const char * const *) ids->pdata);

  return TRUE;
}

static void
shell_folder_view_finalize (GObject *object)
{
  ShellFolderView *self = SHELL_FOLDER_VIEW (object);

  g_clear_object (&self->folder);
  g_free (self->id);
  g_clear_pointer (&self->apps, g_ptr_array_unref);
  for (int i = 0; i < 4; i++)
    g_clear_object (&self->tile_apps[i]);
  g_clear_weak_pointer (&self->parent_view);

  G_OBJECT_CLASS (shell_folder_view_parent_class)->finalize (object);
}

static void
shell_folder_view_class_init (ShellFolderViewClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_folder_view_finalize;

  klass->create_grid = shell_folder_view_create_grid;
  klass->get_item_position = shell_folder_view_get_item_position;
  klass->compare_items = shell_folder_view_compare_items;
  klass->load_apps = shell_folder_view_load_apps;
  klass->accept_drop = shell_folder_view_accept_drop;
}

static void
shell_folder_view_init (ShellFolderView *self)
{
  self->apps = g_ptr_array_new_with_free_func (g_object_unref);
}

static ShellFolderView *
shell_folder_view_new (GSettings       *folder,
                       const char      *id,
                       ShellAppDisplay *parent_view)
{
  ShellFolderView *self = g_object_new (SHELL_TYPE_FOLDER_VIEW,
                                        "layout-manager", clutter_bin_layout_new (),
                                        "x-expand", TRUE,
                                        "y-expand", TRUE,
                                        NULL);
  ShellBaseAppView *view = SHELL_BASE_APP_VIEW (self);

  self->folder = g_object_ref (folder);
  self->id = g_strdup (id);
  g_set_weak_pointer (&self->parent_view, parent_view);

  /* If it doesn't expand, the parent doesn't take into account its
   * preferred width when allocating the second time it allocates, so we
   * apply the "standard hack for ClutterBinLayout" */
  clutter_actor_set_x_expand (CLUTTER_ACTOR (view->grid), TRUE);

  clutter_actor_add_child (CLUTTER_ACTOR (self), view->box);

  view_redisplay (view);
  return self;
}

/* The app the folder's tile shows in its slot @i: the view's first four */
static ShellApp *
shell_folder_view_tile_app (ShellFolderView *self,
                            int              i)
{
  GPtrArray *items = SHELL_BASE_APP_VIEW (self)->ordered_items;

  if (i < (int) items->len && SHELL_IS_APP_ICON (items->pdata[i]))
    return shell_app_icon_get_app (items->pdata[i]);
  return NULL;
}

/* Whether the tile no longer shows the view's first four apps, after a
 * redisplay or a reorder inside the folder's dialog */
static gboolean
shell_folder_view_tile_is_stale (ShellFolderView *self)
{
  for (int i = 0; i < 4; i++)
    if (self->tile_apps[i] != shell_folder_view_tile_app (self, i))
      return TRUE;
  return FALSE;
}

static ClutterActor *
shell_folder_view_create_folder_icon (ShellFolderView *self,
                                      int              size)
{
  ClutterLayoutManager *layout = g_object_new (CLUTTER_TYPE_GRID_LAYOUT,
                                               "row-homogeneous", TRUE,
                                               "column-homogeneous", TRUE,
                                               NULL);
  g_autofree char *style = g_strdup_printf ("width: %dpx; height: %dpx;", size, size);
  int sub_size = (int) floor (FOLDER_SUBICON_FRACTION * size);
  g_autofree char *sub_style = g_strdup_printf ("width: %dpx; height: %dpx;", sub_size, sub_size);
  ClutterActor *icon;
  gboolean rtl;

  icon = g_object_new (ST_TYPE_WIDGET,
                       "layout-manager", layout,
                       "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       "style", style,
                       NULL);
  rtl = shell_util_is_rtl (icon);

  for (int i = 0; i < 4; i++)
    {
      ClutterActor *bin = g_object_new (ST_TYPE_BIN, "style", sub_style, NULL);
      ShellApp *app = shell_folder_view_tile_app (self, i);

      g_set_object (&self->tile_apps[i], app);
      if (app)
        st_bin_set_child (ST_BIN (bin), shell_app_create_icon_texture (app, sub_size));
      clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (layout), bin,
                                  rtl ? (i + 1) % 2 : i % 2, i / 2, 1, 1);
    }

  return icon;
}

static void
shell_folder_view_add_app (ShellFolderView *self,
                           ShellApp        *app)
{
  const char *app_id = shell_app_get_id (app);
  g_auto (GStrv) folder_apps = g_settings_get_strv (self->folder, "apps");
  g_auto (GStrv) excluded = g_settings_get_strv (self->folder, "excluded-apps");
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
  g_auto (GStrv) new_apps = NULL;

  g_strv_builder_addv (builder, (const char **) folder_apps);
  g_strv_builder_add (builder, app_id);
  new_apps = g_strv_builder_end (builder);
  g_settings_set_strv (self->folder, "apps", (const char * const *) new_apps);

  /* Also remove from 'excluded-apps' if the app id is listed there. This
   * is only possible on categories-based folders. */
  if (g_strv_contains ((const char * const *) excluded, app_id))
    {
      g_autoptr (GStrvBuilder) excluded_builder = g_strv_builder_new ();
      g_auto (GStrv) new_excluded = NULL;

      for (int i = 0; excluded[i]; i++)
        {
          if (!g_str_equal (excluded[i], app_id))
            g_strv_builder_add (excluded_builder, excluded[i]);
        }
      new_excluded = g_strv_builder_end (excluded_builder);
      g_settings_set_strv (self->folder, "excluded-apps", (const char * const *) new_excluded);
    }
}

static void
shell_folder_view_remove_app (ShellFolderView *self,
                              ShellApp        *app)
{
  const char *app_id = shell_app_get_id (app);
  g_auto (GStrv) folder_apps = g_settings_get_strv (self->folder, "apps");
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
  g_auto (GStrv) new_apps = NULL;
  gboolean removed = FALSE;

  for (int i = 0; folder_apps[i]; i++)
    {
      if (!removed && g_str_equal (folder_apps[i], app_id))
        removed = TRUE;
      else
        g_strv_builder_add (builder, folder_apps[i]);
    }
  new_apps = g_strv_builder_end (builder);

  /* Remove the folder if this is the last app icon; otherwise, just
   * remove the icon */
  if (!new_apps[0])
    {
      g_autoptr (GSettingsSchema) schema = NULL;
      g_autoptr (GSettings) settings = NULL;
      g_auto (GStrv) keys = NULL;
      g_auto (GStrv) folders = NULL;
      g_autoptr (GStrvBuilder) folders_builder = g_strv_builder_new ();
      g_auto (GStrv) new_folders = NULL;

      self->deleting_folder = TRUE;

      /* Resetting all keys deletes the relocatable schema */
      g_object_get (self->folder, "settings-schema", &schema, NULL);
      keys = g_settings_schema_list_keys (schema);
      for (int i = 0; keys[i]; i++)
        g_settings_reset (self->folder, keys[i]);

      settings = g_settings_new (APP_FOLDERS_SCHEMA);
      folders = g_settings_get_strv (settings, "folder-children");
      for (int i = 0; folders[i]; i++)
        {
          if (!g_str_equal (folders[i], self->id))
            g_strv_builder_add (folders_builder, folders[i]);
        }
      new_folders = g_strv_builder_end (folders_builder);
      g_settings_set_strv (settings, "folder-children", (const char * const *) new_folders);

      self->deleting_folder = FALSE;
    }
  else
    {
      g_auto (GStrv) categories = g_settings_get_strv (self->folder, "categories");

      /* If this is a categories-based folder, also add it to the list of
       * excluded apps */
      if (categories[0])
        {
          g_auto (GStrv) excluded = g_settings_get_strv (self->folder, "excluded-apps");
          g_autoptr (GStrvBuilder) excluded_builder = g_strv_builder_new ();
          g_auto (GStrv) new_excluded = NULL;

          g_strv_builder_addv (excluded_builder, (const char **) excluded);
          g_strv_builder_add (excluded_builder, app_id);
          new_excluded = g_strv_builder_end (excluded_builder);
          g_settings_set_strv (self->folder, "excluded-apps", (const char * const *) new_excluded);
        }

      g_settings_set_strv (self->folder, "apps", (const char * const *) new_apps);
    }
}

/* ShellFolderIcon */

struct _ShellFolderIcon
{
  ShellAppViewItem parent_instance;

  GSettings *folder;
  ShellAppDisplay *parent_view;   /* weak */
  ShellFolderView *view;
  ShellAppFolderDialog *dialog;
};

typedef ShellAppViewItemClass ShellFolderIconClass;

enum
{
  APPS_CHANGED,
  N_FOLDER_SIGNALS,
};

static guint folder_signals[N_FOLDER_SIGNALS];

G_DEFINE_TYPE (ShellFolderIcon, shell_folder_icon, SHELL_TYPE_APP_VIEW_ITEM)

static ClutterActor *
folder_icon_create_icon (int      size,
                         gpointer data)
{
  ShellFolderIcon *self = data;

  if (!self->view)
    return NULL;
  return shell_folder_view_create_folder_icon (self->view, size);
}

static void
update_folder_name (ShellFolderIcon *self)
{
  g_autofree char *name = get_folder_name (self->folder);
  ShellAppViewItem *item = SHELL_APP_VIEW_ITEM (self);

  if (g_strcmp0 (shell_app_view_item_get_name (item), name) == 0)
    return;

  item_set_id_and_name (item, shell_app_view_item_get_id (item), name);
  shell_base_icon_set_label_text (shell_app_view_item_get_icon (item), name);
}

/* Follows the folder's view, after each redisplay of it: an empty folder
 * is hidden, and the app grid leaves a hidden one out */
static void
folder_icon_sync (ShellFolderIcon *self)
{
  update_folder_name (self);
  shell_actor_set_visible (CLUTTER_ACTOR (self),
                           view_get_all_items (SHELL_BASE_APP_VIEW (self->view))->len > 0);
  /* The icon shows the folder's first apps */
  if (shell_folder_view_tile_is_stale (self->view))
    shell_base_icon_update (shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (self)));
}

/* Any change to the folder may change which apps it takes from the grid,
 * or its place there; the grid redisplays once for a burst of them and
 * syncs this icon as it does */
static void
on_folder_changed (ShellFolderIcon *self)
{
  if (!self->view || self->view->deleting_folder)
    return;

  g_signal_emit (self, folder_signals[APPS_CHANGED], 0);
}

static void
on_dialog_open_state_changed (ShellAppFolderDialog *dialog,
                              gboolean              open,
                              ShellFolderIcon      *self)
{
  guint duration = FOLDER_DIALOG_ANIMATION_TIME / 2;
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, G_TYPE_UINT);
  g_value_set_uint (&v, open ? 0 : 255);
  shell_ease_property_full (CLUTTER_ACTOR (self), "opacity", &v, duration,
                            open ? 0 : FOLDER_DIALOG_ANIMATION_TIME - duration, FALSE,
                            open ? CLUTTER_EASE_OUT_QUAD : CLUTTER_EASE_IN_QUAD, NULL, NULL);

  if (open)
    clutter_actor_add_accessible_state (CLUTTER_ACTOR (self), ATK_STATE_EXPANDED);
  else
    clutter_actor_remove_accessible_state (CLUTTER_ACTOR (self), ATK_STATE_EXPANDED);
}

static void
ensure_folder_dialog (ShellFolderIcon *self)
{
  if (self->dialog || !self->parent_view)
    return;

  self->dialog = shell_app_folder_dialog_new (self, self->folder, self->parent_view);
  shell_app_display_add_folder_dialog (self->parent_view, self->dialog);
  g_signal_connect_object (self->dialog, "open-state-changed",
                           G_CALLBACK (on_dialog_open_state_changed), self, 0);
}

static void
folder_icon_open (ShellFolderIcon *self)
{
  StAdjustment *vadjustment;

  ensure_folder_dialog (self);
  if (!self->dialog)
    return;

  vadjustment = st_scroll_view_get_vadjustment (ST_SCROLL_VIEW (SHELL_BASE_APP_VIEW (self->view)->scroll_view));
  st_adjustment_set_value (vadjustment, 0);
  shell_app_folder_dialog_popup (self->dialog);
}

static void
shell_folder_icon_clicked (StButton *button,
                           int       clicked_button)
{
  folder_icon_open (SHELL_FOLDER_ICON (button));
}

static void
shell_folder_icon_unmap (ClutterActor *actor)
{
  ShellFolderIcon *self = SHELL_FOLDER_ICON (actor);

  if (self->dialog)
    shell_app_folder_dialog_popdown (self->dialog, NULL, NULL, NULL);

  CLUTTER_ACTOR_CLASS (shell_folder_icon_parent_class)->unmap (actor);
}

static void
shell_folder_icon_set_hovering_by_dnd (ShellAppViewItem *item,
                                       gboolean          hovering)
{
  if (ITEM_PRIV (item)->other_icon_is_hovering == hovering)
    return;

  SHELL_APP_VIEW_ITEM_CLASS (shell_folder_icon_parent_class)->set_hovering_by_dnd (item, hovering);

  if (hovering)
    st_widget_add_style_pseudo_class (ST_WIDGET (item), "drop");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (item), "drop");
}

static gboolean
shell_folder_icon_can_accept (ShellAppViewItem *item,
                              GObject          *source)
{
  ShellFolderIcon *self = SHELL_FOLDER_ICON (item);
  ShellBaseAppView *view;
  g_auto (GStrv) apps = NULL;

  if (!SHELL_IS_APP_ICON (source))
    return FALSE;

  view = get_view_from_icon (CLUTTER_ACTOR (source));
  if (!view || !SHELL_IS_APP_DISPLAY (view))
    return FALSE;

  apps = g_settings_get_strv (self->folder, "apps");
  return !g_strv_contains ((const char * const *) apps,
                           shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (source)));
}

static void
shell_folder_icon_hover_drag_motion (ShellAppViewItem *item,
                                     ShellDragEvent   *event)
{
  if (!SHELL_APP_VIEW_ITEM_GET_CLASS (item)->can_accept (item, shell_drag_event_get_source (event)))
    set_hovering_by_dnd (item, FALSE);

  SHELL_APP_VIEW_ITEM_CLASS (shell_folder_icon_parent_class)->hover_drag_motion (item, event);
}

static gboolean
shell_folder_icon_accept_drop (ShellAppViewItem *item,
                               GObject          *source,
                               ClutterActor     *actor,
                               float             x,
                               float             y,
                               guint32           time)
{
  ShellFolderIcon *self = SHELL_FOLDER_ICON (item);

  if (!SHELL_APP_VIEW_ITEM_CLASS (shell_folder_icon_parent_class)->accept_drop (item, source, actor,
                                                                               x, y, time))
    return FALSE;

  shell_folder_view_add_app (self->view, shell_app_icon_get_app (SHELL_APP_ICON (source)));
  return TRUE;
}

static ClutterActor *
shell_folder_icon_get_drag_actor (ShellAppViewItem *item)
{
  ShellFolderIcon *self = SHELL_FOLDER_ICON (item);
  ShellBaseIcon *icon;

  icon = shell_base_icon_new (shell_app_view_item_get_name (item),
                              shell_base_icon_get_label (shell_app_view_item_get_icon (item)) != NULL,
                              FALSE, folder_icon_create_icon, g_object_ref (self), g_object_unref);
  st_widget_set_style_class_name (ST_WIDGET (icon),
                                  st_widget_get_style_class_name (ST_WIDGET (self)));
  return g_object_ref_sink (CLUTTER_ACTOR (icon));
}

static ClutterActor *
shell_folder_icon_get_drag_actor_source (ShellAppViewItem *item)
{
  return CLUTTER_ACTOR (item);
}

static void
shell_folder_icon_destroy (ClutterActor *actor)
{
  ShellFolderIcon *self = SHELL_FOLDER_ICON (actor);

  /* The dialog holds the view while there is one */
  if (self->dialog)
    clutter_actor_destroy (CLUTTER_ACTOR (self->dialog));
  else if (self->view)
    clutter_actor_destroy (CLUTTER_ACTOR (self->view));
  self->dialog = NULL;
  g_clear_object (&self->view);

  CLUTTER_ACTOR_CLASS (shell_folder_icon_parent_class)->destroy (actor);
}

static void
shell_folder_icon_finalize (GObject *object)
{
  ShellFolderIcon *self = SHELL_FOLDER_ICON (object);

  g_clear_object (&self->folder);
  g_clear_weak_pointer (&self->parent_view);

  G_OBJECT_CLASS (shell_folder_icon_parent_class)->finalize (object);
}

static void
shell_folder_icon_class_init (ShellFolderIconClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StButtonClass *button_class = ST_BUTTON_CLASS (klass);

  object_class->finalize = shell_folder_icon_finalize;
  actor_class->destroy = shell_folder_icon_destroy;
  actor_class->unmap = shell_folder_icon_unmap;
  button_class->clicked = shell_folder_icon_clicked;

  klass->set_hovering_by_dnd = shell_folder_icon_set_hovering_by_dnd;
  klass->can_accept = shell_folder_icon_can_accept;
  klass->hover_drag_motion = shell_folder_icon_hover_drag_motion;
  klass->accept_drop = shell_folder_icon_accept_drop;
  klass->get_drag_actor = shell_folder_icon_get_drag_actor;
  klass->get_drag_actor_source = shell_folder_icon_get_drag_actor_source;

  folder_signals[APPS_CHANGED] =
    g_signal_new ("apps-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_folder_icon_init (ShellFolderIcon *self)
{
}

static ShellFolderIcon *
shell_folder_icon_new (const char      *id,
                       const char      *path,
                       ShellAppDisplay *parent_view)
{
  ShellFolderIcon *self;
  ShellBaseIcon *icon;

  self = g_object_new (SHELL_TYPE_FOLDER_ICON,
                       "style-class", "overview-tile app-folder",
                       "is-draggable", g_settings_is_writable (shell_global_get_settings (shell_global_get ()), "app-picker-layout"),
                       "expand-title-on-hover", TRUE,
                       NULL);
  st_button_set_button_mask (ST_BUTTON (self), ST_BUTTON_PRIMARY);
  clutter_actor_add_accessible_state (CLUTTER_ACTOR (self), ATK_STATE_EXPANDABLE);

  item_set_id_and_name (SHELL_APP_VIEW_ITEM (self), id, "");
  g_set_weak_pointer (&self->parent_view, parent_view);

  self->folder = g_settings_new_with_path (APP_FOLDER_SCHEMA, path);

  icon = shell_base_icon_new ("", TRUE, TRUE, folder_icon_create_icon, self, NULL);
  item_set_icon (SHELL_APP_VIEW_ITEM (self), icon);
  st_bin_set_child (ST_BIN (self), CLUTTER_ACTOR (icon));
  if (shell_base_icon_get_label (icon))
    st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (shell_base_icon_get_label (icon)));

  self->view = g_object_ref_sink (shell_folder_view_new (self->folder, id, parent_view));

  g_signal_connect_object (self->folder, "changed", G_CALLBACK (on_folder_changed),
                           self, G_CONNECT_SWAPPED);
  update_folder_name (self);
  shell_actor_set_visible (CLUTTER_ACTOR (self),
                           view_get_all_items (SHELL_BASE_APP_VIEW (self->view))->len > 0);
  shell_base_icon_update (icon);

  return self;
}

static void
folder_icon_get_app_ids (ShellFolderIcon *self,
                         GHashTable      *set)
{
  GPtrArray *items = view_get_all_items (SHELL_BASE_APP_VIEW (self->view));

  for (guint i = 0; i < items->len; i++)
    g_hash_table_add (set, g_strdup (shell_app_view_item_get_id (items->pdata[i])));
}

/* ShellAppFolderDialog */

struct _ShellAppFolderDialog
{
  StBin parent_instance;

  ShellFolderIcon *source;      /* weak */
  GSettings *folder;
  ShellFolderView *view;
  ShellAppDisplay *app_display; /* weak */

  ClutterActor *view_box;
  ClutterActor *entry_box;
  StLabel *folder_name_label;
  StEntry *entry;
  StButton *edit_button;

  gboolean is_open;
  ClutterGrab *grab;
  ClutterActor *saved_focus;    /* weak */
  ClutterAction *key_controller;

  gulong drag_motion_id;
  gulong source_mapped_id;
  guint popdown_timeout_id;
  gboolean needs_zoom_and_fade;

  GPtrArray *popdown_callbacks; /* PopdownClosure */
};

typedef StBinClass ShellAppFolderDialogClass;

typedef struct
{
  PopdownCallback callback;
  gpointer data;
  GDestroyNotify destroy;
} PopdownClosure;

enum
{
  OPEN_STATE_CHANGED,
  N_DIALOG_SIGNALS,
};

static guint dialog_signals[N_DIALOG_SIGNALS];

static void shell_app_folder_dialog_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_TYPE_WITH_CODE (ShellAppFolderDialog, shell_app_folder_dialog, ST_TYPE_BIN,
                         G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                shell_app_folder_dialog_drop_target_init))

static void
popdown_closure_free (gpointer data)
{
  PopdownClosure *closure = data;

  if (closure->destroy)
    closure->destroy (closure->data);
  g_free (closure);
}

static void
sync_folder_name (ShellAppFolderDialog *self)
{
  g_autofree char *name = get_folder_name (self->folder);

  st_label_set_text (self->folder_name_label, name);
  st_entry_set_text (self->entry, name);
}

static void
switch_actor_done (ClutterActor *from,
                   gboolean      finished,
                   gpointer      data)
{
  if (finished)
    clutter_actor_set_reactive (from, FALSE);
}

static void
switch_actor (ClutterActor *from,
              ClutterActor *to)
{
  clutter_actor_set_reactive (to, TRUE);
  st_widget_set_can_focus (ST_WIDGET (to), TRUE);
  shell_ease_opacity (to, 255, 300, CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  st_widget_set_can_focus (ST_WIDGET (from), FALSE);
  shell_ease_opacity (from, 0, 300, CLUTTER_EASE_OUT_QUAD, switch_actor_done, NULL);
}

static void
maybe_update_folder_name (ShellAppFolderDialog *self)
{
  g_autofree char *folder_name = get_folder_name (self->folder);
  g_autofree char *new_name = g_strstrip (g_strdup (st_entry_get_text (self->entry)));

  if (!*new_name || g_str_equal (new_name, folder_name))
    return;

  g_settings_set_string (self->folder, "name", new_name);
  g_settings_set_boolean (self->folder, "translate", FALSE);
}

static void
show_folder_label (ShellAppFolderDialog *self)
{
  if (st_button_get_checked (self->edit_button))
    st_button_set_checked (self->edit_button, FALSE);

  maybe_update_folder_name (self);
  switch_actor (CLUTTER_ACTOR (self->entry), CLUTTER_ACTOR (self->folder_name_label));
  st_widget_navigate_focus (ST_WIDGET (self), CLUTTER_ACTOR (self), ST_DIR_TAB_FORWARD, FALSE);
}

static void
show_folder_entry (ShellAppFolderDialog *self)
{
  ClutterActor *text = CLUTTER_ACTOR (st_entry_get_clutter_text (self->entry));

  switch_actor (CLUTTER_ACTOR (self->folder_name_label), CLUTTER_ACTOR (self->entry));
  clutter_text_set_selection (CLUTTER_TEXT (text), 0, -1);
  clutter_actor_grab_key_focus (text);
}

static void
on_edit_button_checked (ShellAppFolderDialog *self)
{
  if (st_button_get_checked (self->edit_button))
    show_folder_entry (self);
  else
    show_folder_label (self);
}

static void
add_folder_name_entry (ShellAppFolderDialog *self)
{
  ClutterActor *ghost_button, *stack, *text;

  self->entry_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                  "style-class", "folder-name-container",
                                  NULL);
  clutter_actor_add_child (self->view_box, self->entry_box);

  /* Empty actor to center the title */
  ghost_button = clutter_actor_new ();
  clutter_actor_add_child (self->entry_box, ghost_button);

  stack = g_object_new (SHELL_TYPE_STACK,
                        "x-expand", TRUE,
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  clutter_actor_add_child (self->entry_box, stack);

  /* Folder name label */
  self->folder_name_label = g_object_new (ST_TYPE_LABEL,
                                          "style-class", "folder-name-label",
                                          "x-expand", TRUE,
                                          "y-expand", TRUE,
                                          "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                          "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                          NULL);
  clutter_actor_add_child (stack, CLUTTER_ACTOR (self->folder_name_label));

  /* Folder name entry */
  self->entry = g_object_new (ST_TYPE_ENTRY,
                              "style-class", "folder-name-entry",
                              "opacity", 0,
                              "reactive", FALSE,
                              "accessible-name", _("Folder name"),
                              NULL);
  text = CLUTTER_ACTOR (st_entry_get_clutter_text (self->entry));
  g_object_set (text,
                "x-expand", TRUE,
                "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                NULL);
  g_signal_connect_object (text, "activate", G_CALLBACK (show_folder_label),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_child (stack, CLUTTER_ACTOR (self->entry));

  /* Edit button */
  self->edit_button = g_object_new (ST_TYPE_BUTTON,
                                    "style-class", "icon-button",
                                    "button-mask", ST_BUTTON_PRIMARY,
                                    "toggle-mode", TRUE,
                                    "reactive", TRUE,
                                    "can-focus", TRUE,
                                    "x-align", CLUTTER_ACTOR_ALIGN_END,
                                    "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    "icon-name", "document-edit-symbolic",
                                    "accessible-name", _("Edit folder name"),
                                    NULL);
  g_signal_connect_object (self->edit_button, "notify::checked",
                           G_CALLBACK (on_edit_button_checked), self, G_CONNECT_SWAPPED);
  clutter_actor_add_child (self->entry_box, CLUTTER_ACTOR (self->edit_button));

  clutter_actor_add_constraint (ghost_button,
                                clutter_bind_constraint_new (CLUTTER_ACTOR (self->edit_button),
                                                             CLUTTER_BIND_SIZE, 0));

  g_signal_connect_object (self->folder, "changed::name", G_CALLBACK (sync_folder_name),
                           self, G_CONNECT_SWAPPED);
  sync_folder_name (self);
}

static void
ease_background_color (ShellAppFolderDialog *self,
                       const CoglColor      *color)
{
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, COGL_TYPE_COLOR);
  g_value_set_boxed (&v, color);
  shell_ease_property (CLUTTER_ACTOR (self), "background-color", &v,
                       FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void zoom_and_fade_out (ShellAppFolderDialog *self);

static void
zoom_and_fade_in (ShellAppFolderDialog *self)
{
  ClutterActor *child = st_bin_get_child (ST_BIN (self));
  ClutterActor *source = CLUTTER_ACTOR (self->source);
  float source_x, source_y, dialog_x, dialog_y;

  if (!source)
    return;

  clutter_actor_get_transformed_position (source, &source_x, &source_y);
  clutter_actor_get_transformed_position (child, &dialog_x, &dialog_y);

  clutter_actor_set_translation (child, source_x - dialog_x, source_y - dialog_y, 0);
  clutter_actor_set_scale (child,
                           clutter_actor_get_width (source) / clutter_actor_get_width (child),
                           clutter_actor_get_height (source) / clutter_actor_get_height (child));
  clutter_actor_set_opacity (child, 0);

  ease_background_color (self, &dialog_shade_normal);
  shell_ease_float (child, "translation-x", 0, FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_float (child, "translation-y", 0, FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_float (child, "scale-x", 1, FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_float (child, "scale-y", 1, FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_opacity (child, 255, FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);

  self->needs_zoom_and_fade = FALSE;

  if (self->source_mapped_id == 0)
    self->source_mapped_id = g_signal_connect_swapped (source, "notify::mapped",
                                                       G_CALLBACK (zoom_and_fade_out), self);
}

static void
run_popdown_callbacks (ShellAppFolderDialog *self)
{
  g_autoptr (GPtrArray) callbacks = self->popdown_callbacks;

  self->popdown_callbacks = g_ptr_array_new_with_free_func (popdown_closure_free);
  for (guint i = 0; i < callbacks->len; i++)
    {
      PopdownClosure *closure = callbacks->pdata[i];

      closure->callback (closure->data);
    }
}

static void
on_zoom_out_done (ClutterActor *child,
                  gboolean      finished,
                  gpointer      data)
{
  ShellAppFolderDialog *self = data;

  if (!finished)
    {
      g_object_unref (self);
      return;
    }

  clutter_actor_set_translation (child, 0, 0, 0);
  clutter_actor_set_scale (child, 1, 1);
  clutter_actor_set_opacity (child, 255);
  clutter_actor_hide (CLUTTER_ACTOR (self));

  run_popdown_callbacks (self);
  g_object_unref (self);
}

static void
zoom_and_fade_out (ShellAppFolderDialog *self)
{
  ClutterActor *child = st_bin_get_child (ST_BIN (self));
  ClutterActor *source = CLUTTER_ACTOR (self->source);
  float source_x, source_y, dialog_x, dialog_y;

  if (!self->is_open)
    return;

  if (!source || !clutter_actor_is_mapped (source))
    {
      clutter_actor_hide (CLUTTER_ACTOR (self));
      return;
    }

  clutter_actor_get_transformed_position (source, &source_x, &source_y);
  clutter_actor_get_transformed_position (child, &dialog_x, &dialog_y);

  ease_background_color (self, &dialog_shade_none);
  shell_ease_opacity (child, 0, FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (child, "translation-x", source_x - dialog_x,
                    FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_float (child, "translation-y", source_y - dialog_y,
                    FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_float (child, "scale-x", clutter_actor_get_width (source) / clutter_actor_get_width (child),
                    FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO, NULL, NULL);
  shell_ease_float (child, "scale-y", clutter_actor_get_height (source) / clutter_actor_get_height (child),
                    FOLDER_DIALOG_ANIMATION_TIME, CLUTTER_EASE_OUT_EXPO,
                    on_zoom_out_done, g_object_ref (self));

  self->needs_zoom_and_fade = FALSE;
}

static void
remove_drag_monitor (ShellAppFolderDialog *self)
{
  g_clear_signal_handler (&self->drag_motion_id, shell_dnd_get_default ());
}

static void
remove_popdown_timeout (ShellAppFolderDialog *self)
{
  g_clear_handle_id (&self->popdown_timeout_id, g_source_remove);
}

static void
set_lighter_background (ShellAppFolderDialog *self,
                        gboolean              lighter)
{
  ease_background_color (self, lighter ? &dialog_shade_highlight : &dialog_shade_normal);
}

static gboolean
within_dialog (ShellAppFolderDialog *self,
               float                 x,
               float                 y)
{
  ClutterActor *child = st_bin_get_child (ST_BIN (self));
  graphene_rect_t extents;
  graphene_point_t point = GRAPHENE_POINT_INIT (x, y);

  clutter_actor_get_transformed_extents (child, &extents);
  return graphene_rect_contains_point (&extents, &point);
}

static ShellDragMotionResult
on_dialog_drag_motion (ShellDnd             *dnd,
                       ShellDragEvent       *event,
                       ShellAppFolderDialog *self)
{
  gboolean inside = within_dialog (self, shell_drag_event_get_x (event),
                                   shell_drag_event_get_y (event));

  set_lighter_background (self, !inside);

  if (inside)
    {
      remove_popdown_timeout (self);
      remove_drag_monitor (self);
    }
  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
setup_drag_monitor (ShellAppFolderDialog *self)
{
  if (self->drag_motion_id)
    return;

  self->drag_motion_id = g_signal_connect (shell_dnd_get_default (), "drag-motion",
                                           G_CALLBACK (on_dialog_drag_motion), self);
}

static void
on_popdown_timeout (gpointer data)
{
  ShellAppFolderDialog *self = data;

  self->popdown_timeout_id = 0;
  shell_app_folder_dialog_popdown (self, NULL, NULL, NULL);
}

static void
setup_popdown_timeout (ShellAppFolderDialog *self)
{
  if (self->popdown_timeout_id > 0)
    return;

  self->popdown_timeout_id = g_timeout_add_once (POPDOWN_DIALOG_TIMEOUT, on_popdown_timeout, self);
  g_source_set_name_by_id (self->popdown_timeout_id, "[nitronic-shell] app folder popdown");
}

static ShellDragMotionResult
dialog_handle_drag_over (ShellDropTarget *target,
                         GObject         *source,
                         ClutterActor    *actor,
                         float            x,
                         float            y,
                         guint32          time)
{
  ShellAppFolderDialog *self = SHELL_APP_FOLDER_DIALOG (target);

  if (within_dialog (self, x, y))
    {
      set_lighter_background (self, FALSE);
      remove_popdown_timeout (self);
      remove_drag_monitor (self);
    }
  else
    {
      setup_popdown_timeout (self);
      setup_drag_monitor (self);
    }

  return SHELL_DRAG_MOTION_RESULT_MOVE_DROP;
}

typedef struct
{
  ShellAppFolderDialog *dialog;
  ShellApp *app;
} DropData;

static void
drop_data_free (gpointer data)
{
  DropData *drop = data;

  g_object_unref (drop->dialog);
  g_object_unref (drop->app);
  g_free (drop);
}

static void
on_drop_popped_down (gpointer data)
{
  DropData *drop = data;
  ShellAppFolderDialog *self = drop->dialog;

  if (self->view)
    shell_folder_view_remove_app (self->view, drop->app);
  if (self->app_display)
    shell_app_display_select_app (self->app_display, shell_app_get_id (drop->app));
}

static gboolean
dialog_accept_drop (ShellDropTarget *target,
                    GObject         *source,
                    ClutterActor    *actor,
                    float            x,
                    float            y,
                    guint32          time)
{
  ShellAppFolderDialog *self = SHELL_APP_FOLDER_DIALOG (target);
  DropData *drop;

  if (!SHELL_IS_APP_ICON (source))
    return FALSE;

  drop = g_new0 (DropData, 1);
  drop->dialog = g_object_ref (self);
  drop->app = g_object_ref (shell_app_icon_get_app (SHELL_APP_ICON (source)));
  shell_app_folder_dialog_popdown (self, on_drop_popped_down, drop, drop_data_free);
  return TRUE;
}

static void
shell_app_folder_dialog_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = dialog_handle_drag_over;
  iface->accept_drop = dialog_accept_drop;
}

static gboolean
on_click_may_recognize (ClutterGesture       *gesture,
                        ShellAppFolderDialog *self)
{
  ClutterActor *child = st_bin_get_child (ST_BIN (self));
  graphene_point_t coords;
  ClutterActorBox box;
  float x, y;

  clutter_gesture_get_point_coords_abs (gesture, 0, &coords);
  if (!clutter_actor_transform_stage_point (child, coords.x, coords.y, &x, &y))
    return TRUE;

  clutter_actor_get_allocation_box (self->view_box, &box);
  return !clutter_actor_box_contains (&box, x, y);
}

static void
on_click_recognize (ShellAppFolderDialog *self)
{
  shell_app_folder_dialog_popdown (self, NULL, NULL, NULL);
}

static gboolean
on_dialog_key_press (ClutterKeyController *controller,
                     ShellAppFolderDialog *self)
{
  guint32 key;

  clutter_key_controller_get_key (controller, &key, NULL, NULL);
  if (key == CLUTTER_KEY_Escape)
    {
      shell_app_folder_dialog_popdown (self, NULL, NULL, NULL);
      return CLUTTER_EVENT_STOP;
    }
  return CLUTTER_EVENT_PROPAGATE;
}

static void
shell_app_folder_dialog_allocate (ClutterActor          *actor,
                                  const ClutterActorBox *box)
{
  ShellAppFolderDialog *self = SHELL_APP_FOLDER_DIALOG (actor);

  CLUTTER_ACTOR_CLASS (shell_app_folder_dialog_parent_class)->allocate (actor, box);

  /* We can only start zooming after receiving an allocation */
  if (self->needs_zoom_and_fade)
    zoom_and_fade_in (self);
}

static void
release_grab (ShellAppFolderDialog *self)
{
  ClutterActor *focus;
  gboolean had_focus;

  if (!self->grab)
    return;

  focus = clutter_stage_get_key_focus (CLUTTER_STAGE (clutter_actor_get_stage (CLUTTER_ACTOR (self))));
  had_focus = focus && clutter_actor_contains (CLUTTER_ACTOR (self), focus);

  if (self->key_controller)
    clutter_actor_remove_action (CLUTTER_ACTOR (self), self->key_controller);
  self->key_controller = NULL;

  shell_global_pop_modal (shell_global_get (), self->grab);
  self->grab = NULL;

  if (had_focus && self->saved_focus)
    clutter_actor_grab_key_focus (self->saved_focus);
  g_clear_weak_pointer (&self->saved_focus);
}

static void
shell_app_folder_dialog_destroy (ClutterActor *actor)
{
  ShellAppFolderDialog *self = SHELL_APP_FOLDER_DIALOG (actor);

  if (self->is_open)
    {
      self->is_open = FALSE;
      release_grab (self);
    }

  if (self->source_mapped_id && self->source)
    g_signal_handler_disconnect (self->source, self->source_mapped_id);
  self->source_mapped_id = 0;

  remove_popdown_timeout (self);
  remove_drag_monitor (self);

  CLUTTER_ACTOR_CLASS (shell_app_folder_dialog_parent_class)->destroy (actor);
}

static void
shell_app_folder_dialog_finalize (GObject *object)
{
  ShellAppFolderDialog *self = SHELL_APP_FOLDER_DIALOG (object);

  g_clear_weak_pointer (&self->source);
  g_clear_weak_pointer (&self->app_display);
  g_clear_weak_pointer (&self->saved_focus);
  g_clear_object (&self->folder);
  g_clear_pointer (&self->popdown_callbacks, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_app_folder_dialog_parent_class)->finalize (object);
}

static void
shell_app_folder_dialog_class_init (ShellAppFolderDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->finalize = shell_app_folder_dialog_finalize;
  actor_class->allocate = shell_app_folder_dialog_allocate;
  actor_class->destroy = shell_app_folder_dialog_destroy;

  dialog_signals[OPEN_STATE_CHANGED] =
    g_signal_new ("open-state-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_app_folder_dialog_init (ShellAppFolderDialog *self)
{
  self->popdown_callbacks = g_ptr_array_new_with_free_func (popdown_closure_free);
}

static ShellAppFolderDialog *
shell_app_folder_dialog_new (ShellFolderIcon *source,
                             GSettings       *folder,
                             ShellAppDisplay *app_display)
{
  ShellAppFolderDialog *self;
  ClutterAction *click;

  self = g_object_new (SHELL_TYPE_APP_FOLDER_DIALOG,
                       "visible", FALSE,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       "reactive", TRUE,
                       "accessible-name", shell_app_view_item_get_name (SHELL_APP_VIEW_ITEM (source)),
                       "accessible-role", ATK_ROLE_PANEL,
                       NULL);

  clutter_actor_add_constraint (CLUTTER_ACTOR (self),
                                g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT, "primary", TRUE, NULL));

  click = clutter_click_gesture_new ();
  g_signal_connect_object (click, "may-recognize", G_CALLBACK (on_click_may_recognize), self, 0);
  g_signal_connect_object (click, "recognize", G_CALLBACK (on_click_recognize),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), click);

  g_set_weak_pointer (&self->source, source);
  self->folder = g_object_ref (folder);
  self->view = source->view;
  g_set_weak_pointer (&self->app_display, app_display);
  shell_dnd_set_delegate (CLUTTER_ACTOR (self), G_OBJECT (self));

  self->view_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                 "style-class", "app-folder-dialog",
                                 "x-expand", TRUE,
                                 "y-expand", TRUE,
                                 "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                 NULL);
  shell_blur_manager_add (shell_blur_manager_get_default (), self->view_box,
                          SHELL_BLUR_TARGET_APP_FOLDER);

  st_bin_set_child (ST_BIN (self),
                    g_object_new (ST_TYPE_BIN,
                                  "style-class", "app-folder-dialog-container",
                                  "child", self->view_box,
                                  "x-align", CLUTTER_ACTOR_ALIGN_FILL,
                                  "y-align", CLUTTER_ACTOR_ALIGN_FILL,
                                  NULL));

  add_folder_name_entry (self);
  clutter_actor_add_child (self->view_box, CLUTTER_ACTOR (self->view));

  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (self));

  return self;
}

static void
shell_app_folder_dialog_popup (ShellAppFolderDialog *self)
{
  ShellGlobal *global = shell_global_get ();
  ClutterActor *focus;

  if (self->is_open)
    return;

  focus = clutter_stage_get_key_focus (CLUTTER_STAGE (shell_global_get_stage (global)));
  g_set_weak_pointer (&self->saved_focus, focus);

  self->grab = shell_global_push_modal (global, CLUTTER_ACTOR (self), SHELL_ACTION_MODE_POPUP);
  self->is_open = TRUE;

  self->key_controller = clutter_key_controller_new (NULL);
  g_signal_connect_object (self->key_controller, "key-press",
                           G_CALLBACK (on_dialog_key_press), self, 0);
  clutter_actor_add_action_full (CLUTTER_ACTOR (self), "grab-helper-key-capture",
                                 CLUTTER_PHASE_CAPTURE, self->key_controller);

  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->edit_button));

  clutter_actor_set_child_above_sibling (clutter_actor_get_parent (CLUTTER_ACTOR (self)),
                                         CLUTTER_ACTOR (self), NULL);

  self->needs_zoom_and_fade = TRUE;
  clutter_actor_show (CLUTTER_ACTOR (self));

  g_signal_emit (self, dialog_signals[OPEN_STATE_CHANGED], 0, TRUE);
}

static void
shell_app_folder_dialog_popdown (ShellAppFolderDialog *self,
                                 PopdownCallback       callback,
                                 gpointer              data,
                                 GDestroyNotify        destroy)
{
  /* Either call the callback right away, or wait for the zoom out
   * animation to finish */
  if (callback)
    {
      if (clutter_actor_is_visible (CLUTTER_ACTOR (self)))
        {
          PopdownClosure *closure = g_new0 (PopdownClosure, 1);

          closure->callback = callback;
          closure->data = data;
          closure->destroy = destroy;
          g_ptr_array_add (self->popdown_callbacks, closure);
        }
      else
        {
          callback (data);
          if (destroy)
            destroy (data);
        }
    }

  if (!self->is_open)
    return;

  zoom_and_fade_out (self);
  show_folder_label (self);

  self->is_open = FALSE;
  release_grab (self);
  g_signal_emit (self, dialog_signals[OPEN_STATE_CHANGED], 0, FALSE);
}

/* ShellAppDisplay */

struct _ShellAppDisplay
{
  ShellBaseAppView parent_instance;

  GSettings *folder_settings;
  GPtrArray *folder_icons;     /* ShellFolderIcon, not owned */
  GHashTable *empty_folders;   /* folder id -> ShellFolderIcon, hidden and kept */
  GPtrArray *app_info_list;    /* GDesktopAppInfo (ref) */

  ShellAppFolderDialog *current_dialog;   /* weak */
  gboolean displaying_dialog;

  ShellAppIcon *placeholder;

  guint redisplay_work_id;
  gboolean save_after_redisplay;
  gulong overview_hidden_id;

  GHashTable *places;          /* app id -> packed place, from app-picker-layout */
  gboolean updating_pages;
};

typedef ShellBaseAppViewClass ShellAppDisplayClass;

G_DEFINE_TYPE (ShellAppDisplay, shell_app_display, SHELL_TYPE_BASE_APP_VIEW)

/* Each place is packed as (page + 1) << 16 | (position + 1), so an app
 * on a page with no position stays told apart from one not laid out */
static void
page_manager_load_pages (ShellAppDisplay *self)
{
  g_autoptr (GVariant) pages = g_settings_get_value (shell_global_get_settings (shell_global_get ()),
                                                     "app-picker-layout");
  gsize n_pages = MIN (g_variant_n_children (pages), G_MAXUINT16 - 1);

  /* Read once per change of the layout: the grid's sort asks for places
   * n log n times a redisplay */
  if (self->places)
    g_hash_table_remove_all (self->places);
  else
    self->places = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  for (gsize i = 0; i < n_pages; i++)
    {
      g_autoptr (GVariant) page_data = g_variant_get_child_value (pages, i);
      GVariantIter iter;
      const char *app_id;
      GVariant *properties;

      g_variant_iter_init (&iter, page_data);
      while (g_variant_iter_loop (&iter, "{&sv}", &app_id, &properties))
        {
          int pos = -1;

          /* The first page an app is on wins */
          if (!g_variant_is_of_type (properties, G_VARIANT_TYPE_VARDICT) ||
              g_hash_table_contains (self->places, app_id))
            continue;
          if (!g_variant_lookup (properties, "position", "i", &pos) ||
              pos < 0 || pos >= G_MAXUINT16 - 1)
            pos = -1;
          g_hash_table_insert (self->places, g_strdup (app_id),
                               GUINT_TO_POINTER (((guint) (i + 1) << 16) | (guint) (pos + 1)));
        }
    }
}

static void
page_manager_get_app_position (ShellAppDisplay *self,
                               const char      *app_id,
                               int             *page,
                               int             *position)
{
  guint place = GPOINTER_TO_UINT (g_hash_table_lookup (self->places, app_id));

  *page = (int) (place >> 16) - 1;
  *position = place ? (int) (place & 0xffff) - 1 : -1;
}

static void
save_pages (ShellAppDisplay *self)
{
  ShellBaseAppView *view = SHELL_BASE_APP_VIEW (self);
  GVariantBuilder pages;
  int n_pages = shell_icon_grid_get_n_pages (view->grid);

  g_variant_builder_init (&pages, G_VARIANT_TYPE ("aa{sv}"));
  for (int i = 0; i < n_pages; i++)
    {
      g_autoptr (GPtrArray) items = visible_items_at_page (view->grid, i);
      GVariantBuilder page;

      g_variant_builder_init (&page, G_VARIANT_TYPE ("a{sv}"));
      for (guint j = 0; j < items->len; j++)
        {
          GVariantBuilder properties;

          g_variant_builder_init (&properties, G_VARIANT_TYPE_VARDICT);
          g_variant_builder_add (&properties, "{sv}", "position", g_variant_new_int32 (j));
          g_variant_builder_add (&page, "{sv}",
                                 shell_app_view_item_get_id (items->pdata[j]),
                                 g_variant_builder_end (&properties));
        }
      g_variant_builder_add (&pages, "a{sv}", &page);
    }

  self->updating_pages = TRUE;
  g_settings_set_value (shell_global_get_settings (shell_global_get ()), "app-picker-layout", g_variant_builder_end (&pages));
  self->updating_pages = FALSE;
}

static void
on_app_picker_layout_changed (ShellAppDisplay *self)
{
  page_manager_load_pages (self);
  if (!self->updating_pages)
    view_redisplay (SHELL_BASE_APP_VIEW (self));
}

static GPtrArray *
shell_app_display_get_app_infos (ShellAppDisplay *self)
{
  return self->app_info_list;
}

static void
shell_app_display_get_item_position (ShellBaseAppView *view,
                                     ShellAppViewItem *item,
                                     int              *page,
                                     int              *position)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);

  if (self->placeholder && item == SHELL_APP_VIEW_ITEM (self->placeholder))
    {
      shell_icon_grid_get_item_position (view->grid, CLUTTER_ACTOR (item), page, position);
      if (*page == -1)
        *page = shell_icon_grid_get_current_page (view->grid);
      return;
    }

  page_manager_get_app_position (self, shell_app_view_item_get_id (item), page, position);
}

static int
shell_app_display_compare_items (ShellBaseAppView *view,
                                 ShellAppViewItem *a,
                                 ShellAppViewItem *b)
{
  int a_page, a_position, b_page, b_position;

  shell_app_display_get_item_position (view, a, &a_page, &a_position);
  shell_app_display_get_item_position (view, b, &b_page, &b_position);

  if (a_page == -1 && b_page == -1)
    return g_utf8_collate (shell_app_view_item_get_name (a), shell_app_view_item_get_name (b));
  if (a_page == -1)
    return 1;
  if (b_page == -1)
    return -1;
  if (a_page != b_page)
    return a_page - b_page;
  return a_position - b_position;
}

static void queue_redisplay (ShellAppDisplay *self);

/* A folder's apps or a favorite changed: the grid redisplays and keeps
 * the layout it shows, once for a burst of changes, before the next frame
 * it's shown in */
static void
queue_redisplay_and_save (ShellAppDisplay *self)
{
  self->save_after_redisplay = TRUE;
  queue_redisplay (self);
}

static void
destroy_kept_folder (gpointer icon)
{
  clutter_actor_destroy (icon);
  g_object_unref (icon);
}

/* A hidden folder kept for a folder that no longer exists goes */
static void
drop_removed_empty_folders (ShellAppDisplay *self,
                            GStrv            folders)
{
  GHashTableIter iter;
  const char *id;

  g_hash_table_iter_init (&iter, self->empty_folders);
  while (g_hash_table_iter_next (&iter, (gpointer *) &id, NULL))
    {
      if (!g_strv_contains ((const char * const *) folders, id))
        g_hash_table_iter_remove (&iter);
    }
}

/* The apps the grid and its folders may show: installed, allowed, not in
 * the dash. Read before any folder redisplays, since folders take from it */
static void
refresh_app_infos (ShellAppDisplay *self)
{
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();
  ShellParentalControls *parental = shell_parental_controls_get_default ();
  GList *installed = shell_app_system_get_installed (shell_app_system_get_default ());   /* transfer none */

  g_ptr_array_set_size (self->app_info_list, 0);
  for (GList *l = installed; l; l = l->next)
    {
      GAppInfo *info = l->data;
      const char *id = g_app_info_get_id (info);

      /* Skip invalid file encodings */
      if (!id || !g_utf8_validate (id, -1, NULL))
        continue;
      if (shell_app_favorites_is_favorite (favorites, id) ||
          !shell_parental_controls_should_show_app (parental, info))
        continue;
      g_ptr_array_add (self->app_info_list, g_object_ref (info));
    }
}

static GPtrArray *
shell_app_display_load_apps (ShellBaseAppView *view)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);
  ShellAppSystem *app_system = shell_app_system_get_default ();
  GPtrArray *app_icons = g_ptr_array_new_with_free_func (g_object_unref);
  g_autoptr (GHashTable) apps_inside_folders = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                                      g_free, NULL);
  g_autofree char *folders_path = NULL;
  g_auto (GStrv) folders = NULL;
  gboolean draggable;

  g_ptr_array_set_size (self->folder_icons, 0);

  g_object_get (self->folder_settings, "path", &folders_path, NULL);
  folders = g_settings_get_strv (self->folder_settings, "folder-children");
  drop_removed_empty_folders (self, folders);
  for (int i = 0; folders[i]; i++)
    {
      ShellAppViewItem *icon = g_hash_table_lookup (view->items, folders[i]);
      gboolean existing = icon != NULL;
      gboolean kept = FALSE;

      if (existing && !SHELL_IS_FOLDER_ICON (icon))
        continue;

      if (!existing)
        {
          icon = g_hash_table_lookup (self->empty_folders, folders[i]);
          kept = icon != NULL;
        }

      if (kept)
        {
          /* Still empty? Its view follows the same installed apps */
          g_object_ref (icon);
          view_redisplay (SHELL_BASE_APP_VIEW (SHELL_FOLDER_ICON (icon)->view));
          folder_icon_sync (SHELL_FOLDER_ICON (icon));
        }
      else if (!existing)
        {
          g_autofree char *path = g_strdup_printf ("%sfolders/%s/", folders_path, folders[i]);

          icon = SHELL_APP_VIEW_ITEM (g_object_ref_sink (shell_folder_icon_new (folders[i], path, self)));
          g_signal_connect_object (icon, "apps-changed", G_CALLBACK (queue_redisplay_and_save),
                                   self, G_CONNECT_SWAPPED);
        }
      else
        {
          g_object_ref (icon);
        }

      /* An empty folder isn't shown. One the grid never showed is kept
       * hidden, so each redisplay doesn't build and destroy it (a default
       * folder whose apps aren't installed stays empty for good); one that
       * was shown goes away with the redisplay */
      if (!clutter_actor_is_visible (CLUTTER_ACTOR (icon)))
        {
          if (!existing && !kept)
            g_hash_table_insert (self->empty_folders, g_strdup (folders[i]), g_object_ref (icon));
          g_object_unref (icon);
          continue;
        }
      if (kept)
        {
          char *key = NULL;
          gpointer value = NULL;

          /* Shown now: the grid holds it, through the ref taken above */
          g_hash_table_steal_extended (self->empty_folders, folders[i], (gpointer *) &key, &value);
          g_free (key);
          g_object_unref (value);
        }

      g_ptr_array_add (app_icons, icon);
      g_ptr_array_add (self->folder_icons, icon);
      folder_icon_get_app_ids (SHELL_FOLDER_ICON (icon), apps_inside_folders);
    }

  draggable = is_draggable_in_grid ();

  for (guint i = 0; i < self->app_info_list->len; i++)
    {
      const char *app_id = g_app_info_get_id (self->app_info_list->pdata[i]);
      ShellAppViewItem *icon;

      if (g_hash_table_contains (apps_inside_folders, app_id))
        continue;

      icon = g_hash_table_lookup (view->items, app_id);
      if (icon)
        {
          g_ptr_array_add (app_icons, g_object_ref (icon));
        }
      else
        {
          ShellApp *app = shell_app_system_lookup_app (app_system, app_id);

          if (app)
            g_ptr_array_add (app_icons, g_object_ref_sink (shell_app_icon_new (app, draggable, TRUE)));
        }
    }

  /* At last, if there's a placeholder available, add it */
  if (self->placeholder)
    g_ptr_array_add (app_icons, g_object_ref (self->placeholder));

  return app_icons;
}

static void
shell_app_display_redisplay (ShellBaseAppView *view)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);
  g_autoptr (GPtrArray) folder_icons = g_ptr_array_copy (self->folder_icons,
                                                         (GCopyFunc) g_object_ref, NULL);

  g_ptr_array_set_free_func (folder_icons, g_object_unref);
  refresh_app_infos (self);
  for (guint i = 0; i < folder_icons->len; i++)
    {
      ShellFolderIcon *icon = folder_icons->pdata[i];

      if (icon->view)
        {
          view_redisplay (SHELL_BASE_APP_VIEW (icon->view));
          folder_icon_sync (icon);
        }
    }

  SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->redisplay (view);

  if (self->save_after_redisplay)
    {
      self->save_after_redisplay = FALSE;
      save_pages (self);
    }
}

static void
shell_app_display_go_to_page (ShellBaseAppView *view,
                              int               page,
                              gboolean          animate)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);

  page = CLAMP (page, 0, MAX (shell_icon_grid_get_n_pages (view->grid) - 1, 0));

  if (shell_icon_grid_get_current_page (view->grid) == page &&
      self->displaying_dialog && self->current_dialog)
    return;
  if (self->displaying_dialog && self->current_dialog)
    shell_app_folder_dialog_popdown (self->current_dialog, NULL, NULL, NULL);

  SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->go_to_page (view, page, animate);
}

static gboolean
shell_app_display_on_scroll (ShellBaseAppView *view,
                             double            dx,
                             double            dy)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);

  if (self->displaying_dialog || !clutter_actor_get_reactive (view->scroll_view))
    return CLUTTER_EVENT_STOP;

  return SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->on_scroll (view, dx, dy);
}

static void
ensure_placeholder (ShellAppDisplay *self,
                    GObject         *source)
{
  ShellApp *app;

  if (self->placeholder)
    return;

  app = shell_app_system_lookup_app (shell_app_system_get_default (),
                                     shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (source)));
  if (!app)
    return;

  self->placeholder = g_object_ref_sink (shell_app_icon_new (app, is_draggable_in_grid (), TRUE));
  shell_app_view_item_scale_and_fade (SHELL_APP_VIEW_ITEM (self->placeholder));
  view_redisplay (SHELL_BASE_APP_VIEW (self));
}

static void
remove_placeholder (ShellAppDisplay *self)
{
  g_autoptr (ShellAppIcon) placeholder = g_steal_pointer (&self->placeholder);

  if (placeholder)
    {
      shell_app_view_item_undo_scale_and_fade (SHELL_APP_VIEW_ITEM (placeholder));
      view_redisplay (SHELL_BASE_APP_VIEW (self));
    }
}

static void
shell_app_display_maybe_move_item (ShellBaseAppView *view,
                                   ShellDragEvent   *event)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);
  GObject *source = self->placeholder ? G_OBJECT (self->placeholder)
                                      : shell_drag_event_get_source (event);

  if (CLUTTER_IS_ACTOR (source))
    maybe_move_item_with_source (view, event, CLUTTER_ACTOR (source));
}

static void
shell_app_display_drag_begin (ShellBaseAppView *view,
                              GObject          *source)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);
  ShellBaseAppView *source_view;

  SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->drag_begin (view, source);

  if (!SHELL_IS_APP_VIEW_ITEM (source))
    return;

  /* When dragging from a folder dialog, the dragged app icon doesn't exist
   * in the app display. We work around that by adding a placeholder icon
   * that is either destroyed on cancel, or becomes the effective new icon
   * when dropped. */
  source_view = get_view_from_icon (CLUTTER_ACTOR (source));
  if ((source_view && SHELL_IS_FOLDER_VIEW (source_view)) ||
      shell_app_favorites_is_favorite (shell_app_favorites_get_default (),
                                       shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (source))))
    ensure_placeholder (self, source);
}

static ShellDragMotionResult
shell_app_display_drag_motion (ShellBaseAppView *view,
                               ShellDragEvent   *event)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);

  if (self->current_dialog)
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  return SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->drag_motion (view, event);
}

static void
shell_app_display_drag_end (ShellBaseAppView *view)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);

  SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->drag_end (view);
  remove_placeholder (self);
  save_pages (self);
}

static void
shell_app_display_drag_cancelled (ShellBaseAppView *view,
                                  GObject          *source)
{
  ShellBaseAppView *source_view = CLUTTER_IS_ACTOR (source)
                                  ? get_view_from_icon (CLUTTER_ACTOR (source)) : NULL;

  if (source_view && SHELL_IS_FOLDER_VIEW (source_view))
    return;

  SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->drag_cancelled (view, source);
}

static gboolean
shell_app_display_accept_drop (ShellBaseAppView *view,
                               GObject          *source)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (view);
  ShellBaseAppView *source_view;
  g_autofree char *id = NULL;

  /* A folder app or dash favourite moves as its placeholder, which holds
   * its slot until the grid is rebuilt from the saved pages; GNOME moved the
   * source itself there, which isn't in the grid, and threw */
  if (!SHELL_BASE_APP_VIEW_CLASS (shell_app_display_parent_class)->accept_drop (
        view, self->placeholder ? G_OBJECT (self->placeholder) : source))
    return FALSE;

  save_pages (self);

  /* Removing it from its folder rebuilds the folder's view, source and all */
  id = g_strdup (shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (source)));

  source_view = get_view_from_icon (CLUTTER_ACTOR (source));
  if (source_view && SHELL_IS_FOLDER_VIEW (source_view) && SHELL_IS_APP_ICON (source))
    shell_folder_view_remove_app (SHELL_FOLDER_VIEW (source_view),
                                  shell_app_icon_get_app (SHELL_APP_ICON (source)));

  if (self->current_dialog)
    shell_app_folder_dialog_popdown (self->current_dialog, NULL, NULL, NULL);

  if (shell_app_favorites_is_favorite (shell_app_favorites_get_default (), id))
    shell_app_favorites_remove_favorite (shell_app_favorites_get_default (), id);

  return TRUE;
}

static void
on_folder_dialog_open_state_changed (ShellAppFolderDialog *dialog,
                                     gboolean              open,
                                     ShellAppDisplay      *self)
{
  g_clear_weak_pointer (&self->current_dialog);

  if (open)
    g_set_weak_pointer (&self->current_dialog, dialog);
  self->displaying_dialog = open;
}

static void
shell_app_display_add_folder_dialog (ShellAppDisplay      *self,
                                     ShellAppFolderDialog *dialog)
{
  clutter_actor_add_child (shell_layout_manager_get_overview_group (shell_layout_manager_get_default ()),
                           CLUTTER_ACTOR (dialog));
  g_signal_connect_object (dialog, "open-state-changed",
                           G_CALLBACK (on_folder_dialog_open_state_changed), self, 0);
}

static gboolean
shell_app_display_create_folder (ShellAppDisplay *self,
                                 const char      *first_id,
                                 const char      *second_id)
{
  ShellBaseAppView *view = SHELL_BASE_APP_VIEW (self);
  g_autofree char *new_folder_id = g_uuid_string_random ();
  g_autofree char *folders_path = NULL;
  g_autofree char *new_folder_path = NULL;
  g_auto (GStrv) folders = NULL;
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
  g_auto (GStrv) new_folders = NULL;
  g_autoptr (GSettings) new_folder_settings = NULL;
  const char *apps[] = { first_id, second_id, NULL };
  ShellAppViewItem *first = g_hash_table_lookup (view->items, first_id);
  ShellAppViewItem *second = g_hash_table_lookup (view->items, second_id);
  g_autofree char *folder_name = NULL;
  ShellAppViewItem *folder_item;
  int folder_page, folder_position, page, position;

  if (!first || !second || !SHELL_IS_APP_ICON (first) || !SHELL_IS_APP_ICON (second))
    return FALSE;

  folders = g_settings_get_strv (self->folder_settings, "folder-children");
  g_strv_builder_addv (builder, (const char **) folders);
  g_strv_builder_add (builder, new_folder_id);
  new_folders = g_strv_builder_end (builder);
  g_settings_set_strv (self->folder_settings, "folder-children", (const char * const *) new_folders);

  /* Create the new folder */
  g_object_get (self->folder_settings, "path", &folders_path, NULL);
  new_folder_path = g_strconcat (folders_path, "folders/", new_folder_id, "/", NULL);
  new_folder_settings = g_settings_new_with_path (APP_FOLDER_SCHEMA, new_folder_path);

  /* The hovered app icon always passes its own id as the first one, and
   * this is where we want the folder to be created */
  shell_icon_grid_get_item_position (view->grid, CLUTTER_ACTOR (first), &folder_page, &folder_position);

  /* Adjust the final position */
  for (int i = 0; apps[i]; i++)
    {
      ShellAppViewItem *item = g_hash_table_lookup (view->items, apps[i]);

      shell_icon_grid_get_item_position (view->grid, CLUTTER_ACTOR (item), &page, &position);
      if (page == folder_page && position < folder_position)
        folder_position--;
    }

  folder_name = find_best_folder_name (shell_app_icon_get_app (SHELL_APP_ICON (first)),
                                       shell_app_icon_get_app (SHELL_APP_ICON (second)));
  if (!folder_name)
    folder_name = g_strdup (_("Unnamed Folder"));

  g_settings_delay (new_folder_settings);
  g_settings_set_string (new_folder_settings, "name", folder_name);
  g_settings_set_strv (new_folder_settings, "apps", apps);
  g_settings_apply (new_folder_settings);

  view_redisplay (view);

  /* Move the folder to where the target icon was */
  folder_item = g_hash_table_lookup (view->items, new_folder_id);
  if (folder_item)
    view_move_item (view, CLUTTER_ACTOR (folder_item), folder_page, folder_position);
  save_pages (self);

  return TRUE;
}

static void
ensure_default_folders (ShellAppDisplay *self)
{
  ShellAppSystem *app_system = shell_app_system_get_default ();
  g_autoptr (GVariant) user_value = g_settings_get_user_value (self->folder_settings,
                                                               "folder-children");
  g_auto (GStrv) current = g_settings_get_strv (self->folder_settings, "folder-children");
  g_autoptr (GStrvBuilder) ids_builder = NULL;
  g_auto (GStrv) ids = NULL;
  g_autofree char *path = NULL;

  if (user_value || current[0])
    return;

  ids_builder = g_strv_builder_new ();
  for (guint i = 0; i < G_N_ELEMENTS (default_folders); i++)
    g_strv_builder_add (ids_builder, default_folders[i].id);
  ids = g_strv_builder_end (ids_builder);
  g_settings_set_strv (self->folder_settings, "folder-children", (const char * const *) ids);

  g_object_get (self->folder_settings, "path", &path, NULL);
  for (guint i = 0; i < G_N_ELEMENTS (default_folders); i++)
    {
      const DefaultFolder *folder = &default_folders[i];
      g_autofree char *child_path = g_strdup_printf ("%sfolders/%s/", path, folder->id);
      g_autoptr (GSettings) child = g_settings_new_with_path (APP_FOLDER_SCHEMA, child_path);

      g_settings_set_string (child, "name", folder->name);
      g_settings_set_boolean (child, "translate", TRUE);

      if (folder->category)
        {
          const char *categories[] = { folder->category, NULL };

          g_settings_set_strv (child, "categories", categories);
        }

      if (folder->apps)
        {
          g_autoptr (GError) error = NULL;
          g_autoptr (GVariant) list = g_variant_parse (G_VARIANT_TYPE_STRING_ARRAY, folder->apps,
                                                       NULL, NULL, &error);
          g_autoptr (GStrvBuilder) apps_builder = g_strv_builder_new ();
          g_auto (GStrv) apps = NULL;
          g_autofree const char **all = NULL;

          if (!list)
            {
              g_warning ("App grid: invalid default folder apps: %s", error->message);
              continue;
            }

          all = g_variant_get_strv (list, NULL);
          for (int j = 0; all[j]; j++)
            {
              if (shell_app_system_lookup_app (app_system, all[j]))
                g_strv_builder_add (apps_builder, all[j]);
            }
          apps = g_strv_builder_end (apps_builder);
          if (apps[0])
            g_settings_set_strv (child, "apps", (const char * const *) apps);
        }
    }
}

static void
on_overview_hidden (ShellAppDisplay *self)
{
  view_go_to_page (SHELL_BASE_APP_VIEW (self), 0, TRUE);
}

static void
redisplay_work (gpointer data)
{
  ShellAppDisplay *self = data;

  view_redisplay (SHELL_BASE_APP_VIEW (self));
  if (self->overview_hidden_id == 0)
    self->overview_hidden_id = g_signal_connect_object (shell_overview_get_default (), "hidden",
                                                        G_CALLBACK (on_overview_hidden),
                                                        self, G_CONNECT_SWAPPED);
}

static void
queue_redisplay (ShellAppDisplay *self)
{
  shell_deferred_work_queue (self->redisplay_work_id);
}

static gboolean
shell_app_display_navigate_focus (StWidget         *widget,
                                  ClutterActor     *from,
                                  StDirectionType   direction)
{
  if (from == CLUTTER_ACTOR (widget) && direction == ST_DIR_DOWN)
    return ST_WIDGET_CLASS (shell_app_display_parent_class)->navigate_focus (widget, NULL,
                                                                            ST_DIR_TAB_FORWARD);
  return ST_WIDGET_CLASS (shell_app_display_parent_class)->navigate_focus (widget, from, direction);
}

static gboolean
on_binding (GObject             *object,
            const char          *action_name,
            guint                key_val,
            ClutterModifierType  modifiers,
            gpointer             data)
{
  ShellBaseAppView *view = SHELL_BASE_APP_VIEW (object);
  int current = shell_icon_grid_get_current_page (view->grid);

  if (g_str_equal (action_name, "next"))
    view_go_to_page (view, current + 1, TRUE);
  else if (g_str_equal (action_name, "prev"))
    view_go_to_page (view, current - 1, TRUE);
  else if (g_str_equal (action_name, "first"))
    view_go_to_page (view, 0, TRUE);
  else if (g_str_equal (action_name, "last"))
    view_go_to_page (view, shell_icon_grid_get_n_pages (view->grid) - 1, TRUE);
  else
    return CLUTTER_EVENT_PROPAGATE;

  return CLUTTER_EVENT_STOP;
}

static void
shell_app_display_destroy (ClutterActor *actor)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (actor);

  g_clear_signal_handler (&self->overview_hidden_id, shell_overview_get_default ());
  g_clear_weak_pointer (&self->current_dialog);
  g_clear_object (&self->placeholder);
  g_clear_pointer (&self->empty_folders, g_hash_table_unref);

  CLUTTER_ACTOR_CLASS (shell_app_display_parent_class)->destroy (actor);
}

static void
shell_app_display_finalize (GObject *object)
{
  ShellAppDisplay *self = SHELL_APP_DISPLAY (object);

  g_clear_object (&self->folder_settings);
  g_clear_pointer (&self->folder_icons, g_ptr_array_unref);
  g_clear_pointer (&self->app_info_list, g_ptr_array_unref);
  g_clear_pointer (&self->places, g_hash_table_unref);

  G_OBJECT_CLASS (shell_app_display_parent_class)->finalize (object);
}

static void
shell_app_display_class_init (ShellAppDisplayClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->finalize = shell_app_display_finalize;
  actor_class->destroy = shell_app_display_destroy;
  widget_class->navigate_focus = shell_app_display_navigate_focus;

  klass->get_item_position = shell_app_display_get_item_position;
  klass->compare_items = shell_app_display_compare_items;
  klass->load_apps = shell_app_display_load_apps;
  klass->redisplay = shell_app_display_redisplay;
  klass->go_to_page = shell_app_display_go_to_page;
  klass->on_scroll = shell_app_display_on_scroll;
  klass->maybe_move_item = shell_app_display_maybe_move_item;
  klass->drag_begin = shell_app_display_drag_begin;
  klass->drag_motion = shell_app_display_drag_motion;
  klass->drag_end = shell_app_display_drag_end;
  klass->drag_cancelled = shell_app_display_drag_cancelled;
  klass->accept_drop = shell_app_display_accept_drop;

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "next", CLUTTER_KEY_Page_Down, 0, G_CALLBACK (on_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "prev", CLUTTER_KEY_Page_Up, 0, G_CALLBACK (on_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "first", CLUTTER_KEY_Home, 0, G_CALLBACK (on_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "last", CLUTTER_KEY_End, 0, G_CALLBACK (on_binding), NULL, NULL);
}

static void
shell_app_display_init (ShellAppDisplay *self)
{
  self->folder_icons = g_ptr_array_new ();
  self->empty_folders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                               destroy_kept_folder);
  self->app_info_list = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * shell_app_display_new:
 *
 * Returns: a new app grid
 */
ShellAppDisplay *
shell_app_display_new (void)
{
  ShellAppDisplay *self = g_object_new (SHELL_TYPE_APP_DISPLAY,
                                        "layout-manager", clutter_bin_layout_new (),
                                        "x-expand", TRUE,
                                        "y-expand", TRUE,
                                        "reactive", TRUE,
                                        NULL);

  page_manager_load_pages (self);
  g_signal_connect_object (shell_global_get_settings (shell_global_get ()), "changed::app-picker-layout",
                           G_CALLBACK (on_app_picker_layout_changed), self, G_CONNECT_SWAPPED);

  clutter_actor_add_child (CLUTTER_ACTOR (self), SHELL_BASE_APP_VIEW (self)->box);

  self->folder_settings = g_settings_new (APP_FOLDERS_SCHEMA);
  ensure_default_folders (self);

  self->redisplay_work_id = shell_deferred_work_add (CLUTTER_ACTOR (self), redisplay_work, self);

  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (queue_redisplay), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->folder_settings, "changed::folder-children",
                           G_CALLBACK (queue_redisplay), self, G_CONNECT_SWAPPED);
  /* Filter the apps through the user's parental controls */
  g_signal_connect_object (shell_parental_controls_get_default (), "app-filter-changed",
                           G_CALLBACK (queue_redisplay), self, G_CONNECT_SWAPPED);
  /* Favorites are in the dash, not the grid or its folders */
  g_signal_connect_object (shell_app_favorites_get_default (), "changed",
                           G_CALLBACK (queue_redisplay_and_save), self, G_CONNECT_SWAPPED);

  return self;
}

/**
 * shell_app_display_select_app:
 * @self: the app grid
 * @app_id: an app
 *
 * Focuses the app's icon, once it is shown.
 */
void
shell_app_display_select_app (ShellAppDisplay *self,
                              const char      *app_id)
{
  view_select_app (SHELL_BASE_APP_VIEW (self), app_id);
}
