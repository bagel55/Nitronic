/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Background apps: the Quick Settings entry listing apps running without a
 * window (as reported by the background portal), each with a button to
 * quit it. Replaces js/ui/status/backgroundApps.js.
 */

#include "config.h"

#include <string.h>

#include <glib/gi18n-lib.h>
#include <clutter/clutter-pango.h>

#include "shell-app-system.h"
#include "shell-background-apps.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-session-mode.h"
#include "shell-spinner.h"
#include "shell-util.h"

#define DBUS_NAME "org.freedesktop.background.Monitor"
#define DBUS_OBJECT_PATH "/org/freedesktop/background/monitor"
#define DBUS_IFACE "org.freedesktop.background.Monitor"

/* Give up waiting for an app to quit after this long */
#define SPINNER_TIMEOUT_SECONDS 5

/* One app */

typedef struct
{
  ShellApp *app;
  StLabel *message;
  ShellSpinner *spinner;
  guint spinner_timeout_id;
} AppItem;

static void
app_item_free (gpointer data)
{
  AppItem *item = data;

  g_clear_handle_id (&item->spinner_timeout_id, g_source_remove);
  g_clear_object (&item->app);
  g_free (item);
}

static void
app_item_set_message (AppItem    *item,
                      const char *message)
{
  st_label_set_text (item->message, message ? message : "");
  shell_actor_set_visible (CLUTTER_ACTOR (item->message), message != NULL);
}

static void
on_spinner_timeout (gpointer user_data)
{
  AppItem *item = user_data;

  /* Assume quitting failed */
  item->spinner_timeout_id = 0;
  shell_spinner_stop (item->spinner);
}

static void
on_quit_action (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  ShellApp *app = SHELL_APP (source);
  g_autoptr (GError) error = NULL;
  g_autoptr (GError) spawn_error = NULL;
  g_autofree char *app_id = NULL;
  const char *argv[] = { "flatpak", "kill", NULL, NULL };

  if (shell_app_activate_action_finish (app, result, &error))
    return;

  /* No quit action: ask flatpak instead */
  app_id = g_strdup (shell_app_get_id (app));
  if (g_str_has_suffix (app_id, ".desktop"))
    app_id[strlen (app_id) - strlen (".desktop")] = '\0';
  argv[2] = app_id;

  if (!shell_util_try_spawn (argv, &spawn_error))
    g_warning ("Background apps: failed to kill application: %s", spawn_error->message);
}

static void
on_close_clicked (StButton *button,
                  AppItem  *item)
{
  shell_spinner_play (item->spinner);
  g_clear_handle_id (&item->spinner_timeout_id, g_source_remove);
  item->spinner_timeout_id = g_timeout_add_seconds_once (SPINNER_TIMEOUT_SECONDS,
                                                         on_spinner_timeout, item);
  g_source_set_name_by_id (item->spinner_timeout_id, "[nitronic-shell] background apps spinner");

  shell_app_activate_action (item->app, "quit", NULL, 0, -1, NULL, on_quit_action, NULL);
}

static void
on_item_activate (ShellPopupBaseMenuItem *menu_item,
                  ClutterEvent           *event,
                  AppItem                *item)
{
  shell_global_launching_from_menu (shell_global_get ());
  shell_app_activate (item->app);
}

static ShellPopupImageMenuItem *
app_item_new (ShellApp  *app,
              AppItem  **item_out)
{
  GIcon *icon = shell_app_get_icon (app);
  ShellPopupImageMenuItem *menu_item = shell_popup_image_menu_item_new_with_gicon (shell_app_get_name (app), icon);
  ClutterActor *actor = CLUTTER_ACTOR (menu_item);
  ClutterActor *label = CLUTTER_ACTOR (shell_popup_image_menu_item_get_label (menu_item));
  ClutterActor *box, *close;
  AppItem *item = g_new0 (AppItem, 1);

  item->app = g_object_ref (app);
  g_object_set_data_full (G_OBJECT (menu_item), "shell-background-app", item, app_item_free);

  st_widget_add_style_class_name (ST_WIDGET (menu_item), "background-app-item");
  st_widget_add_style_class_name (ST_WIDGET (label), "title");

  /* Name and status message above each other */
  box = g_object_new (ST_TYPE_BOX_LAYOUT,
                      "orientation", CLUTTER_ORIENTATION_VERTICAL,
                      "x-expand", TRUE,
                      "x-align", CLUTTER_ACTOR_ALIGN_START,
                      "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                      NULL);
  clutter_actor_add_child (actor, box);

  g_object_ref (label);
  clutter_actor_remove_child (actor, label);
  clutter_actor_add_child (box, label);
  g_object_unref (label);

  item->message = g_object_new (ST_TYPE_LABEL,
                                "style-class", "subtitle",
                                "y-expand", TRUE,
                                "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (item->message));
  app_item_set_message (item, NULL);

  clutter_actor_set_child_above_sibling (actor,
                                         CLUTTER_ACTOR (shell_popup_base_menu_item_get_ornament_icon (SHELL_POPUP_BASE_MENU_ITEM (menu_item))),
                                         NULL);

  item->spinner = shell_spinner_new (16, FALSE, TRUE);
  st_widget_add_style_class_name (ST_WIDGET (item->spinner), "spinner");
  clutter_actor_add_child (actor, CLUTTER_ACTOR (item->spinner));

  close = g_object_new (ST_TYPE_BUTTON,
                        "icon-name", "window-close-symbolic",
                        "style-class", "icon-button",
                        "x-expand", TRUE,
                        "y-expand", FALSE,
                        "x-align", CLUTTER_ACTOR_ALIGN_END,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  clutter_actor_add_child (actor, close);
  g_object_bind_property (item->spinner, "visible", close, "visible",
                          G_BINDING_INVERT_BOOLEAN);
  g_signal_connect (close, "clicked", G_CALLBACK (on_close_clicked), item);

  g_signal_connect (menu_item, "activate", G_CALLBACK (on_item_activate), item);

  *item_out = item;
  return menu_item;
}

/* Indicator */

struct _ShellBackgroundAppsIndicator
{
  ShellSystemIndicator parent_instance;

  ShellQuickToggle *toggle;
  ShellPopupMenuItem *list_title;
  ShellPopupMenuSection *apps_section;
  GDBusProxy *proxy;
  GCancellable *cancellable;
  guint n_apps;
};

G_DEFINE_FINAL_TYPE (ShellBackgroundAppsIndicator, shell_background_apps_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static ShellPopupMenuBase *
toggle_menu (ShellBackgroundAppsIndicator *self)
{
  return shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self->toggle));
}

static void
sync_visibility (ShellBackgroundAppsIndicator *self)
{
  gboolean locked = shell_session_mode_get_is_locked (shell_session_mode_get_default ());

  /* The toggle can't hide while its menu is open, or the menu goes astray;
   * nor show in a locked session */
  shell_actor_set_visible (CLUTTER_ACTOR (self->toggle),
                           !locked &&
                           (shell_popup_menu_base_get_is_open (toggle_menu (self)) || self->n_apps > 0));
}

typedef struct
{
  ShellApp *app;
  char *message;
} BackgroundApp;

static int
compare_apps (gconstpointer a,
              gconstpointer b)
{
  const BackgroundApp *app_a = a;
  const BackgroundApp *app_b = b;

  return g_utf8_collate (shell_app_get_name (app_a->app), shell_app_get_name (app_b->app));
}

static void
background_apps_sync (ShellBackgroundAppsIndicator *self)
{
  g_autoptr (GVariant) apps = NULL;
  g_autoptr (GArray) list = NULL;
  g_autoptr (GHashTable) items = NULL;
  g_autofree char *title = NULL;
  ShellAppSystem *app_system = shell_app_system_get_default ();
  GVariantIter iter;
  GVariant *dict;

  if (!self->proxy)
    {
      self->n_apps = 0;
      sync_visibility (self);
      return;
    }

  shell_popup_menu_base_remove_all (SHELL_POPUP_MENU_BASE (self->apps_section));

  list = g_array_new (FALSE, TRUE, sizeof (BackgroundApp));
  apps = g_dbus_proxy_get_cached_property (self->proxy, "BackgroundApps");
  if (apps && g_variant_is_of_type (apps, G_VARIANT_TYPE ("aa{sv}")))
    {
      g_variant_iter_init (&iter, apps);
      while ((dict = g_variant_iter_next_value (&iter)))
        {
          const char *app_id = NULL, *message = NULL;
          g_autofree char *desktop_id = NULL;
          BackgroundApp entry = { NULL, NULL };

          g_variant_lookup (dict, "app_id", "&s", &app_id);
          g_variant_lookup (dict, "message", "&s", &message);

          if (app_id)
            {
              desktop_id = g_strconcat (app_id, ".desktop", NULL);
              entry.app = shell_app_system_lookup_app (app_system, desktop_id);
            }

          if (entry.app)
            {
              entry.message = g_strdup (message);
              g_array_append_val (list, entry);
            }

          g_variant_unref (dict);
        }
    }

  g_array_sort (list, compare_apps);

  items = g_hash_table_new (NULL, NULL);
  for (guint i = 0; i < list->len; i++)
    {
      BackgroundApp *entry = &g_array_index (list, BackgroundApp, i);
      AppItem *item = g_hash_table_lookup (items, entry->app);

      if (!item)
        {
          ShellPopupImageMenuItem *menu_item = app_item_new (entry->app, &item);

          g_hash_table_insert (items, entry->app, item);
          shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (self->apps_section),
                                               G_OBJECT (menu_item), -1);
        }

      if (entry->message)
        app_item_set_message (item, entry->message);

      g_free (entry->message);
    }

  self->n_apps = g_hash_table_size (items);
  if (self->n_apps == 0)
    title = g_strdup (_("No Background Apps"));
  else
    title = g_strdup_printf (ngettext ("%d Background App", "%d Background Apps", self->n_apps),
                             self->n_apps);
  g_object_set (self->toggle, "title", title, NULL);
  shell_actor_set_visible (CLUTTER_ACTOR (self->list_title), self->n_apps > 0);

  sync_visibility (self);
}

static void
on_proxy (GObject      *source,
          GAsyncResult *result,
          gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  ShellBackgroundAppsIndicator *self;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_BACKGROUND_APPS_INDICATOR (user_data);
  self->proxy = proxy;
  if (proxy)
    g_signal_connect_object (proxy, "g-properties-changed", G_CALLBACK (background_apps_sync),
                             self, G_CONNECT_SWAPPED);
  background_apps_sync (self);
}

static void
open_menu (ShellBackgroundAppsIndicator *self)
{
  shell_popup_menu_base_open (toggle_menu (self), SHELL_POPUP_ANIMATION_FULL);
}

static void
shell_background_apps_indicator_dispose (GObject *object)
{
  ShellBackgroundAppsIndicator *self = SHELL_BACKGROUND_APPS_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->proxy)
    g_signal_handlers_disconnect_by_data (self->proxy, self);
  g_clear_object (&self->proxy);

  G_OBJECT_CLASS (shell_background_apps_indicator_parent_class)->dispose (object);
}

static void
shell_background_apps_indicator_class_init (ShellBackgroundAppsIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_background_apps_indicator_dispose;
}

static void
shell_background_apps_indicator_init (ShellBackgroundAppsIndicator *self)
{
  ShellPopupMenuBase *menu;
  StIcon *icon = NULL;
  ClutterText *text;

  /* Looks like a flat menu without a separate menu button; the arrow icon
   * fakes one */
  self->toggle = g_object_new (SHELL_TYPE_QUICK_TOGGLE,
                               "visible", FALSE,
                               "has-menu", TRUE,
                               "icon-name", "go-next-symbolic",
                               NULL);
  st_widget_add_style_class_name (ST_WIDGET (self->toggle), "background-apps-quick-toggle");
  g_object_get (self->toggle, "icon", &icon, NULL);
  clutter_actor_set_child_above_sibling (clutter_actor_get_parent (CLUTTER_ACTOR (icon)),
                                         CLUTTER_ACTOR (icon), NULL);
  g_clear_object (&icon);

  menu = toggle_menu (self);
  shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu), "background-app-ghost-symbolic",
                                      C_("title", "Background Apps"), NULL);

  self->list_title = g_object_new (SHELL_TYPE_POPUP_MENU_ITEM,
                                   "text", _("Apps known to be running without a window"),
                                   "interactive", FALSE,
                                   NULL);
  text = st_label_get_clutter_text (shell_popup_menu_item_get_label (self->list_title));
  clutter_text_set_line_wrap (text, TRUE);
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->list_title), -1);

  self->apps_section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->apps_section), -1);

  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  shell_popup_menu_base_add_settings_action (menu, _("App Settings"), "nitronic-applications-panel.desktop");

  g_signal_connect_object (self->toggle, "clicked", G_CALLBACK (open_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->toggle, "popup-menu", G_CALLBACK (open_menu), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (menu, "open-state-changed", G_CALLBACK (sync_visibility),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (sync_visibility), self, G_CONNECT_SWAPPED);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self),
                                                  CLUTTER_ACTOR (self->toggle));

  self->cancellable = g_cancellable_new ();
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START, NULL,
                            DBUS_NAME, DBUS_OBJECT_PATH, DBUS_IFACE,
                            self->cancellable, on_proxy, self);
}

ShellBackgroundAppsIndicator *
shell_background_apps_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_BACKGROUND_APPS_INDICATOR, NULL);
}
