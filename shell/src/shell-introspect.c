/*
 * io.github.bagel55.Nitronic.Shell.Introspect: running apps, the focused
 * app and the window list, for Nitronic's portal (screen sharing window
 * picker) and GTK's; plus whether animations are on and the screen size.
 * Replaces js/misc/introspect.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/window.h>
#include <st/st.h>

#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-introspect.h"
#include "shell-sender-checker.h"
#include "shell-window-tracker.h"

#define INTROSPECT_BUS "io.github.bagel55.Nitronic.Shell.Introspect"
#define INTROSPECT_PATH "/io/github/bagel55/Nitronic/Shell/Introspect"
#define INTROSPECT_API_VERSION 3

static const char * const app_allowlist[] = {
  "org.freedesktop.impl.portal.desktop.gtk",
  "org.freedesktop.impl.portal.desktop.nitronic",
  NULL,
};

static const char introspect_xml[] =
  "<node>"
  "  <interface name='" INTROSPECT_BUS "'>"
  "    <signal name='RunningApplicationsChanged'/>"
  "    <signal name='WindowsChanged'/>"
  "    <method name='GetRunningApplications'>"
  "      <arg name='apps' direction='out' type='a{sa{sv}}'/>"
  "    </method>"
  "    <method name='GetWindows'>"
  "      <arg name='windows' direction='out' type='a{ta{sv}}'/>"
  "    </method>"
  "    <property name='AnimationsEnabled' type='b' access='read'/>"
  "    <property name='ScreenSize' type='(ii)' access='read'/>"
  "    <property name='version' type='u' access='read'/>"
  "  </interface>"
  "</node>";

struct _ShellIntrospect
{
  GObject parent_instance;

  GDBusNodeInfo *info;
  GDBusConnection *bus;
  guint object_id, owner_id;
  ShellSenderChecker *checker;

  GVariant *running;          /* a{sa{sv}} */
  char *active_app;
  gboolean running_dirty, active_dirty;
  gboolean animations;
  int screen_width, screen_height;
};

G_DEFINE_FINAL_TYPE (ShellIntrospect, shell_introspect, G_TYPE_OBJECT)

static void
emit_signal (ShellIntrospect *self, const char *name)
{
  if (self->object_id)
    g_dbus_connection_emit_signal (self->bus, NULL, INTROSPECT_PATH, INTROSPECT_BUS, name, NULL, NULL);
}

static void
emit_property (ShellIntrospect *self, const char *name, GVariant *value)
{
  GVariantBuilder changed;

  if (!self->object_id)
    {
      g_variant_unref (g_variant_ref_sink (value));
      return;
    }
  g_variant_builder_init (&changed, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&changed, "{sv}", name, value);
  g_dbus_connection_emit_signal (self->bus, NULL, INTROSPECT_PATH, "org.freedesktop.DBus.Properties",
                                 "PropertiesChanged",
                                 g_variant_new ("(sa{sv}as)", INTROSPECT_BUS, &changed, NULL), NULL);
}

/* An app counts if it has a window that isn't a dialog of another */
static gboolean
is_standalone (ShellApp *app)
{
  g_autoptr (GSList) windows = shell_app_get_windows (app);

  for (GSList *l = windows; l; l = l->next)
    if (!meta_window_get_transient_for (l->data))
      return TRUE;
  return FALSE;
}

static const char *
sandboxed_app_id (ShellApp *app)
{
  g_autoptr (GSList) windows = shell_app_get_windows (app);

  for (GSList *l = windows; l; l = l->next)
    if (meta_window_get_sandboxed_app_id (l->data))
      return meta_window_get_sandboxed_app_id (l->data);
  return NULL;
}

static void
sync_running (ShellIntrospect *self)
{
  ShellApp *focus = shell_window_tracker_get_focus_app (shell_window_tracker_get_default ());
  g_autoptr (GSList) apps = shell_app_system_get_running (shell_app_system_get_default ());
  const char *new_active = NULL;
  GVariantBuilder running;

  g_variant_builder_init (&running, G_VARIANT_TYPE ("a{sa{sv}}"));
  for (GSList *l = apps; l; l = l->next)
    {
      ShellApp *app = l->data;
      const char *sandboxed;
      GVariantBuilder info;

      if (!is_standalone (app))
        continue;

      g_variant_builder_init (&info, G_VARIANT_TYPE ("a{sv}"));
      if (app == focus)
        {
          const char *seats[] = { "seat0", NULL };

          g_variant_builder_add (&info, "{sv}", "active-on-seats", g_variant_new_strv (seats, -1));
          new_active = shell_app_get_id (app);
        }
      sandboxed = sandboxed_app_id (app);
      if (sandboxed)
        g_variant_builder_add (&info, "{sv}", "sandboxed-app-id", g_variant_new_string (sandboxed));
      g_variant_builder_add (&running, "{sa{sv}}", shell_app_get_id (app), &info);
    }

  if (self->running_dirty || (self->active_dirty && g_strcmp0 (self->active_app, new_active) != 0))
    {
      g_clear_pointer (&self->running, g_variant_unref);
      self->running = g_variant_ref_sink (g_variant_builder_end (&running));
      g_free (self->active_app);
      self->active_app = g_strdup (new_active);
      emit_signal (self, "RunningApplicationsChanged");
    }
  else
    {
      g_variant_builder_clear (&running);
    }
  self->running_dirty = FALSE;
  self->active_dirty = FALSE;
}

static void
on_app_state_changed (ShellIntrospect *self)
{
  self->running_dirty = TRUE;
  sync_running (self);
}

static void
on_focus_app_changed (ShellIntrospect *self)
{
  self->active_dirty = TRUE;
  sync_running (self);
}

static void
on_windows_changed (ShellIntrospect *self)
{
  emit_signal (self, "WindowsChanged");
}

static void
sync_animations (ShellIntrospect *self)
{
  gboolean enabled;

  g_object_get (st_settings_get (), "enable-animations", &enabled, NULL);
  if (enabled == self->animations)
    return;
  self->animations = enabled;
  emit_property (self, "AnimationsEnabled", g_variant_new_boolean (enabled));
}

static void
sync_screen_size (ShellIntrospect *self)
{
  ShellGlobal *global = shell_global_get ();
  int width = shell_global_get_screen_width (global);
  int height = shell_global_get_screen_height (global);

  if (width == self->screen_width && height == self->screen_height)
    return;
  self->screen_width = width;
  self->screen_height = height;
  emit_property (self, "ScreenSize", g_variant_new ("(ii)", width, height));
}

static gboolean
is_eligible (MetaWindow *window)
{
  MetaWindowType type;

  if (meta_window_is_override_redirect (window))
    return FALSE;
  type = meta_window_get_window_type (window);
  return type == META_WINDOW_NORMAL || type == META_WINDOW_DIALOG ||
         type == META_WINDOW_MODAL_DIALOG || type == META_WINDOW_UTILITY;
}

static GVariant *
get_windows (void)
{
  MetaWindow *focus = meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));
  g_autoptr (GSList) apps = shell_app_system_get_running (shell_app_system_get_default ());
  GVariantBuilder list;

  g_variant_builder_init (&list, G_VARIANT_TYPE ("a{ta{sv}}"));
  for (GSList *l = apps; l; l = l->next)
    {
      ShellApp *app = l->data;
      g_autoptr (GSList) windows = shell_app_get_windows (app);

      for (GSList *w = windows; w; w = w->next)
        {
          MetaWindow *window = w->data;
          GVariantBuilder props;
          MtkRectangle frame;
          const char *title, *wm_class, *sandboxed;

          if (!is_eligible (window))
            continue;

          meta_window_get_frame_rect (window, &frame);
          g_variant_builder_init (&props, G_VARIANT_TYPE ("a{sv}"));
          g_variant_builder_add (&props, "{sv}", "app-id", g_variant_new_string (shell_app_get_id (app)));
          g_variant_builder_add (&props, "{sv}", "client-type", g_variant_new_uint32 (meta_window_get_client_type (window)));
          g_variant_builder_add (&props, "{sv}", "is-hidden", g_variant_new_boolean (meta_window_is_hidden (window)));
          g_variant_builder_add (&props, "{sv}", "has-focus", g_variant_new_boolean (window == focus));
          g_variant_builder_add (&props, "{sv}", "width", g_variant_new_uint32 (frame.width));
          g_variant_builder_add (&props, "{sv}", "height", g_variant_new_uint32 (frame.height));

          /* Not every window has these */
          title = meta_window_get_title (window);
          if (title)
            g_variant_builder_add (&props, "{sv}", "title", g_variant_new_string (title));
          wm_class = meta_window_get_wm_class (window);
          if (wm_class)
            g_variant_builder_add (&props, "{sv}", "wm-class", g_variant_new_string (wm_class));
          sandboxed = meta_window_get_sandboxed_app_id (window);
          if (sandboxed)
            g_variant_builder_add (&props, "{sv}", "sandboxed-app-id", g_variant_new_string (sandboxed));

          g_variant_builder_add (&list, "{ta{sv}}", meta_window_get_id (window), &props);
        }
    }
  return g_variant_new ("(a{ta{sv}})", &list);
}

typedef struct
{
  ShellIntrospect *self;
  GDBusMethodInvocation *invocation;
} Call;

static void
on_checked (GObject *source, GAsyncResult *result, gpointer data)
{
  Call *call = data;
  g_autoptr (GError) error = NULL;
  const char *method = g_dbus_method_invocation_get_method_name (call->invocation);

  if (!shell_sender_checker_check_finish (SHELL_SENDER_CHECKER (source), result, &error))
    g_dbus_method_invocation_return_gerror (call->invocation, error);
  else if (g_str_equal (method, "GetRunningApplications"))
    g_dbus_method_invocation_return_value (call->invocation, g_variant_new ("(@a{sa{sv}})", call->self->running));
  else
    g_dbus_method_invocation_return_value (call->invocation, get_windows ());

  g_object_unref (call->self);
  g_free (call);
}

static void
handle_method (GDBusConnection *connection, const char *sender, const char *path, const char *interface,
               const char *method, GVariant *params, GDBusMethodInvocation *invocation, gpointer data)
{
  Call *call = g_new0 (Call, 1);

  call->self = g_object_ref (data);
  call->invocation = invocation;
  shell_sender_checker_check (call->self->checker, invocation, on_checked, call);
}

static GVariant *
handle_get_property (GDBusConnection *connection, const char *sender, const char *path,
                     const char *interface, const char *property, GError **error, gpointer data)
{
  ShellIntrospect *self = data;

  if (g_str_equal (property, "AnimationsEnabled"))
    return g_variant_new_boolean (self->animations);
  if (g_str_equal (property, "ScreenSize"))
    return g_variant_new ("(ii)", self->screen_width, self->screen_height);
  if (g_str_equal (property, "version"))
    return g_variant_new_uint32 (INTROSPECT_API_VERSION);
  return NULL;
}

static const GDBusInterfaceVTable vtable = { handle_method, handle_get_property, NULL };

static void
shell_introspect_dispose (GObject *object)
{
  ShellIntrospect *self = SHELL_INTROSPECT (object);

  if (self->object_id)
    g_dbus_connection_unregister_object (self->bus, self->object_id);
  self->object_id = 0;
  g_clear_handle_id (&self->owner_id, g_bus_unown_name);
  g_clear_object (&self->bus);
  g_clear_object (&self->checker);
  g_clear_pointer (&self->info, g_dbus_node_info_unref);
  g_clear_pointer (&self->running, g_variant_unref);
  g_clear_pointer (&self->active_app, g_free);

  G_OBJECT_CLASS (shell_introspect_parent_class)->dispose (object);
}

static void
shell_introspect_class_init (ShellIntrospectClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_introspect_dispose;
}

static void
shell_introspect_init (ShellIntrospect *self)
{
  self->running_dirty = TRUE;
  self->active_dirty = TRUE;
  self->animations = TRUE;
}

/**
 * shell_introspect_new:
 *
 * Exports the introspection service on the session bus.
 *
 * Returns: (transfer full): the service
 */
ShellIntrospect *
shell_introspect_new (void)
{
  ShellIntrospect *self = g_object_new (SHELL_TYPE_INTROSPECT, NULL);
  ShellWindowTracker *tracker = shell_window_tracker_get_default ();
  ShellGlobal *global = shell_global_get ();
  MetaMonitorManager *monitors = meta_backend_get_monitor_manager (shell_global_get_backend (global));
  g_autoptr (GError) error = NULL;

  self->checker = shell_sender_checker_new (app_allowlist);
  self->info = g_dbus_node_info_new_for_xml (introspect_xml, NULL);
  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (self->bus)
    {
      self->object_id = g_dbus_connection_register_object (self->bus, INTROSPECT_PATH,
                                                           self->info->interfaces[0], &vtable,
                                                           self, NULL, &error);
      if (!self->object_id)
        g_warning ("Introspect: %s", error->message);
      self->owner_id = g_bus_own_name_on_connection (self->bus, INTROSPECT_BUS, G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                                     NULL, NULL, NULL, NULL);
    }

  g_signal_connect_object (shell_app_system_get_default (), "app-state-changed",
                           G_CALLBACK (on_app_state_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (tracker, "notify::focus-app", G_CALLBACK (on_focus_app_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (tracker, "tracked-windows-changed", G_CALLBACK (on_windows_changed), self, G_CONNECT_SWAPPED);
  sync_running (self);

  g_signal_connect_object (st_settings_get (), "notify::enable-animations",
                           G_CALLBACK (sync_animations), self, G_CONNECT_SWAPPED);
  sync_animations (self);

  g_signal_connect_object (monitors, "monitors-changed", G_CALLBACK (sync_screen_size), self, G_CONNECT_SWAPPED);
  sync_screen_size (self);

  return self;
}
