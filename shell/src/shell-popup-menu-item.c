/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellPopupBaseMenuItem:
 *
 * The base of the items in popup menus: hover and keyboard selection,
 * activation by click, Space or Return, sensitivity that follows the parent
 * menu, and an optional ornament (radio dot or check mark).
 */

#include "config.h"

#include "shell-ease.h"
#include "shell-enum-types.h"
#include "shell-popup-menu-private.h"
#include "shell-switch.h"

/* ShellPopupBaseMenuItem */

typedef struct
{
  StIcon *ornament_icon;
  ClutterAction *click_gesture;
  ShellPopupMenuBase *parent_menu;   /* weak */
  ShellPopupOrnament ornament;
  gboolean active;
  gboolean interactive;
  gboolean activatable;
  gboolean select_on_hover;
  gboolean sensitive;
} ShellPopupBaseMenuItemPrivate;

enum {
  ITEM_PROP_0,
  ITEM_PROP_ACTIVE,
  ITEM_PROP_SENSITIVE,
  ITEM_PROP_INTERACTIVE,
  ITEM_PROP_ACTIVATABLE,
  ITEM_PROP_SELECT_ON_HOVER,
  ITEM_PROP_ORNAMENT,
  ITEM_N_PROPS
};

enum {
  ITEM_ACTIVATE,
  ITEM_N_SIGNALS
};

static GParamSpec *item_props[ITEM_N_PROPS] = { NULL, };
static guint item_signals[ITEM_N_SIGNALS] = { 0, };

G_DEFINE_TYPE_WITH_PRIVATE (ShellPopupBaseMenuItem, shell_popup_base_menu_item, ST_TYPE_BOX_LAYOUT)

static void
update_ornament_style (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  /* Image items put the ornament after the label, needing no extra room */
  if (SHELL_IS_POPUP_IMAGE_MENU_ITEM (self))
    return;

  if (priv->ornament == SHELL_POPUP_ORNAMENT_CHECK ||
      priv->ornament == SHELL_POPUP_ORNAMENT_NONE)
    st_widget_add_style_class_name (ST_WIDGET (self), "popup-ornamented-menu-item");
  else
    st_widget_remove_style_class_name (ST_WIDGET (self), "popup-ornamented-menu-item");
}

static void
on_recognize (ClutterGesture         *gesture,
              ShellPopupBaseMenuItem *self)
{
  shell_popup_base_menu_item_activate (self, (ClutterEvent *) clutter_get_current_event ());
}

static void
on_pressed_changed (ClutterActor           *gesture,
                    GParamSpec             *pspec,
                    ShellPopupBaseMenuItem *self)
{
  if (clutter_press_gesture_get_pressed (CLUTTER_PRESS_GESTURE (gesture)))
    st_widget_add_style_pseudo_class (ST_WIDGET (self), "active");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self), "active");
}

static gboolean
on_activate_binding (GObject             *object,
                     const char          *action,
                     guint                keyval,
                     ClutterModifierType  mods,
                     gpointer             data)
{
  ShellPopupBaseMenuItem *self = SHELL_POPUP_BASE_MENU_ITEM (object);
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  if (!priv->activatable)
    return CLUTTER_EVENT_PROPAGATE;

  shell_popup_base_menu_item_activate (self, (ClutterEvent *) clutter_get_current_event ());
  return CLUTTER_EVENT_STOP;
}

static void
shell_popup_base_menu_item_real_activate (ShellPopupBaseMenuItem *self,
                                          ClutterEvent           *event)
{
  g_signal_emit (self, item_signals[ITEM_ACTIVATE], 0, event);
}

static void
shell_popup_base_menu_item_real_set_parent_menu (ShellPopupBaseMenuItem *self,
                                                 ShellPopupMenuBase     *menu)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  g_set_weak_pointer (&priv->parent_menu, menu);
}

static gboolean
shell_popup_base_menu_item_real_sync_sensitive (ShellPopupBaseMenuItem *self)
{
  gboolean sensitive = shell_popup_base_menu_item_get_sensitive (self);

  clutter_actor_set_reactive (CLUTTER_ACTOR (self), sensitive);
  st_widget_set_can_focus (ST_WIDGET (self), sensitive);
  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_SENSITIVE]);
  return sensitive;
}

static void
shell_popup_base_menu_item_key_focus_in (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_popup_base_menu_item_parent_class)->key_focus_in (actor);
  shell_popup_base_menu_item_set_active (SHELL_POPUP_BASE_MENU_ITEM (actor), TRUE);
}

static void
shell_popup_base_menu_item_key_focus_out (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_popup_base_menu_item_parent_class)->key_focus_out (actor);
  shell_popup_base_menu_item_set_active (SHELL_POPUP_BASE_MENU_ITEM (actor), FALSE);
}

static void
shell_popup_base_menu_item_constructed (GObject *object)
{
  ShellPopupBaseMenuItem *self = SHELL_POPUP_BASE_MENU_ITEM (object);
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);
  gboolean reactive = priv->interactive;

  G_OBJECT_CLASS (shell_popup_base_menu_item_parent_class)->constructed (object);

  clutter_actor_set_reactive (CLUTTER_ACTOR (self), reactive);
  st_widget_set_track_hover (ST_WIDGET (self), reactive);
  priv->activatable = priv->activatable && reactive;

  priv->click_gesture = clutter_click_gesture_new ();
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->click_gesture), priv->activatable);
  g_signal_connect (priv->click_gesture, "recognize", G_CALLBACK (on_recognize), self);
  g_signal_connect (priv->click_gesture, "notify::pressed", G_CALLBACK (on_pressed_changed), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), priv->click_gesture);

  if (!priv->activatable)
    st_widget_add_style_class_name (ST_WIDGET (self), "popup-inactive-menu-item");

  if (reactive && priv->select_on_hover)
    g_object_bind_property (self, "hover", self, "active", G_BINDING_SYNC_CREATE);
}

static void
shell_popup_base_menu_item_set_property (GObject      *object,
                                         guint         prop_id,
                                         const GValue *value,
                                         GParamSpec   *pspec)
{
  ShellPopupBaseMenuItem *self = SHELL_POPUP_BASE_MENU_ITEM (object);
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  switch (prop_id)
    {
    case ITEM_PROP_ACTIVE:
      shell_popup_base_menu_item_set_active (self, g_value_get_boolean (value));
      break;
    case ITEM_PROP_SENSITIVE:
      shell_popup_base_menu_item_set_sensitive (self, g_value_get_boolean (value));
      break;
    case ITEM_PROP_INTERACTIVE:
      priv->interactive = g_value_get_boolean (value);
      break;
    case ITEM_PROP_ACTIVATABLE:
      priv->activatable = g_value_get_boolean (value);
      break;
    case ITEM_PROP_SELECT_ON_HOVER:
      priv->select_on_hover = g_value_get_boolean (value);
      break;
    case ITEM_PROP_ORNAMENT:
      shell_popup_base_menu_item_set_ornament (self, g_value_get_enum (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_base_menu_item_get_property (GObject    *object,
                                         guint       prop_id,
                                         GValue     *value,
                                         GParamSpec *pspec)
{
  ShellPopupBaseMenuItem *self = SHELL_POPUP_BASE_MENU_ITEM (object);
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  switch (prop_id)
    {
    case ITEM_PROP_ACTIVE:
      g_value_set_boolean (value, priv->active);
      break;
    case ITEM_PROP_SENSITIVE:
      g_value_set_boolean (value, shell_popup_base_menu_item_get_sensitive (self));
      break;
    case ITEM_PROP_INTERACTIVE:
      g_value_set_boolean (value, priv->interactive);
      break;
    case ITEM_PROP_ACTIVATABLE:
      g_value_set_boolean (value, priv->activatable);
      break;
    case ITEM_PROP_SELECT_ON_HOVER:
      g_value_set_boolean (value, priv->select_on_hover);
      break;
    case ITEM_PROP_ORNAMENT:
      g_value_set_enum (value, priv->ornament);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_base_menu_item_dispose (GObject *object)
{
  ShellPopupBaseMenuItem *self = SHELL_POPUP_BASE_MENU_ITEM (object);
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  g_clear_weak_pointer (&priv->parent_menu);

  G_OBJECT_CLASS (shell_popup_base_menu_item_parent_class)->dispose (object);
}

static void
shell_popup_base_menu_item_class_init (ShellPopupBaseMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->constructed = shell_popup_base_menu_item_constructed;
  object_class->set_property = shell_popup_base_menu_item_set_property;
  object_class->get_property = shell_popup_base_menu_item_get_property;
  object_class->dispose = shell_popup_base_menu_item_dispose;
  actor_class->key_focus_in = shell_popup_base_menu_item_key_focus_in;
  actor_class->key_focus_out = shell_popup_base_menu_item_key_focus_out;

  klass->activate = shell_popup_base_menu_item_real_activate;
  klass->set_parent_menu = shell_popup_base_menu_item_real_set_parent_menu;
  klass->sync_sensitive = shell_popup_base_menu_item_real_sync_sensitive;

  /**
   * ShellPopupBaseMenuItem:active:
   *
   * Whether the item is selected (hovered or focused).
   */
  item_props[ITEM_PROP_ACTIVE] =
    g_param_spec_boolean ("active", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);

  /**
   * ShellPopupBaseMenuItem:sensitive:
   *
   * Whether the item can be activated; reads %FALSE while the parent menu
   * is insensitive.
   */
  item_props[ITEM_PROP_SENSITIVE] =
    g_param_spec_boolean ("sensitive", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);

  /**
   * ShellPopupBaseMenuItem:interactive:
   *
   * Whether the item reacts to the pointer at all; a non-interactive item
   * is neither hovered nor activated.
   */
  item_props[ITEM_PROP_INTERACTIVE] =
    g_param_spec_boolean ("interactive", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  /**
   * ShellPopupBaseMenuItem:activatable:
   *
   * Whether clicking or pressing Space/Return activates the item.
   */
  item_props[ITEM_PROP_ACTIVATABLE] =
    g_param_spec_boolean ("activatable", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  /**
   * ShellPopupBaseMenuItem:select-on-hover:
   *
   * Whether hovering the item selects it.
   */
  item_props[ITEM_PROP_SELECT_ON_HOVER] =
    g_param_spec_boolean ("select-on-hover", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  /**
   * ShellPopupBaseMenuItem:ornament:
   *
   * The ornament shown before the item's content.
   */
  item_props[ITEM_PROP_ORNAMENT] =
    g_param_spec_enum ("ornament", NULL, NULL,
                       SHELL_TYPE_POPUP_ORNAMENT, SHELL_POPUP_ORNAMENT_HIDDEN,
                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);

  g_object_class_install_properties (object_class, ITEM_N_PROPS, item_props);

  /**
   * ShellPopupBaseMenuItem::activate:
   * @self: the item
   * @event: (nullable): the event that activated it
   */
  item_signals[ITEM_ACTIVATE] =
    g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1,
                  CLUTTER_TYPE_EVENT | G_SIGNAL_TYPE_STATIC_SCOPE);

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "activate", CLUTTER_KEY_space, 0,
                                       G_CALLBACK (on_activate_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "activate", CLUTTER_KEY_Return, 0,
                                       G_CALLBACK (on_activate_binding), NULL, NULL);
}

static void
shell_popup_base_menu_item_init (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  priv->interactive = TRUE;
  priv->activatable = TRUE;
  priv->select_on_hover = TRUE;
  priv->sensitive = TRUE;
  priv->ornament = SHELL_POPUP_ORNAMENT_NONE;

  st_widget_set_style_class_name (ST_WIDGET (self), "popup-menu-item");
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_MENU_ITEM);

  priv->ornament_icon = ST_ICON (st_icon_new ());
  st_widget_set_style_class_name (ST_WIDGET (priv->ornament_icon), "popup-menu-ornament");
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (priv->ornament_icon));
  shell_popup_base_menu_item_set_ornament (self, SHELL_POPUP_ORNAMENT_HIDDEN);
}

/**
 * shell_popup_base_menu_item_activate:
 * @self: a #ShellPopupBaseMenuItem
 * @event: (nullable): the event that activates it
 */
void
shell_popup_base_menu_item_activate (ShellPopupBaseMenuItem *self,
                                     ClutterEvent           *event)
{
  g_return_if_fail (SHELL_IS_POPUP_BASE_MENU_ITEM (self));

  SHELL_POPUP_BASE_MENU_ITEM_GET_CLASS (self)->activate (self, event);
}

gboolean
shell_popup_base_menu_item_get_active (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  return priv->active;
}

void
shell_popup_base_menu_item_set_active (ShellPopupBaseMenuItem *self,
                                       gboolean                active)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  active = !!active;
  if (priv->active == active)
    return;

  priv->active = active;
  if (active)
    {
      st_widget_add_style_pseudo_class (ST_WIDGET (self), "selected");
      if (st_widget_get_can_focus (ST_WIDGET (self)))
        clutter_actor_grab_key_focus (CLUTTER_ACTOR (self));
    }
  else
    {
      st_widget_remove_style_pseudo_class (ST_WIDGET (self), "selected");
      /* A press that moved on to another item never released here */
      st_widget_remove_style_pseudo_class (ST_WIDGET (self), "active");
    }

  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_ACTIVE]);
}

gboolean
shell_popup_base_menu_item_get_sensitive (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);
  gboolean parent_sensitive = TRUE;

  if (priv->parent_menu)
    parent_sensitive = shell_popup_menu_base_get_sensitive (priv->parent_menu);

  return priv->activatable && priv->sensitive && parent_sensitive;
}

void
shell_popup_base_menu_item_set_sensitive (ShellPopupBaseMenuItem *self,
                                          gboolean                sensitive)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  sensitive = !!sensitive;
  if (priv->sensitive == sensitive)
    return;

  priv->sensitive = sensitive;
  shell_popup_base_menu_item_sync_sensitive (self);
}

/**
 * shell_popup_base_menu_item_sync_sensitive:
 * @self: a #ShellPopupBaseMenuItem
 *
 * Applies the item's sensitivity, after it or its parent menu changed.
 *
 * Returns: whether the item is sensitive
 */
gboolean
shell_popup_base_menu_item_sync_sensitive (ShellPopupBaseMenuItem *self)
{
  return SHELL_POPUP_BASE_MENU_ITEM_GET_CLASS (self)->sync_sensitive (self);
}

ShellPopupOrnament
shell_popup_base_menu_item_get_ornament (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  return priv->ornament;
}

void
shell_popup_base_menu_item_set_ornament (ShellPopupBaseMenuItem *self,
                                         ShellPopupOrnament      ornament)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  const char *icon_name = "";
  gboolean checked = FALSE;

  if (priv->ornament == ornament)
    return;

  priv->ornament = ornament;

  switch (ornament)
    {
    case SHELL_POPUP_ORNAMENT_DOT:
      icon_name = "ornament-dot-checked-symbolic";
      checked = TRUE;
      break;
    case SHELL_POPUP_ORNAMENT_NO_DOT:
      icon_name = "ornament-dot-unchecked-symbolic";
      break;
    case SHELL_POPUP_ORNAMENT_CHECK:
      icon_name = "ornament-check-symbolic";
      checked = TRUE;
      break;
    case SHELL_POPUP_ORNAMENT_NONE:
    case SHELL_POPUP_ORNAMENT_HIDDEN:
      break;
    }

  st_icon_set_icon_name (priv->ornament_icon, icon_name);
  if (checked)
    clutter_actor_add_accessible_state (actor, ATK_STATE_CHECKED);
  else
    clutter_actor_remove_accessible_state (actor, ATK_STATE_CHECKED);

  shell_actor_set_visible (CLUTTER_ACTOR (priv->ornament_icon),
                             ornament != SHELL_POPUP_ORNAMENT_HIDDEN);
  update_ornament_style (self);

  g_object_notify_by_pspec (G_OBJECT (self), item_props[ITEM_PROP_ORNAMENT]);
}

gboolean
shell_popup_base_menu_item_get_activatable (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  return priv->activatable;
}

/**
 * shell_popup_base_menu_item_get_parent_menu:
 * @self: a #ShellPopupBaseMenuItem
 *
 * Returns: (transfer none) (nullable): the menu the item was added to
 */
ShellPopupMenuBase *
shell_popup_base_menu_item_get_parent_menu (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  return priv->parent_menu;
}

/**
 * shell_popup_base_menu_item_set_parent_menu:
 * @self: a #ShellPopupBaseMenuItem
 * @menu: (nullable): the menu the item belongs to
 */
void
shell_popup_base_menu_item_set_parent_menu (ShellPopupBaseMenuItem *self,
                                            ShellPopupMenuBase     *menu)
{
  SHELL_POPUP_BASE_MENU_ITEM_GET_CLASS (self)->set_parent_menu (self, menu);
}

/**
 * shell_popup_base_menu_item_get_top_menu:
 * @self: a #ShellPopupBaseMenuItem
 *
 * Returns: (transfer none): the outermost menu holding the item, or the
 *   item itself when it is in no menu
 */
GObject *
shell_popup_base_menu_item_get_top_menu (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  if (priv->parent_menu)
    return G_OBJECT (shell_popup_menu_base_get_top_menu (priv->parent_menu));

  return G_OBJECT (self);
}

/**
 * shell_popup_base_menu_item_get_ornament_icon:
 * @self: a #ShellPopupBaseMenuItem
 *
 * Returns: (transfer none): the icon showing the ornament
 */
StIcon *
shell_popup_base_menu_item_get_ornament_icon (ShellPopupBaseMenuItem *self)
{
  ShellPopupBaseMenuItemPrivate *priv = shell_popup_base_menu_item_get_instance_private (self);

  return priv->ornament_icon;
}

/* Shared by the items with a text label */

enum {
  TEXT_PROP_0,
  TEXT_PROP_TEXT,
  TEXT_PROP_LABEL,
  TEXT_PROP_ICON,
};

static StLabel *
add_label (StBoxLayout *box,
           const char  *style_class)
{
  ClutterActor *label = CLUTTER_ACTOR (st_label_new (NULL));

  if (style_class)
    st_widget_set_style_class_name (ST_WIDGET (label), style_class);
  clutter_actor_set_y_expand (label, TRUE);
  clutter_actor_set_y_align (label, CLUTTER_ACTOR_ALIGN_CENTER);
  clutter_actor_add_child (CLUTTER_ACTOR (box), label);
  st_widget_set_label_actor (ST_WIDGET (box), label);
  return ST_LABEL (label);
}

static void
install_text_property (GObjectClass *object_class)
{
  g_object_class_install_property (object_class, TEXT_PROP_TEXT,
                                   g_param_spec_string ("text", NULL, NULL, NULL,
                                                        G_PARAM_READWRITE |
                                                        G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (object_class, TEXT_PROP_LABEL,
                                   g_param_spec_object ("label", NULL, NULL, ST_TYPE_LABEL,
                                                        G_PARAM_READABLE |
                                                        G_PARAM_STATIC_STRINGS));
}

static void
install_icon_property (GObjectClass *object_class)
{
  g_object_class_install_property (object_class, TEXT_PROP_ICON,
                                   g_param_spec_object ("icon", NULL, NULL, ST_TYPE_ICON,
                                                        G_PARAM_READABLE |
                                                        G_PARAM_STATIC_STRINGS));
}

/* ShellPopupMenuItem */

typedef struct
{
  StLabel *label;
} ShellPopupMenuItemPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellPopupMenuItem, shell_popup_menu_item, SHELL_TYPE_POPUP_BASE_MENU_ITEM)

static void
shell_popup_menu_item_set_property (GObject      *object,
                                    guint         prop_id,
                                    const GValue *value,
                                    GParamSpec   *pspec)
{
  ShellPopupMenuItemPrivate *priv =
    shell_popup_menu_item_get_instance_private (SHELL_POPUP_MENU_ITEM (object));

  if (prop_id == TEXT_PROP_TEXT)
    st_label_set_text (priv->label, g_value_get_string (value));
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_popup_menu_item_get_property (GObject    *object,
                                    guint       prop_id,
                                    GValue     *value,
                                    GParamSpec *pspec)
{
  ShellPopupMenuItemPrivate *priv =
    shell_popup_menu_item_get_instance_private (SHELL_POPUP_MENU_ITEM (object));

  if (prop_id == TEXT_PROP_TEXT)
    g_value_set_string (value, st_label_get_text (priv->label));
  else if (prop_id == TEXT_PROP_LABEL)
    g_value_set_object (value, priv->label);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_popup_menu_item_class_init (ShellPopupMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_popup_menu_item_set_property;
  object_class->get_property = shell_popup_menu_item_get_property;
  install_text_property (object_class);
}

static void
shell_popup_menu_item_init (ShellPopupMenuItem *self)
{
  ShellPopupMenuItemPrivate *priv = shell_popup_menu_item_get_instance_private (self);

  priv->label = add_label (ST_BOX_LAYOUT (self), NULL);
}

/**
 * shell_popup_menu_item_new:
 * @text: (nullable): the label
 *
 * Returns: a new #ShellPopupMenuItem
 */
ShellPopupMenuItem *
shell_popup_menu_item_new (const char *text)
{
  return g_object_new (SHELL_TYPE_POPUP_MENU_ITEM, "text", text, NULL);
}

/**
 * shell_popup_menu_item_get_label:
 * @self: a #ShellPopupMenuItem
 *
 * Returns: (transfer none): the label
 */
StLabel *
shell_popup_menu_item_get_label (ShellPopupMenuItem *self)
{
  ShellPopupMenuItemPrivate *priv = shell_popup_menu_item_get_instance_private (self);

  return priv->label;
}

/* ShellPopupSeparatorMenuItem */

struct _ShellPopupSeparatorMenuItem
{
  ShellPopupBaseMenuItem parent_instance;

  StLabel *label;
};

G_DEFINE_FINAL_TYPE (ShellPopupSeparatorMenuItem, shell_popup_separator_menu_item,
                     SHELL_TYPE_POPUP_BASE_MENU_ITEM)

static void
sync_separator_label (ShellPopupSeparatorMenuItem *self)
{
  const char *text = st_label_get_text (self->label);

  shell_actor_set_visible (CLUTTER_ACTOR (self->label), text && *text);
}

static void
shell_popup_separator_menu_item_set_property (GObject      *object,
                                              guint         prop_id,
                                              const GValue *value,
                                              GParamSpec   *pspec)
{
  ShellPopupSeparatorMenuItem *self = SHELL_POPUP_SEPARATOR_MENU_ITEM (object);

  if (prop_id == TEXT_PROP_TEXT)
    st_label_set_text (self->label, g_value_get_string (value) ?: "");
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_popup_separator_menu_item_get_property (GObject    *object,
                                              guint       prop_id,
                                              GValue     *value,
                                              GParamSpec *pspec)
{
  ShellPopupSeparatorMenuItem *self = SHELL_POPUP_SEPARATOR_MENU_ITEM (object);

  if (prop_id == TEXT_PROP_TEXT)
    g_value_set_string (value, st_label_get_text (self->label));
  else if (prop_id == TEXT_PROP_LABEL)
    g_value_set_object (value, self->label);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_popup_separator_menu_item_class_init (ShellPopupSeparatorMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_popup_separator_menu_item_set_property;
  object_class->get_property = shell_popup_separator_menu_item_get_property;
  install_text_property (object_class);
}

static void
shell_popup_separator_menu_item_init (ShellPopupSeparatorMenuItem *self)
{
  ClutterActor *separator;

  self->label = ST_LABEL (st_label_new (""));
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->label));
  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (self->label));
  g_signal_connect_swapped (self->label, "notify::text",
                            G_CALLBACK (sync_separator_label), self);
  sync_separator_label (self);

  separator = g_object_new (ST_TYPE_WIDGET,
                            "style-class", "popup-separator-menu-item-separator",
                            "x-expand", TRUE,
                            "y-expand", TRUE,
                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), separator);
}

/**
 * shell_popup_separator_menu_item_new:
 * @text: (nullable): a heading shown in the separator
 *
 * Returns: a new #ShellPopupSeparatorMenuItem
 */
ShellPopupSeparatorMenuItem *
shell_popup_separator_menu_item_new (const char *text)
{
  ShellPopupSeparatorMenuItem *self = g_object_new (SHELL_TYPE_POPUP_SEPARATOR_MENU_ITEM,
                                                    "interactive", FALSE,
                                                    "can-focus", FALSE,
                                                    "accessible-role", ATK_ROLE_SEPARATOR,
                                                    "text", text,
                                                    NULL);

  st_widget_add_style_class_name (ST_WIDGET (self), "popup-separator-menu-item");
  return self;
}

/**
 * shell_popup_separator_menu_item_get_label:
 * @self: a #ShellPopupSeparatorMenuItem
 *
 * Returns: (transfer none): the heading label
 */
StLabel *
shell_popup_separator_menu_item_get_label (ShellPopupSeparatorMenuItem *self)
{
  return self->label;
}

/* ShellPopupSwitchMenuItem */

typedef struct
{
  StLabel *label;
  ShellSwitch *toggle_switch;
  StBin *status_bin;
  StLabel *status_label;
} ShellPopupSwitchMenuItemPrivate;

enum {
  SWITCH_PROP_0,
  SWITCH_PROP_TEXT,
  SWITCH_PROP_STATE,
  SWITCH_PROP_LABEL,
  SWITCH_N_PROPS
};

enum {
  SWITCH_TOGGLED,
  SWITCH_N_SIGNALS
};

static GParamSpec *switch_props[SWITCH_N_PROPS] = { NULL, };
static guint switch_signals[SWITCH_N_SIGNALS] = { 0, };

G_DEFINE_TYPE_WITH_PRIVATE (ShellPopupSwitchMenuItem, shell_popup_switch_menu_item,
                            SHELL_TYPE_POPUP_BASE_MENU_ITEM)

static void
check_accessible_state (ShellPopupSwitchMenuItem *self)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (clutter_actor_get_accessible_role (actor) == ATK_ROLE_CHECK_MENU_ITEM &&
      shell_switch_get_state (priv->toggle_switch))
    clutter_actor_add_accessible_state (actor, ATK_STATE_CHECKED);
  else
    clutter_actor_remove_accessible_state (actor, ATK_STATE_CHECKED);
}

static void
on_switch_toggled (ShellPopupSwitchMenuItem *self)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  g_signal_emit (self, switch_signals[SWITCH_TOGGLED], 0,
                 shell_switch_get_state (priv->toggle_switch));
  g_object_notify_by_pspec (G_OBJECT (self), switch_props[SWITCH_PROP_STATE]);
  check_accessible_state (self);
}

static void
shell_popup_switch_menu_item_activate (ShellPopupBaseMenuItem *item,
                                       ClutterEvent           *event)
{
  ShellPopupSwitchMenuItem *self = SHELL_POPUP_SWITCH_MENU_ITEM (item);
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  if (clutter_actor_is_mapped (CLUTTER_ACTOR (priv->toggle_switch)))
    shell_popup_switch_menu_item_toggle (self);

  /* Space toggles the switch without closing the menu */
  if (event &&
      clutter_event_type (event) == CLUTTER_KEY_PRESS &&
      clutter_event_get_key_symbol (event) == CLUTTER_KEY_space)
    return;

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (shell_popup_switch_menu_item_parent_class)->activate (item, event);
}

static void
shell_popup_switch_menu_item_set_property (GObject      *object,
                                           guint         prop_id,
                                           const GValue *value,
                                           GParamSpec   *pspec)
{
  ShellPopupSwitchMenuItem *self = SHELL_POPUP_SWITCH_MENU_ITEM (object);
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  switch (prop_id)
    {
    case SWITCH_PROP_TEXT:
      st_label_set_text (priv->label, g_value_get_string (value));
      break;
    case SWITCH_PROP_STATE:
      shell_popup_switch_menu_item_set_state (self, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_switch_menu_item_get_property (GObject    *object,
                                           guint       prop_id,
                                           GValue     *value,
                                           GParamSpec *pspec)
{
  ShellPopupSwitchMenuItem *self = SHELL_POPUP_SWITCH_MENU_ITEM (object);
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  switch (prop_id)
    {
    case SWITCH_PROP_TEXT:
      g_value_set_string (value, st_label_get_text (priv->label));
      break;
    case SWITCH_PROP_STATE:
      g_value_set_boolean (value, shell_switch_get_state (priv->toggle_switch));
      break;
    case SWITCH_PROP_LABEL:
      g_value_set_object (value, priv->label);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void shell_popup_switch_menu_item_dispose (GObject *object);

static void
shell_popup_switch_menu_item_class_init (ShellPopupSwitchMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupBaseMenuItemClass *item_class = SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass);

  object_class->set_property = shell_popup_switch_menu_item_set_property;
  object_class->get_property = shell_popup_switch_menu_item_get_property;
  object_class->dispose = shell_popup_switch_menu_item_dispose;
  item_class->activate = shell_popup_switch_menu_item_activate;

  switch_props[SWITCH_PROP_TEXT] =
    g_param_spec_string ("text", NULL, NULL, NULL,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  /**
   * ShellPopupSwitchMenuItem:state:
   *
   * Whether the switch is on.
   */
  switch_props[SWITCH_PROP_STATE] =
    g_param_spec_boolean ("state", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  switch_props[SWITCH_PROP_LABEL] =
    g_param_spec_object ("label", NULL, NULL, ST_TYPE_LABEL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, SWITCH_N_PROPS, switch_props);

  /**
   * ShellPopupSwitchMenuItem::toggled:
   * @self: the item
   * @state: the new state
   */
  switch_signals[SWITCH_TOGGLED] =
    g_signal_new ("toggled", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_popup_switch_menu_item_init (ShellPopupSwitchMenuItem *self)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  priv->label = add_label (ST_BOX_LAYOUT (self), NULL);

  priv->toggle_switch = g_object_ref_sink (shell_switch_new (FALSE));
  g_signal_connect_swapped (priv->toggle_switch, "notify::state",
                            G_CALLBACK (on_switch_toggled), self);
  g_object_bind_property (self, "reactive", priv->toggle_switch, "reactive",
                          G_BINDING_SYNC_CREATE);

  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_CHECK_MENU_ITEM);
  check_accessible_state (self);

  priv->status_bin = ST_BIN (st_bin_new ());
  clutter_actor_set_x_align (CLUTTER_ACTOR (priv->status_bin), CLUTTER_ACTOR_ALIGN_END);
  clutter_actor_set_x_expand (CLUTTER_ACTOR (priv->status_bin), TRUE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (priv->status_bin));

  priv->status_label = g_object_ref_sink (g_object_new (ST_TYPE_LABEL,
                                                        "text", "",
                                                        "style-class", "popup-status-menu-item",
                                                        "y-expand", TRUE,
                                                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                                        NULL));
  st_bin_set_child (priv->status_bin, CLUTTER_ACTOR (priv->toggle_switch));
}

static void
shell_popup_switch_menu_item_dispose (GObject *object)
{
  ShellPopupSwitchMenuItemPrivate *priv =
    shell_popup_switch_menu_item_get_instance_private (SHELL_POPUP_SWITCH_MENU_ITEM (object));

  g_clear_object (&priv->toggle_switch);
  g_clear_object (&priv->status_label);

  G_OBJECT_CLASS (shell_popup_switch_menu_item_parent_class)->dispose (object);
}

/**
 * shell_popup_switch_menu_item_new:
 * @text: (nullable): the label
 * @active: the initial state
 *
 * Returns: a new #ShellPopupSwitchMenuItem
 */
ShellPopupSwitchMenuItem *
shell_popup_switch_menu_item_new (const char *text,
                                  gboolean    active)
{
  return g_object_new (SHELL_TYPE_POPUP_SWITCH_MENU_ITEM,
                       "text", text,
                       "state", active,
                       NULL);
}

/**
 * shell_popup_switch_menu_item_get_label:
 * @self: a #ShellPopupSwitchMenuItem
 *
 * Returns: (transfer none): the label
 */
StLabel *
shell_popup_switch_menu_item_get_label (ShellPopupSwitchMenuItem *self)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  return priv->label;
}

gboolean
shell_popup_switch_menu_item_get_state (ShellPopupSwitchMenuItem *self)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  return shell_switch_get_state (priv->toggle_switch);
}

void
shell_popup_switch_menu_item_set_state (ShellPopupSwitchMenuItem *self,
                                        gboolean                  state)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  shell_switch_set_state (priv->toggle_switch, state);
}

void
shell_popup_switch_menu_item_toggle (ShellPopupSwitchMenuItem *self)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);

  shell_switch_toggle (priv->toggle_switch);
}

/**
 * shell_popup_switch_menu_item_set_status:
 * @self: a #ShellPopupSwitchMenuItem
 * @text: (nullable): a status shown instead of the switch, or %NULL for the switch
 */
void
shell_popup_switch_menu_item_set_status (ShellPopupSwitchMenuItem *self,
                                         const char               *text)
{
  ShellPopupSwitchMenuItemPrivate *priv = shell_popup_switch_menu_item_get_instance_private (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (text)
    {
      st_label_set_text (priv->status_label, text);
      st_bin_set_child (priv->status_bin, CLUTTER_ACTOR (priv->status_label));
      clutter_actor_set_reactive (actor, FALSE);
      clutter_actor_set_accessible_role (actor, ATK_ROLE_MENU_ITEM);
    }
  else
    {
      st_bin_set_child (priv->status_bin, CLUTTER_ACTOR (priv->toggle_switch));
      clutter_actor_set_reactive (actor, TRUE);
      clutter_actor_set_accessible_role (actor, ATK_ROLE_CHECK_MENU_ITEM);
    }
  check_accessible_state (self);
}

/* ShellPopupImageMenuItem */

typedef struct
{
  StIcon *icon;
  StLabel *label;
} ShellPopupImageMenuItemPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellPopupImageMenuItem, shell_popup_image_menu_item,
                            SHELL_TYPE_POPUP_BASE_MENU_ITEM)

static void
shell_popup_image_menu_item_set_property (GObject      *object,
                                          guint         prop_id,
                                          const GValue *value,
                                          GParamSpec   *pspec)
{
  ShellPopupImageMenuItemPrivate *priv =
    shell_popup_image_menu_item_get_instance_private (SHELL_POPUP_IMAGE_MENU_ITEM (object));

  if (prop_id == TEXT_PROP_TEXT)
    st_label_set_text (priv->label, g_value_get_string (value));
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_popup_image_menu_item_get_property (GObject    *object,
                                          guint       prop_id,
                                          GValue     *value,
                                          GParamSpec *pspec)
{
  ShellPopupImageMenuItemPrivate *priv =
    shell_popup_image_menu_item_get_instance_private (SHELL_POPUP_IMAGE_MENU_ITEM (object));

  if (prop_id == TEXT_PROP_TEXT)
    g_value_set_string (value, st_label_get_text (priv->label));
  else if (prop_id == TEXT_PROP_LABEL)
    g_value_set_object (value, priv->label);
  else if (prop_id == TEXT_PROP_ICON)
    g_value_set_object (value, priv->icon);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_popup_image_menu_item_class_init (ShellPopupImageMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_popup_image_menu_item_set_property;
  object_class->get_property = shell_popup_image_menu_item_get_property;
  install_text_property (object_class);
  install_icon_property (object_class);
}

static void
shell_popup_image_menu_item_init (ShellPopupImageMenuItem *self)
{
  ShellPopupImageMenuItemPrivate *priv = shell_popup_image_menu_item_get_instance_private (self);
  ShellPopupBaseMenuItem *item = SHELL_POPUP_BASE_MENU_ITEM (self);

  priv->icon = ST_ICON (st_icon_new ());
  st_widget_set_style_class_name (ST_WIDGET (priv->icon), "popup-menu-icon");
  clutter_actor_set_x_align (CLUTTER_ACTOR (priv->icon), CLUTTER_ACTOR_ALIGN_END);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (priv->icon));

  priv->label = add_label (ST_BOX_LAYOUT (self), NULL);

  /* The ornament goes after the label */
  clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (self),
                                         CLUTTER_ACTOR (shell_popup_base_menu_item_get_ornament_icon (item)),
                                         CLUTTER_ACTOR (priv->label));
  update_ornament_style (item);
}

/**
 * shell_popup_image_menu_item_new:
 * @text: (nullable): the label
 * @icon_name: (nullable): the icon
 *
 * Returns: a new #ShellPopupImageMenuItem
 */
ShellPopupImageMenuItem *
shell_popup_image_menu_item_new (const char *text,
                                 const char *icon_name)
{
  ShellPopupImageMenuItem *self = g_object_new (SHELL_TYPE_POPUP_IMAGE_MENU_ITEM,
                                                "text", text,
                                                NULL);

  shell_popup_image_menu_item_set_icon_name (self, icon_name);
  return self;
}

/**
 * shell_popup_image_menu_item_new_with_gicon:
 * @text: (nullable): the label
 * @gicon: (nullable): the icon
 *
 * Returns: a new #ShellPopupImageMenuItem
 */
ShellPopupImageMenuItem *
shell_popup_image_menu_item_new_with_gicon (const char *text,
                                            GIcon      *gicon)
{
  ShellPopupImageMenuItem *self = g_object_new (SHELL_TYPE_POPUP_IMAGE_MENU_ITEM,
                                                "text", text,
                                                NULL);

  shell_popup_image_menu_item_set_gicon (self, gicon);
  return self;
}

/**
 * shell_popup_image_menu_item_get_label:
 * @self: a #ShellPopupImageMenuItem
 *
 * Returns: (transfer none): the label
 */
StLabel *
shell_popup_image_menu_item_get_label (ShellPopupImageMenuItem *self)
{
  ShellPopupImageMenuItemPrivate *priv = shell_popup_image_menu_item_get_instance_private (self);

  return priv->label;
}

/**
 * shell_popup_image_menu_item_get_icon:
 * @self: a #ShellPopupImageMenuItem
 *
 * Returns: (transfer none): the icon
 */
StIcon *
shell_popup_image_menu_item_get_icon (ShellPopupImageMenuItem *self)
{
  ShellPopupImageMenuItemPrivate *priv = shell_popup_image_menu_item_get_instance_private (self);

  return priv->icon;
}

/**
 * shell_popup_image_menu_item_set_icon_name:
 * @self: a #ShellPopupImageMenuItem
 * @icon_name: (nullable): the icon
 */
void
shell_popup_image_menu_item_set_icon_name (ShellPopupImageMenuItem *self,
                                           const char              *icon_name)
{
  ShellPopupImageMenuItemPrivate *priv = shell_popup_image_menu_item_get_instance_private (self);

  st_icon_set_icon_name (priv->icon, icon_name);
}

/**
 * shell_popup_image_menu_item_set_gicon:
 * @self: a #ShellPopupImageMenuItem
 * @gicon: (nullable): the icon
 */
void
shell_popup_image_menu_item_set_gicon (ShellPopupImageMenuItem *self,
                                       GIcon                   *gicon)
{
  ShellPopupImageMenuItemPrivate *priv = shell_popup_image_menu_item_get_instance_private (self);

  st_icon_set_gicon (priv->icon, gicon);
}

/* ShellPopupSubMenuMenuItem */

struct _ShellPopupSubMenuMenuItem
{
  ShellPopupBaseMenuItem parent_instance;

  StIcon *icon;
  StLabel *label;
  ClutterActor *triangle;
  ShellPopupSubMenu *menu;
};

G_DEFINE_FINAL_TYPE (ShellPopupSubMenuMenuItem, shell_popup_sub_menu_menu_item,
                     SHELL_TYPE_POPUP_BASE_MENU_ITEM)

enum {
  SUB_PROP_0,
  SUB_PROP_LABEL,
  SUB_PROP_ICON,
  SUB_PROP_MENU,
};

static void
shell_popup_sub_menu_menu_item_get_property (GObject    *object,
                                             guint       prop_id,
                                             GValue     *value,
                                             GParamSpec *pspec)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (object);

  switch (prop_id)
    {
    case SUB_PROP_LABEL:
      g_value_set_object (value, self->label);
      break;
    case SUB_PROP_ICON:
      g_value_set_object (value, self->icon);
      break;
    case SUB_PROP_MENU:
      g_value_set_object (value, self->menu);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

/**
 * shell_popup_arrow_icon:
 * @side: the side the arrow points to
 *
 * Returns: (transfer floating): a new arrow icon
 */
StIcon *
shell_popup_arrow_icon (StSide side)
{
  const char *icon_name = NULL;

  switch (side)
    {
    case ST_SIDE_TOP:
      icon_name = "pan-up-symbolic";
      break;
    case ST_SIDE_RIGHT:
      icon_name = "pan-end-symbolic";
      break;
    case ST_SIDE_BOTTOM:
      icon_name = "pan-down-symbolic";
      break;
    case ST_SIDE_LEFT:
      icon_name = "pan-start-symbolic";
      break;
    }

  return g_object_new (ST_TYPE_ICON,
                       "style-class", "popup-menu-arrow",
                       "icon-name", icon_name,
                       "accessible-role", ATK_ROLE_ARROW,
                       "y-expand", TRUE,
                       "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       NULL);
}

static void
sub_menu_open_state_changed (ShellPopupSubMenuMenuItem *self,
                             gboolean                   open)
{
  ShellPopupBaseMenuItem *item = SHELL_POPUP_BASE_MENU_ITEM (self);
  GObject *top = shell_popup_base_menu_item_get_top_menu (item);

  if (open)
    {
      st_widget_add_style_pseudo_class (ST_WIDGET (self), "open");
      st_widget_add_style_pseudo_class (ST_WIDGET (self), "checked");
      clutter_actor_add_accessible_state (CLUTTER_ACTOR (self), ATK_STATE_EXPANDED);
    }
  else
    {
      st_widget_remove_style_pseudo_class (ST_WIDGET (self), "open");
      st_widget_remove_style_pseudo_class (ST_WIDGET (self), "checked");
      clutter_actor_remove_accessible_state (CLUTTER_ACTOR (self), ATK_STATE_EXPANDED);
    }

  if (SHELL_IS_POPUP_MENU_BASE (top))
    _shell_popup_menu_base_set_opened_sub_menu (SHELL_POPUP_MENU_BASE (top),
                                                open ? SHELL_POPUP_MENU_BASE (self->menu) : NULL);
}

static gboolean
on_open_binding (GObject             *object,
                 const char          *action,
                 guint                keyval,
                 ClutterModifierType  mods,
                 gpointer             data)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (object);
  ClutterActor *menu_actor;

  shell_popup_sub_menu_menu_item_set_submenu_shown (self, TRUE);

  menu_actor = shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self->menu));
  st_widget_navigate_focus (ST_WIDGET (menu_actor), NULL, ST_DIR_DOWN, FALSE);
  return CLUTTER_EVENT_STOP;
}

static void
shell_popup_sub_menu_menu_item_activate (ShellPopupBaseMenuItem *item,
                                         ClutterEvent           *event)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (item);

  shell_popup_sub_menu_menu_item_set_submenu_shown (
    self, !shell_popup_menu_base_get_is_open (SHELL_POPUP_MENU_BASE (self->menu)));
}

static void
shell_popup_sub_menu_menu_item_set_parent_menu (ShellPopupBaseMenuItem *item,
                                                ShellPopupMenuBase     *menu)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (item);

  SHELL_POPUP_BASE_MENU_ITEM_CLASS (shell_popup_sub_menu_menu_item_parent_class)->set_parent_menu (item, menu);
  shell_popup_menu_base_set_parent_menu (SHELL_POPUP_MENU_BASE (self->menu), menu);
}

static gboolean
shell_popup_sub_menu_menu_item_sync_sensitive (ShellPopupBaseMenuItem *item)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (item);
  gboolean sensitive;

  sensitive = SHELL_POPUP_BASE_MENU_ITEM_CLASS (shell_popup_sub_menu_menu_item_parent_class)->sync_sensitive (item);
  shell_actor_set_visible (self->triangle, sensitive);
  if (!sensitive)
    shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self->menu), SHELL_POPUP_ANIMATION_FULL);

  return sensitive;
}

static void
shell_popup_sub_menu_menu_item_constructed (GObject *object)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (object);

  G_OBJECT_CLASS (shell_popup_sub_menu_menu_item_parent_class)->constructed (object);

  st_widget_add_style_class_name (ST_WIDGET (self), "popup-submenu-menu-item");
}

static void
shell_popup_sub_menu_menu_item_dispose (GObject *object)
{
  ShellPopupSubMenuMenuItem *self = SHELL_POPUP_SUB_MENU_MENU_ITEM (object);

  /* The submenu's actor lives in the parent menu's box, not in this item:
   * destroy it with the item (GNOME's destroy handler). Here rather than on
   * "destroy", which Clutter emits after this dispose has run. */
  if (self->menu)
    shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (self->menu));
  g_clear_object (&self->menu);

  G_OBJECT_CLASS (shell_popup_sub_menu_menu_item_parent_class)->dispose (object);
}

static void
shell_popup_sub_menu_menu_item_class_init (ShellPopupSubMenuMenuItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupBaseMenuItemClass *item_class = SHELL_POPUP_BASE_MENU_ITEM_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->constructed = shell_popup_sub_menu_menu_item_constructed;
  object_class->dispose = shell_popup_sub_menu_menu_item_dispose;
  object_class->get_property = shell_popup_sub_menu_menu_item_get_property;
  item_class->activate = shell_popup_sub_menu_menu_item_activate;

  g_object_class_install_property (object_class, SUB_PROP_LABEL,
                                   g_param_spec_object ("label", NULL, NULL, ST_TYPE_LABEL,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (object_class, SUB_PROP_ICON,
                                   g_param_spec_object ("icon", NULL, NULL, ST_TYPE_ICON,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (object_class, SUB_PROP_MENU,
                                   g_param_spec_object ("menu", NULL, NULL, SHELL_TYPE_POPUP_SUB_MENU,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
  item_class->set_parent_menu = shell_popup_sub_menu_menu_item_set_parent_menu;
  item_class->sync_sensitive = shell_popup_sub_menu_menu_item_sync_sensitive;

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "open", CLUTTER_KEY_Right, 0,
                                       G_CALLBACK (on_open_binding), NULL, NULL);
}

static void
shell_popup_sub_menu_menu_item_init (ShellPopupSubMenuMenuItem *self)
{
}

static void
on_sub_menu_open_state_changed (ShellPopupMenuBase        *menu,
                                gboolean                   open,
                                ShellPopupSubMenuMenuItem *self)
{
  sub_menu_open_state_changed (self, open);
}

/**
 * shell_popup_sub_menu_menu_item_new:
 * @text: (nullable): the label
 * @want_icon: whether to show an icon before the label
 *
 * Returns: a new #ShellPopupSubMenuMenuItem, which expands its submenu
 *   in place when activated
 */
ShellPopupSubMenuMenuItem *
shell_popup_sub_menu_menu_item_new (const char *text,
                                    gboolean    want_icon)
{
  ShellPopupSubMenuMenuItem *self = g_object_new (SHELL_TYPE_POPUP_SUB_MENU_MENU_ITEM, NULL);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *expander, *triangle_bin;
  graphene_point_t pivot = GRAPHENE_POINT_INIT (0.5f, 0.6f);

  if (want_icon)
    {
      self->icon = ST_ICON (st_icon_new ());
      st_widget_set_style_class_name (ST_WIDGET (self->icon), "popup-menu-icon");
      clutter_actor_add_child (actor, CLUTTER_ACTOR (self->icon));
    }

  self->label = add_label (ST_BOX_LAYOUT (self), NULL);
  st_label_set_text (self->label, text);

  expander = g_object_new (ST_TYPE_BIN,
                           "style-class", "popup-menu-item-expander",
                           "x-expand", TRUE,
                           NULL);
  clutter_actor_add_child (actor, expander);

  self->triangle = CLUTTER_ACTOR (shell_popup_arrow_icon (ST_SIDE_RIGHT));
  clutter_actor_set_pivot_point (self->triangle, pivot.x, pivot.y);

  triangle_bin = g_object_new (ST_TYPE_WIDGET,
                               "y-expand", TRUE,
                               "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                               NULL);
  clutter_actor_add_child (triangle_bin, self->triangle);
  clutter_actor_add_child (actor, triangle_bin);
  clutter_actor_add_accessible_state (actor, ATK_STATE_EXPANDABLE);

  self->menu = _shell_popup_sub_menu_new (actor, self->triangle);
  g_signal_connect_object (self->menu, "open-state-changed",
                           G_CALLBACK (on_sub_menu_open_state_changed), self, 0);

  return self;
}

/**
 * shell_popup_sub_menu_menu_item_get_menu:
 * @self: a #ShellPopupSubMenuMenuItem
 *
 * Returns: (transfer none): the submenu
 */
ShellPopupSubMenu *
shell_popup_sub_menu_menu_item_get_menu (ShellPopupSubMenuMenuItem *self)
{
  return self->menu;
}

/**
 * shell_popup_sub_menu_menu_item_get_label:
 * @self: a #ShellPopupSubMenuMenuItem
 *
 * Returns: (transfer none): the label
 */
StLabel *
shell_popup_sub_menu_menu_item_get_label (ShellPopupSubMenuMenuItem *self)
{
  return self->label;
}

/**
 * shell_popup_sub_menu_menu_item_get_icon:
 * @self: a #ShellPopupSubMenuMenuItem
 *
 * Returns: (transfer none) (nullable): the icon, if the item was made with one
 */
StIcon *
shell_popup_sub_menu_menu_item_get_icon (ShellPopupSubMenuMenuItem *self)
{
  return self->icon;
}

void
shell_popup_sub_menu_menu_item_set_submenu_shown (ShellPopupSubMenuMenuItem *self,
                                                  gboolean                   open)
{
  if (open)
    shell_popup_menu_base_open (SHELL_POPUP_MENU_BASE (self->menu), SHELL_POPUP_ANIMATION_FULL);
  else
    shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self->menu), SHELL_POPUP_ANIMATION_FULL);
}
