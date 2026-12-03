/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * ShellPopupMenuManager:
 *
 * Runs a group of menus, such as those of the top bar: an open menu holds
 * a modal grab, a click outside it or Escape closes it, and hovering or
 * focusing another menu's source switches to that menu.
 * Replaces PopupMenuManager in js/ui/popupMenu.js.
 */

#include "config.h"

#include "shell-global.h"
#include "shell-popup-menu.h"

struct _ShellPopupMenuManager
{
  GObject parent_instance;

  ShellActionMode action_mode;
  GPtrArray *menus;
  ShellPopupMenuBase *active_menu;
  ClutterGrab *grab;

  ClutterAction *key_controller;
  ClutterAction *click_gesture;
  ClutterAction *motion_controller;
  gulong key_focus_id;
};

G_DEFINE_FINAL_TYPE (ShellPopupMenuManager, shell_popup_menu_manager, G_TYPE_OBJECT)

static ShellPopupMenuBase *
find_menu_for_source (ShellPopupMenuManager *self,
                      ClutterActor          *source)
{
  for (; source; source = clutter_actor_get_parent (source))
    {
      for (guint i = 0; i < self->menus->len; i++)
        {
          ShellPopupMenuBase *menu = g_ptr_array_index (self->menus, i);

          if (shell_popup_menu_base_get_source_actor (menu) == source)
            return menu;
        }
    }

  return NULL;
}

static void
change_menu (ShellPopupMenuManager *self,
             ShellPopupMenuBase    *menu)
{
  shell_popup_menu_base_open (menu, self->active_menu ? SHELL_POPUP_ANIMATION_FADE
                                                      : SHELL_POPUP_ANIMATION_FULL);
}

static void
remove_actions (ShellPopupMenuManager *self,
                ShellPopupMenuBase    *menu)
{
  ClutterActor *actor = shell_popup_menu_base_get_actor (menu);

  if (!actor)
    return;

  clutter_actor_remove_action (actor, self->key_controller);
  clutter_actor_remove_action (actor, self->click_gesture);
  clutter_actor_remove_action (actor, self->motion_controller);
}

static void
stop_tracking_key_focus (ShellPopupMenuManager *self)
{
  g_clear_signal_handler (&self->key_focus_id,
                          shell_global_get_stage (shell_global_get ()));
}

static void
on_key_focus_changed (ClutterStage          *stage,
                      GParamSpec            *pspec,
                      ShellPopupMenuManager *self)
{
  ShellPopupMenuBase *menu;

  if (!self->active_menu)
    return;

  menu = find_menu_for_source (self, clutter_stage_get_key_focus (stage));
  if (menu)
    change_menu (self, menu);
}

static void
on_menu_open_state_changed (ShellPopupMenuBase    *menu,
                            gboolean               open,
                            ShellPopupMenuManager *self)
{
  ShellGlobal *global = shell_global_get ();

  if (open && self->active_menu == menu)
    return;

  if (open)
    {
      ShellPopupMenuBase *old_menu = self->active_menu;
      ClutterGrab *old_grab = self->grab;
      ClutterActor *actor = shell_popup_menu_base_get_actor (menu);

      self->grab = shell_global_push_modal (global, actor, self->action_mode);
      self->active_menu = menu;

      if (old_menu)
        {
          remove_actions (self, old_menu);
          shell_popup_menu_base_close (old_menu, SHELL_POPUP_ANIMATION_FADE);
        }
      if (old_grab)
        shell_global_pop_modal (global, old_grab);

      clutter_actor_add_action_full (actor, "popup-manager-key-controller",
                                     CLUTTER_PHASE_CAPTURE, self->key_controller);
      clutter_actor_add_action_full (actor, "popup-manager-click-gesture",
                                     CLUTTER_PHASE_CAPTURE, self->click_gesture);
      clutter_actor_add_action_full (actor, "popup-manager-motion-controller",
                                     CLUTTER_PHASE_CAPTURE, self->motion_controller);

      if (!self->key_focus_id)
        self->key_focus_id = g_signal_connect (shell_global_get_stage (global), "notify::key-focus",
                                               G_CALLBACK (on_key_focus_changed), self);
    }
  else if (self->active_menu == menu)
    {
      self->active_menu = NULL;
      if (self->grab)
        shell_global_pop_modal (global, g_steal_pointer (&self->grab));

      remove_actions (self, menu);
      stop_tracking_key_focus (self);
    }
}

static gboolean
on_key_press (ClutterKeyController  *controller,
              ShellPopupMenuManager *self)
{
  ShellPopupMenuBase *menu = self->active_menu;
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  ClutterActor *actor;
  uint32_t symbol = 0;

  if (!menu)
    return CLUTTER_EVENT_PROPAGATE;

  actor = shell_popup_menu_base_get_actor (menu);
  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);

  if (symbol == CLUTTER_KEY_Down && clutter_stage_get_key_focus (stage) == actor)
    {
      st_widget_navigate_focus (ST_WIDGET (actor), NULL, ST_DIR_TAB_FORWARD, FALSE);
      return CLUTTER_EVENT_STOP;
    }

  if (symbol == CLUTTER_KEY_Escape && shell_popup_menu_base_get_is_open (menu))
    {
      shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

/* Clicks outside the open menu close it */
static gboolean
on_may_recognize (ClutterGesture        *gesture,
                  ShellPopupMenuManager *self)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  const ClutterEvent *event = clutter_gesture_get_point_event (gesture, 0);
  ClutterActor *target;

  if (!self->active_menu || !event)
    return FALSE;

  target = clutter_stage_get_event_actor (stage, event);
  return !clutter_actor_contains (shell_popup_menu_base_get_actor (self->active_menu), target);
}

static void
on_recognize (ClutterGesture        *gesture,
              ShellPopupMenuManager *self)
{
  if (self->active_menu)
    shell_popup_menu_base_close (self->active_menu, SHELL_POPUP_ANIMATION_FULL);
}

static void
on_enter (ClutterMotionController *controller,
          ClutterSprite           *sprite,
          float                    x,
          float                    y,
          ShellPopupMenuManager   *self)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  graphene_point_t coords;
  ClutterActor *target;
  ShellPopupMenuBase *hovered;

  clutter_sprite_get_coords (sprite, &coords);
  target = clutter_stage_get_actor_at_pos (stage, CLUTTER_PICK_ALL, coords.x, coords.y);
  hovered = find_menu_for_source (self, target);

  if (hovered && hovered != self->active_menu)
    change_menu (self, hovered);
}

static void
on_menu_destroy (ShellPopupMenuBase    *menu,
                 ShellPopupMenuManager *self)
{
  shell_popup_menu_manager_remove_menu (self, menu);
}

static void
shell_popup_menu_manager_dispose (GObject *object)
{
  ShellPopupMenuManager *self = SHELL_POPUP_MENU_MANAGER (object);

  while (self->menus->len > 0)
    shell_popup_menu_manager_remove_menu (self, g_ptr_array_index (self->menus, 0));

  g_clear_object (&self->key_controller);
  g_clear_object (&self->click_gesture);
  g_clear_object (&self->motion_controller);

  G_OBJECT_CLASS (shell_popup_menu_manager_parent_class)->dispose (object);
}

static void
shell_popup_menu_manager_finalize (GObject *object)
{
  ShellPopupMenuManager *self = SHELL_POPUP_MENU_MANAGER (object);

  g_ptr_array_unref (self->menus);

  G_OBJECT_CLASS (shell_popup_menu_manager_parent_class)->finalize (object);
}

static void
shell_popup_menu_manager_class_init (ShellPopupMenuManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_popup_menu_manager_dispose;
  object_class->finalize = shell_popup_menu_manager_finalize;
}

static void
shell_popup_menu_manager_init (ShellPopupMenuManager *self)
{
  self->menus = g_ptr_array_new_with_free_func (g_object_unref);

  self->key_controller = g_object_ref_sink (clutter_key_controller_new (NULL));
  g_signal_connect (self->key_controller, "key-press", G_CALLBACK (on_key_press), self);

  self->click_gesture = g_object_ref_sink (clutter_click_gesture_new ());
  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (self->click_gesture), TRUE);
  g_signal_connect (self->click_gesture, "may-recognize", G_CALLBACK (on_may_recognize), self);
  g_signal_connect (self->click_gesture, "recognize", G_CALLBACK (on_recognize), self);

  self->motion_controller = g_object_ref_sink (clutter_motion_controller_new ());
  g_signal_connect (self->motion_controller, "enter", G_CALLBACK (on_enter), self);
}

/**
 * shell_popup_menu_manager_new:
 * @action_mode: the keybindings allowed while a menu is open, usually
 *   %SHELL_ACTION_MODE_POPUP
 *
 * Returns: a new #ShellPopupMenuManager
 */
ShellPopupMenuManager *
shell_popup_menu_manager_new (ShellActionMode action_mode)
{
  ShellPopupMenuManager *self = g_object_new (SHELL_TYPE_POPUP_MENU_MANAGER, NULL);

  self->action_mode = action_mode;
  return self;
}

/**
 * shell_popup_menu_manager_add_menu:
 * @self: a #ShellPopupMenuManager
 * @menu: the menu to manage
 * @position: where among the menus to put it, or -1 for the end
 */
void
shell_popup_menu_manager_add_menu (ShellPopupMenuManager *self,
                                   ShellPopupMenuBase    *menu,
                                   int                    position)
{
  g_return_if_fail (SHELL_IS_POPUP_MENU_MANAGER (self));
  g_return_if_fail (SHELL_IS_POPUP_MENU_BASE (menu));

  if (g_ptr_array_find (self->menus, menu, NULL))
    return;

  g_signal_connect (menu, "open-state-changed", G_CALLBACK (on_menu_open_state_changed), self);
  g_signal_connect (menu, "destroy", G_CALLBACK (on_menu_destroy), self);

  if (position < 0 || (guint) position >= self->menus->len)
    g_ptr_array_add (self->menus, g_object_ref (menu));
  else
    g_ptr_array_insert (self->menus, position, g_object_ref (menu));
}

/**
 * shell_popup_menu_manager_remove_menu:
 * @self: a #ShellPopupMenuManager
 * @menu: a managed menu
 */
void
shell_popup_menu_manager_remove_menu (ShellPopupMenuManager *self,
                                      ShellPopupMenuBase    *menu)
{
  guint index;

  g_return_if_fail (SHELL_IS_POPUP_MENU_MANAGER (self));

  if (menu == self->active_menu)
    {
      self->active_menu = NULL;
      if (self->grab)
        shell_global_pop_modal (shell_global_get (), g_steal_pointer (&self->grab));

      remove_actions (self, menu);
      stop_tracking_key_focus (self);
    }

  if (!g_ptr_array_find (self->menus, menu, &index))
    return;

  g_signal_handlers_disconnect_by_data (menu, self);
  g_ptr_array_remove_index (self->menus, index);
}

/**
 * shell_popup_menu_manager_get_active_menu:
 * @self: a #ShellPopupMenuManager
 *
 * Returns: (transfer none) (nullable): the open menu
 */
ShellPopupMenuBase *
shell_popup_menu_manager_get_active_menu (ShellPopupMenuManager *self)
{
  return self->active_menu;
}
