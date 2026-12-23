/* SPDX-License-Identifier: GPL-2.0-or-later */
/* App folders in the app grid: a folder's tile shows its first four apps,
 * and follows them when an app is dragged to the front inside the folder's
 * dialog (the dialog reorders its own grid before the folder's setting
 * changes, so the redisplay that follows finds the order already moved).
 * An app unpinned from the dash whose category has a shown folder lands in
 * that folder, not loose in the grid. */
#include <clutter/clutter.h>

#include "shell-app-display.h"
#include "shell-app-favorites.h"
#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-overview.h"
#include "test-util.h"

/* A folder listing its apps, one more than its tile shows */
#define ORDER_ID "nitronic-order"
#define ORDER_APPS { "nitronic-order-a.desktop", "nitronic-order-b.desktop", "nitronic-order-c.desktop", \
                     "nitronic-order-d.desktop", "nitronic-order-e.desktop", NULL }
/* A folder taking its apps by category */
#define CATEGORY_ID "nitronic-category"
#define CATEGORY_APPS { "nitronic-category-a.desktop", "nitronic-category-b.desktop", NULL }

static ClutterVirtualInputDevice *pointer;
static ClutterVirtualInputDevice *keyboard;

static ClutterActor *
stage (void)
{
  return CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
}

static ClutterActor *
find_item (ClutterActor *actor, const char *type, const char *id)
{
  ClutterActor *child, *found;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      if (G_TYPE_CHECK_INSTANCE_TYPE (child, g_type_from_name (type)) && clutter_actor_is_mapped (child) &&
          g_strcmp0 (shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (child)), id) == 0)
        return child;
      if ((found = find_item (child, type, id)))
        return found;
    }
  return NULL;
}

static ClutterActor *
find_type (ClutterActor *actor, const char *type)
{
  ClutterActor *child, *found;

  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      if (G_TYPE_CHECK_INSTANCE_TYPE (child, g_type_from_name (type)))
        return child;
      if ((found = find_type (child, type)))
        return found;
    }
  return NULL;
}

static void
collect_icons (ClutterActor *actor, GPtrArray *icons)
{
  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (ST_IS_ICON (child))
        g_ptr_array_add (icons, child);
      collect_icons (child, icons);
    }
}

/* Whether @folder's tile shows @app_id's icon (in slot @slot, or anywhere
 * if @slot is -1) */
static gboolean
tile_shows (const char *folder, const char *app_id, int slot)
{
  ClutterActor *icon = find_item (stage (), "ShellFolderIcon", folder);
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (), app_id);
  g_autoptr (GPtrArray) icons = g_ptr_array_new ();
  GIcon *gicon;

  if (!icon || !app)
    return FALSE;
  gicon = g_app_info_get_icon (G_APP_INFO (shell_app_get_app_info (app)));
  collect_icons (icon, icons);
  for (guint i = 0; i < icons->len; i++)
    {
      GIcon *shown = st_icon_get_gicon (icons->pdata[i]);

      if ((slot == -1 || (int) i == slot) && shown && g_icon_equal (shown, gicon))
        return TRUE;
    }
  return FALSE;
}

typedef struct
{
  const char *folder;
  const char *app_id;
  int         slot;
} TileCheck;

static gboolean
tile_check (gpointer data)
{
  TileCheck *check = data;

  return tile_shows (check->folder, check->app_id, check->slot);
}

static gboolean
modal_count_is (gpointer data)
{
  return shell_global_get_modal_count (shell_global_get ()) == GPOINTER_TO_UINT (data);
}

static gboolean
item_shown (gpointer data)
{
  return find_item (stage (), "ShellFolderIcon", data) != NULL;
}

/* Whether the app grid shows @app_id loose, outside any folder */
static gboolean
loose_in_grid (const char *app_id)
{
  ClutterActor *display = find_type (stage (), "ShellAppDisplay");

  return display && find_item (display, "ShellAppIcon", app_id) != NULL;
}

static void
move_pointer (float x, float y)
{
  clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), x, y);
  /* Virtual input reaches the shell through the backend's input thread */
  shell_automation_sleep (30);
}

static void
button (gboolean pressed)
{
  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (), CLUTTER_BUTTON_PRIMARY,
                                              pressed ? CLUTTER_BUTTON_STATE_PRESSED
                                                      : CLUTTER_BUTTON_STATE_RELEASED);
  shell_automation_sleep (100);
}

static void
tap (guint keyval)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (100);
}

static gboolean
test_unpin_to_folder (GError **error)
{
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();
  const char *apps[] = CATEGORY_APPS;
  TileCheck in_tile = { CATEGORY_ID, apps[0], -1 };

  shell_app_favorites_add_favorite (favorites, apps[0]);
  shell_automation_sleep (500);
  shell_automation_wait_leisure ();
  if (tile_shows (CATEGORY_ID, apps[0], -1))
    return test_fail (error, "a folder's tile shows an app pinned to the dash");

  shell_app_favorites_remove_favorite (favorites, apps[0]);
  if (!shell_automation_wait_for (tile_check, &in_tile, 5000))
    return test_fail (error, "an app unpinned from the dash never reached its category's folder");
  shell_automation_wait_leisure ();
  if (loose_in_grid (apps[0]))
    return test_fail (error, "an app unpinned from the dash shows loose in the grid, not in its category's folder");
  return TRUE;
}

static gboolean
order_starts_with (gpointer data)
{
  g_autoptr (GSettings) folder =
    g_settings_new_with_path ("org.gnome.desktop.app-folders.folder",
                              "/org/gnome/desktop/app-folders/folders/" ORDER_ID "/");
  g_auto (GStrv) order = g_settings_get_strv (folder, "apps");

  return order[0] && g_str_equal (order[0], data);
}

static void
count_drag (guint *drags)
{
  (*drags)++;
}

/* Drags the folder's fifth app, which its tile doesn't show, to the front
 * inside the folder's dialog */
static gboolean
test_reorder_in_folder (GError **error)
{
  const char *apps[] = ORDER_APPS;
  TileCheck first = { ORDER_ID, apps[4], 0 };
  ClutterActor *folder = find_item (stage (), "ShellFolderIcon", ORDER_ID);
  ClutterActor *front, *dragged;
  graphene_rect_t from, to;
  guint modals = shell_global_get_modal_count (shell_global_get ());
  guint drags = 0;
  gulong drag_id;

  if (tile_shows (ORDER_ID, apps[4], -1) || !tile_shows (ORDER_ID, apps[0], 0))
    return test_fail (error, "a folder's tile doesn't show its first four apps");

  g_signal_emit_by_name (folder, "clicked", 1);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals + 1), 5000))
    return test_fail (error, "clicking the folder icon opened no folder");
  shell_automation_sleep (500);
  shell_automation_wait_leisure ();

  front = find_item (stage (), "ShellAppIcon", apps[0]);
  dragged = find_item (stage (), "ShellAppIcon", apps[4]);
  if (!front || !dragged)
    return test_fail (error, "the open folder doesn't show its apps");
  clutter_actor_get_transformed_extents (front, &to);
  clutter_actor_get_transformed_extents (dragged, &from);

  /* Onto the first app's leading edge (the grid's 20 px divider leeway):
   * the dialog moves the others aside */
  drag_id = g_signal_connect_swapped (shell_overview_get_default (), "item-drag-begin",
                                      G_CALLBACK (count_drag), &drags);
  /* The virtual pointer's first absolute motion can land at x 0; a second
   * one puts it where it was sent */
  move_pointer (from.origin.x + from.size.width / 2 + 1, from.origin.y + from.size.height / 2);
  move_pointer (from.origin.x + from.size.width / 2, from.origin.y + from.size.height / 2);
  button (TRUE);
  for (int i = 1; i <= 20; i++)
    {
      float t = i / 20.f;

      move_pointer (from.origin.x + from.size.width / 2 + t * (to.origin.x + 6 -
                                                               from.origin.x - from.size.width / 2),
                    from.origin.y + from.size.height / 2 + t * (to.origin.y - from.origin.y));
    }
  shell_automation_sleep (600);
  button (FALSE);
  g_signal_handler_disconnect (shell_overview_get_default (), drag_id);
  if (!drags)
    return test_fail (error, "pressing an app in an open folder and moving the pointer began no drag");
  if (!shell_automation_wait_for (order_starts_with, (gpointer) apps[4], 5000))
    return test_fail (error, "dragging an app to the front of its folder didn't reorder the folder");
  shell_automation_wait_leisure ();

  tap (CLUTTER_KEY_Escape);
  if (!shell_automation_wait_for (modal_count_is, GUINT_TO_POINTER (modals), 5000))
    return test_fail (error, "the folder didn't close");
  if (!shell_automation_wait_for (tile_check, &first, 5000))
    return test_fail (error, "a folder's tile didn't follow an app dragged to the front inside it");
  return TRUE;
}

static void
write_app (const char *dir, const char *id, const char *name, const char *categories)
{
  g_autofree char *path = g_build_filename (dir, id, NULL);
  g_autofree char *icon = g_strndup (id, strlen (id) - strlen (".desktop"));
  g_autofree char *entry = g_strdup_printf ("[Desktop Entry]\nType=Application\nName=%s\nExec=true\n"
                                            "Icon=%s\nCategories=%s\n", name, icon, categories);

  g_file_set_contents (path, entry, -1, NULL);
}

/* The two folders and their apps, there from startup */
G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  g_autofree char *dir = g_build_filename (g_get_user_data_dir (), "applications", NULL);
  const char *order_apps[] = ORDER_APPS;
  const char *category_apps[] = CATEGORY_APPS;
  const char *children[] = { ORDER_ID, CATEGORY_ID, NULL };
  const char *categories[] = { "X-NitronicCategory", NULL };
  g_autoptr (GSettings) folders = g_settings_new ("org.gnome.desktop.app-folders");
  g_autoptr (GSettings) order =
    g_settings_new_with_path ("org.gnome.desktop.app-folders.folder",
                              "/org/gnome/desktop/app-folders/folders/" ORDER_ID "/");
  g_autoptr (GSettings) category =
    g_settings_new_with_path ("org.gnome.desktop.app-folders.folder",
                              "/org/gnome/desktop/app-folders/folders/" CATEGORY_ID "/");

  g_mkdir_with_parents (dir, 0755);
  for (guint i = 0; order_apps[i]; i++)
    {
      g_autofree char *name = g_strdup_printf ("Order %u", i);

      write_app (dir, order_apps[i], name, "Game;");
    }
  for (guint i = 0; category_apps[i]; i++)
    {
      g_autofree char *name = g_strdup_printf ("Category %u", i);

      write_app (dir, category_apps[i], name, "X-NitronicCategory;");
    }
  g_settings_set_string (order, "name", "Order");
  g_settings_set_strv (order, "apps", order_apps);
  g_settings_set_string (category, "name", "Category");
  g_settings_set_strv (category, "categories", categories);
  g_settings_set_strv (folders, "folder-children", children);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterSeat *seat = clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (stage ())));
  gboolean ok;

  pointer = clutter_seat_create_virtual_device (seat, CLUTTER_POINTER_DEVICE);
  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);

  shell_automation_wait_leisure ();
  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_leisure ();
  shell_overview_show_apps (shell_overview_get_default ());
  if (!shell_automation_wait_for (item_shown, ORDER_ID, 10000) ||
      !shell_automation_wait_for (item_shown, CATEGORY_ID, 10000))
    return test_fail (error, "the app grid doesn't show the module's folders");
  shell_automation_sleep (1000);
  shell_automation_wait_leisure ();

  ok = test_unpin_to_folder (error) && test_reorder_in_folder (error);

  g_clear_object (&pointer);
  g_clear_object (&keyboard);
  return ok;
}
