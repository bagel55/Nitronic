/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The menu of an app icon in the app grid, dash and search.
 */

#include "config.h"

#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>
#include <meta/window.h>

#include "shell-app-favorites.h"
#include "shell-ease.h"
#include "shell-app-menu.h"
#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-overview.h"
#include "shell-parental-controls.h"

struct _ShellAppMenu
{
  ShellPopupMenu parent_instance;

  ShellApp *app;
  gboolean enable_favorites;
  gboolean show_single_windows;

  ShellAppMenuLaunchFunc animate_launch;
  gpointer animate_launch_data;

  ShellPopupSeparatorMenuItem *open_windows_header;
  ShellPopupMenuSection *window_section;
  ShellPopupMenuItem *new_window_item;
  ShellPopupMenuSection *action_section;
  ShellPopupMenuItem *gpu_item;
  ShellPopupMenuItem *toggle_favorite_item;
  ShellPopupMenuItem *details_item;
  ShellPopupMenuItem *quit_item;

  guint update_windows_later_id;
};

G_DEFINE_FINAL_TYPE (ShellAppMenu, shell_app_menu, SHELL_TYPE_POPUP_MENU)

static MetaLaters *
laters (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  return meta_compositor_get_laters (meta_display_get_compositor (display));
}

static void
hide_overview (void)
{
  shell_overview_hide (shell_overview_get_default ());
}

static void
animate_launch (ShellAppMenu *self)
{
  if (self->animate_launch)
    self->animate_launch (self->animate_launch_data);
}

static ShellAppLaunchGpu
get_non_default_launch_gpu (ShellAppMenu *self)
{
  GDesktopAppInfo *info = shell_app_get_app_info (self->app);

  return info && g_desktop_app_info_get_boolean (info, "PrefersNonDefaultGPU")
         ? SHELL_APP_LAUNCH_GPU_DEFAULT
         : SHELL_APP_LAUNCH_GPU_DISCRETE;
}

static void
update_quit_item (ShellAppMenu *self)
{
  shell_actor_set_visible (CLUTTER_ACTOR (self->quit_item),
                            self->app && shell_app_get_state (self->app) == SHELL_APP_STATE_RUNNING);
}

static gboolean
app_has_action (ShellApp   *app,
                const char *name)
{
  GDesktopAppInfo *info = shell_app_get_app_info (app);
  const char * const *actions;

  if (!info)
    return FALSE;

  actions = g_desktop_app_info_list_actions (info);
  return actions && g_strv_contains (actions, name);
}

static void
update_new_window_item (ShellAppMenu *self)
{
  gboolean visible = self->app &&
                     shell_app_can_open_new_window (self->app) &&
                     !app_has_action (self->app, "new-window");

  shell_actor_set_visible (CLUTTER_ACTOR (self->new_window_item), visible);
}

static void
update_favorite_item (ShellAppMenu *self)
{
  GDesktopAppInfo *info = self->app ? shell_app_get_app_info (self->app) : NULL;
  GSettings *settings = shell_global_get_settings (shell_global_get ());
  gboolean can_favorite;
  const char *id;

  can_favorite = info &&
                 self->enable_favorites &&
                 g_settings_is_writable (settings, "favorite-apps") &&
                 shell_parental_controls_should_show_app (shell_parental_controls_get_default (),
                                                          G_APP_INFO (info));

  shell_actor_set_visible (CLUTTER_ACTOR (self->toggle_favorite_item), can_favorite);
  if (!can_favorite)
    return;

  id = shell_app_get_id (self->app);
  st_label_set_text (shell_popup_menu_item_get_label (self->toggle_favorite_item),
                     shell_app_favorites_is_favorite (shell_app_favorites_get_default (), id)
                     ? _("Unpin")
                     : _("Pin to Dash"));
}

static void
update_gpu_item (ShellAppMenu *self)
{
  GDBusProxy *proxy = shell_global_get_switcheroo_control (shell_global_get ());
  g_autoptr (GVariant) dual = proxy ? g_dbus_proxy_get_cached_property (proxy, "HasDualGpu") : NULL;
  gboolean has_dual_gpu = dual && g_variant_is_of_type (dual, G_VARIANT_TYPE_BOOLEAN) &&
                          g_variant_get_boolean (dual);
  gboolean show_item = self->app &&
                       shell_app_get_state (self->app) == SHELL_APP_STATE_STOPPED &&
                       has_dual_gpu;

  shell_actor_set_visible (CLUTTER_ACTOR (self->gpu_item), show_item);
  if (!show_item)
    return;

  st_label_set_text (shell_popup_menu_item_get_label (self->gpu_item),
                     get_non_default_launch_gpu (self) == SHELL_APP_LAUNCH_GPU_DEFAULT
                     ? _("Launch Using Integrated Graphics Card")
                     : _("Launch Using Discrete Graphics Card"));
}

static void
update_details_visibility (ShellAppMenu *self)
{
  ShellApp *sw = shell_app_system_lookup_app (shell_app_system_get_default (),
                                              "org.gnome.Software.desktop");

  shell_actor_set_visible (CLUTTER_ACTOR (self->details_item), sw != NULL);
}

static void
on_app_state_changed (ShellAppMenu *self,
                      ShellApp     *app)
{
  if (self->app != app)
    return;

  update_quit_item (self);
  update_new_window_item (self);
  update_gpu_item (self);
}

/* Actions */

static void
on_new_window (ClutterEvent *event,
               gpointer      data)
{
  ShellAppMenu *self = data;

  animate_launch (self);
  shell_app_open_new_window (self->app, -1);
  hide_overview ();
}

static void
on_launch_gpu (ClutterEvent *event,
               gpointer      data)
{
  ShellAppMenu *self = data;
  g_autoptr (GError) error = NULL;

  animate_launch (self);
  if (!shell_app_launch (self->app, 0, -1, get_non_default_launch_gpu (self), &error))
    g_warning ("Failed to launch %s: %s", shell_app_get_id (self->app), error->message);
  hide_overview ();
}

static void
on_toggle_favorite (ClutterEvent *event,
                    gpointer      data)
{
  ShellAppMenu *self = data;
  ShellAppFavorites *favorites = shell_app_favorites_get_default ();
  const char *id = shell_app_get_id (self->app);

  if (shell_app_favorites_is_favorite (favorites, id))
    shell_app_favorites_remove_favorite (favorites, id);
  else
    shell_app_favorites_add_favorite (favorites, id);
}

static void
on_details (ClutterEvent *event,
            gpointer      data)
{
  ShellAppMenu *self = data;
  GVariantBuilder args;
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);

  if (bus)
    {
      g_variant_builder_init (&args, G_VARIANT_TYPE ("av"));
      g_variant_builder_add (&args, "v",
                             g_variant_new ("(ss)", shell_app_get_id (self->app), ""));
      g_dbus_connection_call (bus,
                              "org.gnome.Software",
                              "/org/gnome/Software",
                              "org.gtk.Actions", "Activate",
                              g_variant_new ("(sava{sv})", "details", &args, NULL),
                              NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    }
  hide_overview ();
}

static void
on_quit (ClutterEvent *event,
         gpointer      data)
{
  ShellAppMenu *self = data;

  shell_app_request_quit (self->app);
}

typedef struct
{
  ShellAppMenu *menu;
  char *action;
} ActionData;

static void
action_data_free (gpointer data)
{
  ActionData *action = data;

  g_free (action->action);
  g_free (action);
}

static void
on_app_action (ClutterEvent *event,
               gpointer      data)
{
  ActionData *action = data;
  ShellAppMenu *self = action->menu;

  if (g_str_equal (action->action, "new-window"))
    animate_launch (self);

  shell_app_launch_action (self->app, action->action,
                           event ? clutter_event_get_time (event) : 0, -1);
  hide_overview ();
}

/* Windows */

typedef struct
{
  MetaWindow *window;
} WindowData;

static void
on_window_activate (ClutterEvent *event,
                    gpointer      data)
{
  MetaWindow *window = data;

  shell_overview_activate_window (shell_overview_get_default (), window,
                                  event ? clutter_event_get_time (event) : 0, -1);
}

static void
sync_window_title (ShellPopupMenuItem *item,
                   GParamSpec         *pspec,
                   MetaWindow         *window)
{
  ShellAppMenu *self = g_object_get_data (G_OBJECT (item), "shell-app-menu");
  const char *title = meta_window_get_title (window);

  if (!title || !*title)
    title = shell_app_get_name (self->app);
  st_label_set_text (shell_popup_menu_item_get_label (item), title);
}

static void
on_window_title_changed (MetaWindow         *window,
                         GParamSpec         *pspec,
                         ShellPopupMenuItem *item)
{
  sync_window_title (item, NULL, window);
}

static void
update_windows_section (ShellAppMenu *self)
{
  g_autoptr (GSList) windows = NULL;
  g_autoptr (GSList) app_windows = NULL;
  GSList *l;
  guint n_windows = 0;

  if (self->update_windows_later_id)
    meta_laters_remove (laters (), self->update_windows_later_id);
  self->update_windows_later_id = 0;

  shell_popup_menu_base_remove_all (SHELL_POPUP_MENU_BASE (self->window_section));
  clutter_actor_hide (CLUTTER_ACTOR (self->open_windows_header));

  if (!self->app)
    return;

  app_windows = shell_app_get_windows (self->app);
  for (l = app_windows; l; l = l->next)
    {
      if (!meta_window_is_skip_taskbar (l->data))
        {
          windows = g_slist_prepend (windows, l->data);
          n_windows++;
        }
    }
  windows = g_slist_reverse (windows);

  if (n_windows < (self->show_single_windows ? 1u : 2u))
    return;

  clutter_actor_show (CLUTTER_ACTOR (self->open_windows_header));

  for (l = windows; l; l = l->next)
    {
      MetaWindow *window = l->data;
      ShellPopupMenuItem *item;

      item = shell_popup_menu_base_add_action (SHELL_POPUP_MENU_BASE (self->window_section),
                                               "", on_window_activate, window, NULL);
      g_object_set_data (G_OBJECT (item), "shell-app-menu", self);
      sync_window_title (item, NULL, window);
      g_signal_connect_object (window, "notify::title",
                               G_CALLBACK (on_window_title_changed), item, 0);
    }
}

static gboolean
update_windows_later (gpointer data)
{
  ShellAppMenu *self = data;

  self->update_windows_later_id = 0;
  update_windows_section (self);
  return G_SOURCE_REMOVE;
}

static void
queue_update_windows_section (ShellAppMenu *self)
{
  if (self->update_windows_later_id)
    return;

  self->update_windows_later_id =
    meta_laters_add (laters (), META_LATER_BEFORE_REDRAW, update_windows_later, self, NULL);
}

/* ShellAppMenu */

static void
shell_app_menu_destroy (ShellPopupMenuBase *base)
{
  ShellAppMenu *self = SHELL_APP_MENU (base);

  shell_app_menu_set_app (self, NULL);

  SHELL_POPUP_MENU_BASE_CLASS (shell_app_menu_parent_class)->destroy (base);

  /* The items are gone: stop updating them */
  g_signal_handlers_disconnect_by_data (shell_app_system_get_default (), self);
  g_signal_handlers_disconnect_by_data (shell_parental_controls_get_default (), self);
  g_signal_handlers_disconnect_by_data (shell_app_favorites_get_default (), self);
  g_signal_handlers_disconnect_by_data (shell_global_get_settings (shell_global_get ()), self);
  g_signal_handlers_disconnect_by_data (shell_global_get (), self);
  if (self->update_windows_later_id)
    {
      meta_laters_remove (laters (), self->update_windows_later_id);
      self->update_windows_later_id = 0;
    }
}

static gboolean
shell_app_menu_is_empty (ShellPopupMenuBase *base)
{
  ShellAppMenu *self = SHELL_APP_MENU (base);

  if (!self->app)
    return TRUE;
  return SHELL_POPUP_MENU_BASE_CLASS (shell_app_menu_parent_class)->is_empty (base);
}

static void
shell_app_menu_dispose (GObject *object)
{
  ShellAppMenu *self = SHELL_APP_MENU (object);

  if (self->update_windows_later_id)
    {
      meta_laters_remove (laters (), self->update_windows_later_id);
      self->update_windows_later_id = 0;
    }
  if (self->app)
    g_signal_handlers_disconnect_by_func (self->app, queue_update_windows_section, self);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_app_menu_parent_class)->dispose (object);
}

static void
shell_app_menu_class_init (ShellAppMenuClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellPopupMenuBaseClass *base_class = SHELL_POPUP_MENU_BASE_CLASS (klass);

  object_class->dispose = shell_app_menu_dispose;
  base_class->destroy = shell_app_menu_destroy;
  base_class->is_empty = shell_app_menu_is_empty;
}

static void
shell_app_menu_init (ShellAppMenu *self)
{
}

static void
add_separator (ShellAppMenu *self)
{
  shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (self),
                                       G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
}

/**
 * shell_app_menu_new:
 * @source_actor: the actor the menu is attached to
 * @side: the arrow side
 * @favorites_section: show the item to pin or unpin the app
 * @show_single_windows: list the windows even if there's only one
 * @animate_launch: (nullable): animates the source actor launching the app
 * @user_data: data for @animate_launch
 *
 * Returns: (transfer floating): a new menu
 */
ShellAppMenu *
shell_app_menu_new (ClutterActor          *source_actor,
                    StSide                 side,
                    gboolean               favorites_section,
                    gboolean               show_single_windows,
                    ShellAppMenuLaunchFunc launch_func,
                    gpointer               user_data)
{
  ShellPopupMenuBase *base;
  ShellAppMenu *self;
  ShellGlobal *global = shell_global_get ();

  if (clutter_get_default_text_direction () == CLUTTER_TEXT_DIRECTION_RTL)
    {
      if (side == ST_SIDE_LEFT)
        side = ST_SIDE_RIGHT;
      else if (side == ST_SIDE_RIGHT)
        side = ST_SIDE_LEFT;
    }

  self = g_object_new (SHELL_TYPE_APP_MENU,
                       "source-actor", source_actor,
                       "arrow-alignment", 0.5f,
                       "arrow-side", side,
                       NULL);
  base = SHELL_POPUP_MENU_BASE (self);

  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_actor (base)), "app-menu");

  self->enable_favorites = favorites_section;
  self->show_single_windows = show_single_windows;
  self->animate_launch = launch_func;
  self->animate_launch_data = user_data;

  /* Translators: This is the heading of a list of open windows */
  self->open_windows_header = shell_popup_separator_menu_item_new (_("Open Windows"));
  shell_popup_menu_base_add_menu_item (base, G_OBJECT (self->open_windows_header), -1);

  self->window_section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (base, G_OBJECT (self->window_section), -1);

  add_separator (self);

  self->new_window_item = shell_popup_menu_base_add_action (base, _("New Window"),
                                                            on_new_window, self, NULL);

  self->action_section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (base, G_OBJECT (self->action_section), -1);

  self->gpu_item = shell_popup_menu_base_add_action (base, "", on_launch_gpu, self, NULL);

  add_separator (self);

  self->toggle_favorite_item = shell_popup_menu_base_add_action (base, "", on_toggle_favorite,
                                                                 self, NULL);

  add_separator (self);

  self->details_item = shell_popup_menu_base_add_action (base, _("App Details"),
                                                         on_details, self, NULL);

  add_separator (self);

  self->quit_item = shell_popup_menu_base_add_action (base, _("Quit"), on_quit, self, NULL);

  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (update_details_visibility), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_app_system_get_default (), "app-state-changed",
                           G_CALLBACK (on_app_state_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_parental_controls_get_default (), "app-filter-changed",
                           G_CALLBACK (update_favorite_item), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_app_favorites_get_default (), "changed",
                           G_CALLBACK (update_favorite_item), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_settings (global), "writable-changed::favorite-apps",
                           G_CALLBACK (update_favorite_item), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (global, "notify::switcheroo-control",
                           G_CALLBACK (update_gpu_item), self, G_CONNECT_SWAPPED);

  update_quit_item (self);
  update_favorite_item (self);
  update_gpu_item (self);
  update_details_visibility (self);

  return self;
}

/**
 * shell_app_menu_set_app:
 * @self: the menu
 * @app: (nullable): the app the menu represents
 */
void
shell_app_menu_set_app (ShellAppMenu *self,
                        ShellApp     *app)
{
  GDesktopAppInfo *info;

  g_return_if_fail (SHELL_IS_APP_MENU (self));

  if (self->app == app)
    return;

  if (self->app)
    g_signal_handlers_disconnect_by_func (self->app, queue_update_windows_section, self);
  g_set_object (&self->app, app);
  if (self->app)
    g_signal_connect_swapped (self->app, "windows-changed",
                              G_CALLBACK (queue_update_windows_section), self);

  update_windows_section (self);

  shell_popup_menu_base_remove_all (SHELL_POPUP_MENU_BASE (self->action_section));
  info = app ? shell_app_get_app_info (app) : NULL;
  if (info)
    {
      const char * const *actions = g_desktop_app_info_list_actions (info);

      for (int i = 0; actions && actions[i]; i++)
        {
          g_autofree char *label = g_desktop_app_info_get_action_name (info, actions[i]);
          ActionData *action = g_new0 (ActionData, 1);

          action->menu = self;
          action->action = g_strdup (actions[i]);
          shell_popup_menu_base_add_action (SHELL_POPUP_MENU_BASE (self->action_section),
                                            label, on_app_action, action, action_data_free);
        }
    }

  update_quit_item (self);
  update_new_window_item (self);
  update_favorite_item (self);
  update_gpu_item (self);
}
