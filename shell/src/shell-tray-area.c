/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellTrayArea:
 *
 * App tray icons in the top bar (built in; was the AppIndicator extension).
 *
 * One button per app that registered a StatusNotifierItem. Left click
 * activates the app (or opens its menu if the app asks for that), right
 * click opens its menu, middle click is the app's secondary action and
 * scrolling is passed on. Menus are built from the app's dbusmenu and
 * look like the shell's own menus, with submenus, check marks and radio
 * items, keyboard navigation and blur.
 */

#include "config.h"

#include <meta/display.h>

#include "shell-blur-manager.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-session-mode.h"
#include "shell-tray-area.h"
#include "shell-tray-item-private.h"

#define MENU_MARGIN 4

struct _ShellTrayArea
{
  StBoxLayout parent_instance;

  ClutterActor *ui_group;
  GHashTable *buttons; /* ShellTrayItem -> StButton */

  /* The open menu */
  ShellTrayItem *menu_item;
  ClutterActor *menu_button;
  ClutterActor *menu;       /* covers the stage while open */
  ClutterActor *menu_box;   /* .popup-menu-content */
  ClutterGrab *grab;
};

enum
{
  MENU_OPEN_CHANGED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellTrayArea, shell_tray_area, ST_TYPE_BOX_LAYOUT)

static void close_menu (ShellTrayArea *self);
static void position_menu (ShellTrayArea *self);

/* Menu */

static void build_items (ShellTrayArea     *self,
                         ClutterActor      *box,
                         ShellTrayMenuNode *node);

static void
on_menu_item_clicked (StButton      *button,
                      int            clicked_button,
                      ShellTrayArea *self)
{
  int id = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (button), "tray-menu-id"));

  if (self->menu_item)
    shell_tray_item_menu_clicked (self->menu_item, id, clutter_get_current_event_time ());
  close_menu (self);
}

static void
on_submenu_clicked (StButton      *button,
                    int            clicked_button,
                    ShellTrayArea *self)
{
  ClutterActor *sub = g_object_get_data (G_OBJECT (button), "tray-submenu");
  StIcon *arrow = g_object_get_data (G_OBJECT (button), "tray-arrow");
  int id = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (button), "tray-menu-id"));
  gboolean open = !clutter_actor_is_visible (sub);

  if (open && self->menu_item)
    shell_tray_item_menu_about_to_show (self->menu_item, id);

  if (open)
    clutter_actor_show (sub);
  else
    clutter_actor_hide (sub);

  st_icon_set_icon_name (arrow, open ? "pan-down-symbolic" : "pan-end-symbolic");
  position_menu (self);
  if (open)
    st_widget_add_style_pseudo_class (ST_WIDGET (button), "open");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (button), "open");
}

static ClutterActor *
make_item (ShellTrayArea     *self,
           ShellTrayMenuNode *node)
{
  ClutterActor *button, *row, *label;
  StIcon *ornament;

  button = g_object_new (ST_TYPE_BUTTON,
                         "style-class", "popup-menu-item",
                         "can-focus", TRUE,
                         "track-hover", TRUE,
                         "x-expand", TRUE,
                         "reactive", node->enabled,
                         NULL);
  if (!node->enabled)
    st_widget_add_style_pseudo_class (ST_WIDGET (button), "insensitive");
  g_object_set_data (G_OBJECT (button), "tray-menu-id", GINT_TO_POINTER (node->id));

  row = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, NULL);
  st_bin_set_child (ST_BIN (button), row);

  ornament = g_object_new (ST_TYPE_ICON, "style-class", "popup-menu-ornament", NULL);
  if (node->toggle == 1)
    st_icon_set_icon_name (ornament, node->toggled ? "ornament-check-symbolic" : NULL);
  else if (node->toggle == 2)
    st_icon_set_icon_name (ornament, node->toggled ? "ornament-dot-checked-symbolic"
                                                   : "ornament-dot-unchecked-symbolic");
  clutter_actor_add_child (row, CLUTTER_ACTOR (ornament));
  if (node->toggle != 2)
    st_widget_add_style_class_name (ST_WIDGET (button), "popup-ornamented-menu-item");

  if (node->icon)
    {
      ClutterActor *icon = g_object_new (ST_TYPE_ICON,
                                         "style-class", "popup-menu-icon",
                                         "gicon", node->icon,
                                         NULL);
      clutter_actor_add_child (row, icon);
    }

  label = g_object_new (ST_TYPE_LABEL,
                        "text", node->label ? node->label : "",
                        "x-expand", TRUE,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  clutter_actor_add_child (row, label);
  st_widget_set_label_actor (ST_WIDGET (button), label);

  return button;
}

static void
build_items (ShellTrayArea     *self,
             ClutterActor      *box,
             ShellTrayMenuNode *node)
{
  for (guint i = 0; node->children && i < node->children->len; i++)
    {
      ShellTrayMenuNode *child = g_ptr_array_index (node->children, i);

      if (!child->visible)
        continue;

      if (child->separator)
        {
          ClutterActor *sep = g_object_new (ST_TYPE_BOX_LAYOUT,
                                            "style-class", "popup-separator-menu-item",
                                            NULL);
          ClutterActor *line = g_object_new (ST_TYPE_WIDGET,
                                             "style-class", "popup-separator-menu-item-separator",
                                             "x-expand", TRUE,
                                             "y-expand", TRUE,
                                             "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                             NULL);

          clutter_actor_add_child (sep, line);
          clutter_actor_add_child (box, sep);
          continue;
        }

      if (child->submenu)
        {
          ClutterActor *button = make_item (self, child);
          ClutterActor *row = st_bin_get_child (ST_BIN (button));
          ClutterActor *arrow = g_object_new (ST_TYPE_ICON,
                                              "style-class", "popup-menu-arrow",
                                              "icon-name", "pan-end-symbolic",
                                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                              NULL);
          ClutterActor *sub = g_object_new (ST_TYPE_BOX_LAYOUT,
                                            "style-class", "popup-sub-menu",
                                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                            "visible", FALSE,
                                            NULL);

          clutter_actor_add_child (row, arrow);
          st_widget_add_style_class_name (ST_WIDGET (button), "popup-submenu-menu-item");
          g_object_set_data (G_OBJECT (button), "tray-submenu", sub);
          g_object_set_data (G_OBJECT (button), "tray-arrow", arrow);
          g_signal_connect (button, "clicked", G_CALLBACK (on_submenu_clicked), self);

          build_items (self, sub, child);
          clutter_actor_add_child (box, button);
          clutter_actor_add_child (box, sub);
          continue;
        }

      {
        ClutterActor *button = make_item (self, child);

        g_signal_connect (button, "clicked", G_CALLBACK (on_menu_item_clicked), self);
        clutter_actor_add_child (box, button);
      }
    }
}

static void
position_menu (ShellTrayArea *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  float bx, by, bw, bh, mw, mh;
  MtkRectangle geometry, rect;
  int monitor;
  float x, y;

  clutter_actor_get_transformed_position (self->menu_button, &bx, &by);
  clutter_actor_get_transformed_size (self->menu_button, &bw, &bh);
  rect = (MtkRectangle) { (int) bx, (int) by, MAX ((int) bw, 1), MAX ((int) bh, 1) };
  monitor = meta_display_get_monitor_index_for_rect (display, &rect);
  meta_display_get_monitor_geometry (display, MAX (monitor, 0), &geometry);

  /* Natural size first, then cap the height to the screen (it scrolls) */
  clutter_actor_set_size (self->menu_box, -1, -1);
  clutter_actor_get_preferred_size (self->menu_box, NULL, NULL, &mw, &mh);
  if (mh > geometry.height - (by + bh - geometry.y) - 2 * MENU_MARGIN)
    clutter_actor_set_height (self->menu_box,
                              geometry.height - (by + bh - geometry.y) - 2 * MENU_MARGIN);

  x = bx + bw / 2 - mw / 2;
  x = CLAMP (x, geometry.x + MENU_MARGIN, geometry.x + geometry.width - mw - MENU_MARGIN);
  y = by + bh + MENU_MARGIN;

  clutter_actor_set_position (self->menu_box, roundf (x), roundf (y));
}

static void
collect_state (ClutterActor *actor,
               GHashTable   *expanded,
               int          *focus_id)
{
  ClutterActor *child;
  ClutterActor *focus = clutter_actor_get_stage (actor)
    ? clutter_stage_get_key_focus (CLUTTER_STAGE (clutter_actor_get_stage (actor)))
    : NULL;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *sub = g_object_get_data (G_OBJECT (child), "tray-submenu");
      int id = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (child), "tray-menu-id"));

      if (sub && clutter_actor_is_visible (sub))
        g_hash_table_add (expanded, GINT_TO_POINTER (id));
      if (child == focus && g_object_get_data (G_OBJECT (child), "tray-menu-id"))
        *focus_id = id;

      collect_state (child, expanded, focus_id);
    }
}

static void
restore_state (ClutterActor *actor,
               GHashTable   *expanded,
               int           focus_id)
{
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *sub = g_object_get_data (G_OBJECT (child), "tray-submenu");
      int id = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (child), "tray-menu-id"));

      if (sub && g_hash_table_contains (expanded, GINT_TO_POINTER (id)))
        {
          clutter_actor_show (sub);
          st_icon_set_icon_name (g_object_get_data (G_OBJECT (child), "tray-arrow"), "pan-down-symbolic");
          st_widget_add_style_pseudo_class (ST_WIDGET (child), "open");
        }
      if (focus_id >= 0 && id == focus_id && g_object_get_data (G_OBJECT (child), "tray-menu-id"))
        clutter_actor_grab_key_focus (child);

      restore_state (child, expanded, focus_id);
    }
}

static void
rebuild_menu (ShellTrayArea *self)
{
  ShellTrayMenuNode *root;
  ClutterActor *scroll, *items;

  g_autoptr (GHashTable) expanded = g_hash_table_new (NULL, NULL);
  int focus_id = -1;

  if (!self->menu || !self->menu_item)
    return;

  /* Keep open submenus and the focused item across the rebuild */
  collect_state (self->menu_box, expanded, &focus_id);
  clutter_actor_destroy_all_children (self->menu_box);
  root = shell_tray_item_get_menu (self->menu_item);
  if (!root)
    return;

  scroll = g_object_new (ST_TYPE_SCROLL_VIEW,
                         "hscrollbar-policy", ST_POLICY_NEVER,
                         "vscrollbar-policy", ST_POLICY_AUTOMATIC,
                         "overlay-scrollbars", TRUE,
                         "y-expand", TRUE,
                         NULL);
  items = g_object_new (ST_TYPE_BOX_LAYOUT,
                        "orientation", CLUTTER_ORIENTATION_VERTICAL,
                        NULL);
  st_scroll_view_set_child (ST_SCROLL_VIEW (scroll), ST_SCROLLABLE (items));
  clutter_actor_add_child (self->menu_box, scroll);

  build_items (self, items, root);
  restore_state (items, expanded, focus_id);
  position_menu (self);

  {
    ClutterActor *focus =
      clutter_stage_get_key_focus (CLUTTER_STAGE (clutter_actor_get_stage (self->menu)));

    if (!focus || !clutter_actor_contains (self->menu, focus))
      st_widget_navigate_focus (ST_WIDGET (items), NULL, ST_DIR_TAB_FORWARD, FALSE);
  }
}

static void
on_item_menu_changed (ShellTrayItem *item,
                      ShellTrayArea *self)
{
  if (item == self->menu_item)
    rebuild_menu (self);
}

static gboolean
on_menu_button_press (ClutterActor  *actor,
                      ClutterEvent  *event,
                      ShellTrayArea *self)
{
  ClutterActor *target = clutter_event_get_source (event);

  if (target && clutter_actor_contains (self->menu_box, target))
    return CLUTTER_EVENT_PROPAGATE;

  close_menu (self);
  return CLUTTER_EVENT_STOP;
}

static gboolean
on_menu_key_press (ClutterActor  *actor,
                   ClutterEvent  *event,
                   ShellTrayArea *self)
{
  guint key = clutter_event_get_key_symbol (event);
  ClutterActor *focus = clutter_stage_get_key_focus (CLUTTER_STAGE (clutter_actor_get_stage (actor)));
  StDirectionType dir;

  switch (key)
    {
    case CLUTTER_KEY_Escape:
      close_menu (self);
      return CLUTTER_EVENT_STOP;
    case CLUTTER_KEY_Up:
      dir = ST_DIR_UP;
      break;
    case CLUTTER_KEY_Down:
      dir = ST_DIR_DOWN;
      break;
    default:
      return CLUTTER_EVENT_PROPAGATE;
    }

  st_widget_navigate_focus (ST_WIDGET (self->menu_box),
                            focus && clutter_actor_contains (self->menu_box, focus) ? focus : NULL,
                            dir, TRUE);
  return CLUTTER_EVENT_STOP;
}

static void
close_menu (ShellTrayArea *self)
{
  if (!self->menu)
    return;

  if (self->grab)
    shell_global_pop_modal (shell_global_get (), self->grab);
  self->grab = NULL;

  if (self->menu_button)
    st_widget_remove_style_pseudo_class (ST_WIDGET (self->menu_button), "active");

  clutter_actor_destroy (self->menu);
  self->menu = NULL;
  self->menu_box = NULL;
  self->menu_button = NULL;
  g_clear_object (&self->menu_item);

  g_signal_emit (self, signals[MENU_OPEN_CHANGED], 0, FALSE);
}

static void
open_menu (ShellTrayArea *self,
           ShellTrayItem *item,
           ClutterActor  *button)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));

  close_menu (self);

  self->menu_item = g_object_ref (item);
  self->menu_button = button;

  self->menu = g_object_new (ST_TYPE_WIDGET,
                             "reactive", TRUE,
                             "name", "trayMenu",
                             NULL);
  clutter_actor_add_constraint (self->menu, clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));
  self->menu_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                 "style-class", "popup-menu-content tray-menu",
                                 "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                 NULL);
  clutter_actor_add_child (self->menu, self->menu_box);
  clutter_actor_add_child (self->ui_group ? self->ui_group : stage, self->menu);
  shell_blur_manager_add (shell_blur_manager_get_default (), self->menu_box,
                          SHELL_BLUR_TARGET_POPUP);

  g_signal_connect (self->menu, "button-press-event", G_CALLBACK (on_menu_button_press), self);
  g_signal_connect (self->menu, "touch-event", G_CALLBACK (on_menu_button_press), self);
  g_signal_connect (self->menu, "key-press-event", G_CALLBACK (on_menu_key_press), self);

  self->grab = shell_global_push_modal (shell_global_get (), self->menu, SHELL_ACTION_MODE_POPUP);
  if (!self->grab)
    {
      clutter_actor_destroy (self->menu);
      self->menu = NULL;
      self->menu_box = NULL;
      self->menu_button = NULL;
      g_clear_object (&self->menu_item);
      return;
    }

  st_widget_add_style_pseudo_class (ST_WIDGET (button), "active");
  g_signal_emit (self, signals[MENU_OPEN_CHANGED], 0, TRUE);

  rebuild_menu (self);
  shell_tray_item_menu_about_to_show (item, 0);
}

/* Buttons */

static void
sync_button (ShellTrayItem *item,
             StButton      *button)
{
  StIcon *icon = ST_ICON (st_bin_get_child (ST_BIN (button)));
  const char *title = shell_tray_item_get_tooltip (item);

  st_icon_set_gicon (icon, shell_tray_item_get_icon (item));
  shell_actor_set_visible (CLUTTER_ACTOR (button), shell_tray_item_get_visible (item));

  if (shell_tray_item_get_attention (item))
    st_widget_add_style_class_name (ST_WIDGET (button), "tray-attention");
  else
    st_widget_remove_style_class_name (ST_WIDGET (button), "tray-attention");

  if (title)
    clutter_actor_set_accessible_name (CLUTTER_ACTOR (button), title);
}

static void
on_item_changed (ShellTrayItem *item,
                 ShellTrayArea *self)
{
  StButton *button = g_hash_table_lookup (self->buttons, item);

  if (button)
    sync_button (item, button);
}

static void
on_button_clicked (StButton      *button,
                   int            clicked_button,
                   ShellTrayArea *self)
{
  ShellTrayItem *item = g_object_get_data (G_OBJECT (button), "tray-item");
  float x, y, w, h;

  if (!item)
    return;

  clutter_actor_get_transformed_position (CLUTTER_ACTOR (button), &x, &y);
  clutter_actor_get_transformed_size (CLUTTER_ACTOR (button), &w, &h);

  if (self->menu && self->menu_item == item)
    {
      close_menu (self);
      return;
    }

  switch (clicked_button)
    {
    case CLUTTER_BUTTON_PRIMARY:
      if (shell_tray_item_is_menu (item) && shell_tray_item_has_menu (item))
        open_menu (self, item, CLUTTER_ACTOR (button));
      else
        shell_tray_item_activate (item, (int) (x + w / 2), (int) (y + h));
      break;
    case CLUTTER_BUTTON_MIDDLE:
      shell_tray_item_secondary_activate (item, (int) (x + w / 2), (int) (y + h));
      break;
    case CLUTTER_BUTTON_SECONDARY:
      if (shell_tray_item_has_menu (item))
        open_menu (self, item, CLUTTER_ACTOR (button));
      else
        shell_tray_item_secondary_activate (item, (int) (x + w / 2), (int) (y + h));
      break;
    }
}

static gboolean
on_button_scroll (ClutterActor  *actor,
                  ClutterEvent  *event,
                  ShellTrayArea *self)
{
  ShellTrayItem *item = g_object_get_data (G_OBJECT (actor), "tray-item");
  double dx = 0, dy = 0;

  switch (clutter_event_get_scroll_direction (event))
    {
    case CLUTTER_SCROLL_UP:
      dy = -1;
      break;
    case CLUTTER_SCROLL_DOWN:
      dy = 1;
      break;
    case CLUTTER_SCROLL_LEFT:
      dx = -1;
      break;
    case CLUTTER_SCROLL_RIGHT:
      dx = 1;
      break;
    case CLUTTER_SCROLL_SMOOTH:
      clutter_event_get_scroll_delta (event, &dx, &dy);
      break;
    }

  if (dy != 0)
    shell_tray_item_scroll (item, (int) (dy * 120), FALSE);
  else if (dx != 0)
    shell_tray_item_scroll (item, (int) (dx * 120), TRUE);

  return CLUTTER_EVENT_STOP;
}

static void
on_item_added (ShellTrayWatcher *watcher,
               ShellTrayItem    *item,
               ShellTrayArea    *self)
{
  StButton *button;
  ClutterActor *icon;

  if (g_hash_table_contains (self->buttons, item))
    return;

  icon = g_object_new (ST_TYPE_ICON, "style-class", "system-status-icon", NULL);
  button = g_object_new (ST_TYPE_BUTTON,
                         "style-class", "panel-button tray-button",
                         "button-mask", ST_BUTTON_PRIMARY | ST_BUTTON_MIDDLE | ST_BUTTON_SECONDARY,
                         "can-focus", TRUE,
                         "track-hover", TRUE,
                         "reactive", TRUE,
                         "child", icon,
                         "visible", FALSE,
                         NULL);
  g_object_set_data_full (G_OBJECT (button), "tray-item", g_object_ref (item), g_object_unref);
  g_signal_connect (button, "clicked", G_CALLBACK (on_button_clicked), self);
  g_signal_connect (button, "scroll-event", G_CALLBACK (on_button_scroll), self);

  g_signal_connect_object (item, "changed", G_CALLBACK (on_item_changed), self, 0);
  g_signal_connect_object (item, "menu-changed", G_CALLBACK (on_item_menu_changed), self, 0);

  g_hash_table_insert (self->buttons, g_object_ref (item), button);
  clutter_actor_insert_child_at_index (CLUTTER_ACTOR (self), CLUTTER_ACTOR (button), 0);
  sync_button (item, button);
}

static void
on_item_removed (ShellTrayWatcher *watcher,
                 ShellTrayItem    *item,
                 ShellTrayArea    *self)
{
  ClutterActor *button = g_hash_table_lookup (self->buttons, item);

  if (!button)
    return;

  if (self->menu_item == item)
    close_menu (self);

  g_signal_handlers_disconnect_by_data (item, self);
  clutter_actor_destroy (button);
  g_hash_table_remove (self->buttons, item);
}

/**
 * shell_tray_area_new:
 * @ui_group: the actor menus are shown in
 *
 * Returns: a new #ShellTrayArea for the top bar
 */
ShellTrayArea *
shell_tray_area_new (ClutterActor *ui_group)
{
  ShellTrayArea *self = g_object_new (SHELL_TYPE_TRAY_AREA, NULL);
  ShellTrayWatcher *watcher = shell_tray_watcher_get_default ();
  GList *items;

  self->ui_group = ui_group;

  /* The menu sits in uiGroup above the lock screen and system dialogs:
   * close it whenever they come up, as every popup menu does */
  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (close_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get (), "system-modal-opened",
                           G_CALLBACK (close_menu), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (watcher, "item-added", G_CALLBACK (on_item_added), self, 0);
  g_signal_connect_object (watcher, "item-removed", G_CALLBACK (on_item_removed), self, 0);

  items = shell_tray_watcher_get_items (watcher);
  for (GList *l = items; l; l = l->next)
    on_item_added (watcher, l->data, self);
  g_list_free (items);

  return self;
}

static void
shell_tray_area_dispose (GObject *object)
{
  ShellTrayArea *self = SHELL_TRAY_AREA (object);

  close_menu (self);
  g_clear_pointer (&self->buttons, g_hash_table_unref);

  G_OBJECT_CLASS (shell_tray_area_parent_class)->dispose (object);
}

static void
shell_tray_area_hide (ClutterActor *actor)
{
  CLUTTER_ACTOR_CLASS (shell_tray_area_parent_class)->hide (actor);
  close_menu (SHELL_TRAY_AREA (actor));
}

static void
shell_tray_area_class_init (ShellTrayAreaClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_tray_area_dispose;
  CLUTTER_ACTOR_CLASS (klass)->hide = shell_tray_area_hide;

  /**
   * ShellTrayArea::menu-open-changed:
   * @self: the tray area
   * @open: whether an app's menu is open
   */
  signals[MENU_OPEN_CHANGED] =
    g_signal_new ("menu-open-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_tray_area_init (ShellTrayArea *self)
{
  self->buttons = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  st_widget_set_style_class_name (ST_WIDGET (self), "tray-area");
}
