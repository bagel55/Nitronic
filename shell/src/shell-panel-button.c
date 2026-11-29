/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellPanelButtonBox:
 *
 * A top bar item: padded by the theme's `-natural-hpadding`, shrinking to
 * `-minimum-hpadding` when the bar is crowded. The panel places its
 * #ShellPanelButtonBox:container.
 */

#include "config.h"

#include <meta/display.h>
#include <meta/meta-workspace-manager.h>
#include <meta/workspace.h>

#include "shell-global.h"
#include "shell-panel-button.h"

/* ShellPanelButtonBox */

typedef struct
{
  StBin *container;
  float min_hpadding;
  float nat_hpadding;
} ShellPanelButtonBoxPrivate;

enum {
  BOX_PROP_0,
  BOX_PROP_CONTAINER,
};

G_DEFINE_TYPE_WITH_PRIVATE (ShellPanelButtonBox, shell_panel_button_box, ST_TYPE_WIDGET)

static void
shell_panel_button_box_style_changed (StWidget *widget)
{
  ShellPanelButtonBoxPrivate *priv =
    shell_panel_button_box_get_instance_private (SHELL_PANEL_BUTTON_BOX (widget));
  StThemeNode *node = st_widget_get_theme_node (widget);

  ST_WIDGET_CLASS (shell_panel_button_box_parent_class)->style_changed (widget);

  priv->min_hpadding = st_theme_node_get_length (node, "-minimum-hpadding");
  priv->nat_hpadding = st_theme_node_get_length (node, "-natural-hpadding");
}

static void
shell_panel_button_box_get_preferred_width (ClutterActor *actor,
                                            float         for_height,
                                            float        *min_width_p,
                                            float        *natural_width_p)
{
  ShellPanelButtonBoxPrivate *priv =
    shell_panel_button_box_get_instance_private (SHELL_PANEL_BUTTON_BOX (actor));
  ClutterActor *child = clutter_actor_get_first_child (actor);
  float min = 0, nat = 0;

  if (child)
    clutter_actor_get_preferred_width (child, -1, &min, &nat);

  if (min_width_p)
    *min_width_p = min + 2 * priv->min_hpadding;
  if (natural_width_p)
    *natural_width_p = nat + 2 * priv->nat_hpadding;
}

static void
shell_panel_button_box_get_preferred_height (ClutterActor *actor,
                                             float         for_width,
                                             float        *min_height_p,
                                             float        *natural_height_p)
{
  ClutterActor *child = clutter_actor_get_first_child (actor);
  float min = 0, nat = 0;

  if (child)
    clutter_actor_get_preferred_height (child, -1, &min, &nat);

  if (min_height_p)
    *min_height_p = min;
  if (natural_height_p)
    *natural_height_p = nat;
}

static void
shell_panel_button_box_allocate (ClutterActor          *actor,
                                 const ClutterActorBox *box)
{
  ShellPanelButtonBoxPrivate *priv =
    shell_panel_button_box_get_instance_private (SHELL_PANEL_BUTTON_BOX (actor));
  ClutterActor *child;
  ClutterActorBox child_box;
  float nat_width, avail_width, avail_height, padding;

  clutter_actor_set_allocation (actor, box);

  child = clutter_actor_get_first_child (actor);
  if (!child)
    return;

  clutter_actor_get_preferred_width (child, -1, NULL, &nat_width);
  avail_width = box->x2 - box->x1;
  avail_height = box->y2 - box->y1;

  padding = nat_width + 2 * priv->nat_hpadding <= avail_width
    ? priv->nat_hpadding
    : priv->min_hpadding;

  child_box.x1 = padding;
  child_box.x2 = avail_width - padding;
  child_box.y1 = 0;
  child_box.y2 = avail_height;
  clutter_actor_allocate (child, &child_box);
}

static void
shell_panel_button_box_destroy (ClutterActor *actor)
{
  ShellPanelButtonBoxPrivate *priv =
    shell_panel_button_box_get_instance_private (SHELL_PANEL_BUTTON_BOX (actor));

  if (priv->container)
    {
      StBin *container = g_steal_pointer (&priv->container);

      st_bin_set_child (container, NULL);
      clutter_actor_destroy (CLUTTER_ACTOR (container));
      g_object_unref (container);
    }

  CLUTTER_ACTOR_CLASS (shell_panel_button_box_parent_class)->destroy (actor);
}

static void
shell_panel_button_box_get_property (GObject    *object,
                                     guint       prop_id,
                                     GValue     *value,
                                     GParamSpec *pspec)
{
  ShellPanelButtonBoxPrivate *priv =
    shell_panel_button_box_get_instance_private (SHELL_PANEL_BUTTON_BOX (object));

  if (prop_id == BOX_PROP_CONTAINER)
    g_value_set_object (value, priv->container);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_panel_button_box_constructed (GObject *object)
{
  ShellPanelButtonBoxPrivate *priv =
    shell_panel_button_box_get_instance_private (SHELL_PANEL_BUTTON_BOX (object));

  G_OBJECT_CLASS (shell_panel_button_box_parent_class)->constructed (object);

  /* The default style class, unless one was given */
  if (!st_widget_get_style_class_name (ST_WIDGET (object)))
    st_widget_set_style_class_name (ST_WIDGET (object), "panel-button");

  priv->container = g_object_ref_sink (ST_BIN (st_bin_new ()));
  st_bin_set_child (priv->container, CLUTTER_ACTOR (object));
}

static void
shell_panel_button_box_class_init (ShellPanelButtonBoxClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->constructed = shell_panel_button_box_constructed;
  object_class->get_property = shell_panel_button_box_get_property;
  actor_class->get_preferred_width = shell_panel_button_box_get_preferred_width;
  actor_class->get_preferred_height = shell_panel_button_box_get_preferred_height;
  actor_class->allocate = shell_panel_button_box_allocate;
  actor_class->destroy = shell_panel_button_box_destroy;
  widget_class->style_changed = shell_panel_button_box_style_changed;

  /**
   * ShellPanelButtonBox:container:
   *
   * The bin holding the button, which the panel places.
   */
  g_object_class_install_property (object_class, BOX_PROP_CONTAINER,
                                   g_param_spec_object ("container", NULL, NULL, ST_TYPE_BIN,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
}

static void
shell_panel_button_box_init (ShellPanelButtonBox *self)
{
  clutter_actor_set_x_expand (CLUTTER_ACTOR (self), TRUE);
  clutter_actor_set_y_expand (CLUTTER_ACTOR (self), TRUE);
}

/**
 * shell_panel_button_box_get_container:
 * @self: a #ShellPanelButtonBox
 *
 * Returns: (transfer none) (nullable): the bin holding the button
 */
StBin *
shell_panel_button_box_get_container (ShellPanelButtonBox *self)
{
  ShellPanelButtonBoxPrivate *priv = shell_panel_button_box_get_instance_private (self);

  return priv->container;
}

/* ShellPanelButton */

typedef struct
{
  ShellPopupMenuBase *menu;
  ClutterAction *click_gesture;
  ClutterAction *key_controller;
  float menu_alignment;
  gboolean dont_create_menu;
} ShellPanelButtonPrivate;

enum {
  PROP_0,
  PROP_MENU_ALIGNMENT,
  PROP_DONT_CREATE_MENU,
  PROP_MENU,
  N_PROPS
};

enum {
  MENU_SET,
  N_SIGNALS
};

static GParamSpec *props[N_PROPS] = { NULL, };
static guint signals[N_SIGNALS] = { 0, };

G_DEFINE_TYPE_WITH_PRIVATE (ShellPanelButton, shell_panel_button, SHELL_TYPE_PANEL_BUTTON_BOX)

static void
on_click (ClutterGesture   *gesture,
          ShellPanelButton *self)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (self);

  if (priv->menu)
    shell_popup_menu_base_toggle (priv->menu);
}

/* Left and Right move along the top bar, also from inside an open menu */
static gboolean
on_menu_key_press (ClutterKeyController *controller,
                   ShellPanelButton     *self)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (self);
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  StFocusManager *focus_manager = shell_global_get_focus_manager (shell_global_get ());
  ClutterActor *key_focus, *focus_actor, *menu_actor;
  StWidget *group;
  uint32_t symbol = 0;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  if (symbol != CLUTTER_KEY_Left && symbol != CLUTTER_KEY_Right)
    return CLUTTER_EVENT_PROPAGATE;

  key_focus = clutter_stage_get_key_focus (stage);
  menu_actor = priv->menu ? shell_popup_menu_base_get_actor (priv->menu) : NULL;
  focus_actor = menu_actor && clutter_actor_contains (menu_actor, key_focus)
    ? CLUTTER_ACTOR (self) : key_focus;

  group = focus_actor ? st_focus_manager_get_group (focus_manager, ST_WIDGET (focus_actor)) : NULL;
  if (!group)
    return CLUTTER_EVENT_PROPAGATE;

  st_widget_navigate_focus (group, focus_actor,
                            symbol == CLUTTER_KEY_Left ? ST_DIR_LEFT : ST_DIR_RIGHT,
                            FALSE);
  return CLUTTER_EVENT_STOP;
}

static void
on_open_state_changed (ShellPopupMenuBase *menu,
                       gboolean            open,
                       ShellPanelButton   *self)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  MetaWorkspace *workspace;
  ClutterActor *menu_actor = shell_popup_menu_base_get_actor (menu);
  MtkRectangle work_area;
  int scale_factor;
  float margins;
  g_autofree char *style = NULL;

  if (open)
    st_widget_add_style_pseudo_class (ST_WIDGET (self), "active");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self), "active");

  if (!ST_IS_WIDGET (menu_actor) || menu_actor == CLUTTER_ACTOR (self))
    return;

  /* A max-height only helps when part of the menu scrolls, so its minimum
   * height is below its natural one. Work area and margins are physical
   * pixels; CSS is logical. */
  workspace = meta_workspace_manager_get_active_workspace (shell_global_get_workspace_manager (global));
  meta_workspace_get_work_area_for_monitor (workspace,
                                            meta_display_get_primary_monitor (display),
                                            &work_area);
  scale_factor = st_theme_context_get_scale_factor (
    st_theme_context_get_for_stage (shell_global_get_stage (global)));
  margins = clutter_actor_get_margin_top (menu_actor) + clutter_actor_get_margin_bottom (menu_actor);

  style = g_strdup_printf ("max-height: %dpx;",
                           (int) roundf ((work_area.height - margins) / MAX (scale_factor, 1)));
  st_widget_set_style (ST_WIDGET (menu_actor), style);
}

static void
shell_panel_button_hide (ClutterActor *actor)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (SHELL_PANEL_BUTTON (actor));

  CLUTTER_ACTOR_CLASS (shell_panel_button_parent_class)->hide (actor);

  if (priv->menu)
    shell_popup_menu_base_close (priv->menu, SHELL_POPUP_ANIMATION_NONE);
}

static void
shell_panel_button_destroy (ClutterActor *actor)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (SHELL_PANEL_BUTTON (actor));

  if (priv->menu)
    {
      g_autoptr (ShellPopupMenuBase) menu = g_steal_pointer (&priv->menu);

      g_signal_handlers_disconnect_by_data (menu, actor);
      shell_popup_menu_base_destroy (menu);
    }

  CLUTTER_ACTOR_CLASS (shell_panel_button_parent_class)->destroy (actor);
}

static void
shell_panel_button_constructed (GObject *object)
{
  ShellPanelButton *self = SHELL_PANEL_BUTTON (object);
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (self);

  G_OBJECT_CLASS (shell_panel_button_parent_class)->constructed (object);

  priv->click_gesture = clutter_click_gesture_new ();
  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (priv->click_gesture), TRUE);
  g_signal_connect (priv->click_gesture, "recognize", G_CALLBACK (on_click), self);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->click_gesture), !priv->dont_create_menu);
  clutter_actor_add_action (CLUTTER_ACTOR (self), priv->click_gesture);

  priv->key_controller = g_object_ref_sink (clutter_key_controller_new (NULL));
  g_signal_connect (priv->key_controller, "key-press", G_CALLBACK (on_menu_key_press), self);

  if (priv->dont_create_menu)
    {
      priv->menu = SHELL_POPUP_MENU_BASE (shell_popup_dummy_menu_new (CLUTTER_ACTOR (self)));
      clutter_actor_add_action (CLUTTER_ACTOR (self), priv->key_controller);
    }
  else
    {
      ShellPopupMenu *menu = shell_popup_menu_new (CLUTTER_ACTOR (self), priv->menu_alignment, ST_SIDE_TOP);

      shell_panel_button_set_menu (self, SHELL_POPUP_MENU_BASE (menu));
      g_object_unref (menu);
    }
}

static void
shell_panel_button_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (SHELL_PANEL_BUTTON (object));

  switch (prop_id)
    {
    case PROP_MENU_ALIGNMENT:
      priv->menu_alignment = g_value_get_float (value);
      break;
    case PROP_DONT_CREATE_MENU:
      priv->dont_create_menu = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_panel_button_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (SHELL_PANEL_BUTTON (object));

  switch (prop_id)
    {
    case PROP_MENU_ALIGNMENT:
      g_value_set_float (value, priv->menu_alignment);
      break;
    case PROP_DONT_CREATE_MENU:
      g_value_set_boolean (value, priv->dont_create_menu);
      break;
    case PROP_MENU:
      g_value_set_object (value, priv->menu);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_panel_button_dispose (GObject *object)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (SHELL_PANEL_BUTTON (object));

  g_clear_object (&priv->menu);
  g_clear_object (&priv->key_controller);

  G_OBJECT_CLASS (shell_panel_button_parent_class)->dispose (object);
}

static void
shell_panel_button_class_init (ShellPanelButtonClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->constructed = shell_panel_button_constructed;
  object_class->set_property = shell_panel_button_set_property;
  object_class->get_property = shell_panel_button_get_property;
  object_class->dispose = shell_panel_button_dispose;
  actor_class->hide = shell_panel_button_hide;
  actor_class->destroy = shell_panel_button_destroy;

  /**
   * ShellPanelButton:menu-alignment:
   *
   * Where along the button the menu's arrow points, from 0 to 1.
   */
  props[PROP_MENU_ALIGNMENT] =
    g_param_spec_float ("menu-alignment", NULL, NULL, 0, 1, 0,
                        G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  /**
   * ShellPanelButton:dont-create-menu:
   *
   * Whether the button acts on its own instead of opening a menu.
   */
  props[PROP_DONT_CREATE_MENU] =
    g_param_spec_boolean ("dont-create-menu", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
  props[PROP_MENU] =
    g_param_spec_object ("menu", NULL, NULL, SHELL_TYPE_POPUP_MENU_BASE,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellPanelButton::menu-set:
   *
   * Emitted when the button got a new menu.
   */
  signals[MENU_SET] =
    g_signal_new ("menu-set", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_panel_button_init (ShellPanelButton *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  clutter_actor_set_reactive (actor, TRUE);
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);
  st_widget_set_track_hover (ST_WIDGET (self), TRUE);
  clutter_actor_set_accessible_role (actor, ATK_ROLE_MENU);
}

/**
 * shell_panel_button_new:
 * @menu_alignment: where along the button the menu's arrow points
 * @name_text: (nullable): the accessible name
 * @dont_create_menu: whether the button acts on its own instead
 *
 * Returns: a new #ShellPanelButton
 */
ShellPanelButton *
shell_panel_button_new (float       menu_alignment,
                        const char *name_text,
                        gboolean    dont_create_menu)
{
  return g_object_new (SHELL_TYPE_PANEL_BUTTON,
                       "menu-alignment", menu_alignment,
                       "accessible-name", name_text ? name_text : "",
                       "dont-create-menu", dont_create_menu,
                       NULL);
}

/**
 * shell_panel_button_get_menu:
 * @self: a #ShellPanelButton
 *
 * Returns: (transfer none) (nullable): the button's menu
 */
ShellPopupMenuBase *
shell_panel_button_get_menu (ShellPanelButton *self)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (self);

  return priv->menu;
}

/**
 * shell_panel_button_set_menu:
 * @self: a #ShellPanelButton
 * @menu: (nullable): the new menu; the old one is destroyed
 */
void
shell_panel_button_set_menu (ShellPanelButton   *self,
                             ShellPopupMenuBase *menu)
{
  ShellPanelButtonPrivate *priv = shell_panel_button_get_instance_private (self);
  ClutterActor *ui_group = shell_global_get_ui_group (shell_global_get ());

  if (priv->menu)
    {
      g_autoptr (ShellPopupMenuBase) old = g_steal_pointer (&priv->menu);
      ClutterActor *old_actor = shell_popup_menu_base_get_actor (old);

      if (old_actor)
        clutter_actor_remove_action (old_actor, priv->key_controller);
      g_signal_handlers_disconnect_by_data (old, self);
      shell_popup_menu_base_destroy (old);
    }

  if (menu)
    {
      ClutterActor *actor = shell_popup_menu_base_get_actor (menu);

      priv->menu = g_object_ref (menu);
      st_widget_add_style_class_name (ST_WIDGET (actor), "panel-menu");
      g_signal_connect (menu, "open-state-changed", G_CALLBACK (on_open_state_changed), self);
      clutter_actor_add_action (actor, priv->key_controller);

      if (ui_group)
        clutter_actor_add_child (ui_group, actor);
      clutter_actor_hide (actor);
    }

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (priv->click_gesture), menu != NULL);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_MENU]);
  g_signal_emit (self, signals[MENU_SET], 0);
}

void
shell_panel_button_set_sensitive (ShellPanelButton *self,
                                  gboolean          sensitive)
{
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), sensitive);
  st_widget_set_can_focus (ST_WIDGET (self), sensitive);
  st_widget_set_track_hover (ST_WIDGET (self), sensitive);
}
