/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellQuickSettingsItem:
 *
 * The building blocks of Quick Settings: toggles, toggles with a menu,
 * sliders, the menus that expand below them, the grid that holds them,
 * the Quick Settings menu itself and the top bar indicators that feed it.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <clutter/clutter-pango.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-quick-settings.h"

#define DIM_BRIGHTNESS -0.4

/* ShellQuickToggleMenu */

struct _ShellQuickToggleMenu
{
  ShellPopupMenuBase parent_instance;

  ClutterActor *header;
  StIcon *header_icon;
  StLabel *header_title;
  StLabel *header_subtitle;
  ClutterActor *header_spacer;
};

G_DEFINE_FINAL_TYPE (ShellQuickToggleMenu, shell_quick_toggle_menu, SHELL_TYPE_POPUP_MENU_BASE)

/* Grid spacing from the container's spacing-rows and spacing-columns */
static void
on_grid_style_changed (StWidget          *container,
                       ClutterGridLayout *layout)
{
  StThemeNode *node = st_widget_get_theme_node (container);
  double length;

  if (st_theme_node_lookup_length (node, "spacing-rows", FALSE, &length))
    clutter_grid_layout_set_row_spacing (layout, (guint) length);
  if (st_theme_node_lookup_length (node, "spacing-columns", FALSE, &length))
    clutter_grid_layout_set_column_spacing (layout, (guint) length);
}

static ClutterGridPosition
header_side (ShellQuickToggleMenu *self)
{
  ClutterActor *actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self));

  return clutter_actor_get_text_direction (actor) == CLUTTER_TEXT_DIRECTION_RTL
    ? CLUTTER_GRID_POSITION_LEFT
    : CLUTTER_GRID_POSITION_RIGHT;
}

static void
sync_checked (ShellQuickToggleMenu *self)
{
  ClutterActor *source = shell_popup_menu_base_get_source_actor (SHELL_POPUP_MENU_BASE (self));

  if (ST_IS_BUTTON (source) && st_button_get_checked (ST_BUTTON (source)))
    st_widget_add_style_class_name (ST_WIDGET (self->header_icon), "active");
  else
    st_widget_remove_style_class_name (ST_WIDGET (self->header_icon), "active");
}

static void
on_grown (ClutterActor *actor,
          gboolean      finished,
          gpointer      user_data)
{
  ClutterActor *box = user_data;

  if (!finished)
    return;

  shell_ease_opacity (box, 255, SHELL_QUICK_SETTINGS_ANIMATION_TIME / 2,
                      CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  clutter_actor_set_height (actor, -1);
}

static gboolean
shell_quick_toggle_menu_open (ShellPopupMenuBase  *base,
                              ShellPopupAnimation  animation)
{
  ClutterActor *actor = shell_popup_menu_base_get_actor (base);
  ClutterActor *box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (base));
  float previous_height, target_height, distance;
  guint duration;

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_quick_toggle_menu_parent_class)->open (base, animation))
    return FALSE;

  previous_height = clutter_actor_get_height (actor);
  clutter_actor_set_height (actor, -1);
  clutter_actor_get_preferred_height (actor, -1, &target_height, NULL);
  clutter_actor_set_height (actor, previous_height);
  distance = fabsf (target_height - previous_height);

  duration = animation != SHELL_POPUP_ANIMATION_NONE ? SHELL_QUICK_SETTINGS_ANIMATION_TIME / 2 : 0;

  clutter_actor_set_opacity (box, 0);
  shell_ease_float (actor, "height", target_height,
                    target_height > 0 ? (guint) (duration * (distance / target_height)) : 0,
                    CLUTTER_EASE_OUT_QUAD, on_grown, box);
  return TRUE;
}

static void
on_shrunk (ClutterActor *actor,
           gboolean      finished,
           gpointer      user_data)
{
  if (!finished)
    return;

  clutter_actor_hide (actor);
  g_signal_emit_by_name (user_data, "menu-closed");
}

typedef struct
{
  ShellQuickToggleMenu *menu;   /* weak */
  guint duration;
} CloseData;

static void
on_box_hidden (ClutterActor *box,
               gboolean      finished,
               gpointer      user_data)
{
  CloseData *d = user_data;

  if (finished && d->menu)
    {
      ClutterActor *actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (d->menu));

      shell_ease_float (actor, "height", 0, d->duration, CLUTTER_EASE_OUT_QUAD,
                        on_shrunk, d->menu);
    }

  g_clear_weak_pointer (&d->menu);
  g_free (d);
}

static gboolean
shell_quick_toggle_menu_close (ShellPopupMenuBase  *base,
                               ShellPopupAnimation  animation)
{
  ClutterActor *box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (base));
  CloseData *d;
  guint duration;

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_quick_toggle_menu_parent_class)->close (base, animation))
    return FALSE;

  duration = animation != SHELL_POPUP_ANIMATION_NONE ? SHELL_QUICK_SETTINGS_ANIMATION_TIME / 2 : 0;

  d = g_new0 (CloseData, 1);
  g_set_weak_pointer (&d->menu, SHELL_QUICK_TOGGLE_MENU (base));
  d->duration = duration;
  shell_ease_opacity (box, 0, (guint) (duration * (clutter_actor_get_opacity (box) / 255.0)),
                      CLUTTER_EASE_OUT_QUAD, on_box_hidden, d);
  return TRUE;
}

static void
shell_quick_toggle_menu_constructed (GObject *object)
{
  ShellQuickToggleMenu *self = SHELL_QUICK_TOGGLE_MENU (object);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (object);
  ClutterActor *source = shell_popup_menu_base_get_source_actor (base);
  ClutterActor *box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (base));
  ClutterConstraint *constraint;
  ClutterLayoutManager *header_layout;
  ClutterActor *actor;
  ClutterGridPosition side;

  G_OBJECT_CLASS (shell_quick_toggle_menu_parent_class)->constructed (object);

  /* The menu sits right below its toggle */
  constraint = clutter_bind_constraint_new (source, CLUTTER_BIND_Y, 0);
  g_object_bind_property (source, "height", constraint, "offset", G_BINDING_DEFAULT);

  actor = g_object_new (ST_TYPE_WIDGET,
                        "layout-manager", clutter_bin_layout_new (),
                        "style-class", "quick-toggle-menu-container",
                        "reactive", TRUE,
                        "x-expand", TRUE,
                        "y-expand", FALSE,
                        "height", 0.0f,
                        NULL);
  clutter_actor_add_constraint (actor, constraint);
  shell_popup_menu_base_set_actor (base, actor);
  clutter_actor_add_child (actor, box);
  st_widget_set_keynav_flags (ST_WIDGET (actor), ST_KEYNAV_FLAG_WRAP_VERTICALLY);
  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (actor));

  header_layout = clutter_grid_layout_new ();
  self->header = g_object_new (ST_TYPE_WIDGET,
                               "style-class", "header",
                               "layout-manager", header_layout,
                               "visible", FALSE,
                               NULL);
  g_signal_connect_object (self->header, "style-changed", G_CALLBACK (on_grid_style_changed),
                           header_layout, 0);
  clutter_actor_add_child (box, self->header);

  self->header_icon = g_object_new (ST_TYPE_ICON,
                                    "style-class", "icon",
                                    "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    NULL);
  self->header_title = g_object_new (ST_TYPE_LABEL,
                                     "style-class", "title",
                                     "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                     "y-expand", TRUE,
                                     NULL);
  self->header_subtitle = g_object_new (ST_TYPE_LABEL,
                                        "style-class", "subtitle",
                                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                        NULL);
  self->header_spacer = g_object_new (CLUTTER_TYPE_ACTOR, "x-expand", TRUE, NULL);

  side = header_side (self);
  clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (header_layout),
                              CLUTTER_ACTOR (self->header_icon), 0, 0, 1, 2);
  clutter_grid_layout_attach_next_to (CLUTTER_GRID_LAYOUT (header_layout),
                                      CLUTTER_ACTOR (self->header_title),
                                      CLUTTER_ACTOR (self->header_icon), side, 1, 1);
  clutter_grid_layout_attach_next_to (CLUTTER_GRID_LAYOUT (header_layout),
                                      self->header_spacer,
                                      CLUTTER_ACTOR (self->header_title), side, 1, 1);
  clutter_grid_layout_attach_next_to (CLUTTER_GRID_LAYOUT (header_layout),
                                      CLUTTER_ACTOR (self->header_subtitle),
                                      CLUTTER_ACTOR (self->header_title),
                                      CLUTTER_GRID_POSITION_BOTTOM, 1, 1);

  g_signal_connect_object (source, "notify::checked", G_CALLBACK (sync_checked), self,
                           G_CONNECT_SWAPPED);
  sync_checked (self);
}

static void
shell_quick_toggle_menu_class_init (ShellQuickToggleMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->constructed = shell_quick_toggle_menu_constructed;
  base_class->open = shell_quick_toggle_menu_open;
  base_class->close = shell_quick_toggle_menu_close;
}

static void
shell_quick_toggle_menu_init (ShellQuickToggleMenu *self)
{
}

/**
 * shell_quick_toggle_menu_new:
 * @source_actor: the toggle the menu belongs to
 *
 * Returns: a new #ShellQuickToggleMenu, which expands below @source_actor
 *   inside Quick Settings
 */
ShellQuickToggleMenu *
shell_quick_toggle_menu_new (ClutterActor *source_actor)
{
  return g_object_new (SHELL_TYPE_QUICK_TOGGLE_MENU,
                       "source-actor", source_actor,
                       "style-class", "quick-toggle-menu",
                       NULL);
}

static void
set_header_text (ShellQuickToggleMenu *self,
                 const char           *title,
                 const char           *subtitle)
{
  st_label_set_text (self->header_title, title);
  st_label_set_text (self->header_subtitle, subtitle ? subtitle : "");
  shell_actor_set_visible (CLUTTER_ACTOR (self->header_subtitle), subtitle && *subtitle);
  clutter_actor_show (self->header);
}

/**
 * shell_quick_toggle_menu_set_header:
 * @self: a #ShellQuickToggleMenu
 * @icon_name: the header icon
 * @title: the header title
 * @subtitle: (nullable): a line below the title
 */
void
shell_quick_toggle_menu_set_header (ShellQuickToggleMenu *self,
                                    const char           *icon_name,
                                    const char           *title,
                                    const char           *subtitle)
{
  st_icon_set_icon_name (self->header_icon, icon_name);
  set_header_text (self, title, subtitle);
}

/**
 * shell_quick_toggle_menu_set_header_gicon:
 * @self: a #ShellQuickToggleMenu
 * @gicon: the header icon
 * @title: the header title
 * @subtitle: (nullable): a line below the title
 */
void
shell_quick_toggle_menu_set_header_gicon (ShellQuickToggleMenu *self,
                                          GIcon                *gicon,
                                          const char           *title,
                                          const char           *subtitle)
{
  st_icon_set_gicon (self->header_icon, gicon);
  set_header_text (self, title, subtitle);
}

/**
 * shell_quick_toggle_menu_add_header_suffix:
 * @self: a #ShellQuickToggleMenu
 * @actor: an actor to show after the title, such as a spinner
 */
void
shell_quick_toggle_menu_add_header_suffix (ShellQuickToggleMenu *self,
                                           ClutterActor         *actor)
{
  ClutterGridLayout *layout = CLUTTER_GRID_LAYOUT (clutter_actor_get_layout_manager (self->header));
  ClutterGridPosition side = header_side (self);

  g_object_ref (self->header_spacer);
  clutter_actor_remove_child (self->header, self->header_spacer);
  clutter_grid_layout_attach_next_to (layout, actor, CLUTTER_ACTOR (self->header_title), side, 1, 1);
  clutter_grid_layout_attach_next_to (layout, self->header_spacer, actor, side, 1, 1);
  g_object_unref (self->header_spacer);
}

/* ShellQuickSettingsItem */

typedef struct
{
  ShellPopupMenuBase *menu;
  ShellPopupMenuManager *menu_manager;
  gboolean has_menu;
} ShellQuickSettingsItemPrivate;

enum {
  ITEM_PROP_0,
  ITEM_PROP_HAS_MENU,
  ITEM_PROP_MENU,
  ITEM_N_PROPS
};

static GParamSpec *item_props[ITEM_N_PROPS] = { NULL, };

G_DEFINE_TYPE_WITH_PRIVATE (ShellQuickSettingsItem, shell_quick_settings_item, ST_TYPE_BUTTON)

static void
shell_quick_settings_item_constructed (GObject *object)
{
  ShellQuickSettingsItem *self = SHELL_QUICK_SETTINGS_ITEM (object);
  ShellQuickSettingsItemPrivate *priv = shell_quick_settings_item_get_instance_private (self);

  G_OBJECT_CLASS (shell_quick_settings_item_parent_class)->constructed (object);

  if (priv->has_menu || SHELL_IS_QUICK_MENU_TOGGLE (self) || SHELL_IS_QUICK_SLIDER (self))
    {
      g_autoptr (ShellQuickToggleMenu) menu = shell_quick_toggle_menu_new (CLUTTER_ACTOR (self));

      priv->has_menu = TRUE;
      shell_quick_settings_item_set_menu (self, SHELL_POPUP_MENU_BASE (menu));
      clutter_actor_hide (shell_popup_menu_base_get_actor (priv->menu));

      priv->menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);
      shell_popup_menu_manager_add_menu (priv->menu_manager, priv->menu, -1);
    }
}

static void
shell_quick_settings_item_set_property (GObject      *object,
                                        guint         prop_id,
                                        const GValue *value,
                                        GParamSpec   *pspec)
{
  ShellQuickSettingsItem *self = SHELL_QUICK_SETTINGS_ITEM (object);
  ShellQuickSettingsItemPrivate *priv = shell_quick_settings_item_get_instance_private (self);

  switch (prop_id)
    {
    case ITEM_PROP_HAS_MENU:
      priv->has_menu = g_value_get_boolean (value);
      break;
    case ITEM_PROP_MENU:
      shell_quick_settings_item_set_menu (self, g_value_get_object (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_settings_item_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  ShellQuickSettingsItemPrivate *priv =
    shell_quick_settings_item_get_instance_private (SHELL_QUICK_SETTINGS_ITEM (object));

  switch (prop_id)
    {
    case ITEM_PROP_HAS_MENU:
      g_value_set_boolean (value, priv->has_menu);
      break;
    case ITEM_PROP_MENU:
      g_value_set_object (value, priv->menu);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_settings_item_dispose (GObject *object)
{
  ShellQuickSettingsItemPrivate *priv =
    shell_quick_settings_item_get_instance_private (SHELL_QUICK_SETTINGS_ITEM (object));

  g_clear_object (&priv->menu_manager);
  g_clear_object (&priv->menu);

  G_OBJECT_CLASS (shell_quick_settings_item_parent_class)->dispose (object);
}

static void
shell_quick_settings_item_class_init (ShellQuickSettingsItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_quick_settings_item_constructed;
  object_class->set_property = shell_quick_settings_item_set_property;
  object_class->get_property = shell_quick_settings_item_get_property;
  object_class->dispose = shell_quick_settings_item_dispose;

  /**
   * ShellQuickSettingsItem:has-menu:
   *
   * Whether the item gets a menu that expands below it.
   */
  item_props[ITEM_PROP_HAS_MENU] =
    g_param_spec_boolean ("has-menu", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  /**
   * ShellQuickSettingsItem:menu:
   *
   * The menu shown below the item in Quick Settings.
   */
  item_props[ITEM_PROP_MENU] =
    g_param_spec_object ("menu", NULL, NULL, SHELL_TYPE_POPUP_MENU_BASE,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, ITEM_N_PROPS, item_props);
}

static void
shell_quick_settings_item_init (ShellQuickSettingsItem *self)
{
}

/**
 * shell_quick_settings_item_get_menu:
 * @self: a #ShellQuickSettingsItem
 *
 * Returns: (transfer none) (nullable): the item's menu
 */
ShellPopupMenuBase *
shell_quick_settings_item_get_menu (ShellQuickSettingsItem *self)
{
  ShellQuickSettingsItemPrivate *priv = shell_quick_settings_item_get_instance_private (self);

  return priv->menu;
}

/**
 * shell_quick_settings_item_set_menu:
 * @self: a #ShellQuickSettingsItem
 * @menu: (nullable): the menu shown below the item
 */
void
shell_quick_settings_item_set_menu (ShellQuickSettingsItem *self,
                                    ShellPopupMenuBase     *menu)
{
  ShellQuickSettingsItemPrivate *priv = shell_quick_settings_item_get_instance_private (self);

  if (g_set_object (&priv->menu, menu))
    g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_MENU]);
}

/* Shared: an icon whose icon-name and gicon are the item's */

enum {
  ICON_PROP_ICON_NAME = 100,
  ICON_PROP_GICON,
};

/* icon-name is the item's own, shadowing StButton's: StButton would
 * replace the item's contents with a bare icon */
static void
install_icon_properties (GObjectClass *object_class)
{
  g_object_class_install_property (object_class, ICON_PROP_ICON_NAME,
                                   g_param_spec_string ("icon-name", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, ICON_PROP_GICON,
                                   g_param_spec_object ("gicon", NULL, NULL, G_TYPE_ICON,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
}

static void
forward_icon_notify (StIcon     *icon,
                     GParamSpec *pspec,
                     GObject    *owner)
{
  g_object_notify (owner, g_param_spec_get_name (pspec));
}

static void
link_icon (GObject *owner,
           GObject *icon)
{
  g_signal_connect_object (icon, "notify::icon-name", G_CALLBACK (forward_icon_notify), owner, 0);
  g_signal_connect_object (icon, "notify::gicon", G_CALLBACK (forward_icon_notify), owner, 0);
}

static gboolean
icon_set_property (GObject      *icon,
                   guint         prop_id,
                   const GValue *value)
{
  if (prop_id == ICON_PROP_ICON_NAME)
    g_object_set_property (icon, "icon-name", value);
  else if (prop_id == ICON_PROP_GICON)
    g_object_set_property (icon, "gicon", value);
  else
    return FALSE;
  return TRUE;
}

static gboolean
icon_get_property (GObject *icon,
                   guint    prop_id,
                   GValue  *value)
{
  if (prop_id == ICON_PROP_ICON_NAME)
    g_object_get_property (icon, "icon-name", value);
  else if (prop_id == ICON_PROP_GICON)
    g_object_get_property (icon, "gicon", value);
  else
    return FALSE;
  return TRUE;
}

static ClutterActor *
menu_button_new (const char *style_class)
{
  return g_object_new (ST_TYPE_BUTTON,
                       "style-class", style_class,
                       "child", g_object_new (ST_TYPE_ICON, "icon-name", "go-next-symbolic", NULL),
                       "can-focus", TRUE,
                       "x-expand", FALSE,
                       "y-expand", TRUE,
                       NULL);
}

static void
open_item_menu (ShellQuickSettingsItem *item)
{
  ShellPopupMenuBase *menu = shell_quick_settings_item_get_menu (item);

  if (menu)
    shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
}

/* ShellQuickToggle */

typedef struct
{
  StIcon *icon;
  StLabel *title;
  StLabel *subtitle;
} ShellQuickTogglePrivate;

enum {
  TOGGLE_PROP_0,
  TOGGLE_PROP_TITLE,
  TOGGLE_PROP_SUBTITLE,
  TOGGLE_PROP_ICON,
};

G_DEFINE_TYPE_WITH_PRIVATE (ShellQuickToggle, shell_quick_toggle, SHELL_TYPE_QUICK_SETTINGS_ITEM)

static void
shell_quick_toggle_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  ShellQuickTogglePrivate *priv = shell_quick_toggle_get_instance_private (SHELL_QUICK_TOGGLE (object));
  const char *text;

  if (icon_set_property (G_OBJECT (priv->icon), prop_id, value))
    return;

  switch (prop_id)
    {
    case TOGGLE_PROP_TITLE:
      st_label_set_text (priv->title, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    case TOGGLE_PROP_SUBTITLE:
      text = g_value_get_string (value);
      st_label_set_text (priv->subtitle, text);
      shell_actor_set_visible (CLUTTER_ACTOR (priv->subtitle), text != NULL);
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_toggle_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellQuickTogglePrivate *priv = shell_quick_toggle_get_instance_private (SHELL_QUICK_TOGGLE (object));

  if (icon_get_property (G_OBJECT (priv->icon), prop_id, value))
    return;

  switch (prop_id)
    {
    case TOGGLE_PROP_TITLE:
      g_value_set_string (value, st_label_get_text (priv->title));
      break;
    case TOGGLE_PROP_SUBTITLE:
      g_value_set_string (value, clutter_actor_is_visible (CLUTTER_ACTOR (priv->subtitle))
                                 ? st_label_get_text (priv->subtitle) : NULL);
      break;
    case TOGGLE_PROP_ICON:
      g_value_set_object (value, priv->icon);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_toggle_class_init (ShellQuickToggleClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_quick_toggle_set_property;
  object_class->get_property = shell_quick_toggle_get_property;

  g_object_class_install_property (object_class, TOGGLE_PROP_TITLE,
                                   g_param_spec_string ("title", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, TOGGLE_PROP_SUBTITLE,
                                   g_param_spec_string ("subtitle", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  /**
   * ShellQuickToggle:icon:
   *
   * The toggle's icon.
   */
  g_object_class_install_property (object_class, TOGGLE_PROP_ICON,
                                   g_param_spec_object ("icon", NULL, NULL, ST_TYPE_ICON,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
  install_icon_properties (object_class);
}

static void
shell_quick_toggle_init (ShellQuickToggle *self)
{
  ShellQuickTogglePrivate *priv = shell_quick_toggle_get_instance_private (self);
  ClutterActor *box, *title_box;
  AtkObject *accessible;

  st_widget_set_style_class_name (ST_WIDGET (self), "quick-toggle button");
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_TOGGLE_BUTTON);
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);

  box = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, NULL);
  st_bin_set_child (ST_BIN (self), box);

  priv->icon = g_object_new (ST_TYPE_ICON,
                             "style-class", "quick-toggle-icon",
                             "x-expand", FALSE,
                             NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (priv->icon));
  link_icon (G_OBJECT (self), G_OBJECT (priv->icon));

  priv->title = g_object_new (ST_TYPE_LABEL,
                              "style-class", "quick-toggle-title",
                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              "x-align", CLUTTER_ACTOR_ALIGN_START,
                              "x-expand", TRUE,
                              NULL);
  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (priv->title));
  clutter_text_set_ellipsize (st_label_get_clutter_text (priv->title),
                              PANGO_ELLIPSIZE_END);

  priv->subtitle = g_object_new (ST_TYPE_LABEL,
                                 "style-class", "quick-toggle-subtitle",
                                 "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                 "x-align", CLUTTER_ACTOR_ALIGN_START,
                                 "x-expand", TRUE,
                                 "visible", FALSE,
                                 NULL);
  accessible = clutter_actor_get_accessible (CLUTTER_ACTOR (self));
  if (accessible)
    atk_object_add_relationship (accessible, ATK_RELATION_DESCRIBED_BY,
                                 clutter_actor_get_accessible (CLUTTER_ACTOR (priv->subtitle)));

  title_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            "x-align", CLUTTER_ACTOR_ALIGN_START,
                            "x-expand", TRUE,
                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            NULL);
  clutter_actor_add_child (title_box, CLUTTER_ACTOR (priv->title));
  clutter_actor_add_child (title_box, CLUTTER_ACTOR (priv->subtitle));
  clutter_actor_add_child (box, title_box);
}

/* ShellQuickMenuToggle */

typedef struct
{
  ShellQuickToggle *contents;
  ClutterActor *menu_button;
  gboolean menu_enabled;
} ShellQuickMenuTogglePrivate;

enum {
  MT_PROP_0,
  MT_PROP_TITLE,
  MT_PROP_SUBTITLE,
  MT_PROP_MENU_ENABLED,
  MT_PROP_MENU_BUTTON_ACCESSIBLE_NAME,
};

G_DEFINE_TYPE_WITH_PRIVATE (ShellQuickMenuToggle, shell_quick_menu_toggle, SHELL_TYPE_QUICK_SETTINGS_ITEM)

static void
shell_quick_menu_toggle_set_property (GObject      *object,
                                      guint         prop_id,
                                      const GValue *value,
                                      GParamSpec   *pspec)
{
  ShellQuickMenuTogglePrivate *priv =
    shell_quick_menu_toggle_get_instance_private (SHELL_QUICK_MENU_TOGGLE (object));

  switch (prop_id)
    {
    case ICON_PROP_ICON_NAME:
      g_object_set_property (G_OBJECT (priv->contents), "icon-name", value);
      break;
    case ICON_PROP_GICON:
      g_object_set_property (G_OBJECT (priv->contents), "gicon", value);
      break;
    case MT_PROP_TITLE:
      g_object_set_property (G_OBJECT (priv->contents), "title", value);
      break;
    case MT_PROP_SUBTITLE:
      g_object_set_property (G_OBJECT (priv->contents), "subtitle", value);
      break;
    case MT_PROP_MENU_ENABLED:
      if (priv->menu_enabled != g_value_get_boolean (value))
        {
          priv->menu_enabled = g_value_get_boolean (value);
          shell_actor_set_visible (priv->menu_button, priv->menu_enabled);
          g_object_notify_by_pspec (object, pspec);
        }
      break;
    case MT_PROP_MENU_BUTTON_ACCESSIBLE_NAME:
      clutter_actor_set_accessible_name (priv->menu_button, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_menu_toggle_get_property (GObject    *object,
                                      guint       prop_id,
                                      GValue     *value,
                                      GParamSpec *pspec)
{
  ShellQuickMenuTogglePrivate *priv =
    shell_quick_menu_toggle_get_instance_private (SHELL_QUICK_MENU_TOGGLE (object));

  switch (prop_id)
    {
    case ICON_PROP_ICON_NAME:
      g_object_get_property (G_OBJECT (priv->contents), "icon-name", value);
      break;
    case ICON_PROP_GICON:
      g_object_get_property (G_OBJECT (priv->contents), "gicon", value);
      break;
    case MT_PROP_TITLE:
      g_object_get_property (G_OBJECT (priv->contents), "title", value);
      break;
    case MT_PROP_SUBTITLE:
      g_object_get_property (G_OBJECT (priv->contents), "subtitle", value);
      break;
    case MT_PROP_MENU_ENABLED:
      g_value_set_boolean (value, priv->menu_enabled);
      break;
    case MT_PROP_MENU_BUTTON_ACCESSIBLE_NAME:
      g_value_set_string (value, clutter_actor_get_accessible_name (priv->menu_button));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
on_contents_clicked (StButton             *contents,
                     int                   button,
                     ShellQuickMenuToggle *self)
{
  g_signal_emit_by_name (self, "clicked", button);
}

static void
emit_popup_menu (ShellQuickMenuToggle *self)
{
  g_signal_emit_by_name (self, "popup-menu");
}

static void
on_menu_toggle_popup_menu (ShellQuickMenuToggle *self)
{
  ShellQuickMenuTogglePrivate *priv = shell_quick_menu_toggle_get_instance_private (self);

  if (priv->menu_enabled)
    open_item_menu (SHELL_QUICK_SETTINGS_ITEM (self));
}

static void
forward_contents_notify (GObject              *contents,
                         GParamSpec           *pspec,
                         ShellQuickMenuToggle *self)
{
  g_object_notify (G_OBJECT (self), g_param_spec_get_name (pspec));
}

static void
shell_quick_menu_toggle_class_init (ShellQuickMenuToggleClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_quick_menu_toggle_set_property;
  object_class->get_property = shell_quick_menu_toggle_get_property;

  g_object_class_install_property (object_class, MT_PROP_TITLE,
                                   g_param_spec_string ("title", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, MT_PROP_SUBTITLE,
                                   g_param_spec_string ("subtitle", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  /**
   * ShellQuickMenuToggle:menu-enabled:
   *
   * Whether the arrow that opens the menu is shown.
   */
  g_object_class_install_property (object_class, MT_PROP_MENU_ENABLED,
                                   g_param_spec_boolean ("menu-enabled", NULL, NULL, TRUE,
                                                         G_PARAM_READWRITE |
                                                         G_PARAM_STATIC_STRINGS |
                                                         G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, MT_PROP_MENU_BUTTON_ACCESSIBLE_NAME,
                                   g_param_spec_string ("menu-button-accessible-name", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  install_icon_properties (object_class);
}

static void
shell_quick_menu_toggle_init (ShellQuickMenuToggle *self)
{
  ShellQuickMenuTogglePrivate *priv = shell_quick_menu_toggle_get_instance_private (self);
  ClutterActor *box, *separator;

  st_widget_set_style_class_name (ST_WIDGET (self), "quick-toggle-has-menu");
  priv->menu_enabled = TRUE;

  box = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, NULL);
  st_bin_set_child (ST_BIN (self), box);

  priv->contents = g_object_new (SHELL_TYPE_QUICK_TOGGLE, "x-expand", TRUE, NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (priv->contents));

  separator = g_object_new (ST_TYPE_WIDGET, "style-class", "quick-toggle-separator", NULL);
  clutter_actor_add_child (box, separator);

  priv->menu_button = menu_button_new ("quick-toggle-menu-button icon-button");
  clutter_actor_set_accessible_name (priv->menu_button, _("Open menu"));
  clutter_actor_add_child (box, priv->menu_button);

  g_object_bind_property (priv->menu_button, "visible", separator, "visible", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "toggle-mode", priv->contents, "toggle-mode", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "checked", priv->contents, "checked",
                          G_BINDING_SYNC_CREATE | G_BINDING_BIDIRECTIONAL);
  g_object_bind_property (self, "reactive", priv->menu_button, "reactive", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self, "checked", priv->menu_button, "checked", G_BINDING_SYNC_CREATE);

  g_signal_connect_object (priv->contents, "notify::title", G_CALLBACK (forward_contents_notify), self, 0);
  g_signal_connect_object (priv->contents, "notify::subtitle", G_CALLBACK (forward_contents_notify), self, 0);
  g_signal_connect_object (priv->contents, "notify::icon-name", G_CALLBACK (forward_contents_notify), self, 0);
  g_signal_connect_object (priv->contents, "notify::gicon", G_CALLBACK (forward_contents_notify), self, 0);

  g_signal_connect_object (priv->contents, "clicked", G_CALLBACK (on_contents_clicked), self, 0);
  g_signal_connect_object (priv->menu_button, "clicked", G_CALLBACK (open_item_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (priv->menu_button, "popup-menu", G_CALLBACK (emit_popup_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (priv->contents, "popup-menu", G_CALLBACK (emit_popup_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect (self, "popup-menu", G_CALLBACK (on_menu_toggle_popup_menu), NULL);
}

/* ShellQuickSlider */

typedef struct
{
  StIcon *icon;
  ClutterActor *icon_button;
  ShellSlider *slider;
  ClutterActor *slider_bin;
  ClutterActor *menu_button;
  gboolean menu_enabled;
} ShellQuickSliderPrivate;

enum {
  SL_PROP_0,
  SL_PROP_ICON_REACTIVE,
  SL_PROP_ICON_LABEL,
  SL_PROP_MENU_ENABLED,
  SL_PROP_MENU_BUTTON_ACCESSIBLE_NAME,
  SL_PROP_SLIDER,
};

enum {
  ICON_CLICKED,
  SL_N_SIGNALS
};

static guint slider_signals[SL_N_SIGNALS] = { 0, };

G_DEFINE_TYPE_WITH_PRIVATE (ShellQuickSlider, shell_quick_slider, SHELL_TYPE_QUICK_SETTINGS_ITEM)

static void
shell_quick_slider_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (SHELL_QUICK_SLIDER (object));
  gboolean b;

  if (icon_set_property (G_OBJECT (priv->icon), prop_id, value))
    return;

  switch (prop_id)
    {
    case SL_PROP_ICON_REACTIVE:
      b = g_value_get_boolean (value);
      clutter_actor_set_reactive (priv->icon_button, b);
      st_widget_set_can_focus (ST_WIDGET (priv->icon_button), b);
      g_object_notify_by_pspec (object, pspec);
      break;
    case SL_PROP_ICON_LABEL:
      clutter_actor_set_accessible_name (priv->icon_button, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    case SL_PROP_MENU_ENABLED:
      if (priv->menu_enabled != g_value_get_boolean (value))
        {
          priv->menu_enabled = g_value_get_boolean (value);
          shell_actor_set_visible (priv->menu_button, priv->menu_enabled);
          g_object_notify_by_pspec (object, pspec);
        }
      break;
    case SL_PROP_MENU_BUTTON_ACCESSIBLE_NAME:
      clutter_actor_set_accessible_name (priv->menu_button, g_value_get_string (value));
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_slider_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (SHELL_QUICK_SLIDER (object));

  if (icon_get_property (G_OBJECT (priv->icon), prop_id, value))
    return;

  switch (prop_id)
    {
    case SL_PROP_ICON_REACTIVE:
      g_value_set_boolean (value, clutter_actor_get_reactive (priv->icon_button));
      break;
    case SL_PROP_ICON_LABEL:
      g_value_set_string (value, clutter_actor_get_accessible_name (priv->icon_button));
      break;
    case SL_PROP_MENU_ENABLED:
      g_value_set_boolean (value, priv->menu_enabled);
      break;
    case SL_PROP_MENU_BUTTON_ACCESSIBLE_NAME:
      g_value_set_string (value, clutter_actor_get_accessible_name (priv->menu_button));
      break;
    case SL_PROP_SLIDER:
      g_value_set_object (value, priv->slider);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
on_icon_clicked (ShellQuickSlider *self)
{
  g_signal_emit (self, slider_signals[ICON_CLICKED], 0);
}

/* A non-interactive icon looks like a plain icon, not a disabled button */
static void
on_icon_button_reactive (ClutterActor *button)
{
  st_widget_remove_style_pseudo_class (ST_WIDGET (button), "insensitive");
}

static void
on_slider_focus_in (ShellQuickSlider *self)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (self);

  st_widget_add_style_pseudo_class (ST_WIDGET (priv->slider_bin), "focus");
}

static void
on_slider_focus_out (ShellQuickSlider *self)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (self);

  st_widget_remove_style_pseudo_class (ST_WIDGET (priv->slider_bin), "focus");
}

static void
on_slider_popup_menu (ShellQuickSlider *self)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (self);

  if (priv->menu_enabled)
    open_item_menu (SHELL_QUICK_SETTINGS_ITEM (self));
}

static void
shell_quick_slider_class_init (ShellQuickSliderClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_quick_slider_set_property;
  object_class->get_property = shell_quick_slider_get_property;

  /**
   * ShellQuickSlider:icon-reactive:
   *
   * Whether the icon is a button (e.g. to mute).
   */
  g_object_class_install_property (object_class, SL_PROP_ICON_REACTIVE,
                                   g_param_spec_boolean ("icon-reactive", NULL, NULL, FALSE,
                                                         G_PARAM_READWRITE |
                                                         G_PARAM_STATIC_STRINGS |
                                                         G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, SL_PROP_ICON_LABEL,
                                   g_param_spec_string ("icon-label", NULL, NULL, "",
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, SL_PROP_MENU_ENABLED,
                                   g_param_spec_boolean ("menu-enabled", NULL, NULL, FALSE,
                                                         G_PARAM_READWRITE |
                                                         G_PARAM_STATIC_STRINGS |
                                                         G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, SL_PROP_MENU_BUTTON_ACCESSIBLE_NAME,
                                   g_param_spec_string ("menu-button-accessible-name", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS |
                                                        G_PARAM_EXPLICIT_NOTIFY));
  g_object_class_install_property (object_class, SL_PROP_SLIDER,
                                   g_param_spec_object ("slider", NULL, NULL, SHELL_TYPE_SLIDER,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
  install_icon_properties (object_class);

  /**
   * ShellQuickSlider::icon-clicked:
   *
   * The icon was clicked while #ShellQuickSlider:icon-reactive.
   */
  slider_signals[ICON_CLICKED] =
    g_signal_new ("icon-clicked", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_quick_slider_init (ShellQuickSlider *self)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (self);
  ClutterActor *box;

  st_widget_set_style_class_name (ST_WIDGET (self), "quick-slider");
  st_widget_set_can_focus (ST_WIDGET (self), FALSE);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), FALSE);

  box = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, NULL);
  st_bin_set_child (ST_BIN (self), box);

  priv->icon = ST_ICON (st_icon_new ());
  link_icon (G_OBJECT (self), G_OBJECT (priv->icon));
  priv->icon_button = g_object_new (ST_TYPE_BUTTON,
                                    "child", priv->icon,
                                    "style-class", "icon-button flat",
                                    "can-focus", FALSE,
                                    "reactive", FALSE,
                                    "x-expand", FALSE,
                                    "y-expand", TRUE,
                                    NULL);
  g_signal_connect_object (priv->icon_button, "clicked", G_CALLBACK (on_icon_clicked), self, G_CONNECT_SWAPPED);
  g_signal_connect (priv->icon_button, "notify::reactive", G_CALLBACK (on_icon_button_reactive), NULL);
  on_icon_button_reactive (priv->icon_button);
  clutter_actor_add_child (box, priv->icon_button);

  priv->slider = shell_slider_new (0);
  priv->slider_bin = g_object_new (ST_TYPE_BIN,
                                   "style-class", "slider-bin",
                                   "child", priv->slider,
                                   "reactive", TRUE,
                                   "x-expand", TRUE,
                                   "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                   NULL);
  clutter_actor_add_child (box, priv->slider_bin);
  g_signal_connect_object (priv->slider, "key-focus-in", G_CALLBACK (on_slider_focus_in), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (priv->slider, "key-focus-out", G_CALLBACK (on_slider_focus_out), self, G_CONNECT_SWAPPED);

  priv->menu_button = menu_button_new ("icon-button flat");
  clutter_actor_set_accessible_name (priv->menu_button, _("Open menu"));
  clutter_actor_hide (priv->menu_button);
  clutter_actor_add_child (box, priv->menu_button);
  g_signal_connect_object (priv->menu_button, "clicked", G_CALLBACK (open_item_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (priv->slider, "popup-menu", G_CALLBACK (on_slider_popup_menu), self, G_CONNECT_SWAPPED);
}

/**
 * shell_quick_slider_get_slider:
 * @self: a #ShellQuickSlider
 *
 * Returns: (transfer none): the slider
 */
ShellSlider *
shell_quick_slider_get_slider (ShellQuickSlider *self)
{
  ShellQuickSliderPrivate *priv = shell_quick_slider_get_instance_private (self);

  return priv->slider;
}

/* ShellQuickSettingsLayout */

#define SHELL_TYPE_QUICK_SETTINGS_LAYOUT_META (shell_quick_settings_layout_meta_get_type ())
G_DECLARE_FINAL_TYPE (ShellQuickSettingsLayoutMeta, shell_quick_settings_layout_meta,
                      SHELL, QUICK_SETTINGS_LAYOUT_META, ClutterLayoutMeta)

struct _ShellQuickSettingsLayoutMeta
{
  ClutterLayoutMeta parent_instance;

  int column_span;
};

G_DEFINE_FINAL_TYPE (ShellQuickSettingsLayoutMeta, shell_quick_settings_layout_meta, CLUTTER_TYPE_LAYOUT_META)

enum {
  META_PROP_0,
  META_PROP_COLUMN_SPAN,
};

static void
shell_quick_settings_layout_meta_set_property (GObject      *object,
                                               guint         prop_id,
                                               const GValue *value,
                                               GParamSpec   *pspec)
{
  ShellQuickSettingsLayoutMeta *self = SHELL_QUICK_SETTINGS_LAYOUT_META (object);

  if (prop_id == META_PROP_COLUMN_SPAN)
    {
      self->column_span = g_value_get_int (value);
      clutter_layout_manager_layout_changed (clutter_layout_meta_get_manager (CLUTTER_LAYOUT_META (self)));
    }
  else
    {
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_quick_settings_layout_meta_get_property (GObject    *object,
                                               guint       prop_id,
                                               GValue     *value,
                                               GParamSpec *pspec)
{
  if (prop_id == META_PROP_COLUMN_SPAN)
    g_value_set_int (value, SHELL_QUICK_SETTINGS_LAYOUT_META (object)->column_span);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_quick_settings_layout_meta_class_init (ShellQuickSettingsLayoutMetaClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_quick_settings_layout_meta_set_property;
  object_class->get_property = shell_quick_settings_layout_meta_get_property;

  g_object_class_install_property (object_class, META_PROP_COLUMN_SPAN,
                                   g_param_spec_int ("column-span", NULL, NULL, 1, G_MAXINT32, 1,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void
shell_quick_settings_layout_meta_init (ShellQuickSettingsLayoutMeta *self)
{
  self->column_span = 1;
}

#define SHELL_TYPE_QUICK_SETTINGS_LAYOUT (shell_quick_settings_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellQuickSettingsLayout, shell_quick_settings_layout,
                      SHELL, QUICK_SETTINGS_LAYOUT, ClutterLayoutManager)

/* The grid of items. The overlay is a placeholder as tall as the open
 * toggle menu; it goes below the row of the toggle whose menu is open. */
struct _ShellQuickSettingsLayout
{
  ClutterLayoutManager parent_instance;

  ClutterActor *container;  /* weak */
  ClutterActor *overlay;
  int row_spacing;
  int column_spacing;
  int n_columns;
};

G_DEFINE_FINAL_TYPE (ShellQuickSettingsLayout, shell_quick_settings_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static int
column_span (ShellQuickSettingsLayout *self,
             ClutterActor             *container,
             ClutterActor             *child)
{
  ShellQuickSettingsLayoutMeta *meta = SHELL_QUICK_SETTINGS_LAYOUT_META (
    clutter_layout_manager_get_child_meta (CLUTTER_LAYOUT_MANAGER (self), container, child));

  return CLAMP (meta->column_span, 1, self->n_columns);
}

/* Visible children, grouped in rows; each row is a GPtrArray */
static GPtrArray *
get_rows (ShellQuickSettingsLayout *self,
          ClutterActor             *container)
{
  GPtrArray *rows = g_ptr_array_new_with_free_func ((GDestroyNotify) g_ptr_array_unref);
  GPtrArray *row = NULL;
  ClutterActor *child;
  int line_index = 0;

  for (child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      int span;

      if (!clutter_actor_is_visible (child) || child == self->overlay)
        continue;

      span = column_span (self, container, child);

      if (line_index == 0 || line_index + span > self->n_columns)
        {
          row = g_ptr_array_new ();
          g_ptr_array_add (rows, row);
          if (line_index + span > self->n_columns)
            line_index = 0;
        }

      g_ptr_array_add (row, child);
      line_index = (line_index + span) % self->n_columns;
    }

  return rows;
}

static void
row_height (GPtrArray *row,
            float     *min_p,
            float     *nat_p)
{
  float min = 0, nat = 0;

  for (guint i = 0; i < row->len; i++)
    {
      float child_min, child_nat;

      clutter_actor_get_preferred_height (g_ptr_array_index (row, i), -1, &child_min, &child_nat);
      min = MAX (min, child_min);
      nat = MAX (nat, child_nat);
    }

  if (min_p)
    *min_p = min;
  if (nat_p)
    *nat_p = nat;
}

static void
shell_quick_settings_layout_get_preferred_width (ClutterLayoutManager *manager,
                                                 ClutterActor         *container,
                                                 float                 for_height,
                                                 float                *min_p,
                                                 float                *nat_p)
{
  ShellQuickSettingsLayout *self = SHELL_QUICK_SETTINGS_LAYOUT (manager);
  float min = 0, nat = 0, spacing;
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (container); child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;
      int span;

      if (child == self->overlay)
        continue;

      clutter_actor_get_preferred_width (child, -1, &child_min, &child_nat);
      span = column_span (self, container, child);
      min = MAX (min, child_min / span);
      nat = MAX (nat, child_nat / span);
    }

  spacing = (self->n_columns - 1) * self->column_spacing;
  if (min_p)
    *min_p = self->n_columns * min + spacing;
  if (nat_p)
    *nat_p = self->n_columns * nat + spacing;
}

static void
shell_quick_settings_layout_get_preferred_height (ClutterLayoutManager *manager,
                                                  ClutterActor         *container,
                                                  float                 for_width,
                                                  float                *min_p,
                                                  float                *nat_p)
{
  ShellQuickSettingsLayout *self = SHELL_QUICK_SETTINGS_LAYOUT (manager);
  g_autoptr (GPtrArray) rows = get_rows (self, container);
  float min = 0, nat = 0, spacing;

  if (self->overlay)
    clutter_actor_get_preferred_height (self->overlay, for_width, &min, &nat);

  spacing = rows->len > 0 ? (rows->len - 1) * self->row_spacing : 0;
  min += spacing;
  nat += spacing;

  for (guint i = 0; i < rows->len; i++)
    {
      float row_min, row_nat;

      row_height (g_ptr_array_index (rows, i), &row_min, &row_nat);
      min += row_min;
      nat += row_nat;
    }

  if (min_p)
    *min_p = min;
  if (nat_p)
    *nat_p = nat;
}

static gboolean
row_has_open_menu (GPtrArray *row)
{
  for (guint i = 0; i < row->len; i++)
    {
      ClutterActor *child = g_ptr_array_index (row, i);
      ShellPopupMenuBase *menu;
      ClutterActor *menu_actor;

      if (!SHELL_IS_QUICK_SETTINGS_ITEM (child))
        continue;

      menu = shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (child));
      menu_actor = menu ? shell_popup_menu_base_get_actor (menu) : NULL;
      if (menu_actor && clutter_actor_is_visible (menu_actor))
        return TRUE;
    }

  return FALSE;
}

static void
shell_quick_settings_layout_allocate (ClutterLayoutManager  *manager,
                                      ClutterActor          *container,
                                      const ClutterActorBox *box)
{
  ShellQuickSettingsLayout *self = SHELL_QUICK_SETTINGS_LAYOUT (manager);
  g_autoptr (GPtrArray) rows = get_rows (self, container);
  float width = clutter_actor_box_get_width (box);
  float overlay_height = 0, child_width, y;
  gboolean rtl = clutter_actor_get_text_direction (container) == CLUTTER_TEXT_DIRECTION_RTL;

  if (self->overlay)
    {
      clutter_actor_get_preferred_height (self->overlay, width, NULL, &overlay_height);
      clutter_actor_allocate_available_size (self->overlay, 0, 0, width, overlay_height);
    }

  child_width = floorf ((width - (self->n_columns - 1) * self->column_spacing) / self->n_columns);

  y = box->y1;
  for (guint r = 0; r < rows->len; r++)
    {
      GPtrArray *row = g_ptr_array_index (rows, r);
      float row_nat;
      int line_index = 0;

      row_height (row, NULL, &row_nat);

      for (guint i = 0; i < row->len; i++)
        {
          ClutterActor *child = g_ptr_array_index (row, i);
          int span = column_span (self, container, child);
          float w = child_width * span + self->column_spacing * (span - 1);
          float x = box->x1 + line_index * (child_width + self->column_spacing);
          ClutterActorBox child_box;

          if (rtl)
            x = box->x2 - w - x;

          clutter_actor_box_init (&child_box, x, y, x + w, y + row_nat);
          clutter_actor_allocate (child, &child_box);

          line_index = (line_index + span) % self->n_columns;
        }

      y += row_nat + self->row_spacing;

      if (row_has_open_menu (row))
        y += overlay_height;
    }
}

static GType
shell_quick_settings_layout_get_child_meta_type (ClutterLayoutManager *manager)
{
  return SHELL_TYPE_QUICK_SETTINGS_LAYOUT_META;
}

static void
on_container_style_changed (StWidget                 *container,
                            ShellQuickSettingsLayout *self)
{
  StThemeNode *node = st_widget_get_theme_node (container);
  gboolean changed = FALSE;
  double length;

  if (st_theme_node_lookup_length (node, "spacing-rows", FALSE, &length))
    {
      self->row_spacing = (int) length;
      changed = TRUE;
    }
  if (st_theme_node_lookup_length (node, "spacing-columns", FALSE, &length))
    {
      self->column_spacing = (int) length;
      changed = TRUE;
    }

  if (changed)
    clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
shell_quick_settings_layout_set_container (ClutterLayoutManager *manager,
                                           ClutterActor         *container)
{
  ShellQuickSettingsLayout *self = SHELL_QUICK_SETTINGS_LAYOUT (manager);

  if (self->container)
    g_signal_handlers_disconnect_by_func (self->container, on_container_style_changed, self);

  g_set_weak_pointer (&self->container, container);

  if (container)
    g_signal_connect (container, "style-changed", G_CALLBACK (on_container_style_changed), self);

  CLUTTER_LAYOUT_MANAGER_CLASS (shell_quick_settings_layout_parent_class)->set_container (manager, container);
}

static void
shell_quick_settings_layout_dispose (GObject *object)
{
  ShellQuickSettingsLayout *self = SHELL_QUICK_SETTINGS_LAYOUT (object);

  if (self->container)
    g_signal_handlers_disconnect_by_func (self->container, on_container_style_changed, self);
  g_clear_weak_pointer (&self->container);
  g_clear_object (&self->overlay);

  G_OBJECT_CLASS (shell_quick_settings_layout_parent_class)->dispose (object);
}

static void
shell_quick_settings_layout_class_init (ShellQuickSettingsLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  object_class->dispose = shell_quick_settings_layout_dispose;
  layout_class->get_preferred_width = shell_quick_settings_layout_get_preferred_width;
  layout_class->get_preferred_height = shell_quick_settings_layout_get_preferred_height;
  layout_class->allocate = shell_quick_settings_layout_allocate;
  layout_class->get_child_meta_type = shell_quick_settings_layout_get_child_meta_type;
  layout_class->set_container = shell_quick_settings_layout_set_container;
}

static void
shell_quick_settings_layout_init (ShellQuickSettingsLayout *self)
{
  self->n_columns = 1;
}

/* ShellQuickSettingsMenu */

struct _ShellQuickSettingsMenu
{
  ShellPopupMenu parent_instance;

  int n_columns;
  ClutterActor *grid;
  ClutterActor *overlay;
  ClutterConstraint *x_constraint;
  ClutterConstraint *y_constraint;
  ShellPopupMenuBase *active_menu;  /* weak */
  guint offset_later_id;
};

enum {
  QS_PROP_0,
  QS_PROP_N_COLUMNS,
};

G_DEFINE_FINAL_TYPE (ShellQuickSettingsMenu, shell_quick_settings_menu, SHELL_TYPE_POPUP_MENU)

static MetaLaters *
get_laters (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  return meta_compositor_get_laters (meta_display_get_compositor (display));
}

/* The overlay follows the grid, including spacing from actors in between */
static gboolean
update_overlay_offset (gpointer data)
{
  ShellQuickSettingsMenu *self = data;
  ClutterActor *bp = CLUTTER_ACTOR (shell_popup_menu_get_box_pointer (SHELL_POPUP_MENU (self)));
  graphene_point3d_t origin = GRAPHENE_POINT3D_INIT (0, 0, 0), offset;

  self->offset_later_id = 0;

  clutter_actor_apply_relative_transform_to_point (self->grid, bp, &origin, &offset);
  clutter_bind_constraint_set_offset (CLUTTER_BIND_CONSTRAINT (self->x_constraint), offset.x);
  clutter_bind_constraint_set_offset (CLUTTER_BIND_CONSTRAINT (self->y_constraint), offset.y);
  return G_SOURCE_REMOVE;
}

static void
queue_overlay_offset (ShellQuickSettingsMenu *self)
{
  if (!self->offset_later_id)
    self->offset_later_id = meta_laters_add (get_laters (), META_LATER_BEFORE_REDRAW,
                                             update_overlay_offset, self, NULL);
}

static void
on_dim_done (ClutterActor *actor,
             gboolean      finished,
             gpointer      user_data)
{
  ClutterActorMeta *effect = CLUTTER_ACTOR_META (clutter_actor_get_effect (actor, "dim"));

  if (effect)
    clutter_actor_meta_set_enabled (effect, GPOINTER_TO_INT (user_data));
}

static void
set_dimmed (ShellQuickSettingsMenu *self,
            gboolean                dim)
{
  ClutterActor *bp = CLUTTER_ACTOR (shell_popup_menu_get_box_pointer (SHELL_POPUP_MENU (self)));
  ClutterEffect *effect = clutter_actor_get_effect (bp, "dim");
  g_auto (GValue) value = G_VALUE_INIT;
  uint8_t level = (uint8_t) (127 * (1 + (dim ? DIM_BRIGHTNESS : 0)));
  CoglColor color = { level, level, level, 255 };

  if (!effect)
    return;

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (effect), TRUE);
  g_value_init (&value, COGL_TYPE_COLOR);
  g_value_set_boxed (&value, &color);
  shell_ease_property (bp, "@effects.dim.brightness", &value,
                       SHELL_QUICK_SETTINGS_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                       on_dim_done, GINT_TO_POINTER (dim));
}

static void
on_item_menu_open_state_changed (ShellPopupMenuBase     *menu,
                                 gboolean                open,
                                 ShellQuickSettingsMenu *self)
{
  set_dimmed (self, open);
  g_set_weak_pointer (&self->active_menu, open ? menu : NULL);
}

static void
complete_add_item (ShellQuickSettingsMenu *self,
                   ClutterActor           *item,
                   int                     span)
{
  ShellPopupMenuBase *menu;

  clutter_layout_manager_child_set (clutter_actor_get_layout_manager (self->grid),
                                    self->grid, item, "column-span", span, NULL);

  if (!SHELL_IS_QUICK_SETTINGS_ITEM (item))
    return;

  menu = shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (item));
  if (!menu)
    return;

  clutter_actor_add_child (self->overlay, shell_popup_menu_base_get_actor (menu));
  g_signal_connect_object (menu, "open-state-changed",
                           G_CALLBACK (on_item_menu_open_state_changed), self, 0);
}

static gboolean
shell_quick_settings_menu_close (ShellPopupMenuBase  *base,
                                 ShellPopupAnimation  animation)
{
  ShellQuickSettingsMenu *self = SHELL_QUICK_SETTINGS_MENU (base);

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_quick_settings_menu_parent_class)->close (base, animation))
    return FALSE;

  if (self->active_menu)
    shell_popup_menu_base_close (self->active_menu, animation);
  return TRUE;
}

static void
on_menu_closed (ShellPopupMenuBase *base)
{
  clutter_actor_hide (shell_popup_menu_base_get_actor (base));
}

static void
shell_quick_settings_menu_constructed (GObject *object)
{
  ShellQuickSettingsMenu *self = SHELL_QUICK_SETTINGS_MENU (object);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (object);
  ClutterActor *bp, *actor, *placeholder, *box;
  ShellQuickSettingsLayout *layout;
  StBin *bin;

  G_OBJECT_CLASS (shell_quick_settings_menu_parent_class)->constructed (object);

  bp = CLUTTER_ACTOR (shell_popup_menu_get_box_pointer (SHELL_POPUP_MENU (self)));
  box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (base));

  actor = g_object_new (ST_TYPE_WIDGET, "reactive", TRUE, "width", 0.0f, "height", 0.0f, NULL);
  shell_popup_menu_base_set_actor (base, actor);
  clutter_actor_add_child (actor, bp);
  /* Undo the box pointer's own keyboard handling */
  st_widget_set_keynav_flags (ST_WIDGET (bp), ST_KEYNAV_FLAG_NONE);
  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (actor));

  g_signal_connect (self, "menu-closed", G_CALLBACK (on_menu_closed), NULL);

  clutter_actor_add_effect_with_name (bp, "dim", clutter_brightness_contrast_effect_new ());
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (clutter_actor_get_effect (bp, "dim")), FALSE);
  st_widget_add_style_class_name (ST_WIDGET (box), "quick-settings");

  /* Layer for the toggle menus, above the grid */
  self->overlay = g_object_new (CLUTTER_TYPE_ACTOR, "layout-manager", clutter_bin_layout_new (), NULL);

  /* Keeps room in the grid for the open menu */
  placeholder = g_object_new (CLUTTER_TYPE_ACTOR, NULL);
  clutter_actor_add_constraint (placeholder, clutter_bind_constraint_new (self->overlay, CLUTTER_BIND_HEIGHT, 0));

  layout = g_object_new (SHELL_TYPE_QUICK_SETTINGS_LAYOUT, NULL);
  layout->overlay = g_object_ref (placeholder);
  layout->n_columns = MAX (self->n_columns, 1);
  self->grid = g_object_new (ST_TYPE_WIDGET,
                             "style-class", "quick-settings-grid",
                             "layout-manager", layout,
                             NULL);
  clutter_actor_add_child (box, self->grid);
  clutter_actor_add_child (self->grid, placeholder);

  self->x_constraint = clutter_bind_constraint_new (bp, CLUTTER_BIND_X, 0);
  self->y_constraint = clutter_bind_constraint_new (bp, CLUTTER_BIND_Y, 0);

  bin = shell_box_pointer_get_bin (SHELL_BOX_POINTER (bp));
  g_signal_connect_object (self->grid, "notify::x", G_CALLBACK (queue_overlay_offset), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->grid, "notify::y", G_CALLBACK (queue_overlay_offset), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (box, "notify::x", G_CALLBACK (queue_overlay_offset), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (box, "notify::y", G_CALLBACK (queue_overlay_offset), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (bin, "notify::x", G_CALLBACK (queue_overlay_offset), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (bin, "notify::y", G_CALLBACK (queue_overlay_offset), self, G_CONNECT_SWAPPED);

  clutter_actor_add_constraint (self->overlay, self->x_constraint);
  clutter_actor_add_constraint (self->overlay, self->y_constraint);
  clutter_actor_add_constraint (self->overlay, clutter_bind_constraint_new (self->grid, CLUTTER_BIND_WIDTH, 0));

  clutter_actor_add_child (actor, self->overlay);
}

static void
shell_quick_settings_menu_set_property (GObject      *object,
                                        guint         prop_id,
                                        const GValue *value,
                                        GParamSpec   *pspec)
{
  if (prop_id == QS_PROP_N_COLUMNS)
    SHELL_QUICK_SETTINGS_MENU (object)->n_columns = g_value_get_int (value);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_quick_settings_menu_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  if (prop_id == QS_PROP_N_COLUMNS)
    g_value_set_int (value, SHELL_QUICK_SETTINGS_MENU (object)->n_columns);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_quick_settings_menu_dispose (GObject *object)
{
  ShellQuickSettingsMenu *self = SHELL_QUICK_SETTINGS_MENU (object);

  if (self->offset_later_id)
    {
      meta_laters_remove (get_laters (), self->offset_later_id);
      self->offset_later_id = 0;
    }
  g_clear_weak_pointer (&self->active_menu);

  G_OBJECT_CLASS (shell_quick_settings_menu_parent_class)->dispose (object);
}

static void
shell_quick_settings_menu_class_init (ShellQuickSettingsMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->constructed = shell_quick_settings_menu_constructed;
  object_class->set_property = shell_quick_settings_menu_set_property;
  object_class->get_property = shell_quick_settings_menu_get_property;
  object_class->dispose = shell_quick_settings_menu_dispose;
  base_class->close = shell_quick_settings_menu_close;

  g_object_class_install_property (object_class, QS_PROP_N_COLUMNS,
                                   g_param_spec_int ("n-columns", NULL, NULL, 1, G_MAXINT32, 1,
                                                     G_PARAM_READWRITE |
                                                     G_PARAM_CONSTRUCT_ONLY |
                                                     G_PARAM_STATIC_STRINGS));
}

static void
shell_quick_settings_menu_init (ShellQuickSettingsMenu *self)
{
  self->n_columns = 1;
}

/**
 * shell_quick_settings_menu_new:
 * @source_actor: the top bar button
 * @n_columns: columns in the grid
 *
 * Returns: a new #ShellQuickSettingsMenu
 */
ShellQuickSettingsMenu *
shell_quick_settings_menu_new (ClutterActor *source_actor,
                               int           n_columns)
{
  return g_object_new (SHELL_TYPE_QUICK_SETTINGS_MENU,
                       "source-actor", source_actor,
                       "arrow-alignment", 0.0f,
                       "arrow-side", ST_SIDE_TOP,
                       "n-columns", n_columns,
                       NULL);
}

/**
 * shell_quick_settings_menu_add_item:
 * @self: a #ShellQuickSettingsMenu
 * @item: an item for the grid
 * @column_span: how many columns it takes
 */
void
shell_quick_settings_menu_add_item (ShellQuickSettingsMenu *self,
                                    ClutterActor           *item,
                                    int                     column_span)
{
  clutter_actor_add_child (self->grid, item);
  complete_add_item (self, item, column_span);
}

/**
 * shell_quick_settings_menu_insert_item_before:
 * @self: a #ShellQuickSettingsMenu
 * @item: an item for the grid
 * @sibling: the item to insert it before
 * @column_span: how many columns it takes
 */
void
shell_quick_settings_menu_insert_item_before (ShellQuickSettingsMenu *self,
                                              ClutterActor           *item,
                                              ClutterActor           *sibling,
                                              int                     column_span)
{
  clutter_actor_insert_child_below (self->grid, item, sibling);
  complete_add_item (self, item, column_span);
}

/**
 * shell_quick_settings_menu_get_first_item:
 * @self: a #ShellQuickSettingsMenu
 *
 * Returns: (transfer none) (nullable): the first child of the grid
 */
ClutterActor *
shell_quick_settings_menu_get_first_item (ShellQuickSettingsMenu *self)
{
  return clutter_actor_get_first_child (self->grid);
}

/* ShellSystemIndicator */

typedef struct
{
  GPtrArray *items;
} ShellSystemIndicatorPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellSystemIndicator, shell_system_indicator, ST_TYPE_BOX_LAYOUT)

static void
sync_indicators_visible (ShellSystemIndicator *self)
{
  ClutterActor *child;
  gboolean visible = FALSE;

  for (child = clutter_actor_get_first_child (CLUTTER_ACTOR (self)); child && !visible;
       child = clutter_actor_get_next_sibling (child))
    visible = clutter_actor_is_visible (child);

  shell_actor_set_visible (CLUTTER_ACTOR (self), visible);
}

static void
shell_system_indicator_finalize (GObject *object)
{
  ShellSystemIndicatorPrivate *priv =
    shell_system_indicator_get_instance_private (SHELL_SYSTEM_INDICATOR (object));

  g_ptr_array_unref (priv->items);

  G_OBJECT_CLASS (shell_system_indicator_parent_class)->finalize (object);
}

static void
shell_system_indicator_dispose (GObject *object)
{
  ShellSystemIndicatorPrivate *priv =
    shell_system_indicator_get_instance_private (SHELL_SYSTEM_INDICATOR (object));

  g_ptr_array_set_size (priv->items, 0);

  G_OBJECT_CLASS (shell_system_indicator_parent_class)->dispose (object);
}

static void
shell_system_indicator_class_init (ShellSystemIndicatorClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_system_indicator_dispose;
  object_class->finalize = shell_system_indicator_finalize;
}

static void
shell_system_indicator_init (ShellSystemIndicator *self)
{
  ShellSystemIndicatorPrivate *priv = shell_system_indicator_get_instance_private (self);

  priv->items = g_ptr_array_new_with_free_func (g_object_unref);

  st_widget_set_style_class_name (ST_WIDGET (self), "panel-status-indicators-box");
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), TRUE);
  clutter_actor_hide (CLUTTER_ACTOR (self));
}

/**
 * shell_system_indicator_add_indicator:
 * @self: a #ShellSystemIndicator
 *
 * Adds an icon to the indicator; the indicator shows while any of its
 * icons does.
 *
 * Returns: (transfer none): the new icon
 */
StIcon *
shell_system_indicator_add_indicator (ShellSystemIndicator *self)
{
  ClutterActor *icon = g_object_new (ST_TYPE_ICON, "style-class", "system-status-icon", NULL);

  clutter_actor_add_child (CLUTTER_ACTOR (self), icon);
  g_signal_connect_object (icon, "notify::visible", G_CALLBACK (sync_indicators_visible),
                           self, G_CONNECT_SWAPPED);
  sync_indicators_visible (self);
  return ST_ICON (icon);
}

/**
 * shell_system_indicator_add_quick_settings_item:
 * @self: a #ShellSystemIndicator
 * @item: an item the indicator contributes to Quick Settings
 */
void
shell_system_indicator_add_quick_settings_item (ShellSystemIndicator *self,
                                                ClutterActor         *item)
{
  ShellSystemIndicatorPrivate *priv = shell_system_indicator_get_instance_private (self);

  g_ptr_array_add (priv->items, g_object_ref_sink (item));
}

/**
 * shell_system_indicator_get_quick_settings_items:
 * @self: a #ShellSystemIndicator
 *
 * Returns: (transfer container) (element-type ClutterActor): the items the
 *   indicator contributes to Quick Settings
 */
GList *
shell_system_indicator_get_quick_settings_items (ShellSystemIndicator *self)
{
  ShellSystemIndicatorPrivate *priv = shell_system_indicator_get_instance_private (self);
  GList *items = NULL;

  for (guint i = priv->items->len; i > 0; i--)
    items = g_list_prepend (items, g_ptr_array_index (priv->items, i - 1));

  return items;
}

/**
 * shell_quick_settings_menu_find_for_actor:
 * @actor: an actor
 *
 * Finds the Quick Settings menu @actor is part of, such as an item or a
 * toggle's menu item.
 *
 * Returns: (transfer none) (nullable): the enclosing #ShellQuickSettingsMenu
 */
ShellQuickSettingsMenu *
shell_quick_settings_menu_find_for_actor (ClutterActor *actor)
{
  g_return_val_if_fail (CLUTTER_IS_ACTOR (actor), NULL);

  for (; actor; actor = clutter_actor_get_parent (actor))
    {
      ShellPopupMenuBase *menu = shell_popup_menu_base_get_for_actor (actor);

      if (SHELL_IS_QUICK_SETTINGS_MENU (menu))
        return SHELL_QUICK_SETTINGS_MENU (menu);
    }

  return NULL;
}
