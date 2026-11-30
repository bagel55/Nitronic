/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellPopupMenuBase:
 *
 * A list of menu items in a vertical box: popup menus, submenus that expand
 * in place, and sections that group items inside another menu. Tracks the
 * selected item, sensitivity, and separators that hide when they have
 * nothing to separate.
 */

#include "config.h"

#include <meta/meta-backend.h>

#include "shell-app-system.h"
#include "shell-blur-manager.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-popup-menu-private.h"
#include "shell-session-mode.h"
#define ST_H_INSIDE
#include "st/st-enum-types.h"
#undef ST_H_INSIDE

#define SUB_MENU_ANIMATION_TIME 250

static GQuark menu_quark;
static GQuark keep_alive_quark;

/* ShellPopupMenuBase */

typedef struct
{
  ClutterActor *source_actor;     /* weak */
  ClutterActor *focus_actor;      /* weak */
  ClutterActor *actor;
  StBoxLayout *box;
  ShellPopupMenuBase *parent_menu; /* weak */
  ShellPopupBaseMenuItem *active_item;
  ShellPopupMenuBase *opened_sub_menu; /* weak */
  GPtrArray *settings_actions;    /* weak refs to items */
  char *style_class;
  guint length;
  gboolean is_open;
  gboolean sensitive;
  gboolean destroyed;
} ShellPopupMenuBasePrivate;

enum {
  PROP_0,
  PROP_SOURCE_ACTOR,
  PROP_FOCUS_ACTOR,
  PROP_ACTOR,
  PROP_BOX,
  PROP_STYLE_CLASS,
  PROP_IS_OPEN,
  PROP_SENSITIVE,
  PROP_LENGTH,
  N_PROPS
};

enum {
  OPEN_STATE_CHANGED,
  ACTIVE_CHANGED,
  ACTIVATE,
  MENU_CLOSED,
  DESTROY,
  N_SIGNALS
};

static GParamSpec *props[N_PROPS] = { NULL, };
static guint signals[N_SIGNALS] = { 0, };

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (ShellPopupMenuBase, shell_popup_menu_base, G_TYPE_OBJECT)

#define PRIV(self) ((ShellPopupMenuBasePrivate *) shell_popup_menu_base_get_instance_private (SHELL_POPUP_MENU_BASE (self)))

/**
 * shell_popup_menu_base_get_for_actor:
 * @actor: an actor
 *
 * Returns: (transfer none) (nullable): the menu whose actor @actor is
 */
ShellPopupMenuBase *
shell_popup_menu_base_get_for_actor (ClutterActor *actor)
{
  return g_object_get_qdata (G_OBJECT (actor), menu_quark);
}

static ClutterActor *
item_actor (GObject *item)
{
  if (SHELL_IS_POPUP_MENU_BASE (item))
    return PRIV (item)->actor;
  return CLUTTER_ACTOR (item);
}

static gboolean
child_is_section (ClutterActor *child)
{
  return SHELL_IS_POPUP_MENU_SECTION (shell_popup_menu_base_get_for_actor (child));
}

static gboolean
child_is_visible (ClutterActor *child)
{
  ShellPopupMenuBase *menu = shell_popup_menu_base_get_for_actor (child);

  if (SHELL_IS_POPUP_MENU_SECTION (menu) && shell_popup_menu_base_is_empty (menu))
    return FALSE;
  return clutter_actor_is_visible (child);
}

static void
on_session_updated (ShellSessionMode   *mode,
                    ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  gboolean allowed = shell_session_mode_get_allow_settings (mode);

  for (guint i = 0; i < priv->settings_actions->len; i++)
    {
      GWeakRef *ref = g_ptr_array_index (priv->settings_actions, i);
      g_autoptr (ClutterActor) item = g_weak_ref_get (ref);

      if (item)
        shell_actor_set_visible (item, allowed);
    }

  shell_popup_menu_base_close (self, SHELL_POPUP_ANIMATION_FULL);
}

static void
on_actor_destroy (ClutterActor       *actor,
                  ShellPopupMenuBase *self)
{
  shell_popup_menu_base_destroy (self);
}

static gboolean shell_popup_menu_base_real_is_empty (ShellPopupMenuBase *self);

static gboolean
shell_popup_menu_base_real_open (ShellPopupMenuBase  *self,
                                 ShellPopupAnimation  animation)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  const ClutterEvent *event;
  MetaBackend *backend;

  if (priv->is_open || shell_popup_menu_base_is_empty (self))
    return FALSE;

  priv->is_open = TRUE;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_IS_OPEN]);
  g_signal_emit (self, signals[OPEN_STATE_CHANGED], 0, TRUE);
  clutter_actor_show (priv->actor);

  /* Opened from the keyboard: start keyboard navigation */
  event = clutter_get_current_event ();
  backend = shell_global_get_backend (shell_global_get ());
  if (event && meta_backend_get_last_input_device (backend) == clutter_event_get_source_device (event))
    {
      ClutterEventType type = clutter_event_type (event);

      if (type == CLUTTER_KEY_PRESS || type == CLUTTER_KEY_RELEASE)
        st_widget_navigate_focus (ST_WIDGET (priv->actor), NULL, ST_DIR_TAB_FORWARD, FALSE);
    }

  return TRUE;
}

static gboolean
shell_popup_menu_base_real_close (ShellPopupMenuBase  *self,
                                  ShellPopupAnimation  animation)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  if (!priv->is_open)
    return FALSE;

  priv->is_open = FALSE;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_IS_OPEN]);
  g_signal_emit (self, signals[OPEN_STATE_CHANGED], 0, FALSE);
  return TRUE;
}

static gboolean
shell_popup_menu_base_real_get_sensitive (ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  gboolean parent_sensitive = TRUE;

  if (priv->parent_menu)
    parent_sensitive = shell_popup_menu_base_get_sensitive (priv->parent_menu);

  return priv->sensitive && parent_sensitive;
}

static void
shell_popup_menu_base_real_destroy (ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  shell_popup_menu_base_close (self, SHELL_POPUP_ANIMATION_NONE);
  shell_popup_menu_base_remove_all (self);

  if (priv->actor)
    {
      g_signal_handlers_disconnect_by_func (priv->actor, on_actor_destroy, self);
      /* The caller of destroy holds a reference until we return */
      g_object_set_qdata (G_OBJECT (priv->actor), keep_alive_quark, NULL);
      clutter_actor_destroy (priv->actor);
    }

  g_signal_emit (self, signals[DESTROY], 0);

  g_signal_handlers_disconnect_by_func (shell_session_mode_get_default (),
                                        on_session_updated, self);
}

static void
shell_popup_menu_base_constructed (GObject *object)
{
  ShellPopupMenuBasePrivate *priv = PRIV (object);

  G_OBJECT_CLASS (shell_popup_menu_base_parent_class)->constructed (object);

  if (priv->style_class)
    st_widget_set_style_class_name (ST_WIDGET (priv->box), priv->style_class);

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (on_session_updated), object, 0);
}

static void
shell_popup_menu_base_set_property (GObject      *object,
                                    guint         prop_id,
                                    const GValue *value,
                                    GParamSpec   *pspec)
{
  ShellPopupMenuBase *self = SHELL_POPUP_MENU_BASE (object);
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  switch (prop_id)
    {
    case PROP_SOURCE_ACTOR:
      g_set_weak_pointer (&priv->source_actor, g_value_get_object (value));
      g_set_weak_pointer (&priv->focus_actor, priv->source_actor);
      break;
    case PROP_FOCUS_ACTOR:
      shell_popup_menu_base_set_focus_actor (self, g_value_get_object (value));
      break;
    case PROP_ACTOR:
      shell_popup_menu_base_set_actor (self, g_value_get_object (value));
      break;
    case PROP_STYLE_CLASS:
      priv->style_class = g_value_dup_string (value);
      break;
    case PROP_SENSITIVE:
      shell_popup_menu_base_set_sensitive (self, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_menu_base_get_property (GObject    *object,
                                    guint       prop_id,
                                    GValue     *value,
                                    GParamSpec *pspec)
{
  ShellPopupMenuBase *self = SHELL_POPUP_MENU_BASE (object);
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  switch (prop_id)
    {
    case PROP_SOURCE_ACTOR:
      g_value_set_object (value, priv->source_actor);
      break;
    case PROP_FOCUS_ACTOR:
      g_value_set_object (value, priv->focus_actor);
      break;
    case PROP_ACTOR:
      g_value_set_object (value, priv->actor);
      break;
    case PROP_BOX:
      g_value_set_object (value, priv->box);
      break;
    case PROP_STYLE_CLASS:
      g_value_set_string (value, priv->style_class);
      break;
    case PROP_IS_OPEN:
      g_value_set_boolean (value, priv->is_open);
      break;
    case PROP_SENSITIVE:
      g_value_set_boolean (value, shell_popup_menu_base_get_sensitive (self));
      break;
    case PROP_LENGTH:
      g_value_set_uint (value, priv->length);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_menu_base_dispose (GObject *object)
{
  ShellPopupMenuBasePrivate *priv = PRIV (object);

  if (priv->actor)
    {
      g_signal_handlers_disconnect_by_func (priv->actor, on_actor_destroy, object);
      if (g_object_get_qdata (G_OBJECT (priv->actor), menu_quark) == object)
        g_object_set_qdata (G_OBJECT (priv->actor), menu_quark, NULL);
      g_clear_object (&priv->actor);
    }
  g_clear_object (&priv->box);
  g_clear_weak_pointer (&priv->source_actor);
  g_clear_weak_pointer (&priv->focus_actor);
  g_clear_weak_pointer (&priv->parent_menu);
  g_clear_weak_pointer (&priv->active_item);
  g_clear_weak_pointer (&priv->opened_sub_menu);

  G_OBJECT_CLASS (shell_popup_menu_base_parent_class)->dispose (object);
}

static void
clear_weak_ref (gpointer data)
{
  g_weak_ref_clear (data);
  g_free (data);
}

static void
shell_popup_menu_base_finalize (GObject *object)
{
  ShellPopupMenuBasePrivate *priv = PRIV (object);

  g_ptr_array_unref (priv->settings_actions);
  g_free (priv->style_class);

  G_OBJECT_CLASS (shell_popup_menu_base_parent_class)->finalize (object);
}

static void
shell_popup_menu_base_class_init (ShellPopupMenuBaseClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  menu_quark = g_quark_from_static_string ("shell-popup-menu");
  keep_alive_quark = g_quark_from_static_string ("shell-popup-menu-keep-alive");

  object_class->constructed = shell_popup_menu_base_constructed;
  object_class->set_property = shell_popup_menu_base_set_property;
  object_class->get_property = shell_popup_menu_base_get_property;
  object_class->dispose = shell_popup_menu_base_dispose;
  object_class->finalize = shell_popup_menu_base_finalize;

  klass->open = shell_popup_menu_base_real_open;
  klass->close = shell_popup_menu_base_real_close;
  klass->get_sensitive = shell_popup_menu_base_real_get_sensitive;
  klass->destroy = shell_popup_menu_base_real_destroy;
  klass->is_empty = shell_popup_menu_base_real_is_empty;

  /**
   * ShellPopupMenuBase:source-actor:
   *
   * The actor the menu belongs to, e.g. the button that opens it.
   */
  props[PROP_SOURCE_ACTOR] =
    g_param_spec_object ("source-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  /**
   * ShellPopupMenuBase:focus-actor:
   *
   * The actor to give the key focus back to; the source actor by default.
   */
  props[PROP_FOCUS_ACTOR] =
    g_param_spec_object ("focus-actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellPopupMenuBase:actor:
   *
   * The actor showing the menu. Destroying it destroys the menu.
   */
  props[PROP_ACTOR] =
    g_param_spec_object ("actor", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellPopupMenuBase:box:
   *
   * The box holding the items.
   */
  props[PROP_BOX] =
    g_param_spec_object ("box", NULL, NULL, ST_TYPE_BOX_LAYOUT,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  /**
   * ShellPopupMenuBase:style-class:
   *
   * The style class of #ShellPopupMenuBase:box.
   */
  props[PROP_STYLE_CLASS] =
    g_param_spec_string ("style-class", NULL, NULL, NULL,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  props[PROP_IS_OPEN] =
    g_param_spec_boolean ("is-open", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_SENSITIVE] =
    g_param_spec_boolean ("sensitive", NULL, NULL, TRUE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellPopupMenuBase:length:
   *
   * The number of items and sections added with
   * shell_popup_menu_base_add_menu_item().
   */
  props[PROP_LENGTH] =
    g_param_spec_uint ("length", NULL, NULL, 0, G_MAXUINT, 0,
                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[OPEN_STATE_CHANGED] =
    g_signal_new ("open-state-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
  /**
   * ShellPopupMenuBase::active-changed:
   * @self: the menu
   * @item: (nullable): the selected item
   */
  signals[ACTIVE_CHANGED] =
    g_signal_new ("active-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_POPUP_BASE_MENU_ITEM);
  /**
   * ShellPopupMenuBase::activate:
   * @self: the menu
   * @item: the activated item
   */
  signals[ACTIVATE] =
    g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_POPUP_BASE_MENU_ITEM);
  /**
   * ShellPopupMenuBase::menu-closed:
   *
   * Emitted when the menu finished closing.
   */
  signals[MENU_CLOSED] =
    g_signal_new ("menu-closed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[DESTROY] =
    g_signal_new ("destroy", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_popup_menu_base_init (ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  priv->sensitive = TRUE;
  priv->settings_actions = g_ptr_array_new_with_free_func (clear_weak_ref);
  priv->box = g_object_ref_sink (g_object_new (ST_TYPE_BOX_LAYOUT,
                                               "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                               "x-expand", TRUE,
                                               "y-expand", TRUE,
                                               NULL));
}

gboolean
shell_popup_menu_base_open (ShellPopupMenuBase  *self,
                            ShellPopupAnimation  animation)
{
  g_return_val_if_fail (SHELL_IS_POPUP_MENU_BASE (self), FALSE);

  return SHELL_POPUP_MENU_BASE_GET_CLASS (self)->open (self, animation);
}

gboolean
shell_popup_menu_base_close (ShellPopupMenuBase  *self,
                             ShellPopupAnimation  animation)
{
  g_return_val_if_fail (SHELL_IS_POPUP_MENU_BASE (self), FALSE);

  return SHELL_POPUP_MENU_BASE_GET_CLASS (self)->close (self, animation);
}

void
shell_popup_menu_base_toggle (ShellPopupMenuBase *self)
{
  g_return_if_fail (SHELL_IS_POPUP_MENU_BASE (self));

  if (SHELL_IS_POPUP_DUMMY_MENU (self))
    return;

  if (PRIV (self)->is_open)
    shell_popup_menu_base_close (self, SHELL_POPUP_ANIMATION_FULL);
  else
    shell_popup_menu_base_open (self, SHELL_POPUP_ANIMATION_FULL);
}

/**
 * shell_popup_menu_base_destroy:
 * @self: a #ShellPopupMenuBase
 *
 * Closes the menu, destroys its items and actor, and emits
 * #ShellPopupMenuBase::destroy.
 */
void
shell_popup_menu_base_destroy (ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv;

  g_return_if_fail (SHELL_IS_POPUP_MENU_BASE (self));

  priv = PRIV (self);
  if (priv->destroyed)
    return;

  priv->destroyed = TRUE;
  g_object_ref (self);
  SHELL_POPUP_MENU_BASE_GET_CLASS (self)->destroy (self);
  g_object_unref (self);
}

gboolean
shell_popup_menu_base_get_is_open (ShellPopupMenuBase *self)
{
  return PRIV (self)->is_open;
}

/**
 * shell_popup_menu_base_get_actor:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none) (nullable): the actor showing the menu
 */
ClutterActor *
shell_popup_menu_base_get_actor (ShellPopupMenuBase *self)
{
  return PRIV (self)->actor;
}

/**
 * shell_popup_menu_base_set_actor:
 * @self: a #ShellPopupMenuBase
 * @actor: the actor showing the menu
 */
void
shell_popup_menu_base_set_actor (ShellPopupMenuBase *self,
                                 ClutterActor       *actor)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  if (priv->actor == actor)
    return;

  if (priv->actor)
    {
      g_signal_handlers_disconnect_by_func (priv->actor, on_actor_destroy, self);
      if (g_object_get_qdata (G_OBJECT (priv->actor), menu_quark) == self)
        g_object_set_qdata (G_OBJECT (priv->actor), menu_quark, NULL);
      g_clear_object (&priv->actor);
    }

  if (actor)
    {
      priv->actor = g_object_ref_sink (actor);
      g_object_set_qdata (G_OBJECT (actor), menu_quark, self);
      g_signal_connect (actor, "destroy", G_CALLBACK (on_actor_destroy), self);
    }

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ACTOR]);
}

/**
 * shell_popup_menu_base_get_box:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none): the box holding the items
 */
StBoxLayout *
shell_popup_menu_base_get_box (ShellPopupMenuBase *self)
{
  return PRIV (self)->box;
}

/**
 * shell_popup_menu_base_get_source_actor:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none) (nullable): the actor the menu belongs to
 */
ClutterActor *
shell_popup_menu_base_get_source_actor (ShellPopupMenuBase *self)
{
  return PRIV (self)->source_actor;
}

/**
 * shell_popup_menu_base_get_focus_actor:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none) (nullable): the actor to return the key focus to
 */
ClutterActor *
shell_popup_menu_base_get_focus_actor (ShellPopupMenuBase *self)
{
  return PRIV (self)->focus_actor;
}

/**
 * shell_popup_menu_base_set_focus_actor:
 * @self: a #ShellPopupMenuBase
 * @actor: (nullable): the actor to return the key focus to
 */
void
shell_popup_menu_base_set_focus_actor (ShellPopupMenuBase *self,
                                       ClutterActor       *actor)
{
  if (g_set_weak_pointer (&PRIV (self)->focus_actor, actor))
    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_FOCUS_ACTOR]);
}

gboolean
shell_popup_menu_base_get_sensitive (ShellPopupMenuBase *self)
{
  return SHELL_POPUP_MENU_BASE_GET_CLASS (self)->get_sensitive (self);
}

void
shell_popup_menu_base_set_sensitive (ShellPopupMenuBase *self,
                                     gboolean            sensitive)
{
  PRIV (self)->sensitive = !!sensitive;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_SENSITIVE]);
}

/**
 * shell_popup_menu_base_get_parent_menu:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none) (nullable): the menu this one is part of
 */
ShellPopupMenuBase *
shell_popup_menu_base_get_parent_menu (ShellPopupMenuBase *self)
{
  return PRIV (self)->parent_menu;
}

/**
 * shell_popup_menu_base_set_parent_menu:
 * @self: a #ShellPopupMenuBase
 * @parent: (nullable): the menu this one is part of
 */
void
shell_popup_menu_base_set_parent_menu (ShellPopupMenuBase *self,
                                       ShellPopupMenuBase *parent)
{
  g_set_weak_pointer (&PRIV (self)->parent_menu, parent);
}

/**
 * shell_popup_menu_base_get_top_menu:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none): the outermost menu this one is part of
 */
ShellPopupMenuBase *
shell_popup_menu_base_get_top_menu (ShellPopupMenuBase *self)
{
  while (PRIV (self)->parent_menu)
    self = PRIV (self)->parent_menu;
  return self;
}

/**
 * shell_popup_menu_base_get_active_item:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none) (nullable): the selected item
 */
ShellPopupBaseMenuItem *
shell_popup_menu_base_get_active_item (ShellPopupMenuBase *self)
{
  return PRIV (self)->active_item;
}

/* A top-level menu keeps at most one submenu open */
void
_shell_popup_menu_base_set_opened_sub_menu (ShellPopupMenuBase *self,
                                            ShellPopupMenuBase *submenu)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  if (priv->opened_sub_menu && priv->opened_sub_menu != submenu)
    shell_popup_menu_base_close (priv->opened_sub_menu, SHELL_POPUP_ANIMATION_FULL);

  g_set_weak_pointer (&priv->opened_sub_menu, submenu);
}

static void
set_active_item (ShellPopupMenuBase     *self,
                 ShellPopupBaseMenuItem *item)
{
  g_set_weak_pointer (&PRIV (self)->active_item, item);
}

static void
deactivate_active_item (ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  if (priv->active_item)
    shell_popup_base_menu_item_set_active (priv->active_item, FALSE);
}

/**
 * shell_popup_menu_base_item_activated:
 * @self: a #ShellPopupMenuBase
 * @animation: how to close
 *
 * Closes the outermost menu after an item was activated.
 */
void
shell_popup_menu_base_item_activated (ShellPopupMenuBase  *self,
                                      ShellPopupAnimation  animation)
{
  shell_popup_menu_base_close (shell_popup_menu_base_get_top_menu (self), animation);
}

static void
on_sub_menu_active_changed (ShellPopupMenuBase     *submenu,
                            ShellPopupBaseMenuItem *item,
                            ShellPopupMenuBase     *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  if (priv->active_item == item)
    return;

  deactivate_active_item (self);
  set_active_item (self, item);
  g_signal_emit (self, signals[ACTIVE_CHANGED], 0, item);
}

static void
on_item_active_changed (ShellPopupBaseMenuItem *item,
                        GParamSpec             *pspec,
                        ShellPopupMenuBase     *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  gboolean active = shell_popup_base_menu_item_get_active (item);

  if (active && priv->active_item != item)
    {
      deactivate_active_item (self);
      set_active_item (self, item);
      g_signal_emit (self, signals[ACTIVE_CHANGED], 0, item);
    }
  else if (!active && priv->active_item == item)
    {
      set_active_item (self, NULL);
      g_signal_emit (self, signals[ACTIVE_CHANGED], 0, NULL);
    }
}

static void
on_item_sensitive_changed (ShellPopupBaseMenuItem *item,
                           GParamSpec             *pspec,
                           ShellPopupMenuBase     *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());

  if (!priv->actor)
    return;

  if (!shell_popup_base_menu_item_get_sensitive (item) && priv->active_item == item)
    {
      if (!st_widget_navigate_focus (ST_WIDGET (priv->actor), CLUTTER_ACTOR (item),
                                     ST_DIR_TAB_FORWARD, TRUE))
        clutter_actor_grab_key_focus (priv->actor);
    }
  else if (shell_popup_base_menu_item_get_sensitive (item) && !priv->active_item)
    {
      if (clutter_stage_get_key_focus (stage) == priv->actor)
        clutter_actor_grab_key_focus (CLUTTER_ACTOR (item));
    }
}

static void
on_item_activate (ShellPopupBaseMenuItem *item,
                  ClutterEvent           *event,
                  ShellPopupMenuBase     *self)
{
  g_signal_emit (self, signals[ACTIVATE], 0, item);
  shell_popup_menu_base_item_activated (self, SHELL_POPUP_ANIMATION_FULL);
}

static void
on_item_destroy (ShellPopupBaseMenuItem *item,
                 ShellPopupMenuBase     *self)
{
  if (PRIV (self)->active_item == item)
    set_active_item (self, NULL);

  g_signal_handlers_disconnect_by_data (self, item);
  g_signal_handlers_disconnect_by_data (item, self);
}

static void
on_parent_sensitive_changed (ShellPopupMenuBase     *self,
                             GParamSpec             *pspec,
                             ShellPopupBaseMenuItem *item)
{
  shell_popup_base_menu_item_sync_sensitive (item);
}

static void
connect_item_signals (ShellPopupMenuBase     *self,
                      ShellPopupBaseMenuItem *item)
{
  g_signal_connect_object (item, "notify::active", G_CALLBACK (on_item_active_changed), self, 0);
  g_signal_connect_object (item, "notify::sensitive", G_CALLBACK (on_item_sensitive_changed), self, 0);
  g_signal_connect_object (item, "activate", G_CALLBACK (on_item_activate), self, G_CONNECT_AFTER);
  g_signal_connect_object (item, "destroy", G_CALLBACK (on_item_destroy), self, 0);

  g_signal_connect_object (self, "notify::sensitive", G_CALLBACK (on_parent_sensitive_changed), item, 0);
}

static void
update_separator_visibility (ShellPopupMenuBase          *self,
                             ShellPopupSeparatorMenuItem *separator)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  ClutterActor *actor = CLUTTER_ACTOR (separator);
  const char *text = st_label_get_text (shell_popup_separator_menu_item_get_label (separator));
  ClutterActor *child;

  if (text && *text)
    return;

  if (clutter_actor_get_parent (actor) != CLUTTER_ACTOR (priv->box))
    return;

  for (child = clutter_actor_get_previous_sibling (actor);
       child && !child_is_visible (child);
       child = clutter_actor_get_previous_sibling (child))
    ;
  if (!child || SHELL_IS_POPUP_SEPARATOR_MENU_ITEM (child))
    {
      clutter_actor_hide (actor);
      return;
    }

  for (child = clutter_actor_get_next_sibling (actor);
       child && !child_is_visible (child);
       child = clutter_actor_get_next_sibling (child))
    ;
  if (!child || SHELL_IS_POPUP_SEPARATOR_MENU_ITEM (child))
    {
      clutter_actor_hide (actor);
      return;
    }

  clutter_actor_show (actor);
}

static void
on_open_state_update_separator (ShellPopupMenuBase          *self,
                                gboolean                     open,
                                ShellPopupSeparatorMenuItem *separator)
{
  update_separator_visibility (self, separator);
}

static void
on_open_state_forward_to_section (ShellPopupMenuBase *self,
                                  gboolean            open,
                                  ShellPopupMenuBase *section)
{
  if (open)
    shell_popup_menu_base_open (section, SHELL_POPUP_ANIMATION_FULL);
  else
    shell_popup_menu_base_close (section, SHELL_POPUP_ANIMATION_FULL);
}

static void
on_menu_closed_forward (ShellPopupMenuBase *self,
                        ShellPopupMenuBase *section)
{
  g_signal_emit (section, signals[MENU_CLOSED], 0);
}

static void
on_sensitive_forward (ShellPopupMenuBase *self,
                      GParamSpec         *pspec,
                      ShellPopupMenuBase *section)
{
  g_object_notify_by_pspec (G_OBJECT (section), props[PROP_SENSITIVE]);
}

static void
on_section_destroy (ShellPopupMenuBase *section,
                    ShellPopupMenuBase *self)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);

  priv->length--;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_LENGTH]);
  g_signal_handlers_disconnect_by_data (self, section);
  g_signal_handlers_disconnect_by_data (section, self);
}

static void
on_menu_closed_close_sub_menu (ShellPopupMenuBase *self,
                               ShellPopupMenuBase *submenu)
{
  shell_popup_menu_base_close (submenu, SHELL_POPUP_ANIMATION_NONE);
}

static void
on_sub_menu_destroy (ShellPopupMenuBase *submenu,
                     ShellPopupMenuBase *self)
{
  g_signal_handlers_disconnect_by_data (submenu, self);
  g_signal_handlers_disconnect_by_data (self, submenu);
}

/**
 * shell_popup_menu_base_add_menu_item:
 * @self: a #ShellPopupMenuBase
 * @item: a #ShellPopupBaseMenuItem or #ShellPopupMenuSection
 * @position: where among the items to insert it, or -1 for the end
 */
void
shell_popup_menu_base_add_menu_item (ShellPopupMenuBase *self,
                                     GObject            *item,
                                     int                 position)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  ClutterActor *box = CLUTTER_ACTOR (priv->box);
  ClutterActor *actor;
  ClutterActor *before = NULL;

  g_return_if_fail (SHELL_IS_POPUP_MENU_BASE (self));
  g_return_if_fail (SHELL_IS_POPUP_BASE_MENU_ITEM (item) || SHELL_IS_POPUP_MENU_SECTION (item));

  actor = item_actor (item);

  if (position >= 0)
    {
      GList *items = shell_popup_menu_base_get_menu_items (self);
      GObject *at = g_list_nth_data (items, position);

      if (at)
        before = item_actor (at);
      g_list_free (items);
    }

  if (before)
    clutter_actor_insert_child_below (box, actor, before);
  else
    clutter_actor_add_child (box, actor);

  if (SHELL_IS_POPUP_MENU_SECTION (item))
    {
      ShellPopupMenuBase *section = SHELL_POPUP_MENU_BASE (item);

      g_signal_connect_object (section, "active-changed", G_CALLBACK (on_sub_menu_active_changed), self, 0);
      g_signal_connect_object (section, "destroy", G_CALLBACK (on_section_destroy), self, 0);

      g_signal_connect_object (self, "open-state-changed", G_CALLBACK (on_open_state_forward_to_section), section, 0);
      g_signal_connect_object (self, "menu-closed", G_CALLBACK (on_menu_closed_forward), section, 0);
      g_signal_connect_object (self, "notify::sensitive", G_CALLBACK (on_sensitive_forward), section, 0);

      /* A section lives as long as its actor is in a menu */
      g_object_set_qdata_full (G_OBJECT (actor), keep_alive_quark,
                               g_object_ref (section), g_object_unref);

      shell_popup_menu_base_set_parent_menu (section, self);
    }
  else
    {
      ShellPopupBaseMenuItem *menu_item = SHELL_POPUP_BASE_MENU_ITEM (item);

      if (SHELL_IS_POPUP_SUB_MENU_MENU_ITEM (item))
        {
          ShellPopupMenuBase *submenu =
            SHELL_POPUP_MENU_BASE (shell_popup_sub_menu_menu_item_get_menu (SHELL_POPUP_SUB_MENU_MENU_ITEM (item)));
          ClutterActor *submenu_actor = PRIV (submenu)->actor;

          if (before)
            clutter_actor_insert_child_below (box, submenu_actor, before);
          else
            clutter_actor_insert_child_above (box, submenu_actor, actor);

          g_signal_connect_object (submenu, "active-changed", G_CALLBACK (on_sub_menu_active_changed), self, 0);
          g_signal_connect_object (submenu, "destroy", G_CALLBACK (on_sub_menu_destroy), self, 0);
          g_signal_connect_object (self, "menu-closed", G_CALLBACK (on_menu_closed_close_sub_menu), submenu, 0);
        }
      else if (SHELL_IS_POPUP_SEPARATOR_MENU_ITEM (item))
        {
          /* Adjacent items change visibility or position at any time; opening
           * the menu is when it shows */
          g_signal_connect_object (self, "open-state-changed",
                                   G_CALLBACK (on_open_state_update_separator), item, 0);
        }

      connect_item_signals (self, menu_item);
      shell_popup_base_menu_item_set_parent_menu (menu_item, self);
    }

  priv->length++;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_LENGTH]);
}

/**
 * shell_popup_menu_base_move_menu_item:
 * @self: a #ShellPopupMenuBase
 * @item: an item or section of the menu
 * @position: its new position among the other items
 */
void
shell_popup_menu_base_move_menu_item (ShellPopupMenuBase *self,
                                      GObject            *item,
                                      int                 position)
{
  ClutterActor *box = CLUTTER_ACTOR (PRIV (self)->box);
  GList *items = shell_popup_menu_base_get_menu_items (self);
  GList *l = items;

  while (l && position > 0)
    {
      if (l->data != item)
        position--;
      l = l->next;
    }

  if (l)
    {
      if (l->data != item)
        clutter_actor_set_child_below_sibling (box, item_actor (item), item_actor (l->data));
    }
  else
    {
      clutter_actor_set_child_above_sibling (box, item_actor (item), NULL);
    }

  g_list_free (items);
}

/**
 * shell_popup_menu_base_get_menu_items:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer container) (element-type GObject): the items and
 *   sections, in order
 */
GList *
shell_popup_menu_base_get_menu_items (ShellPopupMenuBase *self)
{
  ClutterActor *box = CLUTTER_ACTOR (PRIV (self)->box);
  GList *items = NULL;
  ClutterActor *child;

  for (child = clutter_actor_get_last_child (box); child;
       child = clutter_actor_get_previous_sibling (child))
    {
      if (SHELL_IS_POPUP_BASE_MENU_ITEM (child))
        items = g_list_prepend (items, child);
      else if (child_is_section (child))
        items = g_list_prepend (items, shell_popup_menu_base_get_for_actor (child));
    }

  return items;
}

guint
shell_popup_menu_base_get_n_menu_items (ShellPopupMenuBase *self)
{
  GList *items = shell_popup_menu_base_get_menu_items (self);
  guint n = g_list_length (items);

  g_list_free (items);
  return n;
}

/**
 * shell_popup_menu_base_get_first_menu_item:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: (transfer none) (nullable): the first item or section
 */
GObject *
shell_popup_menu_base_get_first_menu_item (ShellPopupMenuBase *self)
{
  GList *items = shell_popup_menu_base_get_menu_items (self);
  GObject *first = items ? items->data : NULL;

  g_list_free (items);
  return first;
}

/**
 * shell_popup_menu_base_remove_all:
 * @self: a #ShellPopupMenuBase
 *
 * Destroys all items and sections.
 */
void
shell_popup_menu_base_remove_all (ShellPopupMenuBase *self)
{
  GList *items = shell_popup_menu_base_get_menu_items (self);

  for (GList *l = items; l; l = l->next)
    {
      if (SHELL_IS_POPUP_MENU_BASE (l->data))
        shell_popup_menu_base_destroy (l->data);
      else
        clutter_actor_destroy (l->data);
    }

  g_list_free (items);
}

/**
 * shell_popup_menu_base_is_empty:
 * @self: a #ShellPopupMenuBase
 *
 * Returns: whether the menu has nothing to show; by default, whether
 *   nothing but separators is visible
 */
gboolean
shell_popup_menu_base_is_empty (ShellPopupMenuBase *self)
{
  return SHELL_POPUP_MENU_BASE_GET_CLASS (self)->is_empty (self);
}

static gboolean
shell_popup_menu_base_real_is_empty (ShellPopupMenuBase *self)
{
  ClutterActor *box = CLUTTER_ACTOR (PRIV (self)->box);
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (box); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (SHELL_IS_POPUP_SEPARATOR_MENU_ITEM (child))
        continue;
      if (child_is_visible (child))
        return FALSE;
    }

  return TRUE;
}

typedef struct
{
  ShellPopupMenuActionFunc callback;
  gpointer user_data;
  GDestroyNotify destroy;
} ActionData;

static void
action_data_free (gpointer data,
                  GClosure *closure)
{
  ActionData *d = data;

  if (d->destroy)
    d->destroy (d->user_data);
  g_free (d);
}

static void
on_action_activate (ShellPopupBaseMenuItem *item,
                    ClutterEvent           *event,
                    ActionData             *d)
{
  d->callback (event, d->user_data);
}

static void
connect_action (ShellPopupMenuBase       *self,
                ShellPopupBaseMenuItem   *item,
                ShellPopupMenuActionFunc  callback,
                gpointer                  user_data,
                GDestroyNotify            destroy)
{
  ActionData *d = g_new0 (ActionData, 1);

  d->callback = callback;
  d->user_data = user_data;
  d->destroy = destroy;

  shell_popup_menu_base_add_menu_item (self, G_OBJECT (item), -1);
  g_signal_connect_data (item, "activate", G_CALLBACK (on_action_activate),
                         d, action_data_free, 0);
}

/**
 * shell_popup_menu_base_add_action:
 * @self: a #ShellPopupMenuBase
 * @title: the label
 * @callback: (scope notified) (closure user_data) (destroy destroy): called on activation
 * @user_data: data for @callback
 * @destroy: frees @user_data
 *
 * Returns: (transfer none): the new item
 */
ShellPopupMenuItem *
shell_popup_menu_base_add_action (ShellPopupMenuBase       *self,
                                  const char               *title,
                                  ShellPopupMenuActionFunc  callback,
                                  gpointer                  user_data,
                                  GDestroyNotify            destroy)
{
  ShellPopupMenuItem *item = shell_popup_menu_item_new (title);

  connect_action (self, SHELL_POPUP_BASE_MENU_ITEM (item), callback, user_data, destroy);
  return item;
}

/**
 * shell_popup_menu_base_add_image_action:
 * @self: a #ShellPopupMenuBase
 * @title: the label
 * @icon_name: (nullable): the icon
 * @callback: (scope notified) (closure user_data) (destroy destroy): called on activation
 * @user_data: data for @callback
 * @destroy: frees @user_data
 *
 * Returns: (transfer none): the new item
 */
ShellPopupImageMenuItem *
shell_popup_menu_base_add_image_action (ShellPopupMenuBase       *self,
                                        const char               *title,
                                        const char               *icon_name,
                                        ShellPopupMenuActionFunc  callback,
                                        gpointer                  user_data,
                                        GDestroyNotify            destroy)
{
  ShellPopupImageMenuItem *item = shell_popup_image_menu_item_new (title, icon_name);

  connect_action (self, SHELL_POPUP_BASE_MENU_ITEM (item), callback, user_data, destroy);
  return item;
}

static void
open_settings (ClutterEvent *event,
               gpointer      user_data)
{
  const char *desktop_file = user_data;
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (), desktop_file);

  if (!app)
    {
      g_message ("Settings panel for desktop file %s could not be loaded!", desktop_file);
      return;
    }

  g_signal_emit_by_name (shell_global_get (), "launching-from-menu");
  shell_app_activate (app);
}

/**
 * shell_popup_menu_base_add_settings_action:
 * @self: a #ShellPopupMenuBase
 * @title: the label
 * @desktop_file: the Settings panel to open
 *
 * Adds an item opening a Settings panel, shown only while the session mode
 * allows Settings.
 *
 * Returns: (transfer none): the new item
 */
ShellPopupMenuItem *
shell_popup_menu_base_add_settings_action (ShellPopupMenuBase *self,
                                           const char         *title,
                                           const char         *desktop_file)
{
  ShellPopupMenuBasePrivate *priv = PRIV (self);
  ShellPopupMenuItem *item;
  GWeakRef *ref = g_new0 (GWeakRef, 1);

  item = shell_popup_menu_base_add_action (self, title, open_settings,
                                           g_strdup (desktop_file), g_free);
  shell_actor_set_visible (CLUTTER_ACTOR (item),
                             shell_session_mode_get_allow_settings (shell_session_mode_get_default ()));

  g_weak_ref_init (ref, item);
  g_ptr_array_add (priv->settings_actions, ref);

  return item;
}

/* ShellPopupMenu */

typedef struct
{
  ShellBoxPointer *box_pointer;
  ClutterAction *key_controller;
  float arrow_alignment;
  StSide arrow_side;
  gulong system_modal_id;
  gboolean source_destroyed;
} ShellPopupMenuPrivate;

enum {
  MENU_PROP_0,
  MENU_PROP_ARROW_ALIGNMENT,
  MENU_PROP_ARROW_SIDE,
  MENU_PROP_BOX_POINTER,
  MENU_N_PROPS
};

static GParamSpec *menu_props[MENU_N_PROPS] = { NULL, };

G_DEFINE_TYPE_WITH_PRIVATE (ShellPopupMenu, shell_popup_menu, SHELL_TYPE_POPUP_MENU_BASE)

static gboolean
on_source_key_press (ClutterKeyController *controller,
                     ShellPopupMenu       *self)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (self);
  ClutterActor *source = shell_popup_menu_base_get_source_actor (base);
  ClutterModifierType pressed = 0, latched = 0;
  uint32_t symbol = 0, nav_key = 0;

  /* No toggling by keyboard when the pointer can't toggle it either */
  if (!source || !clutter_actor_get_reactive (source))
    return CLUTTER_EVENT_PROPAGATE;

  switch (shell_box_pointer_get_arrow_side (priv->box_pointer))
    {
    case ST_SIDE_TOP:
      nav_key = CLUTTER_KEY_Down;
      break;
    case ST_SIDE_BOTTOM:
      nav_key = CLUTTER_KEY_Up;
      break;
    case ST_SIDE_LEFT:
      nav_key = CLUTTER_KEY_Right;
      break;
    case ST_SIDE_RIGHT:
      nav_key = CLUTTER_KEY_Left;
      break;
    }

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  clutter_key_controller_get_state (controller, &pressed, &latched, NULL);

  /* Leave key presses with modifiers alone */
  if (pressed || latched)
    return CLUTTER_EVENT_PROPAGATE;

  if (symbol == CLUTTER_KEY_space || symbol == CLUTTER_KEY_Return)
    {
      shell_popup_menu_base_toggle (base);
      return CLUTTER_EVENT_STOP;
    }

  if (symbol == nav_key)
    {
      if (!shell_popup_menu_base_get_is_open (base))
        shell_popup_menu_base_toggle (base);
      st_widget_navigate_focus (ST_WIDGET (shell_popup_menu_base_get_actor (base)),
                                NULL, ST_DIR_TAB_FORWARD, FALSE);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static void
on_source_mapped (ClutterActor   *source,
                  GParamSpec     *pspec,
                  ShellPopupMenu *self)
{
  if (!clutter_actor_is_mapped (source))
    shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self), SHELL_POPUP_ANIMATION_FULL);
}

static void
on_source_destroy (ClutterActor   *source,
                   ShellPopupMenu *self)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);

  priv->source_destroyed = TRUE;
}

static void
on_system_modal_opened (ShellGlobal    *global,
                        ShellPopupMenu *self)
{
  shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (self), SHELL_POPUP_ANIMATION_FULL);
}

static void
on_box_pointer_closed (gpointer user_data)
{
  g_signal_emit (user_data, signals[MENU_CLOSED], 0);
}

static gboolean
shell_popup_menu_open (ShellPopupMenuBase  *base,
                       ShellPopupAnimation  animation)
{
  ShellPopupMenu *self = SHELL_POPUP_MENU (base);
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);
  ClutterActor *source = shell_popup_menu_base_get_source_actor (base);
  ClutterActor *actor = shell_popup_menu_base_get_actor (base);
  ClutterActor *parent;

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_popup_menu_parent_class)->open (base, animation))
    return FALSE;

  if (!priv->system_modal_id)
    priv->system_modal_id = g_signal_connect (shell_global_get (), "system-modal-opened",
                                              G_CALLBACK (on_system_modal_opened), self);

  shell_box_pointer_set_source_actor (priv->box_pointer, source, priv->arrow_alignment);
  shell_box_pointer_open (priv->box_pointer, animation, NULL, NULL);

  parent = clutter_actor_get_parent (actor);
  if (parent)
    clutter_actor_set_child_above_sibling (parent, actor, NULL);

  /* Positioning needs the source allocated first */
  if (source && !clutter_actor_has_allocation (source) && clutter_actor_get_parent (source))
    clutter_actor_queue_relayout (clutter_actor_get_parent (source));

  return TRUE;
}

static gboolean
shell_popup_menu_close (ShellPopupMenuBase  *base,
                        ShellPopupAnimation  animation)
{
  ShellPopupMenu *self = SHELL_POPUP_MENU (base);
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);

  deactivate_active_item (base);

  if (clutter_actor_is_visible (CLUTTER_ACTOR (priv->box_pointer)))
    shell_box_pointer_close (priv->box_pointer, animation, on_box_pointer_closed, self);

  return SHELL_POPUP_MENU_BASE_CLASS (shell_popup_menu_parent_class)->close (base, animation);
}

static void
disconnect_source (ShellPopupMenu *self)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);
  ClutterActor *source = shell_popup_menu_base_get_source_actor (SHELL_POPUP_MENU_BASE (self));

  if (source)
    {
      g_signal_handlers_disconnect_by_data (source, self);
      if (!priv->source_destroyed && priv->key_controller)
        clutter_actor_remove_action (source, priv->key_controller);
    }
  g_clear_object (&priv->key_controller);

  if (priv->system_modal_id)
    g_clear_signal_handler (&priv->system_modal_id, shell_global_get ());
}

static void
shell_popup_menu_destroy (ShellPopupMenuBase *base)
{
  disconnect_source (SHELL_POPUP_MENU (base));

  SHELL_POPUP_MENU_BASE_CLASS (shell_popup_menu_parent_class)->destroy (base);
}

static void
shell_popup_menu_constructed (GObject *object)
{
  ShellPopupMenu *self = SHELL_POPUP_MENU (object);
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (object);
  ClutterActor *source;
  ClutterActor *bp;
  StBoxLayout *box;

  G_OBJECT_CLASS (shell_popup_menu_parent_class)->constructed (object);

  box = shell_popup_menu_base_get_box (base);
  st_widget_set_style_class_name (ST_WIDGET (box), "popup-menu-content");

  priv->box_pointer = g_object_ref_sink (shell_box_pointer_new (priv->arrow_side));
  bp = CLUTTER_ACTOR (priv->box_pointer);
  shell_popup_menu_base_set_actor (base, bp);
  st_widget_set_style_class_name (ST_WIDGET (bp), "popup-menu-boxpointer");
  st_widget_add_style_class_name (ST_WIDGET (bp), "popup-menu");

  st_bin_set_child (shell_box_pointer_get_bin (priv->box_pointer), CLUTTER_ACTOR (box));
  shell_blur_manager_add (shell_blur_manager_get_default (), CLUTTER_ACTOR (box),
                          SHELL_BLUR_TARGET_POPUP);
  st_widget_set_keynav_flags (ST_WIDGET (bp), ST_KEYNAV_FLAG_WRAP_VERTICALLY);

  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (bp));
  clutter_actor_set_reactive (bp, TRUE);

  source = shell_popup_menu_base_get_source_actor (base);
  if (source)
    {
      priv->key_controller = g_object_ref_sink (clutter_key_controller_new (NULL));
      g_signal_connect (priv->key_controller, "key-press", G_CALLBACK (on_source_key_press), self);

      g_signal_connect (source, "notify::mapped", G_CALLBACK (on_source_mapped), self);
      g_signal_connect (source, "destroy", G_CALLBACK (on_source_destroy), self);
      clutter_actor_add_action (source, priv->key_controller);
    }
}

static void
shell_popup_menu_set_property (GObject      *object,
                               guint         prop_id,
                               const GValue *value,
                               GParamSpec   *pspec)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (SHELL_POPUP_MENU (object));

  switch (prop_id)
    {
    case MENU_PROP_ARROW_ALIGNMENT:
      priv->arrow_alignment = g_value_get_float (value);
      break;
    case MENU_PROP_ARROW_SIDE:
      priv->arrow_side = g_value_get_enum (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_menu_get_property (GObject    *object,
                               guint       prop_id,
                               GValue     *value,
                               GParamSpec *pspec)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (SHELL_POPUP_MENU (object));

  switch (prop_id)
    {
    case MENU_PROP_ARROW_ALIGNMENT:
      g_value_set_float (value, priv->arrow_alignment);
      break;
    case MENU_PROP_ARROW_SIDE:
      g_value_set_enum (value, priv->arrow_side);
      break;
    case MENU_PROP_BOX_POINTER:
      g_value_set_object (value, priv->box_pointer);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_popup_menu_dispose (GObject *object)
{
  ShellPopupMenu *self = SHELL_POPUP_MENU (object);
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);

  disconnect_source (self);

  /* Its closing animation reports back to the menu */
  if (priv->box_pointer)
    clutter_actor_remove_all_transitions (CLUTTER_ACTOR (priv->box_pointer));
  g_clear_object (&priv->box_pointer);
  g_clear_object (&priv->key_controller);

  G_OBJECT_CLASS (shell_popup_menu_parent_class)->dispose (object);
}

static void
shell_popup_menu_class_init (ShellPopupMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->constructed = shell_popup_menu_constructed;
  object_class->set_property = shell_popup_menu_set_property;
  object_class->get_property = shell_popup_menu_get_property;
  object_class->dispose = shell_popup_menu_dispose;
  base_class->open = shell_popup_menu_open;
  base_class->close = shell_popup_menu_close;
  base_class->destroy = shell_popup_menu_destroy;

  /**
   * ShellPopupMenu:arrow-alignment:
   *
   * Where along the source actor the arrow points, from 0 to 1.
   */
  menu_props[MENU_PROP_ARROW_ALIGNMENT] =
    g_param_spec_float ("arrow-alignment", NULL, NULL, 0, 1, 0,
                        G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  /**
   * ShellPopupMenu:arrow-side:
   *
   * The side of the menu the arrow is on.
   */
  menu_props[MENU_PROP_ARROW_SIDE] =
    g_param_spec_enum ("arrow-side", NULL, NULL, ST_TYPE_SIDE, ST_SIDE_TOP,
                       G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  menu_props[MENU_PROP_BOX_POINTER] =
    g_param_spec_object ("box-pointer", NULL, NULL, SHELL_TYPE_BOX_POINTER,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, MENU_N_PROPS, menu_props);
}

static void
shell_popup_menu_init (ShellPopupMenu *self)
{
}

/**
 * shell_popup_menu_new:
 * @source_actor: (nullable): the actor the menu opens from
 * @arrow_alignment: where along @source_actor the arrow points, from 0 to 1
 * @arrow_side: the side of the menu the arrow is on
 *
 * Returns: a new #ShellPopupMenu
 */
ShellPopupMenu *
shell_popup_menu_new (ClutterActor *source_actor,
                      float         arrow_alignment,
                      StSide        arrow_side)
{
  return g_object_new (SHELL_TYPE_POPUP_MENU,
                       "source-actor", source_actor,
                       "arrow-alignment", arrow_alignment,
                       "arrow-side", arrow_side,
                       NULL);
}

/**
 * shell_popup_menu_get_box_pointer:
 * @self: a #ShellPopupMenu
 *
 * Returns: (transfer none): the box pointer the menu is shown in
 */
ShellBoxPointer *
shell_popup_menu_get_box_pointer (ShellPopupMenu *self)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);

  return priv->box_pointer;
}

void
shell_popup_menu_set_arrow_origin (ShellPopupMenu *self,
                                   float           origin)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);

  shell_box_pointer_set_arrow_origin (priv->box_pointer, origin);
}

void
shell_popup_menu_set_source_alignment (ShellPopupMenu *self,
                                       float           alignment)
{
  ShellPopupMenuPrivate *priv = shell_popup_menu_get_instance_private (self);

  shell_box_pointer_set_source_alignment (priv->box_pointer, alignment);
}

/* ShellPopupSubMenu */

struct _ShellPopupSubMenu
{
  ShellPopupMenuBase parent_instance;

  ClutterActor *arrow;
};

G_DEFINE_FINAL_TYPE (ShellPopupSubMenu, shell_popup_sub_menu, SHELL_TYPE_POPUP_MENU_BASE)

static gboolean
sub_menu_needs_scrollbar (ShellPopupSubMenu *self)
{
  ShellPopupMenuBase *top = shell_popup_menu_base_get_top_menu (SHELL_POPUP_MENU_BASE (self));
  ClutterActor *top_actor = shell_popup_menu_base_get_actor (top);
  float natural_height;
  int max_height;

  if (!ST_IS_WIDGET (top_actor))
    return FALSE;

  clutter_actor_get_preferred_height (top_actor, -1, NULL, &natural_height);
  max_height = st_theme_node_get_max_height (st_widget_get_theme_node (ST_WIDGET (top_actor)));
  return max_height >= 0 && natural_height >= max_height;
}

static gboolean
shell_popup_sub_menu_get_sensitive (ShellPopupMenuBase *base)
{
  ShellPopupMenuBasePrivate *priv = PRIV (base);

  if (!priv->sensitive)
    return FALSE;
  if (SHELL_IS_POPUP_BASE_MENU_ITEM (priv->source_actor))
    return shell_popup_base_menu_item_get_sensitive (SHELL_POPUP_BASE_MENU_ITEM (priv->source_actor));
  return TRUE;
}

static void
ease_arrow (ShellPopupSubMenu *self,
            double             angle,
            guint              duration)
{
  g_auto (GValue) v = G_VALUE_INIT;

  g_value_init (&v, G_TYPE_DOUBLE);
  g_value_set_double (&v, angle);
  shell_ease_property (self->arrow, "rotation-angle-z", &v, duration,
                       CLUTTER_EASE_OUT_EXPO, NULL, NULL);
}

static void
on_sub_menu_opened (ClutterActor *actor,
                    gboolean      finished,
                    gpointer      user_data)
{
  if (finished)
    clutter_actor_set_height (actor, -1);
}

static void
on_sub_menu_closed (ClutterActor *actor,
                    gboolean      finished,
                    gpointer      user_data)
{
  if (!finished)
    return;

  clutter_actor_hide (actor);
  clutter_actor_set_height (actor, -1);
}

static gboolean
shell_popup_sub_menu_open (ShellPopupMenuBase  *base,
                           ShellPopupAnimation  animation)
{
  ShellPopupSubMenu *self = SHELL_POPUP_SUB_MENU (base);
  ClutterActor *actor = PRIV (base)->actor;
  gboolean needs_scrollbar, animate;
  float natural_height;
  guint duration;

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_popup_sub_menu_parent_class)->open (base, animation))
    return FALSE;

  needs_scrollbar = sub_menu_needs_scrollbar (self);

  /* St.ScrollView always reserves room for an automatic scrollbar, which
   * looks bad when none is needed. Changes after opening aren't handled. */
  g_object_set (actor, "vscrollbar-policy",
                needs_scrollbar ? ST_POLICY_AUTOMATIC : ST_POLICY_NEVER,
                NULL);

  if (needs_scrollbar)
    st_widget_add_style_pseudo_class (ST_WIDGET (actor), "scrolled");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (actor), "scrolled");

  /* Animating along with a scrollbar looks odd */
  animate = animation != SHELL_POPUP_ANIMATION_NONE && !needs_scrollbar;
  duration = animate ? SUB_MENU_ANIMATION_TIME : 0;

  clutter_actor_get_preferred_height (actor, -1, NULL, &natural_height);
  clutter_actor_set_height (actor, 0);
  shell_ease_float (actor, "height", natural_height, duration,
                    CLUTTER_EASE_OUT_EXPO, on_sub_menu_opened, NULL);
  ease_arrow (self,
              clutter_actor_get_text_direction (actor) == CLUTTER_TEXT_DIRECTION_RTL ? -90 : 90,
              duration);
  return TRUE;
}

static gboolean
shell_popup_sub_menu_close (ShellPopupMenuBase  *base,
                            ShellPopupAnimation  animation)
{
  ShellPopupSubMenu *self = SHELL_POPUP_SUB_MENU (base);
  ClutterActor *actor = PRIV (base)->actor;
  gboolean animate;
  guint duration;

  if (!SHELL_POPUP_MENU_BASE_CLASS (shell_popup_sub_menu_parent_class)->close (base, animation))
    return FALSE;

  deactivate_active_item (base);

  animate = animation != SHELL_POPUP_ANIMATION_NONE && !sub_menu_needs_scrollbar (self);
  duration = animate ? SUB_MENU_ANIMATION_TIME : 0;

  shell_ease_float (actor, "height", 0, duration, CLUTTER_EASE_OUT_EXPO,
                    on_sub_menu_closed, NULL);
  ease_arrow (self, 0, duration);
  return TRUE;
}

static gboolean
on_sub_menu_key_press (ClutterKeyController *controller,
                       ShellPopupSubMenu    *self)
{
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (self);
  uint32_t symbol = 0;

  /* Left returns to the parent menu */
  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  if (shell_popup_menu_base_get_is_open (base) && symbol == CLUTTER_KEY_Left)
    {
      ClutterActor *source = shell_popup_menu_base_get_source_actor (base);

      shell_popup_menu_base_close (base, SHELL_POPUP_ANIMATION_FULL);
      if (source)
        clutter_actor_grab_key_focus (source);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static void
shell_popup_sub_menu_dispose (GObject *object)
{
  ShellPopupSubMenu *self = SHELL_POPUP_SUB_MENU (object);

  g_clear_object (&self->arrow);

  G_OBJECT_CLASS (shell_popup_sub_menu_parent_class)->dispose (object);
}

static void
shell_popup_sub_menu_class_init (ShellPopupSubMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->dispose = shell_popup_sub_menu_dispose;
  base_class->open = shell_popup_sub_menu_open;
  base_class->close = shell_popup_sub_menu_close;
  base_class->get_sensitive = shell_popup_sub_menu_get_sensitive;
}

static void
shell_popup_sub_menu_init (ShellPopupSubMenu *self)
{
}

ShellPopupSubMenu *
_shell_popup_sub_menu_new (ClutterActor *source_actor,
                           ClutterActor *arrow)
{
  ShellPopupSubMenu *self = g_object_new (SHELL_TYPE_POPUP_SUB_MENU,
                                          "source-actor", source_actor,
                                          NULL);
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (self);
  ClutterActor *actor;
  ClutterAction *key_controller;

  self->arrow = g_object_ref (arrow);

  /* A submenu may be a long "More..." list, so it scrolls; the scrollbar
   * only kicks in when the top menu has a CSS max-height */
  actor = g_object_new (ST_TYPE_SCROLL_VIEW,
                        "style-class", "popup-sub-menu",
                        "vscrollbar-policy", ST_POLICY_NEVER,
                        "child", shell_popup_menu_base_get_box (base),
                        "clip-to-allocation", TRUE,
                        NULL);
  shell_popup_menu_base_set_actor (base, actor);
  clutter_actor_hide (actor);

  key_controller = clutter_key_controller_new (NULL);
  g_signal_connect_object (key_controller, "key-press",
                           G_CALLBACK (on_sub_menu_key_press), self, 0);
  clutter_actor_add_action (actor, key_controller);

  return self;
}

/* ShellPopupMenuSection */

G_DEFINE_TYPE (ShellPopupMenuSection, shell_popup_menu_section, SHELL_TYPE_POPUP_MENU_BASE)

/* Sections ignore opening and closing, but tell their items */
static gboolean
shell_popup_menu_section_open (ShellPopupMenuBase  *base,
                               ShellPopupAnimation  animation)
{
  g_signal_emit (base, signals[OPEN_STATE_CHANGED], 0, TRUE);
  return FALSE;
}

static gboolean
shell_popup_menu_section_close (ShellPopupMenuBase  *base,
                                ShellPopupAnimation  animation)
{
  g_signal_emit (base, signals[OPEN_STATE_CHANGED], 0, FALSE);
  return FALSE;
}

static void
shell_popup_menu_section_constructed (GObject *object)
{
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (object);
  ClutterActor *box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (base));

  G_OBJECT_CLASS (shell_popup_menu_section_parent_class)->constructed (object);

  shell_popup_menu_base_set_actor (base, box);
  PRIV (base)->is_open = TRUE;
  st_widget_add_style_class_name (ST_WIDGET (box), "popup-menu-section");
}

static void
shell_popup_menu_section_class_init (ShellPopupMenuSectionClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->constructed = shell_popup_menu_section_constructed;
  base_class->open = shell_popup_menu_section_open;
  base_class->close = shell_popup_menu_section_close;
}

static void
shell_popup_menu_section_init (ShellPopupMenuSection *self)
{
}

/**
 * shell_popup_menu_section_new:
 *
 * Returns: a new #ShellPopupMenuSection, a group of items inside another
 *   menu that is invisible as such
 */
ShellPopupMenuSection *
shell_popup_menu_section_new (void)
{
  return g_object_new (SHELL_TYPE_POPUP_MENU_SECTION, NULL);
}

/* ShellPopupDummyMenu */

struct _ShellPopupDummyMenu
{
  ShellPopupMenuBase parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellPopupDummyMenu, shell_popup_dummy_menu, SHELL_TYPE_POPUP_MENU_BASE)

static gboolean
shell_popup_dummy_menu_open (ShellPopupMenuBase  *base,
                             ShellPopupAnimation  animation)
{
  ShellPopupMenuBasePrivate *priv = PRIV (base);

  if (priv->is_open)
    return FALSE;

  priv->is_open = TRUE;
  g_object_notify_by_pspec (G_OBJECT (base), props[PROP_IS_OPEN]);
  g_signal_emit (base, signals[OPEN_STATE_CHANGED], 0, TRUE);
  return TRUE;
}

static gboolean
shell_popup_dummy_menu_get_sensitive (ShellPopupMenuBase *base)
{
  return TRUE;
}

/* The actor is the source; it isn't the menu's to destroy */
static void
shell_popup_dummy_menu_destroy (ShellPopupMenuBase *base)
{
  ShellPopupMenuBasePrivate *priv = PRIV (base);

  if (priv->actor)
    g_signal_handlers_disconnect_by_func (priv->actor, on_actor_destroy, base);

  g_signal_emit (base, signals[DESTROY], 0);

  g_signal_handlers_disconnect_by_func (shell_session_mode_get_default (),
                                        on_session_updated, base);
}

static void
shell_popup_dummy_menu_constructed (GObject *object)
{
  ShellPopupMenuBase *base = SHELL_POPUP_MENU_BASE (object);

  G_OBJECT_CLASS (shell_popup_dummy_menu_parent_class)->constructed (object);

  shell_popup_menu_base_set_actor (base, shell_popup_menu_base_get_source_actor (base));
}

static void
shell_popup_dummy_menu_class_init (ShellPopupDummyMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->constructed = shell_popup_dummy_menu_constructed;
  base_class->open = shell_popup_dummy_menu_open;
  base_class->get_sensitive = shell_popup_dummy_menu_get_sensitive;
  base_class->destroy = shell_popup_dummy_menu_destroy;
}

static void
shell_popup_dummy_menu_init (ShellPopupDummyMenu *self)
{
}

/**
 * shell_popup_dummy_menu_new:
 * @source_actor: the actor standing in for a menu
 *
 * Returns: a new #ShellPopupDummyMenu, a menu without items for buttons
 *   that act on their own when clicked
 */
ShellPopupDummyMenu *
shell_popup_dummy_menu_new (ClutterActor *source_actor)
{
  return g_object_new (SHELL_TYPE_POPUP_DUMMY_MENU,
                       "source-actor", source_actor,
                       NULL);
}
