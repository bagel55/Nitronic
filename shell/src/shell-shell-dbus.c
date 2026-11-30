/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * ShellShellDBus:
 *
 * The shell's own D-Bus API at /org/gnome/Shell (`org.gnome.Shell`, kept
 * under that name for Settings, the media keys daemon and the portal):
 * OSDs, monitor labels, accelerator grabs for other processes, the overview
 * and screen transitions.
 *
 * `Eval` runs code in the shell's script engine and only answers in unsafe
 * mode; the engine side is the #ShellShellDBus::eval handler.
 */

#include "config.h"

#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/util.h>

#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-osd-window-manager.h"
#include "shell-overview.h"
#include "shell-screen-transition.h"
#include "shell-sender-checker.h"
#include "shell-shell-dbus.h"
#include "shell-util.h"
#include "shell-wm.h"

#define SHELL_DBUS_PATH "/org/gnome/Shell"
#define SHELL_DBUS_IFACE "org.gnome.Shell"

static const char * const sender_allowlist[] = {
  "org.gnome.Settings",
  "io.github.bagel55.Nitronic.Daemon.MediaKeys",
  "org.freedesktop.impl.portal.desktop.nitronic",
  NULL,
};

struct _ShellShellDBus
{
  GObject parent_instance;

  GDBusConnection *bus;
  guint object_id;
  ShellSenderChecker *checker;
  ShellMonitorLabeler *monitor_labeler;

  GHashTable *grabbed;   /* action (uint) -> sender */
  GHashTable *grabbers;  /* sender -> watch id */

  gboolean overview_visible;
};

enum
{
  EVAL,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellShellDBus, shell_shell_dbus, G_TYPE_OBJECT)

/* Accelerators grabbed for other processes */

static gboolean
ungrab_accelerator (ShellShellDBus *self,
                    guint           action)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  if (!meta_display_ungrab_accelerator (display, action))
    return FALSE;

  g_hash_table_remove (self->grabbed, GUINT_TO_POINTER (action));
  return TRUE;
}

static void
on_grabber_vanished (GDBusConnection *connection,
                     const char      *name,
                     gpointer         user_data)
{
  ShellShellDBus *self = user_data;
  g_autoptr (GList) actions = g_hash_table_get_keys (self->grabbed);
  GList *l;

  for (l = actions; l; l = l->next)
    {
      if (g_strcmp0 (g_hash_table_lookup (self->grabbed, l->data), name) == 0)
        ungrab_accelerator (self, GPOINTER_TO_UINT (l->data));
    }

  /* removing the entry unwatches the name */
  g_hash_table_remove (self->grabbers, name);
}

static void
unwatch_name (gpointer id)
{
  g_bus_unwatch_name (GPOINTER_TO_UINT (id));
}

static guint
grab_accelerator_for_sender (ShellShellDBus *self,
                             const char     *accelerator,
                             guint           mode_flags,
                             guint           grab_flags,
                             const char     *sender)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  g_autofree char *binding_name = NULL;
  guint action;

  action = meta_display_grab_accelerator (display, accelerator, grab_flags);
  if (action == META_KEYBINDING_ACTION_NONE)
    return META_KEYBINDING_ACTION_NONE;

  binding_name = meta_external_binding_name_for_action (action);
  shell_wm_allow_keybinding (shell_global_get_window_manager (global), binding_name, mode_flags);

  g_hash_table_insert (self->grabbed, GUINT_TO_POINTER (action), g_strdup (sender));

  if (!g_hash_table_contains (self->grabbers, sender))
    {
      guint id = g_bus_watch_name_on_connection (self->bus, sender,
                                                 G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                 NULL, on_grabber_vanished,
                                                 self, NULL);

      g_hash_table_insert (self->grabbers, g_strdup (sender), GUINT_TO_POINTER (id));
    }

  return action;
}

static gboolean
ungrab_accelerator_for_sender (ShellShellDBus *self,
                               guint           action,
                               const char     *sender)
{
  const char *grabbed_by = g_hash_table_lookup (self->grabbed, GUINT_TO_POINTER (action));

  if (g_strcmp0 (sender, grabbed_by) != 0)
    return FALSE;

  return ungrab_accelerator (self, action);
}

static void
emit_accelerator_signal (ShellShellDBus     *self,
                         const char         *signal_name,
                         guint               action,
                         ClutterInputDevice *device,
                         guint               timestamp)
{
  ShellGlobal *global = shell_global_get ();
  const char *destination = g_hash_table_lookup (self->grabbed, GUINT_TO_POINTER (action));
  g_autoptr (GAppLaunchContext) context = NULL;
  g_autofree char *token = NULL;
  const char *device_node;
  GVariantBuilder params;

  if (!destination || !self->object_id)
    return;

  context = shell_global_create_app_launch_context (global, 0, -1);
  token = g_app_launch_context_get_startup_notify_id (context, NULL, NULL);

  g_variant_builder_init (&params, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&params, "{sv}", "timestamp", g_variant_new_uint32 (timestamp));
  g_variant_builder_add (&params, "{sv}", "action-mode",
                         g_variant_new_uint32 (shell_global_get_action_mode (global)));
  g_variant_builder_add (&params, "{sv}", "activation-token", g_variant_new_string (token ? token : ""));

  device_node = device ? clutter_input_device_get_device_node (device) : NULL;
  if (device_node)
    g_variant_builder_add (&params, "{sv}", "device-node", g_variant_new_string (device_node));

  g_dbus_connection_emit_signal (self->bus, destination, SHELL_DBUS_PATH, SHELL_DBUS_IFACE,
                                 signal_name,
                                 g_variant_new ("(ua{sv})", action, &params),
                                 NULL);
}

static void
on_accelerator_activated (MetaDisplay        *display,
                          guint               action,
                          ClutterInputDevice *device,
                          guint               timestamp,
                          ShellShellDBus     *self)
{
  emit_accelerator_signal (self, "AcceleratorActivated", action, device, timestamp);
}

static void
on_accelerator_deactivated (MetaDisplay        *display,
                            guint               action,
                            ClutterInputDevice *device,
                            guint               timestamp,
                            ShellShellDBus     *self)
{
  emit_accelerator_signal (self, "AcceleratorDeactivated", action, device, timestamp);
}

/* Methods */

static void
show_osd (GVariant *params)
{
  ShellOsdWindowManager *osd = shell_osd_window_manager_get_default ();
  const char *connector = NULL, *label = NULL, *icon_name = NULL;
  double level = -1, max_level = -1;
  g_autoptr (GIcon) icon = NULL;
  g_autoptr (GVariant) dict = g_variant_get_child_value (params, 0);

  g_variant_lookup (dict, "connector", "&s", &connector);
  g_variant_lookup (dict, "label", "&s", &label);
  g_variant_lookup (dict, "level", "d", &level);
  g_variant_lookup (dict, "max_level", "d", &max_level);
  g_variant_lookup (dict, "icon", "&s", &icon_name);

  if (icon_name && *icon_name)
    icon = g_icon_new_for_string (icon_name, NULL);

  if (connector)
    {
      MetaBackend *backend = shell_global_get_backend (shell_global_get ());
      MetaMonitorManager *manager = meta_backend_get_monitor_manager (backend);
      int monitor = meta_monitor_manager_get_monitor_for_connector (manager, connector);

      shell_osd_window_manager_show_one (osd, monitor, icon, label, level, max_level);
    }
  else
    {
      shell_osd_window_manager_show_all (osd, icon, label, level, max_level);
    }
}

static void
handle_checked_method (ShellShellDBus        *self,
                       GDBusMethodInvocation *invocation)
{
  const char *method = g_dbus_method_invocation_get_method_name (invocation);
  const char *sender = g_dbus_method_invocation_get_sender (invocation);
  GVariant *params = g_dbus_method_invocation_get_parameters (invocation);
  ShellOverview *overview = shell_overview_get_default ();

  if (g_str_equal (method, "FocusSearch"))
    {
      shell_overview_focus_search (overview);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method, "ShowOSD"))
    {
      show_osd (params);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method, "FocusApp"))
    {
      const char *id;

      g_variant_get (params, "(&s)", &id);
      if (!shell_app_system_lookup_app (shell_app_system_get_default (), id))
        {
          g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                                 G_DBUS_ERROR_FILE_NOT_FOUND,
                                                 "No app with ID %s", id);
          return;
        }
      shell_overview_select_app (overview, id);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method, "ShowApplications"))
    {
      shell_overview_show_state (overview, SHELL_CONTROLS_STATE_APP_GRID);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method, "GrabAccelerator"))
    {
      const char *accel;
      guint mode_flags, grab_flags, action;

      g_variant_get (params, "(&suu)", &accel, &mode_flags, &grab_flags);
      action = grab_accelerator_for_sender (self, accel, mode_flags, grab_flags, sender);
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(u)", action));
    }
  else if (g_str_equal (method, "GrabAccelerators"))
    {
      g_autoptr (GVariantIter) iter = NULL;
      GVariantBuilder actions;
      const char *accel;
      guint mode_flags, grab_flags;

      g_variant_get (params, "(a(suu))", &iter);
      g_variant_builder_init (&actions, G_VARIANT_TYPE ("au"));
      while (g_variant_iter_next (iter, "(&suu)", &accel, &mode_flags, &grab_flags))
        g_variant_builder_add (&actions, "u",
                               grab_accelerator_for_sender (self, accel, mode_flags,
                                                            grab_flags, sender));
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(au)", &actions));
    }
  else if (g_str_equal (method, "UngrabAccelerator"))
    {
      guint action;

      g_variant_get (params, "(u)", &action);
      g_dbus_method_invocation_return_value (invocation,
                                             g_variant_new ("(b)",
                                                            ungrab_accelerator_for_sender (self, action, sender)));
    }
  else if (g_str_equal (method, "UngrabAccelerators"))
    {
      g_autoptr (GVariantIter) iter = NULL;
      gboolean success = TRUE;
      guint action;

      g_variant_get (params, "(au)", &iter);
      while (g_variant_iter_next (iter, "u", &action))
        success &= ungrab_accelerator_for_sender (self, action, sender);
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(b)", success));
    }
  else if (g_str_equal (method, "ScreenTransition"))
    {
      shell_screen_transition_run (shell_screen_transition_get_default ());
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method, "ShowMonitorLabels"))
    {
      g_autoptr (GVariant) labels = g_variant_get_child_value (params, 0);

      shell_monitor_labeler_show (self->monitor_labeler, sender, labels);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method, "HideMonitorLabels"))
    {
      shell_monitor_labeler_hide (self->monitor_labeler, sender);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_UNKNOWN_METHOD,
                                             "Unknown method %s", method);
    }
}

typedef struct
{
  ShellShellDBus *self;
  GDBusMethodInvocation *invocation;
} CheckData;

static void
on_sender_checked (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  CheckData *data = user_data;
  g_autoptr (GError) error = NULL;

  if (!shell_sender_checker_check_finish (SHELL_SENDER_CHECKER (source), result, &error))
    g_dbus_method_invocation_return_gerror (data->invocation, error);
  else
    handle_checked_method (data->self, data->invocation);

  g_object_unref (data->self);
  g_free (data);
}

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  ShellShellDBus *self = user_data;
  CheckData *data;

  if (g_str_equal (method_name, "Eval"))
    {
      MetaContext *context = shell_global_get_context (shell_global_get ());
      gboolean handled = FALSE, unsafe_mode = FALSE;
      const char *code;

      g_object_get (context, "unsafe-mode", &unsafe_mode, NULL);
      if (!unsafe_mode)
        {
          g_dbus_method_invocation_return_value (invocation, g_variant_new ("(bs)", FALSE, ""));
          return;
        }

      g_variant_get (parameters, "(&s)", &code);
      g_signal_emit (self, signals[EVAL], 0, code, invocation, &handled);
      if (!handled)
        g_dbus_method_invocation_return_value (invocation, g_variant_new ("(bs)", FALSE, ""));
      return;
    }

  data = g_new0 (CheckData, 1);
  data->self = g_object_ref (self);
  data->invocation = invocation;
  shell_sender_checker_check (self->checker, invocation, on_sender_checked, data);
}

static GVariant *
handle_get_property (GDBusConnection  *connection,
                     const char       *sender,
                     const char       *object_path,
                     const char       *interface_name,
                     const char       *property_name,
                     GError          **error,
                     gpointer          user_data)
{
  ShellShellDBus *self = user_data;

  if (g_str_equal (property_name, "Mode"))
    return g_variant_new_string (shell_global_get_session_mode (shell_global_get ()));
  if (g_str_equal (property_name, "OverviewActive"))
    return g_variant_new_boolean (self->overview_visible);
  if (g_str_equal (property_name, "ShellVersion"))
    return g_variant_new_string (PACKAGE_VERSION);

  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
               "Unknown property %s", property_name);
  return NULL;
}

static gboolean
handle_set_property (GDBusConnection  *connection,
                     const char       *sender,
                     const char       *object_path,
                     const char       *interface_name,
                     const char       *property_name,
                     GVariant         *value,
                     GError          **error,
                     gpointer          user_data)
{
  ShellOverview *overview = shell_overview_get_default ();

  if (!g_str_equal (property_name, "OverviewActive"))
    {
      g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_PROPERTY_READ_ONLY,
                   "Property %s is read-only", property_name);
      return FALSE;
    }

  if (g_variant_get_boolean (value))
    shell_overview_show (overview);
  else
    shell_overview_hide (overview);
  return TRUE;
}

static const GDBusInterfaceVTable vtable = {
  handle_method_call,
  handle_get_property,
  handle_set_property,
};

static void
check_overview_visible_changed (ShellShellDBus *self)
{
  gboolean visible = shell_overview_get_visible (shell_overview_get_default ());
  GVariantBuilder changed;

  if (visible == self->overview_visible)
    return;
  self->overview_visible = visible;

  if (!self->object_id)
    return;

  g_variant_builder_init (&changed, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&changed, "{sv}", "OverviewActive", g_variant_new_boolean (visible));
  g_dbus_connection_emit_signal (self->bus, NULL, SHELL_DBUS_PATH,
                                 "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                 g_variant_new ("(sa{sv}as)", SHELL_DBUS_IFACE, &changed, NULL),
                                 NULL);
}

static void
shell_shell_dbus_dispose (GObject *object)
{
  ShellShellDBus *self = SHELL_SHELL_DBUS (object);

  if (self->object_id)
    g_dbus_connection_unregister_object (self->bus, self->object_id);
  self->object_id = 0;

  g_clear_pointer (&self->grabbers, g_hash_table_unref);
  g_clear_pointer (&self->grabbed, g_hash_table_unref);
  g_clear_object (&self->checker);
  g_clear_object (&self->monitor_labeler);
  g_clear_object (&self->bus);

  G_OBJECT_CLASS (shell_shell_dbus_parent_class)->dispose (object);
}

static void
shell_shell_dbus_class_init (ShellShellDBusClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_shell_dbus_dispose;

  /**
   * ShellShellDBus::eval:
   * @self: the service
   * @code: the code to run
   * @invocation: the call, which the handler must answer with `(bs)`
   *
   * Emitted for `Eval` in unsafe mode.
   *
   * Returns: %TRUE if the handler took the call
   */
  signals[EVAL] =
    g_signal_new ("eval", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, g_signal_accumulator_true_handled, NULL, NULL,
                  G_TYPE_BOOLEAN, 2, G_TYPE_STRING, G_TYPE_DBUS_METHOD_INVOCATION);
}

static void
shell_shell_dbus_init (ShellShellDBus *self)
{
  self->grabbed = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL, g_free);
  self->grabbers = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, unwatch_name);
}

/**
 * shell_shell_dbus_new:
 * @monitor_labeler: shows the labels Settings asks for
 *
 * Exports the shell's D-Bus API on the session bus.
 *
 * Returns: (transfer full): the service
 */
ShellShellDBus *
shell_shell_dbus_new (ShellMonitorLabeler *monitor_labeler)
{
  ShellGlobal *global = shell_global_get ();
  ShellOverview *overview = shell_overview_get_default ();
  g_autoptr (GError) error = NULL;
  ShellShellDBus *self;
  GDBusInterfaceInfo *info;

  self = g_object_new (SHELL_TYPE_SHELL_DBUS, NULL);
  self->monitor_labeler = g_object_ref (monitor_labeler);
  self->checker = shell_sender_checker_new (sender_allowlist);

  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  info = shell_util_lookup_dbus_interface (SHELL_DBUS_IFACE);
  if (self->bus && info)
    {
      self->object_id = g_dbus_connection_register_object (self->bus, SHELL_DBUS_PATH, info,
                                                           &vtable, self, NULL, &error);
    }
  if (!self->object_id)
    g_warning ("Failed to export %s: %s", SHELL_DBUS_IFACE,
               error ? error->message : "interface not found");

  g_signal_connect_object (shell_global_get_display (global), "accelerator-activated",
                           G_CALLBACK (on_accelerator_activated), self, 0);
  g_signal_connect_object (shell_global_get_display (global), "accelerator-deactivated",
                           G_CALLBACK (on_accelerator_deactivated), self, 0);

  g_signal_connect_object (overview, "showing",
                           G_CALLBACK (check_overview_visible_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "hidden",
                           G_CALLBACK (check_overview_visible_changed), self, G_CONNECT_SWAPPED);

  return self;
}
