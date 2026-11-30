/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Location services: the Geoclue agent that decides which apps may see the
 * location (asking the user once per app and remembering the answer in the
 * permission store), and the top bar indicator shown while it's in use.
 */

#include "config.h"

#include <gio/gdesktopappinfo.h>
#include <glib/gi18n-lib.h>

#include "shell-app-system.h"
#include "shell-location.h"
#include "shell-permission-dialogs.h"

#define LOCATION_SCHEMA "org.gnome.system.location"
#define KEY_ENABLED "enabled"
#define KEY_MAX_ACCURACY_LEVEL "max-accuracy-level"

#define GEOCLUE_BUS_NAME "org.freedesktop.GeoClue2"
#define GEOCLUE_MANAGER_PATH "/org/freedesktop/GeoClue2/Manager"
#define GEOCLUE_MANAGER_IFACE "org.freedesktop.GeoClue2.Manager"
#define AGENT_PATH "/org/freedesktop/GeoClue2/Agent"
#define AGENT_IFACE "org.freedesktop.GeoClue2.Agent"
/* Geoclue only accepts agents it knows by this id */
#define AGENT_ID "gnome-shell"

#define PERMISSION_STORE_BUS_NAME "org.freedesktop.impl.portal.PermissionStore"
#define PERMISSION_STORE_PATH "/org/freedesktop/impl/portal/PermissionStore"
#define PERMISSION_STORE_IFACE "org.freedesktop.impl.portal.PermissionStore"
#define APP_PERMISSIONS_TABLE "location"
#define APP_PERMISSIONS_ID "location"

typedef enum
{
  ACCURACY_NONE = 0,
  ACCURACY_COUNTRY = 1,
  ACCURACY_CITY = 4,
  ACCURACY_NEIGHBORHOOD = 5,
  ACCURACY_STREET = 6,
  ACCURACY_EXACT = 8,
} AccuracyLevel;

static const struct
{
  const char *name;
  AccuracyLevel level;
} accuracy_levels[] = {
  { "NONE", ACCURACY_NONE },
  { "COUNTRY", ACCURACY_COUNTRY },
  { "CITY", ACCURACY_CITY },
  { "NEIGHBORHOOD", ACCURACY_NEIGHBORHOOD },
  { "STREET", ACCURACY_STREET },
  { "EXACT", ACCURACY_EXACT },
};

static guint
accuracy_level_from_string (const char *str)
{
  for (guint i = 0; str && i < G_N_ELEMENTS (accuracy_levels); i++)
    {
      if (g_ascii_strcasecmp (accuracy_levels[i].name, str) == 0)
        return accuracy_levels[i].level;
    }

  return ACCURACY_NONE;
}

static const char *
accuracy_level_to_string (guint level)
{
  for (guint i = 0; i < G_N_ELEMENTS (accuracy_levels); i++)
    {
      if (accuracy_levels[i].level == level)
        return accuracy_levels[i].name;
    }

  return "NONE";
}

static const char agent_xml[] =
  "<node>"
  "  <interface name='org.freedesktop.GeoClue2.Agent'>"
  "    <property name='MaxAccuracyLevel' type='u' access='read'/>"
  "    <method name='AuthorizeApp'>"
  "      <arg name='desktop_id' type='s' direction='in'/>"
  "      <arg name='req_accuracy_level' type='u' direction='in'/>"
  "      <arg name='authorized' type='b' direction='out'/>"
  "      <arg name='allowed_accuracy_level' type='u' direction='out'/>"
  "    </method>"
  "  </interface>"
  "</node>";

struct _ShellGeoclueAgent
{
  GObject parent_instance;

  GSettings *settings;
  GDBusConnection *system_bus;
  GDBusNodeInfo *info;
  guint registration_id;
  guint watch_id;
  GDBusProxy *manager;
  gboolean connecting;
  gboolean agent_added;
  GDBusProxy *perm_store;
  GCancellable *cancellable;
};

enum
{
  PROP_0,
  PROP_ENABLED,
  PROP_IN_USE,
  PROP_MAX_ACCURACY_LEVEL,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

G_DEFINE_FINAL_TYPE (ShellGeoclueAgent, shell_geoclue_agent, G_TYPE_OBJECT)

gboolean
shell_geoclue_agent_get_enabled (ShellGeoclueAgent *self)
{
  return g_settings_get_boolean (self->settings, KEY_ENABLED);
}

void
shell_geoclue_agent_set_enabled (ShellGeoclueAgent *self,
                                 gboolean           enabled)
{
  g_settings_set_boolean (self->settings, KEY_ENABLED, enabled);
}

gboolean
shell_geoclue_agent_get_in_use (ShellGeoclueAgent *self)
{
  g_autoptr (GVariant) value = NULL;

  if (!self->manager)
    return FALSE;

  value = g_dbus_proxy_get_cached_property (self->manager, "InUse");
  return value && g_variant_is_of_type (value, G_VARIANT_TYPE_BOOLEAN) &&
         g_variant_get_boolean (value);
}

guint
shell_geoclue_agent_get_max_accuracy_level (ShellGeoclueAgent *self)
{
  g_autofree char *level = NULL;

  if (!shell_geoclue_agent_get_enabled (self))
    return ACCURACY_NONE;

  level = g_settings_get_string (self->settings, KEY_MAX_ACCURACY_LEVEL);
  return accuracy_level_from_string (level);
}

static void
notify_max_accuracy_level (ShellGeoclueAgent *self)
{
  GVariantBuilder changed;

  if (!self->registration_id)
    return;

  g_variant_builder_init (&changed, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&changed, "{sv}", "MaxAccuracyLevel",
                         g_variant_new_uint32 (shell_geoclue_agent_get_max_accuracy_level (self)));
  g_dbus_connection_emit_signal (self->system_bus, NULL, AGENT_PATH,
                                 "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                 g_variant_new ("(sa{sv}as)", AGENT_IFACE, &changed, NULL),
                                 NULL);
}

/* Geoclue */

static void
on_manager_properties_changed (GDBusProxy        *proxy,
                               GVariant          *changed,
                               GStrv              invalidated,
                               ShellGeoclueAgent *self)
{
  g_autoptr (GVariant) in_use = g_variant_lookup_value (changed, "InUse", NULL);

  if (in_use)
    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_IN_USE]);
}

static void
on_agent_added (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;
  ShellGeoclueAgent *self;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!ret)
    {
      g_message ("%s", error->message);
      return;
    }

  self = user_data;
  self->connecting = FALSE;
  self->agent_added = TRUE;
  notify_max_accuracy_level (self);
}

static void
add_agent (ShellGeoclueAgent *self)
{
  g_dbus_proxy_call (self->manager, "AddAgent", g_variant_new ("(s)", AGENT_ID),
                     G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable, on_agent_added, self);
}

static void
on_manager_proxy (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_finish (result, &error);
  ShellGeoclueAgent *self;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = user_data;
  if (!proxy)
    {
      g_message ("%s", error->message);
      self->connecting = FALSE;
      return;
    }

  self->manager = proxy;
  g_signal_connect_object (proxy, "g-properties-changed",
                           G_CALLBACK (on_manager_properties_changed), self, 0);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_IN_USE]);

  add_agent (self);
}

static gboolean
connect_to_geoclue (ShellGeoclueAgent *self)
{
  if (self->manager || self->connecting || !self->system_bus)
    return FALSE;

  self->connecting = TRUE;
  g_dbus_proxy_new (self->system_bus, G_DBUS_PROXY_FLAGS_NONE, NULL,
                    GEOCLUE_BUS_NAME, GEOCLUE_MANAGER_PATH, GEOCLUE_MANAGER_IFACE,
                    self->cancellable, on_manager_proxy, self);
  return TRUE;
}

static void
on_geoclue_appeared (GDBusConnection *connection,
                     const char      *name,
                     const char      *owner,
                     gpointer         user_data)
{
  ShellGeoclueAgent *self = user_data;

  /* A proxy made before Geoclue was running couldn't register us */
  if (self->manager && !self->agent_added)
    add_agent (self);
  else
    connect_to_geoclue (self);
}

static void
on_geoclue_vanished (GDBusConnection *connection,
                     const char      *name,
                     gpointer         user_data)
{
  ShellGeoclueAgent *self = user_data;

  if (!self->manager)
    return;

  g_signal_handlers_disconnect_by_data (self->manager, self);
  g_clear_object (&self->manager);
  self->agent_added = FALSE;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_IN_USE]);
}

static void
max_accuracy_level_changed (ShellGeoclueAgent *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_MAX_ACCURACY_LEVEL]);

  /* Geoclue must be up with us registered as its agent before it hears
   * about the change */
  if (!connect_to_geoclue (self))
    notify_max_accuracy_level (self);
}

static void
on_enabled_changed (ShellGeoclueAgent *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ENABLED]);
  max_accuracy_level_changed (self);
}

/* Authorizing an app */

typedef struct
{
  ShellGeoclueAgent *self;
  GDBusMethodInvocation *invocation;
  char *desktop_id;
  guint req_level;
  guint max_level;
  guint level;
  GDBusProxy *perm_store;
  ShellApp *app;
  GVariant *permissions; /* a{sas}: desktop id -> level, date */
} Authorizer;

static void
authorizer_free (Authorizer *auth)
{
  g_object_unref (auth->self);
  g_clear_object (&auth->invocation);
  g_free (auth->desktop_id);
  g_clear_object (&auth->perm_store);
  g_clear_object (&auth->app);
  g_clear_pointer (&auth->permissions, g_variant_unref);
  g_free (auth);
}

static void
on_permissions_saved (GObject      *source,
                      GAsyncResult *result,
                      gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (!ret)
    g_message ("%s", error->message);
}

static void
authorizer_complete (Authorizer *auth)
{
  if (auth->level != ACCURACY_NONE)
    auth->level = MIN (auth->level, auth->max_level);

  if (auth->perm_store)
    {
      g_autofree char *date = g_strdup_printf ("%" G_GINT64_FORMAT, g_get_real_time () / G_USEC_PER_SEC);
      const char *entry[] = { accuracy_level_to_string (auth->level), date, NULL };
      GVariantBuilder permissions;

      g_variant_builder_init (&permissions, G_VARIANT_TYPE ("a{sas}"));
      if (auth->permissions)
        {
          GVariantIter iter;
          const char *id;
          GVariant *levels;

          g_variant_iter_init (&iter, auth->permissions);
          while (g_variant_iter_next (&iter, "{&s@as}", &id, &levels))
            {
              if (g_strcmp0 (id, auth->desktop_id) != 0)
                g_variant_builder_add (&permissions, "{s@as}", id, levels);
              g_variant_unref (levels);
            }
        }
      g_variant_builder_add (&permissions, "{s^as}", auth->desktop_id, entry);

      g_dbus_proxy_call (auth->perm_store, "Set",
                         g_variant_new ("(sbsa{sas}v)", APP_PERMISSIONS_TABLE, TRUE,
                                        APP_PERMISSIONS_ID, &permissions,
                                        g_variant_new_array (G_VARIANT_TYPE_VARIANT, NULL, 0)),
                         G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_permissions_saved, NULL);
    }

  g_dbus_method_invocation_return_value (g_steal_pointer (&auth->invocation),
                                         g_variant_new ("(bu)", auth->level != ACCURACY_NONE,
                                                        auth->level));
  authorizer_free (auth);
}

static void
on_dialog_response (ShellGeolocationDialog *dialog,
                    guint                   level,
                    Authorizer             *auth)
{
  g_signal_handlers_disconnect_by_data (dialog, auth);
  auth->level = level;
  authorizer_complete (auth);
}

static void
ask_user (Authorizer *auth)
{
  GDesktopAppInfo *info = shell_app_get_app_info (auth->app);
  g_autofree char *reason = info ? g_desktop_app_info_get_locale_string (info, "X-Geoclue-Reason") : NULL;
  ShellGeolocationDialog *dialog;

  dialog = shell_geolocation_dialog_new (shell_app_get_name (auth->app), reason, auth->req_level);
  g_signal_connect (dialog, "response", G_CALLBACK (on_dialog_response), auth);
  shell_modal_dialog_open (SHELL_MODAL_DIALOG (dialog));
}

static void
on_permissions_looked_up (GObject      *source,
                          GAsyncResult *result,
                          gpointer      user_data)
{
  Authorizer *auth = user_data;
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GVariant) permission = NULL;
  g_autoptr (GError) error = NULL;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (!ret && error->domain == G_DBUS_ERROR)
    {
      /* Likely no permission store; just authorize the app */
      auth->level = auth->req_level;
      g_clear_object (&auth->perm_store);
      authorizer_complete (auth);
      return;
    }

  if (ret)
    {
      auth->permissions = g_variant_get_child_value (ret, 0);
    }
  else
    {
      /* The store errors on an unknown id, as on the first run: ask the
       * user, and the id gets added if they say yes */
      g_message ("%s", error->message);
    }

  if (auth->permissions)
    permission = g_variant_lookup_value (auth->permissions, auth->desktop_id,
                                         G_VARIANT_TYPE_STRING_ARRAY);
  if (!permission)
    {
      ask_user (auth);
      return;
    }

  {
    g_autofree const char **levels = g_variant_get_strv (permission, NULL);

    auth->level = accuracy_level_from_string (levels[0] ? levels[0] : "NONE");
  }
  authorizer_complete (auth);
}

static void
authorize_app (ShellGeoclueAgent     *self,
               GDBusMethodInvocation *invocation,
               const char            *desktop_id,
               guint                  req_level)
{
  Authorizer *auth = g_new0 (Authorizer, 1);
  g_autofree char *app_id = g_strconcat (desktop_id, ".desktop", NULL);

  auth->self = g_object_ref (self);
  auth->invocation = g_object_ref (invocation);
  auth->desktop_id = g_strdup (desktop_id);
  auth->req_level = req_level;
  auth->max_level = shell_geoclue_agent_get_max_accuracy_level (self);
  auth->level = ACCURACY_NONE;
  auth->perm_store = self->perm_store ? g_object_ref (self->perm_store) : NULL;

  auth->app = shell_app_system_lookup_app (shell_app_system_get_default (), app_id);
  if (auth->app)
    g_object_ref (auth->app);

  if (!auth->app || !auth->perm_store)
    {
      authorizer_complete (auth);
      return;
    }

  g_dbus_proxy_call (auth->perm_store, "Lookup",
                     g_variant_new ("(ss)", APP_PERMISSIONS_TABLE, APP_PERMISSIONS_ID),
                     G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_permissions_looked_up, auth);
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
  const char *desktop_id;
  guint req_level;

  if (g_strcmp0 (method_name, "AuthorizeApp") != 0)
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
                                             "Unknown method %s", method_name);
      return;
    }

  g_variant_get (parameters, "(&su)", &desktop_id, &req_level);
  authorize_app (user_data, invocation, desktop_id, req_level);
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
  if (g_strcmp0 (property_name, "MaxAccuracyLevel") == 0)
    return g_variant_new_uint32 (shell_geoclue_agent_get_max_accuracy_level (user_data));

  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
               "Unknown property %s", property_name);
  return NULL;
}

static const GDBusInterfaceVTable vtable = {
  .method_call = handle_method_call,
  .get_property = handle_get_property,
};

static void
on_perm_store_proxy (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!proxy)
    {
      g_message ("%s", error->message);
      return;
    }

  SHELL_GEOCLUE_AGENT (user_data)->perm_store = proxy;
}

/* GObject */

static void
shell_geoclue_agent_dispose (GObject *object)
{
  ShellGeoclueAgent *self = SHELL_GEOCLUE_AGENT (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_handle_id (&self->watch_id, g_bus_unwatch_name);
  if (self->registration_id)
    g_dbus_connection_unregister_object (self->system_bus, self->registration_id);
  self->registration_id = 0;
  g_clear_object (&self->manager);
  g_clear_object (&self->perm_store);
  g_clear_object (&self->system_bus);
  g_clear_pointer (&self->info, g_dbus_node_info_unref);
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_geoclue_agent_parent_class)->dispose (object);
}

static void
shell_geoclue_agent_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case PROP_ENABLED:
      shell_geoclue_agent_set_enabled (SHELL_GEOCLUE_AGENT (object), g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_geoclue_agent_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ShellGeoclueAgent *self = SHELL_GEOCLUE_AGENT (object);

  switch (prop_id)
    {
    case PROP_ENABLED:
      g_value_set_boolean (value, shell_geoclue_agent_get_enabled (self));
      break;
    case PROP_IN_USE:
      g_value_set_boolean (value, shell_geoclue_agent_get_in_use (self));
      break;
    case PROP_MAX_ACCURACY_LEVEL:
      g_value_set_int (value, shell_geoclue_agent_get_max_accuracy_level (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_geoclue_agent_class_init (ShellGeoclueAgentClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_geoclue_agent_dispose;
  object_class->set_property = shell_geoclue_agent_set_property;
  object_class->get_property = shell_geoclue_agent_get_property;

  props[PROP_ENABLED] =
    g_param_spec_boolean ("enabled", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_IN_USE] =
    g_param_spec_boolean ("in-use", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_MAX_ACCURACY_LEVEL] =
    g_param_spec_int ("max-accuracy-level", NULL, NULL, 0, 8, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_geoclue_agent_init (ShellGeoclueAgent *self)
{
}

static ShellGeoclueAgent *
geoclue_agent_new (void)
{
  ShellGeoclueAgent *self = g_object_new (SHELL_TYPE_GEOCLUE_AGENT, NULL);
  g_autoptr (GError) error = NULL;

  self->cancellable = g_cancellable_new ();
  self->settings = g_settings_new (LOCATION_SCHEMA);
  g_signal_connect_object (self->settings, "changed::" KEY_ENABLED,
                           G_CALLBACK (on_enabled_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->settings, "changed::" KEY_MAX_ACCURACY_LEVEL,
                           G_CALLBACK (max_accuracy_level_changed), self, G_CONNECT_SWAPPED);

  self->info = g_dbus_node_info_new_for_xml (agent_xml, NULL);
  self->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  if (self->system_bus)
    {
      self->registration_id =
        g_dbus_connection_register_object (self->system_bus, AGENT_PATH, self->info->interfaces[0],
                                           &vtable, self, NULL, &error);
      if (!self->registration_id)
        g_warning ("Geoclue agent: %s", error->message);

      self->watch_id = g_bus_watch_name_on_connection (self->system_bus, GEOCLUE_BUS_NAME,
                                                       G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                       on_geoclue_appeared, on_geoclue_vanished,
                                                       self, NULL);
    }
  else
    {
      g_warning ("Geoclue agent: no system bus: %s", error->message);
    }

  max_accuracy_level_changed (self);
  connect_to_geoclue (self);

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            PERMISSION_STORE_BUS_NAME, PERMISSION_STORE_PATH,
                            PERMISSION_STORE_IFACE, self->cancellable,
                            on_perm_store_proxy, self);

  return self;
}

/**
 * shell_geoclue_agent_get_default:
 *
 * Returns: (transfer none): the Geoclue agent, registered on first use
 */
ShellGeoclueAgent *
shell_geoclue_agent_get_default (void)
{
  static ShellGeoclueAgent *agent = NULL;

  if (!agent)
    agent = geoclue_agent_new ();

  return agent;
}

/* Indicator */

struct _ShellLocationIndicator
{
  ShellSystemIndicator parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellLocationIndicator, shell_location_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
shell_location_indicator_class_init (ShellLocationIndicatorClass *klass)
{
}

static void
shell_location_indicator_init (ShellLocationIndicator *self)
{
  StIcon *icon = shell_system_indicator_add_indicator (SHELL_SYSTEM_INDICATOR (self));

  st_icon_set_icon_name (icon, "location-services-active-symbolic");
  g_object_bind_property (shell_geoclue_agent_get_default (), "in-use",
                          icon, "visible", G_BINDING_SYNC_CREATE);
}

ShellLocationIndicator *
shell_location_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_LOCATION_INDICATOR, NULL);
}
