/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Starts the shell: creates its parts in order and wires them together, loads
 * the theme and follows the session mode. Was main.js.
 */
#include "config.h"

#include <gio/gdesktopappinfo.h>
#include <glib/gi18n-lib.h>
#include <meta/keybindings.h>
#include <meta/meta-backend.h>
#include <meta/meta-context.h>
#include <meta/meta-remote-access-controller.h>

#include "shell-action-modes.h"
#include "shell-app-favorites.h"
#include "shell-app-usage.h"
#include "shell-app.h"
#include "shell-audio-device-selection.h"
#include "shell-automation-private.h"
#include "shell-break-dispatcher.h"
#include "shell-brightness-manager.h"
#include "shell-component-manager.h"
#include "shell-dnd.h"
#include "shell-end-session-dialog.h"
#include "shell-global.h"
#include "shell-input-sources.h"
#include "shell-introspect.h"
#include "shell-keyboard.h"
#include "shell-layout-manager.h"
#include "shell-locate-pointer.h"
#include "shell-login-manager.h"
#include "shell-magnifier.h"
#include "shell-main-private.h"
#include "shell-modal-dialog.h"
#include "shell-mount-dialogs.h"
#include "shell-notification-daemon.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "shell-pad-osd.h"
#include "shell-parental-controls.h"
#include "shell-permission-dialogs.h"
#include "shell-pointer-a11y-timeout.h"
#include "shell-run-dialog.h"
#include "shell-session-mode.h"
#include "shell-shell-dbus.h"
#include "shell-switcher-popup.h"
#include "shell-system-actions.h"
#include "shell-system-dialogs.h"
#include "shell-tiling-manager.h"
#include "shell-time-limits-dispatcher.h"
#include "shell-util.h"
#include "shell-window-attention.h"
#include "shell-window-manager.h"
#include "shell-window-tracker.h"
#include "shell-wm.h"
#include "st.h"

#define WELCOME_DIALOG_LAST_SHOWN_VERSION "welcome-dialog-last-shown-version"
/* Mention the point release, or the dialog shows every time until this
 * version is current. */
#define WELCOME_DIALOG_LAST_TOUR_CHANGE "40.beta"
#define LOG_DOMAIN "Nitronic Shell"
/* journal id outside tools look for */
#define SHELL_STARTED_MESSAGE_ID "f3ea493c22934e26811cd62abe8e203a"
#define SHELL_KEYBINDINGS_SCHEMA "io.github.bagel55.Nitronic.Shell.keybindings"

typedef struct
{
  ShellSessionMode *session_mode;
  ShellLayoutManager *layout_manager;
  ClutterActor *ui_group;
  ShellOverview *overview;
  ShellWindowManager *wm;

  ShellOsdWindowManager *osd_window_manager;
  ShellMonitorLabeler *monitor_labeler;
  ShellKbdA11yDialog *kbd_a11y_dialog;
  ShellMagnifier *magnifier;
  ShellLocatePointer *locate_pointer;
  ShellScreenShield *screen_shield;
  ShellInputMethod *input_method;
  ShellScreenshotUI *screenshot_ui;
  ShellBrightnessManager *brightness_manager;
  ShellMessageTray *message_tray;
  ShellPanel *panel;
  ShellNotificationDaemon *notification_daemon;
  ShellWindowAttentionHandler *window_attention_handler;
  ShellComponentManager *component_manager;
  ShellIntrospect *introspect;
  ShellBreakManager *break_manager;
  ShellTimeLimitsManager *time_limits_manager;
  ShellBreakDispatcher *break_dispatcher;
  ShellTimeLimitsDispatcher *time_limits_dispatcher;
  ShellPointerA11yTimeout *pointer_a11y_timeout;
  ShellEndSessionDialog *end_session_dialog;
  ShellAccessPortal *access_portal;
  ShellAudioDeviceSelection *audio_device_selection;
  ShellShellDBus *shell_dbus;
  ShellMountOperationHandler *mount_operation_handler;

  ShellRunDialog *run_dialog;
  ShellWelcomeDialog *welcome_dialog;

  GSettings *keybinding_settings;
  gulong screenshot_after_overview_id;
  gboolean remote_access_inhibited;

  GFile *default_stylesheet;
  GResource *theme_resource;
  GResource *icon_resource;
  GResource *osk_resource;

  /* animations */
  gboolean animations_enabled;
  GHashTable *remote_access_handles;

  GDateTime *start_date;
} ShellMain;

static ShellMain shell_main;

static void load_default_stylesheet (void);
static void open_run_dialog_keybinding (MetaDisplay        *display,
                                        MetaWindow         *window,
                                        const ClutterEvent *event,
                                        MetaKeyBinding     *binding,
                                        gpointer            user_data);

/* Accessors */

/**
 * shell_main_get_panel:
 *
 * Returns: (transfer none) (nullable): the top bar
 */
ShellPanel *
shell_main_get_panel (void)
{
  return shell_main.panel;
}

/**
 * shell_main_get_message_tray:
 *
 * Returns: (transfer none) (nullable): the notification banners
 */
ShellMessageTray *
shell_main_get_message_tray (void)
{
  return shell_main.message_tray;
}

/**
 * shell_main_get_screen_shield:
 *
 * Returns: (transfer none) (nullable): the lock screen, if the session can lock
 */
ShellScreenShield *
shell_main_get_screen_shield (void)
{
  return shell_main.screen_shield;
}

/**
 * shell_main_get_screenshot_ui:
 *
 * Returns: (transfer none) (nullable): the screenshot UI
 */
ShellScreenshotUI *
shell_main_get_screenshot_ui (void)
{
  return shell_main.screenshot_ui;
}

/**
 * shell_main_get_osd_window_manager:
 *
 * Returns: (transfer none) (nullable): the on-screen displays
 */
ShellOsdWindowManager *
shell_main_get_osd_window_manager (void)
{
  return shell_main.osd_window_manager;
}

/**
 * shell_main_get_monitor_labeler:
 *
 * Returns: (transfer none) (nullable): the monitor labels
 */
ShellMonitorLabeler *
shell_main_get_monitor_labeler (void)
{
  return shell_main.monitor_labeler;
}

/**
 * shell_main_get_break_manager:
 *
 * Returns: (transfer none) (nullable): the break reminders
 */
ShellBreakManager *
shell_main_get_break_manager (void)
{
  return shell_main.break_manager;
}

/**
 * shell_main_get_time_limits_manager:
 *
 * Returns: (transfer none) (nullable): the screen time limits
 */
ShellTimeLimitsManager *
shell_main_get_time_limits_manager (void)
{
  return shell_main.time_limits_manager;
}

/* Notifications */

/**
 * shell_main_notify:
 * @message: a message
 * @details: (nullable): more about it
 *
 * Shows a transient notification from the system.
 */
void
shell_main_notify (const char *message,
                   const char *details)
{
  ShellNotificationManager *manager = shell_notification_manager_get_default ();
  ShellNotificationSource *source = shell_notification_manager_get_system_source (manager);
  g_autoptr (ShellNotification) notification = NULL;

  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", message,
                               "body", details,
                               "is-transient", TRUE,
                               NULL);
  shell_notification_source_add_notification (source, notification);
}

static void
on_notify_error (ShellGlobal *global,
                 const char  *message,
                 const char  *details)
{
  /* also on stderr, so it's logged somewhere */
  if (details && *details)
    g_warning ("error: %s: %s", message, details);
  else
    g_warning ("error: %s", message);

  shell_main_notify (message, details);
}

/* Theme */

static GFile *
get_stylesheet (const char *name)
{
  ShellGlobal *global = shell_global_get ();
  const char * const *data_dirs = g_get_system_data_dirs ();
  g_autofree char *uri = g_strdup_printf ("resource:///org/gnome/shell/theme/%s", name);
  g_autofree char *local = NULL;
  GFile *stylesheet;

  stylesheet = g_file_new_for_uri (uri);
  if (g_file_query_exists (stylesheet, NULL))
    return stylesheet;
  g_object_unref (stylesheet);

  for (int i = 0; data_dirs[i]; i++)
    {
      const char *packages[] = { "nitronic-shell", "gnome-shell" };

      for (guint j = 0; j < G_N_ELEMENTS (packages); j++)
        {
          g_autofree char *path = g_build_filename (data_dirs[i], packages[j], "theme", name, NULL);

          stylesheet = g_file_new_for_path (path);
          if (g_file_query_exists (stylesheet, NULL))
            return stylesheet;
          g_object_unref (stylesheet);
        }
    }

  local = g_build_filename (shell_global_get_datadir (global), "theme", name, NULL);
  stylesheet = g_file_new_for_path (local);
  if (g_file_query_exists (stylesheet, NULL))
    return stylesheet;
  g_object_unref (stylesheet);

  return NULL;
}

static const char *
get_style_variant (void)
{
  StSystemColorScheme color_scheme = st_settings_get_color_scheme (st_settings_get ());
  g_autofree char *mode_scheme = NULL;

  g_object_get (shell_main.session_mode, "color-scheme", &mode_scheme, NULL);

  if (g_strcmp0 (mode_scheme, "force-dark") == 0)
    return "dark";
  if (g_strcmp0 (mode_scheme, "force-light") == 0)
    return "light";
  if (g_strcmp0 (mode_scheme, "prefer-dark") == 0)
    return color_scheme == ST_SYSTEM_COLOR_SCHEME_PREFER_LIGHT ? "light" : "dark";
  if (g_strcmp0 (mode_scheme, "prefer-light") == 0)
    return color_scheme == ST_SYSTEM_COLOR_SCHEME_PREFER_DARK ? "dark" : "light";
  return "";
}

/* name with ".css" replaced by "-suffix.css" */
static char *
stylesheet_variant_name (const char *name,
                         const char *suffix)
{
  g_autoptr (GString) string = g_string_new (name);
  g_autofree char *replacement = g_strdup_printf ("-%s.css", suffix);

  g_string_replace (string, ".css", replacement, 1);
  return g_strdup (string->str);
}

static GFile *
get_default_stylesheet (void)
{
  g_autofree char *name = NULL;
  GFile *stylesheet = NULL;

  g_object_get (shell_main.session_mode, "stylesheet-name", &name, NULL);
  if (!name)
    return NULL;

  /* a high contrast variant first */
  if (st_settings_get_high_contrast (st_settings_get ()))
    {
      g_autofree char *variant = stylesheet_variant_name (name, "high-contrast");

      stylesheet = get_stylesheet (variant);
    }

  if (!stylesheet)
    {
      g_autofree char *variant = stylesheet_variant_name (name, get_style_variant ());

      stylesheet = get_stylesheet (variant);
    }

  if (!stylesheet)
    stylesheet = get_stylesheet (name);

  return stylesheet;
}

/**
 * shell_main_load_theme:
 * @error: the error
 *
 * Reloads the theme's stylesheets, keeping the custom ones the previous theme
 * had.
 *
 * Returns: whether a stylesheet was found
 */
gboolean
shell_main_load_theme (GError **error)
{
  StThemeContext *context = st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ()));
  StTheme *previous = st_theme_context_get_theme (context);
  g_autoptr (StTheme) theme = NULL;

  if (!shell_main.default_stylesheet)
    {
      g_autofree char *name = NULL;

      g_object_get (shell_main.session_mode, "stylesheet-name", &name, NULL);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                   "No valid stylesheet found for '%s'", name);
      return FALSE;
    }

  theme = st_theme_new (NULL, NULL, shell_main.default_stylesheet);

  if (previous)
    {
      for (GSList *l = st_theme_get_custom_stylesheets (previous); l; l = l->next)
        st_theme_load_stylesheet (theme, l->data, NULL);
    }

  st_theme_context_set_theme (context, theme);
  return TRUE;
}

static void
load_default_stylesheet (void)
{
  g_autoptr (GFile) stylesheet = get_default_stylesheet ();
  g_autoptr (GError) error = NULL;

  if (shell_main.default_stylesheet && stylesheet &&
      g_file_equal (shell_main.default_stylesheet, stylesheet))
    return;

  g_set_object (&shell_main.default_stylesheet, stylesheet);
  if (!shell_main_load_theme (&error))
    g_warning ("%s", error->message);
}

static GResource *
load_resource (const char *name)
{
  g_autofree char *path = g_build_filename (shell_global_get_datadir (shell_global_get ()), name, NULL);
  g_autoptr (GError) error = NULL;
  GResource *resource;

  resource = g_resource_load (path, &error);
  if (!resource)
    {
      g_warning ("Failed to load %s: %s", path, error->message);
      return NULL;
    }

  g_resources_register (resource);
  return resource;
}

static void
reload_theme_resource (void)
{
  g_autofree char *name = NULL;

  if (shell_main.theme_resource)
    {
      g_resources_unregister (shell_main.theme_resource);
      g_clear_pointer (&shell_main.theme_resource, g_resource_unref);
    }

  g_object_get (shell_main.session_mode, "theme-resource-name", &name, NULL);
  if (name)
    shell_main.theme_resource = load_resource (name);
}

/* Animations: off without hardware rendering, over VNC and while a remote
 * desktop client asks, unless forced. */

static gboolean
should_enable_animations (void)
{
  ShellGlobal *global = shell_global_get ();
  MetaBackend *backend = shell_global_get_backend (global);

  if (shell_global_get_force_animations (global))
    return TRUE;

  if (g_hash_table_size (shell_main.remote_access_handles) > 0)
    return FALSE;

  if (!meta_backend_is_rendering_hardware_accelerated (backend))
    return FALSE;

  if (shell_util_has_x11_display_extension (shell_global_get_display (global), "VNC-EXTENSION"))
    return FALSE;

  return TRUE;
}

static void
sync_animations_enabled (void)
{
  gboolean enable = should_enable_animations ();

  if (shell_main.animations_enabled == enable)
    return;
  shell_main.animations_enabled = enable;

  if (enable)
    st_settings_uninhibit_animations (st_settings_get ());
  else
    st_settings_inhibit_animations (st_settings_get ());
}

static void
on_remote_access_handle_stopped (MetaRemoteAccessHandle *handle)
{
  g_hash_table_remove (shell_main.remote_access_handles, handle);
  sync_animations_enabled ();
}

static void
on_new_remote_access_handle (MetaRemoteAccessController *controller,
                             MetaRemoteAccessHandle     *handle)
{
  if (!meta_remote_access_handle_get_disable_animations (handle))
    return;

  g_hash_table_add (shell_main.remote_access_handles, g_object_ref (handle));
  sync_animations_enabled ();
  g_signal_connect (handle, "stopped", G_CALLBACK (on_remote_access_handle_stopped), NULL);
}

static void
init_animations (void)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  MetaRemoteAccessController *controller = meta_backend_get_remote_access_controller (backend);

  shell_main.animations_enabled = TRUE;
  shell_main.remote_access_handles = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);

  g_signal_connect (shell_global_get (), "notify::force-animations",
                    G_CALLBACK (sync_animations_enabled), NULL);
  sync_animations_enabled ();

  if (controller)
    g_signal_connect (controller, "new-handle", G_CALLBACK (on_new_remote_access_handle), NULL);
}

/* Dialogs */

static gboolean
on_internal_command (ShellRunDialog *dialog,
                     const char     *command)
{
  g_autoptr (GError) error = NULL;

  /* reload the theme */
  if (g_str_equal (command, "rt"))
    {
      reload_theme_resource ();
      if (!shell_main_load_theme (&error))
        g_warning ("%s", error->message);
      return TRUE;
    }

  return FALSE;
}

static void
open_run_dialog (void)
{
  if (!shell_main.run_dialog)
    {
      shell_main.run_dialog = shell_run_dialog_new ();
      g_object_bind_property (shell_parental_controls_get_default (),
                              "any-parental-controls-enabled",
                              shell_main.run_dialog, "parental-controls-enabled",
                              G_BINDING_SYNC_CREATE);
      g_signal_connect (shell_main.run_dialog, "internal-command",
                        G_CALLBACK (on_internal_command), NULL);
    }

  shell_run_dialog_present (shell_main.run_dialog);
}

static void
open_run_dialog_keybinding (MetaDisplay        *display,
                            MetaWindow         *window,
                            const ClutterEvent *event,
                            MetaKeyBinding     *binding,
                            gpointer            user_data)
{
  open_run_dialog ();
}

static void
open_welcome_dialog (void)
{
  if (!shell_main.welcome_dialog)
    {
      shell_main.welcome_dialog = shell_welcome_dialog_new ();
      g_signal_connect_swapped (shell_main.welcome_dialog, "tour-launched",
                                G_CALLBACK (shell_overview_hide), shell_main.overview);
    }

  shell_welcome_dialog_present (shell_main.welcome_dialog);
}

static void
handle_show_welcome_screen (void)
{
  GSettings *settings = shell_global_get_settings (shell_global_get ());
  g_autofree char *last_shown = g_settings_get_string (settings, WELCOME_DIALOG_LAST_SHOWN_VERSION);

  if (shell_util_version_compare (WELCOME_DIALOG_LAST_TOUR_CHANGE, last_shown) > 0)
    {
      open_welcome_dialog ();
      g_settings_set_string (settings, WELCOME_DIALOG_LAST_SHOWN_VERSION, PACKAGE_VERSION);
    }
}

static void
on_lock_warning_deleted (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!g_file_delete_finish (G_FILE (source), result, &error) &&
      !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
    g_warning ("Failed to remove the lock warning mark: %s", error->message);
}

static void
on_lock_warning_touched (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  /* only the first time */
  if (!shell_util_touch_file_finish (G_FILE (source), result, &error))
    {
      if (error)
        g_warning ("Failed to mark the lock warning shown: %s", error->message);
      return;
    }

  shell_main_notify (_("Screen Lock disabled"),
                     _("Screen locking requires the Nitronic login screen"));
}

static void
handle_lock_screen_warning (void)
{
  g_autofree char *path = g_build_filename (shell_global_get_userdatadir (shell_global_get ()),
                                            "lock-warning-shown", NULL);
  g_autoptr (GFile) file = g_file_new_for_path (path);

  if (shell_main.screen_shield)
    g_file_delete_async (file, G_PRIORITY_DEFAULT, NULL, on_lock_warning_deleted, NULL);
  else
    shell_util_touch_file_async (file, on_lock_warning_touched, NULL);
}

/* Session mode */

static void
on_session_updated (void)
{
  ShellWM *wm = shell_global_get_window_manager (shell_global_get ());
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  MetaRemoteAccessController *controller;
  gboolean is_primary, has_run_dialog, allow_screencast;

  g_object_get (shell_main.session_mode,
                "is-primary", &is_primary,
                "has-run-dialog", &has_run_dialog,
                "allow-screencast", &allow_screencast,
                NULL);

  if (is_primary)
    load_default_stylesheet ();

  shell_wm_allow_keybinding (wm, "overlay-key",
                             SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW);
  shell_wm_allow_keybinding (wm, "locate-pointer-key", SHELL_ACTION_MODE_ALL);

  if (meta_keybindings_set_custom_handler ("panel-run-dialog",
                                           has_run_dialog ? open_run_dialog_keybinding : NULL,
                                           NULL, NULL))
    shell_wm_allow_keybinding (wm, "panel-run-dialog",
                               SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW);

  if (!has_run_dialog)
    {
      if (shell_main.run_dialog)
        shell_modal_dialog_close (SHELL_MODAL_DIALOG (shell_main.run_dialog));
      if (shell_main.welcome_dialog)
        shell_modal_dialog_close (SHELL_MODAL_DIALOG (shell_main.welcome_dialog));
    }

  controller = meta_backend_get_remote_access_controller (backend);
  if (controller && !meta_backend_is_headless (backend))
    {
      if (allow_screencast && shell_main.remote_access_inhibited)
        {
          meta_remote_access_controller_uninhibit_remote_access (controller);
          shell_main.remote_access_inhibited = FALSE;
        }
      else if (!allow_screencast && !shell_main.remote_access_inhibited)
        {
          meta_remote_access_controller_inhibit_remote_access (controller);
          shell_main.remote_access_inhibited = TRUE;
        }
    }
}

/* Keybindings */

static ShellApp *
get_nth_favorite_app (int n)
{
  g_autoptr (GList) favorites = NULL;
  gboolean has_overview;

  g_object_get (shell_main.session_mode, "has-overview", &has_overview, NULL);
  if (!has_overview)
    return NULL;

  favorites = shell_app_favorites_get_favorites (shell_app_favorites_get_default ());
  return g_list_nth_data (favorites, n);
}

static void
switch_to_application (MetaDisplay        *display,
                       MetaWindow         *window,
                       const ClutterEvent *event,
                       MetaKeyBinding     *binding,
                       gpointer            user_data)
{
  ShellApp *app = get_nth_favorite_app (GPOINTER_TO_INT (user_data));

  if (!app)
    return;

  shell_overview_hide (shell_main.overview);
  shell_app_activate (app);
}

static void
open_new_window_application (MetaDisplay        *display,
                             MetaWindow         *window,
                             const ClutterEvent *event,
                             MetaKeyBinding     *binding,
                             gpointer            user_data)
{
  ShellApp *app = get_nth_favorite_app (GPOINTER_TO_INT (user_data));

  if (app)
    shell_app_open_new_window (app, -1);
}

static void
toggle_message_tray (MetaDisplay        *display,
                     MetaWindow         *window,
                     const ClutterEvent *event,
                     MetaKeyBinding     *binding,
                     gpointer            user_data)
{
  shell_panel_toggle_calendar (shell_main.panel);
}

static void
toggle_quick_settings (MetaDisplay        *display,
                       MetaWindow         *window,
                       const ClutterEvent *event,
                       MetaKeyBinding     *binding,
                       gpointer            user_data)
{
  shell_panel_toggle_quick_settings (shell_main.panel);
}

/* Super+number opens a favorite; the top bar's menus have shortcuts too. */
static void
add_app_shortcuts (void)
{
  ShellWM *wm = shell_global_get_window_manager (shell_global_get ());
  guint modes = SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW;

  shell_main.keybinding_settings = g_settings_new (SHELL_KEYBINDINGS_SCHEMA);

  for (int i = 1; i <= 9; i++)
    {
      g_autofree char *switch_name = g_strdup_printf ("switch-to-application-%d", i);
      g_autofree char *new_window_name = g_strdup_printf ("open-new-window-application-%d", i);

      shell_wm_add_keybinding (wm, switch_name, shell_main.keybinding_settings,
                               META_KEY_BINDING_IGNORE_AUTOREPEAT, modes,
                               switch_to_application, GINT_TO_POINTER (i - 1), NULL);
      shell_wm_add_keybinding (wm, new_window_name, shell_main.keybinding_settings,
                               META_KEY_BINDING_IGNORE_AUTOREPEAT, modes,
                               open_new_window_application, GINT_TO_POINTER (i - 1), NULL);
    }

  shell_wm_add_keybinding (wm, "toggle-message-tray", shell_main.keybinding_settings,
                           META_KEY_BINDING_IGNORE_AUTOREPEAT, modes | SHELL_ACTION_MODE_POPUP,
                           toggle_message_tray, NULL, NULL);
  shell_wm_add_keybinding (wm, "toggle-quick-settings", shell_main.keybinding_settings,
                           META_KEY_BINDING_IGNORE_AUTOREPEAT, modes | SHELL_ACTION_MODE_POPUP,
                           toggle_quick_settings, NULL, NULL);
}

/* Wiring */

static void
on_launching_from_menu (void)
{
  shell_overview_hide (shell_main.overview);
  shell_panel_close_quick_settings (shell_main.panel);
  shell_panel_close_calendar (shell_main.panel);
}

static void
on_startup_animation_done (GObject      *source,
                           GAsyncResult *result,
                           gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!shell_overview_run_startup_animation_finish (SHELL_OVERVIEW (source), result, &error))
    g_warning ("Startup animation failed: %s", error->message);

  shell_layout_manager_overview_startup_done (shell_main.layout_manager);
}

static void
on_run_overview_startup_animation (void)
{
  shell_overview_run_startup_animation (shell_main.overview, NULL,
                                        on_startup_animation_done, NULL);
}

static gboolean
on_hot_corner_triggered (ShellLayoutManager *manager,
                         int                 monitor_index)
{
  ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (manager, monitor_index);

  if (monitor && shell_layout_monitor_get_in_fullscreen (monitor) &&
      !shell_overview_get_visible (shell_main.overview))
    return FALSE;
  if (!shell_overview_should_toggle_by_corner_or_button (shell_main.overview))
    return FALSE;

  shell_overview_toggle (shell_main.overview);
  return shell_overview_get_animation_in_progress (shell_main.overview);
}

static void
on_overview_showing (void)
{
  shell_input_source_manager_set_overview_visible (shell_input_source_manager_get_default (), TRUE);
  g_object_set (shell_main.wm, "overview-visible", TRUE, "overview-closing", FALSE, NULL);
}

static void
on_overview_shown (void)
{
  g_object_set (shell_main.wm, "overview-closing", FALSE, NULL);
}

static void
on_overview_hiding (void)
{
  g_object_set (shell_main.wm, "overview-closing", TRUE, NULL);
}

static void
on_overview_hidden (void)
{
  shell_input_source_manager_set_overview_visible (shell_input_source_manager_get_default (), FALSE);
  g_object_set (shell_main.wm, "overview-visible", FALSE, "overview-closing", FALSE, NULL);
}

static void
on_lock_screen (ShellSystemActions *actions,
                gboolean            animate)
{
  if (shell_main.screen_shield)
    shell_screen_shield_lock (shell_main.screen_shield, animate);
}

static void
on_overview_hidden_open_screenshot (void)
{
  g_clear_signal_handler (&shell_main.screenshot_after_overview_id, shell_main.overview);
  shell_screenshot_ui_open (shell_main.screenshot_ui, SHELL_SCREENSHOT_UI_MODE_SCREENSHOT);
}

static void
on_open_screenshot_ui (ShellSystemActions *actions,
                       gboolean            after_overview)
{
  /* from search: once the overview is out of the way */
  if (after_overview && shell_overview_get_visible (shell_main.overview))
    {
      if (!shell_main.screenshot_after_overview_id)
        shell_main.screenshot_after_overview_id =
          g_signal_connect_swapped (shell_main.overview, "hidden",
                                    G_CALLBACK (on_overview_hidden_open_screenshot), NULL);
      return;
    }

  shell_screenshot_ui_open (shell_main.screenshot_ui, SHELL_SCREENSHOT_UI_MODE_SCREENSHOT);
}

static void
set_drag_active (void)
{
  shell_message_tray_set_drag_active (shell_main.message_tray, TRUE);
}

static void
set_drag_inactive (void)
{
  shell_message_tray_set_drag_active (shell_main.message_tray, FALSE);
}

static void
on_shutdown (void)
{
  ClutterBackend *backend = clutter_context_get_backend (
    clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()))));

  clutter_backend_set_input_method (backend, NULL);
  /* blocks until the screen time history has been written */
  shell_time_limits_manager_shutdown (shell_main.time_limits_manager);
}

static void
undo_unsafe_mode (gpointer user_data)
{
  g_object_set (shell_global_get_context (shell_global_get ()), "unsafe-mode", FALSE, NULL);
}

static void
on_unsafe_mode_changed (MetaContext *context)
{
  ShellNotificationManager *manager = shell_notification_manager_get_default ();
  ShellNotificationSource *source;
  g_autoptr (ShellNotification) notification = NULL;
  gboolean unsafe_mode;

  g_object_get (context, "unsafe-mode", &unsafe_mode, NULL);
  if (!unsafe_mode)
    return;

  source = shell_notification_manager_get_system_source (manager);
  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", _("System was put in unsafe mode"),
                               "body", _("Apps now have unrestricted access"),
                               "is-transient", TRUE,
                               NULL);
  shell_notification_add_action (notification, _("Undo"), undo_unsafe_mode, NULL, NULL);
  shell_notification_source_add_notification (source, notification);
}

static void
notify_ready (gpointer user_data)
{
  shell_util_sd_notify ();
  meta_context_notify_ready (shell_global_get_context (shell_global_get ()));
}

static void
on_startup_prepared (void)
{
  shell_screen_shield_show_dialog (shell_main.screen_shield);
}

static void
on_startup_complete (void)
{
  ShellGlobal *global = shell_global_get ();
  const char *mode = shell_session_mode_get_current_mode (shell_main.session_mode);
  gboolean regular_session = g_strcmp0 (mode, "gdm") != 0 && g_strcmp0 (mode, "initial-setup") != 0;

  if (shell_global_get_action_mode (global) == SHELL_ACTION_MODE_NONE)
    shell_global_set_action_mode (global, SHELL_ACTION_MODE_NORMAL);

  if (shell_main.screen_shield)
    shell_screen_shield_lock_if_was_locked (shell_main.screen_shield);

  if (regular_session)
    {
      g_autofree char *date = g_date_time_format (shell_main.start_date, "%c");
      g_autofree char *message = g_strdup_printf ("Nitronic Shell started at %s", date);

      g_log_structured (LOG_DOMAIN, G_LOG_LEVEL_MESSAGE,
                        "MESSAGE", "%s", message,
                        "MESSAGE_ID", SHELL_STARTED_MESSAGE_ID);
    }

  if (!_shell_automation_active ())
    {
      g_autoptr (GCredentials) credentials = g_credentials_new ();
      gboolean show_welcome_dialog;

      g_object_get (shell_main.session_mode, "show-welcome-dialog", &show_welcome_dialog, NULL);

      if (g_credentials_get_unix_user (credentials, NULL) == 0)
        shell_main_notify (_("Logged in as a privileged user"),
                           _("Running a session as a privileged user should be avoided for security reasons. If possible, you should log in as a normal user."));
      else if (show_welcome_dialog)
        handle_show_welcome_screen ();
    }

  if (regular_session)
    handle_lock_screen_warning ();

  shell_login_manager_register_display_with_gdm ();

  _shell_automation_start ();
}

static gboolean
initialize_ui (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ShellSystemActions *system_actions;
  ClutterBackend *clutter_backend;
  gboolean is_greeter;

  /* before startup, so the module is there for startup-complete */
  _shell_automation_init ();

  /* The window tracker uses the app system's .desktop files to match
   * windows; setting both up now keeps that predictable. */
  shell_window_tracker_get_default ();
  shell_app_usage_get_default ();

  reload_theme_resource ();
  shell_main.icon_resource = load_resource ("nitronic-shell-icons.gresource");
  shell_main.osk_resource = load_resource ("nitronic-shell-osk-layouts.gresource");

  shell_main.default_stylesheet = get_default_stylesheet ();
  if (!shell_main_load_theme (error))
    return FALSE;

  init_animations ();

  /* the stage hierarchy, early */
  shell_main.layout_manager = shell_layout_manager_get_default ();
  shell_main.ui_group = shell_layout_manager_get_ui_group (shell_main.layout_manager);

  shell_pad_osd_service_get_default ();
  shell_xdnd_handler_get_default ();
  shell_ctrl_alt_tab_manager_get_default ();
  shell_main.osd_window_manager = shell_osd_window_manager_new (shell_main.ui_group);
  shell_main.monitor_labeler = shell_monitor_labeler_new (shell_main.ui_group);
  shell_main.overview = shell_overview_get_default ();
  g_signal_connect (shell_main.layout_manager, "run-overview-startup-animation",
                    G_CALLBACK (on_run_overview_startup_animation), NULL);
  g_signal_connect (shell_main.layout_manager, "hot-corner-triggered",
                    G_CALLBACK (on_hot_corner_triggered), NULL);

  shell_main.kbd_a11y_dialog = shell_kbd_a11y_dialog_new ();
  shell_main.wm = shell_window_manager_get_default ();
  shell_window_manager_start (shell_main.wm);

  /* with per-window input sources, the overview keeps its own */
  g_signal_connect (shell_main.overview, "showing", G_CALLBACK (on_overview_showing), NULL);
  g_signal_connect (shell_main.overview, "shown", G_CALLBACK (on_overview_shown), NULL);
  g_signal_connect (shell_main.overview, "hiding", G_CALLBACK (on_overview_hiding), NULL);
  g_signal_connect (shell_main.overview, "hidden", G_CALLBACK (on_overview_hidden), NULL);

  add_app_shortcuts ();
  shell_main.magnifier = shell_magnifier_new (shell_main.ui_group);
  shell_main.locate_pointer = shell_locate_pointer_new (shell_main.ui_group);

  if (shell_login_manager_can_lock ())
    shell_main.screen_shield = shell_screen_shield_new ();

  shell_main.input_method = shell_input_method_new ();
  clutter_backend = clutter_context_get_backend (
    clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (global))));
  clutter_backend_set_input_method (clutter_backend, CLUTTER_INPUT_METHOD (shell_main.input_method));

  shell_main.screenshot_ui =
    shell_screenshot_ui_new (shell_layout_manager_get_screenshot_ui_group (shell_main.layout_manager));

  system_actions = shell_system_actions_get_default ();
  g_signal_connect (system_actions, "lock-screen", G_CALLBACK (on_lock_screen), NULL);
  g_signal_connect_swapped (system_actions, "activated::logout",
                            G_CALLBACK (shell_overview_hide), shell_main.overview);
  g_signal_connect (system_actions, "open-screenshot-ui", G_CALLBACK (on_open_screenshot_ui), NULL);

  shell_main.brightness_manager = shell_brightness_manager_new (shell_main.osd_window_manager);

  shell_main.message_tray =
    shell_message_tray_new (shell_layout_manager_get_panel_box (shell_main.layout_manager));
  shell_layout_manager_add_chrome (shell_main.layout_manager,
                                   CLUTTER_ACTOR (shell_main.message_tray), SHELL_CHROME_NONE);
  shell_layout_manager_track_chrome (shell_main.layout_manager,
                                     shell_message_tray_get_banner_bin (shell_main.message_tray));

  /* no banners get in the way of drags */
  g_signal_connect_swapped (shell_main.overview, "window-drag-begin", G_CALLBACK (set_drag_active), NULL);
  g_signal_connect_swapped (shell_main.overview, "item-drag-begin", G_CALLBACK (set_drag_active), NULL);
  g_signal_connect_swapped (shell_main.overview, "window-drag-cancelled", G_CALLBACK (set_drag_inactive), NULL);
  g_signal_connect_swapped (shell_main.overview, "window-drag-end", G_CALLBACK (set_drag_inactive), NULL);
  g_signal_connect_swapped (shell_main.overview, "item-drag-cancelled", G_CALLBACK (set_drag_inactive), NULL);
  g_signal_connect_swapped (shell_main.overview, "item-drag-end", G_CALLBACK (set_drag_inactive), NULL);
  g_signal_connect_swapped (shell_xdnd_handler_get_default (), "drag-begin", G_CALLBACK (set_drag_active), NULL);
  g_signal_connect_swapped (shell_xdnd_handler_get_default (), "drag-end", G_CALLBACK (set_drag_inactive), NULL);

  shell_main.panel = shell_panel_new (shell_main.message_tray, shell_main.brightness_manager);
  shell_tiling_manager_enable (shell_tiling_manager_get_default (), shell_main.ui_group);
  shell_keyboard_manager_get_default ();
  shell_main.notification_daemon = shell_notification_daemon_new ();
  shell_main.window_attention_handler = shell_window_attention_handler_new ();
  shell_main.component_manager = shell_component_manager_new ();

  shell_main.introspect = shell_introspect_new ();

  /* break reminders (the dispatcher also exports them over D-Bus) and screen
   * time limits */
  shell_main.break_manager = shell_break_manager_new ();
  shell_main.time_limits_manager = shell_time_limits_manager_new ();
  /* parental controls' screen time limit keeps the session locked */
  if (shell_main.screen_shield)
    g_object_bind_property (shell_main.time_limits_manager, "should-lock-session",
                            shell_main.screen_shield, "auth-blocked", G_BINDING_SYNC_CREATE);
  shell_main.break_dispatcher = shell_break_dispatcher_new (shell_main.break_manager);
  shell_main.time_limits_dispatcher = shell_time_limits_dispatcher_new (shell_main.time_limits_manager);

  g_signal_connect (global, "shutdown", G_CALLBACK (on_shutdown), NULL);

  shell_layout_manager_start (shell_main.layout_manager);
  shell_overview_setup (shell_main.overview);

  shell_main.pointer_a11y_timeout = shell_pointer_a11y_timeout_new (shell_main.ui_group);

  g_signal_connect (shell_global_get_context (global), "notify::unsafe-mode",
                    G_CALLBACK (on_unsafe_mode_changed), NULL);

  /* the bus object nitronic-session asks to log out */
  shell_main.end_session_dialog = shell_end_session_dialog_new ();

  /* ready for the session manager's next phase */
  g_idle_add_once (notify_ready, NULL);

  shell_main.start_date = g_date_time_new_now_local ();

  shell_login_manager_register_session_with_gdm ();

  g_object_get (shell_main.session_mode, "is-greeter", &is_greeter, NULL);
  if (is_greeter && shell_main.screen_shield)
    g_signal_connect (shell_main.layout_manager, "startup-prepared",
                      G_CALLBACK (on_startup_prepared), NULL);

  g_signal_connect (shell_main.layout_manager, "startup-complete",
                    G_CALLBACK (on_startup_complete), NULL);

  return TRUE;
}

static void
sync_audio_allow_settings (void)
{
  g_object_set (shell_main.audio_device_selection,
                "allow-settings", shell_session_mode_get_allow_settings (shell_main.session_mode),
                NULL);
}

static void
on_notifications_service_watched (GDBusConnection *connection,
                                  const char      *name,
                                  gpointer         user_data)
{
  guint *watch_id = user_data;

  g_clear_handle_id (watch_id, g_bus_unwatch_name);
}

static void
on_notifications_service_appeared (GDBusConnection *connection,
                                   const char      *name,
                                   const char      *name_owner,
                                   gpointer         user_data)
{
  on_notifications_service_watched (connection, name, user_data);
}

static void
start_notifications_service (void)
{
  static guint watch_id;

  /* activates the service that owns org.freedesktop.Notifications */
  watch_id = g_bus_watch_name (G_BUS_TYPE_SESSION, "io.github.bagel55.Nitronic.Shell.Notifications",
                               G_BUS_NAME_WATCHER_FLAGS_AUTO_START,
                               on_notifications_service_appeared,
                               on_notifications_service_watched,
                               &watch_id, NULL);
}

static void
start (gpointer user_data)
{
  ShellGlobal *global = shell_global_get ();
  MetaContext *context = shell_global_get_context (global);
  const char *current_desktop = g_getenv ("XDG_CURRENT_DESKTOP");
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) desktops = NULL;

  g_signal_connect (global, "launching-from-menu", G_CALLBACK (on_launching_from_menu), NULL);
  /* errors reported from C */
  g_signal_connect (global, "notify-error", G_CALLBACK (on_notify_error), NULL);

  desktops = current_desktop ? g_strsplit (current_desktop, ":", -1) : NULL;
  if (!desktops || !g_strv_contains ((const char * const *) desktops, "Nitronic"))
    {
      G_GNUC_BEGIN_IGNORE_DEPRECATIONS
      g_desktop_app_info_set_desktop_env ("Nitronic");
      G_GNUC_END_IGNORE_DEPRECATIONS
    }

  shell_main.session_mode = shell_session_mode_get_default ();
  g_signal_connect (shell_main.session_mode, "updated", G_CALLBACK (on_session_updated), NULL);

  g_signal_connect (st_settings_get (), "notify::high-contrast",
                    G_CALLBACK (load_default_stylesheet), NULL);
  g_signal_connect (st_settings_get (), "notify::color-scheme",
                    G_CALLBACK (load_default_stylesheet), NULL);

  /* parental controls before the UI */
  shell_parental_controls_get_default ();

  if (!initialize_ui (&error))
    {
      meta_context_terminate_with_error (context, g_steal_pointer (&error));
      return;
    }

  shell_main.access_portal = shell_access_portal_new ();
  shell_main.audio_device_selection = shell_audio_device_selection_new ();
  sync_audio_allow_settings ();
  g_signal_connect (shell_main.session_mode, "updated", G_CALLBACK (sync_audio_allow_settings), NULL);
  g_signal_connect_swapped (shell_main.audio_device_selection, "activated",
                            G_CALLBACK (shell_overview_hide), shell_main.overview);
  shell_main.shell_dbus = shell_shell_dbus_new (shell_main.monitor_labeler);
  shell_main.mount_operation_handler = shell_mount_operation_handler_new ();

  start_notifications_service ();

  on_session_updated ();
}

/**
 * _shell_main_queue_start: (skip)
 *
 * Starts the shell from the main loop, once Mutter's has started running.
 */
void
_shell_main_queue_start (void)
{
  g_idle_add_once (start, NULL);
}
