/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The top bar's own chrome, as shell/PARITY.md describes it:
 *  - autohide (panel-only-in-overview): the bar slides away and frees the
 *    work area, comes back for the overview and while a menu is open, and
 *    gives the space back when switched off
 *  - the box pointer under a top bar menu: arrow up, below the bar, inside
 *    the monitor, under its button
 *  - blur behind the bar: follows its switch, the global switch and high
 *    contrast
 *  - the tray: a fake app's StatusNotifierItem registered with the shell's
 *    watcher gets a button, a click reaches the app's Activate, and the
 *    button goes when the app leaves the bus */
#include <clutter/clutter.h>
#include <st/st.h>

#include "shell-box-pointer.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-main.h"
#include "shell-overview.h"
#include "shell-panel-button.h"
#include "shell-popup-menu.h"
#include "shell-tray-area.h"
#include "test-util.h"

#define BLUR_SCHEMA "io.github.bagel55.Nitronic.Shell.blur"
#define BLUR_EFFECT "nitronic-blur"

/* Autohide */

static ClutterActor *
panel_box (void)
{
  return shell_layout_manager_get_panel_box (shell_layout_manager_get_default ());
}

static int
work_area_top (void)
{
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  MtkRectangle area;

  shell_layout_manager_get_work_area_for_monitor (layout,
                                                  shell_layout_manager_get_primary_index (layout),
                                                  &area);
  return area.y;
}

static gboolean
bar_hidden (gpointer data)
{
  ClutterActor *box = panel_box ();
  float ty;

  clutter_actor_get_translation (box, NULL, &ty, NULL);
  return work_area_top () == 0 &&
         (!clutter_actor_is_visible (box) || ty <= -clutter_actor_get_height (box) + 0.5f);
}

static gboolean
bar_shown (gpointer data)
{
  ClutterActor *box = panel_box ();
  float ty;

  clutter_actor_get_translation (box, NULL, &ty, NULL);
  return clutter_actor_is_visible (box) && ty > -0.5f;
}

static gboolean
bar_shown_with_space (gpointer data)
{
  return bar_shown (NULL) && work_area_top () > 0;
}

static gboolean
overview_visible (gpointer data)
{
  return shell_overview_get_visible (shell_overview_get_default ()) == GPOINTER_TO_INT (data);
}

static ShellPopupMenuBase *
get_menu (const char *role)
{
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), role);

  return indicator && SHELL_IS_PANEL_BUTTON (indicator)
    ? shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator))
    : NULL;
}

static gboolean
test_autohide (GError **error)
{
  GSettings *settings = shell_global_get_settings (shell_global_get ());
  ShellOverview *overview = shell_overview_get_default ();
  ShellPopupMenuBase *menu = get_menu ("dateMenu");

  /* The session starts in the overview */
  shell_overview_hide (overview);
  if (!shell_automation_wait_for (overview_visible, GINT_TO_POINTER (FALSE), 5000))
    return test_fail (error, "autohide: the overview didn't close");
  if (!shell_automation_wait_for (bar_shown_with_space, NULL, 2000))
    return test_fail (error, "autohide: the bar isn't shown with its space reserved at start");

  g_settings_set_boolean (settings, "panel-only-in-overview", TRUE);
  if (!shell_automation_wait_for (bar_hidden, NULL, 3000))
    {
      float ty;

      clutter_actor_get_translation (panel_box (), NULL, &ty, NULL);
      return test_fail (error, "autohide: switched on, the bar stayed or kept its space "
                        "(work area top %d, bar translation %.0f, height %.0f, visible %d, classes %s, pseudo %s)",
                        work_area_top (), ty, clutter_actor_get_height (panel_box ()),
                        clutter_actor_is_visible (panel_box ()),
                        st_widget_get_style_class_name (ST_WIDGET (shell_main_get_panel ())),
                        st_widget_get_style_pseudo_class (ST_WIDGET (shell_main_get_panel ())));
    }

  shell_overview_show (overview);
  if (!shell_automation_wait_for (overview_visible, GINT_TO_POINTER (TRUE), 5000) ||
      !shell_automation_wait_for (bar_shown, NULL, 3000))
    return test_fail (error, "autohide: the bar didn't come back for the overview");
  shell_overview_hide (overview);
  if (!shell_automation_wait_for (overview_visible, GINT_TO_POINTER (FALSE), 5000) ||
      !shell_automation_wait_for (bar_hidden, NULL, 3000))
    return test_fail (error, "autohide: the bar stayed after the overview closed");

  if (menu)
    {
      shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_NONE);
      if (!shell_automation_wait_for (bar_shown, NULL, 3000))
        return test_fail (error, "autohide: the bar hid under its open menu");
      shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_NONE);
      if (!shell_automation_wait_for (bar_hidden, NULL, 3000))
        return test_fail (error, "autohide: the bar stayed after its menu closed");
    }

  g_settings_set_boolean (settings, "panel-only-in-overview", FALSE);
  if (!shell_automation_wait_for (bar_shown_with_space, NULL, 3000))
    return test_fail (error, "autohide: switched off, the bar or its space didn't come back");
  return TRUE;
}

/* Box pointer */

static gboolean
mapped (gpointer actor)
{
  return clutter_actor_is_mapped (actor) && clutter_actor_get_height (actor) > 0;
}

static gboolean
test_box_pointer (GError **error)
{
  ShellPopupMenuBase *menu = get_menu ("dateMenu");
  ClutterActor *source = shell_panel_get_indicator (shell_main_get_panel (), "dateMenu");
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  ShellLayoutMonitor *monitor =
    shell_layout_manager_get_monitor (layout, shell_layout_manager_get_primary_index (layout));
  ShellBoxPointer *box;
  graphene_rect_t r, s, bar;
  int mx, mw, mh;

  if (!menu || !SHELL_IS_POPUP_MENU (menu))
    return test_fail (error, "box pointer: no date menu");
  box = shell_popup_menu_get_box_pointer (SHELL_POPUP_MENU (menu));

  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FULL);
  if (!shell_automation_wait_for (mapped, box, 3000))
    return test_fail (error, "box pointer: the date menu didn't show");
  shell_automation_wait_leisure ();

  clutter_actor_get_transformed_extents (CLUTTER_ACTOR (box), &r);
  clutter_actor_get_transformed_extents (source, &s);
  clutter_actor_get_transformed_extents (CLUTTER_ACTOR (shell_main_get_panel ()), &bar);
  mx = shell_layout_monitor_get_x (monitor);
  mw = shell_layout_monitor_get_width (monitor);
  mh = shell_layout_monitor_get_height (monitor);

  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_NONE);

  if (shell_box_pointer_get_arrow_side (box) != ST_SIDE_TOP)
    return test_fail (error, "box pointer: a top bar menu's arrow isn't on top");
  if (r.origin.y < bar.origin.y + bar.size.height - 1)
    return test_fail (error, "box pointer: the menu (y %.0f) overlaps the bar (bottom %.0f)",
                      r.origin.y, bar.origin.y + bar.size.height);
  if (r.origin.x < mx || r.origin.x + r.size.width > mx + mw || r.origin.y + r.size.height > mh)
    return test_fail (error, "box pointer: the menu (%.0f,%.0f %.0fx%.0f) leaves the monitor",
                      r.origin.x, r.origin.y, r.size.width, r.size.height);
  if (s.origin.x + s.size.width / 2 < r.origin.x ||
      s.origin.x + s.size.width / 2 > r.origin.x + r.size.width)
    return test_fail (error, "box pointer: the menu isn't under its button");
  return TRUE;
}

/* Blur */

typedef struct
{
  ClutterActor *actor;
  gboolean      blurred;
} BlurWait;

static gboolean
blur_is (gpointer data)
{
  BlurWait *wait = data;
  ClutterEffect *effect = clutter_actor_get_effect (wait->actor, BLUR_EFFECT);

  /* Blur off keeps the effect, disabled */
  return (effect && clutter_actor_meta_get_enabled (CLUTTER_ACTOR_META (effect))) == wait->blurred;
}

static gboolean
test_blur (GError **error)
{
  g_autoptr (GSettings) blur = g_settings_new (BLUR_SCHEMA);
  g_autoptr (GSettings) a11y = g_settings_new ("org.gnome.desktop.a11y.interface");
  BlurWait wait = { CLUTTER_ACTOR (shell_main_get_panel ()), TRUE };

  g_settings_set_boolean (blur, "enabled", TRUE);
  g_settings_set_boolean (blur, "panel", TRUE);
  if (!shell_automation_wait_for (blur_is, &wait, 2000))
    return test_fail (error, "blur: the bar isn't blurred with blur on");

  wait.blurred = FALSE;
  g_settings_set_boolean (blur, "panel", FALSE);
  if (!shell_automation_wait_for (blur_is, &wait, 2000))
    return test_fail (error, "blur: the bar's switch off left it blurred");
  g_settings_set_boolean (blur, "panel", TRUE);
  g_settings_set_boolean (blur, "enabled", FALSE);
  if (!shell_automation_wait_for (blur_is, &wait, 2000))
    return test_fail (error, "blur: the global switch off left the bar blurred");
  g_settings_set_boolean (blur, "enabled", TRUE);
  g_settings_set_boolean (a11y, "high-contrast", TRUE);
  if (!shell_automation_wait_for (blur_is, &wait, 2000))
    return test_fail (error, "blur: high contrast left the bar blurred");

  wait.blurred = TRUE;
  g_settings_set_boolean (a11y, "high-contrast", FALSE);
  if (!shell_automation_wait_for (blur_is, &wait, 2000))
    return test_fail (error, "blur: the bar wasn't blurred again after high contrast");
  return TRUE;
}

/* Tray */

static const char item_xml[] =
  "<node><interface name='org.kde.StatusNotifierItem'>"
  "<property name='Category' type='s' access='read'/>"
  "<property name='Id' type='s' access='read'/>"
  "<property name='Title' type='s' access='read'/>"
  "<property name='Status' type='s' access='read'/>"
  "<property name='IconName' type='s' access='read'/>"
  "<property name='ItemIsMenu' type='b' access='read'/>"
  "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
  "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
  "<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
  "<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
  "</interface></node>";

static gboolean activated;

static void
item_method_call (GDBusConnection       *connection,
                  const char            *sender,
                  const char            *object_path,
                  const char            *interface_name,
                  const char            *method_name,
                  GVariant              *parameters,
                  GDBusMethodInvocation *invocation,
                  gpointer               user_data)
{
  if (g_str_equal (method_name, "Activate"))
    activated = TRUE;
  g_dbus_method_invocation_return_value (invocation, NULL);
}

static GVariant *
item_get_property (GDBusConnection  *connection,
                   const char       *sender,
                   const char       *object_path,
                   const char       *interface_name,
                   const char       *property_name,
                   GError          **error,
                   gpointer          user_data)
{
  if (g_str_equal (property_name, "Category"))
    return g_variant_new_string ("ApplicationStatus");
  if (g_str_equal (property_name, "Id"))
    return g_variant_new_string ("nitronic-tray-test");
  if (g_str_equal (property_name, "Title"))
    return g_variant_new_string ("Tray test");
  if (g_str_equal (property_name, "Status"))
    return g_variant_new_string ("Active");
  if (g_str_equal (property_name, "IconName"))
    return g_variant_new_string ("dialog-information-symbolic");
  if (g_str_equal (property_name, "ItemIsMenu"))
    return g_variant_new_boolean (FALSE);
  return NULL;
}

static const GDBusInterfaceVTable item_vtable = { item_method_call, item_get_property, NULL };

static void
find_tray (ClutterActor  *actor,
           ClutterActor **tray)
{
  ClutterActor *child;

  if (SHELL_IS_TRAY_AREA (actor))
    {
      *tray = actor;
      return;
    }
  for (child = clutter_actor_get_first_child (actor); child && !*tray;
       child = clutter_actor_get_next_sibling (child))
    find_tray (child, tray);
}

static ClutterActor *
tray_button (ClutterActor *tray)
{
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (tray); child;
       child = clutter_actor_get_next_sibling (child))
    if (g_object_get_data (G_OBJECT (child), "tray-item") && clutter_actor_is_visible (child))
      return child;
  return NULL;
}

static gboolean
tray_has_button (gpointer tray)
{
  return tray_button (tray) != NULL;
}

static gboolean
tray_empty (gpointer tray)
{
  return tray_button (tray) == NULL;
}

static gboolean
flag_set (gpointer flag)
{
  return *(gboolean *) flag;
}

static gboolean
test_tray (GError **error)
{
  g_autoptr (GDBusNodeInfo) info = g_dbus_node_info_new_for_xml (item_xml, NULL);
  g_autoptr (GDBusConnection) app = NULL;
  g_autoptr (GVariant) reply = NULL;
  g_autofree char *address = NULL;
  ClutterActor *tray = NULL;
  ClutterActor *button;

  find_tray (CLUTTER_ACTOR (shell_main_get_panel ()), &tray);
  if (!tray)
    return test_fail (error, "tray: no tray in the top bar");

  /* The app is its own bus connection, as a real one is */
  address = g_dbus_address_get_for_bus_sync (G_BUS_TYPE_SESSION, NULL, error);
  if (!address)
    return FALSE;
  app = g_dbus_connection_new_for_address_sync (address,
                                                G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                NULL, NULL, error);
  if (!app ||
      !g_dbus_connection_register_object (app, "/StatusNotifierItem", info->interfaces[0],
                                          &item_vtable, NULL, NULL, error))
    return FALSE;

  /* Asynchronously: the watcher answers from this same main loop */
  g_dbus_connection_call (app, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                          "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
                          g_variant_new ("(s)", "/StatusNotifierItem"), NULL,
                          G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  if (!shell_automation_wait_for (tray_has_button, tray, 5000))
    return test_fail (error, "tray: a registered item got no button");

  button = tray_button (tray);
  g_signal_emit_by_name (button, "clicked", CLUTTER_BUTTON_PRIMARY);
  if (!shell_automation_wait_for (flag_set, &activated, 3000))
    return test_fail (error, "tray: a click didn't reach the item's Activate");

  g_dbus_connection_close_sync (app, NULL, NULL);
  if (!shell_automation_wait_for (tray_empty, tray, 5000))
    return test_fail (error, "tray: the button stayed after its app left the bus");
  return TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  shell_automation_wait_leisure ();

  return test_autohide (error) &&
         test_box_pointer (error) &&
         test_blur (error) &&
         test_tray (error);
}
