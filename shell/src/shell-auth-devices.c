/*
 * The devices and services the login and unlock screens listen to:
 * pre-authenticated credentials (oVirt, VMware), smartcards, fingerprint
 * readers, FIDO2 keys and network realms. Replaces js/gdm/oVirt.js,
 * vmware.js, credentialManager.js, smartcardManager.js,
 * fingerprintManager.js, fido2TokenManager.js and realmd.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <gudev/gudev.h>

#include "shell-auth-devices.h"
#include "shell-util.h"

/* Credential managers */

struct _ShellCredentialManager
{
  GObject parent_instance;
  char *service;
  char *token;
  GDBusProxy *proxy;
};

G_DEFINE_FINAL_TYPE (ShellCredentialManager, shell_credential_manager, G_TYPE_OBJECT)

enum { USER_AUTHENTICATED, N_CREDENTIAL_SIGNALS };
static guint credential_signals[N_CREDENTIAL_SIGNALS];

static void
shell_credential_manager_finalize (GObject *object)
{
  ShellCredentialManager *self = SHELL_CREDENTIAL_MANAGER (object);

  g_clear_object (&self->proxy);
  g_free (self->service);
  g_free (self->token);

  G_OBJECT_CLASS (shell_credential_manager_parent_class)->finalize (object);
}

static void
shell_credential_manager_class_init (ShellCredentialManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_credential_manager_finalize;

  credential_signals[USER_AUTHENTICATED] =
    g_signal_new ("user-authenticated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
shell_credential_manager_init (ShellCredentialManager *self)
{
}

static void
on_credentials_signal (GDBusProxy             *proxy,
                       const char             *sender,
                       const char             *signal_name,
                       GVariant               *parameters,
                       ShellCredentialManager *self)
{
  const char *token;

  if (!g_str_equal (signal_name, "UserAuthenticated"))
    return;

  g_variant_get (parameters, "(&s)", &token);
  shell_credential_manager_set_token (self, token);
}

static ShellCredentialManager *
credential_manager_new (const char *service,
                        GBusType    bus,
                        const char *name,
                        const char *path,
                        const char *iface)
{
  g_autofree char *xml =
    g_strdup_printf ("<node><interface name='%s'>"
                     "<signal name='UserAuthenticated'><arg type='s' name='token'/></signal>"
                     "</interface></node>", iface);
  g_autoptr (GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (xml, NULL);
  ShellCredentialManager *self = g_object_new (SHELL_TYPE_CREDENTIAL_MANAGER, NULL);
  g_autoptr (GError) error = NULL;

  self->service = g_strdup (service);
  self->proxy = g_dbus_proxy_new_for_bus_sync (bus, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
                                               node->interfaces[0], name, path, iface,
                                               NULL, &error);
  if (self->proxy)
    g_signal_connect (self->proxy, "g-signal", G_CALLBACK (on_credentials_signal), self);
  else
    g_debug ("No %s credentials: %s", service, error->message);

  return self;
}

/**
 * shell_credential_manager_get_ovirt:
 *
 * Returns: (transfer none): the oVirt guest agent's credentials
 */
ShellCredentialManager *
shell_credential_manager_get_ovirt (void)
{
  static ShellCredentialManager *instance;

  if (!instance)
    instance = credential_manager_new (SHELL_OVIRT_SERVICE_NAME, G_BUS_TYPE_SYSTEM,
                                       "org.ovirt.vdsm.Credentials",
                                       "/org/ovirt/vdsm/Credentials",
                                       "org.ovirt.vdsm.Credentials");
  return instance;
}

/**
 * shell_credential_manager_get_vmware:
 *
 * Returns: (transfer none): the VMware view agent's credentials
 */
ShellCredentialManager *
shell_credential_manager_get_vmware (void)
{
  static ShellCredentialManager *instance;

  if (!instance)
    instance = credential_manager_new (SHELL_VMWARE_SERVICE_NAME, G_BUS_TYPE_SESSION,
                                       "org.vmware.viewagent.Credentials",
                                       "/org/vmware/viewagent/Credentials",
                                       "org.vmware.viewagent.Credentials");
  return instance;
}

const char *
shell_credential_manager_get_service (ShellCredentialManager *self)
{
  return self->service;
}

const char *
shell_credential_manager_get_token (ShellCredentialManager *self)
{
  return self->token;
}

void
shell_credential_manager_set_token (ShellCredentialManager *self,
                                    const char             *token)
{
  g_free (self->token);
  self->token = g_strdup (token);
  if (self->token && *self->token)
    g_signal_emit (self, credential_signals[USER_AUTHENTICATED], 0, self->token);
}

/* Smartcards */

#define SMARTCARD_NAME "io.github.bagel55.Nitronic.Daemon.Smartcard"
#define SMARTCARD_PATH "/io/github/bagel55/Nitronic/Daemon/Smartcard"
#define TOKEN_IFACE SMARTCARD_NAME ".Token"

static const char token_xml[] =
  "<node><interface name='" TOKEN_IFACE "'>"
  "<property name='Name' type='s' access='read'/>"
  "<property name='Driver' type='o' access='read'/>"
  "<property name='IsInserted' type='b' access='read'/>"
  "<property name='UsedToLogin' type='b' access='read'/>"
  "</interface></node>";

struct _ShellSmartcardManager
{
  GObject parent_instance;
  GDBusObjectManager *object_manager;
  GDBusNodeInfo *token_info;
  GHashTable *inserted;     /* object path -> token */
  GDBusProxy *login_token;
  GPtrArray *tokens;
};

G_DEFINE_FINAL_TYPE (ShellSmartcardManager, shell_smartcard_manager, G_TYPE_OBJECT)

enum { SMARTCARD_INSERTED, SMARTCARD_REMOVED, N_SMARTCARD_SIGNALS };
static guint smartcard_signals[N_SMARTCARD_SIGNALS];

static gboolean
token_bool (GDBusProxy *token, const char *name)
{
  g_autoptr (GVariant) v = g_dbus_proxy_get_cached_property (token, name);

  return v && g_variant_get_boolean (v);
}

gboolean
shell_smartcard_token_get_used_to_login (GDBusProxy *token)
{
  return token_bool (token, "UsedToLogin");
}

static void
update_token (ShellSmartcardManager *self,
              GDBusProxy            *token)
{
  const char *path = g_dbus_proxy_get_object_path (token);

  g_hash_table_remove (self->inserted, path);
  if (token_bool (token, "IsInserted"))
    g_hash_table_insert (self->inserted, g_strdup (path), token);

  if (token_bool (token, "UsedToLogin"))
    g_set_object (&self->login_token, token);
}

static void
on_token_properties_changed (GDBusProxy            *token,
                             GVariant              *changed,
                             GStrv                  invalidated,
                             ShellSmartcardManager *self)
{
  g_autoptr (GVariant) inserted = g_variant_lookup_value (changed, "IsInserted", NULL);

  if (!inserted)
    return;

  update_token (self, token);
  g_signal_emit (self, smartcard_signals[token_bool (token, "IsInserted")
                                           ? SMARTCARD_INSERTED : SMARTCARD_REMOVED],
                 0, token);
}

static void
add_token (ShellSmartcardManager *self,
           GDBusProxy            *token)
{
  /* An alias mirroring the real token; skip it to avoid duplicate events */
  if (g_str_has_suffix (g_dbus_proxy_get_object_path (token), "/login_token"))
    return;
  if (g_ptr_array_find (self->tokens, token, NULL))
    return;

  g_dbus_proxy_set_interface_info (token, self->token_info->interfaces[0]);
  g_ptr_array_add (self->tokens, g_object_ref (token));
  update_token (self, token);
  g_signal_connect_object (token, "g-properties-changed",
                           G_CALLBACK (on_token_properties_changed), self, 0);

  if (token_bool (token, "IsInserted"))
    g_signal_emit (self, smartcard_signals[SMARTCARD_INSERTED], 0, token);
}

static void
remove_token (ShellSmartcardManager *self,
              GDBusProxy            *token)
{
  const char *path = g_dbus_proxy_get_object_path (token);

  if (g_hash_table_lookup (self->inserted, path) == token)
    {
      g_hash_table_remove (self->inserted, path);
      g_signal_emit (self, smartcard_signals[SMARTCARD_REMOVED], 0, token);
    }

  if (self->login_token == token)
    g_clear_object (&self->login_token);

  g_signal_handlers_disconnect_by_data (token, self);
  g_ptr_array_remove (self->tokens, token);
}

static void
on_interface_added (GDBusObjectManager    *manager,
                    GDBusObject           *object,
                    GDBusInterface        *iface,
                    ShellSmartcardManager *self)
{
  if (g_str_equal (g_dbus_proxy_get_interface_name (G_DBUS_PROXY (iface)), TOKEN_IFACE))
    add_token (self, G_DBUS_PROXY (iface));
}

static void
on_interface_removed (GDBusObjectManager    *manager,
                      GDBusObject           *object,
                      GDBusInterface        *iface,
                      ShellSmartcardManager *self)
{
  if (g_str_equal (g_dbus_proxy_get_interface_name (G_DBUS_PROXY (iface)), TOKEN_IFACE))
    remove_token (self, G_DBUS_PROXY (iface));
}

static void
on_object_added (GDBusObjectManager    *manager,
                 GDBusObject           *object,
                 ShellSmartcardManager *self)
{
  g_autoptr (GDBusInterface) iface = g_dbus_object_get_interface (object, TOKEN_IFACE);

  if (iface)
    add_token (self, G_DBUS_PROXY (iface));
}

static void
on_object_removed (GDBusObjectManager    *manager,
                   GDBusObject           *object,
                   ShellSmartcardManager *self)
{
  g_autoptr (GDBusInterface) iface = g_dbus_object_get_interface (object, TOKEN_IFACE);

  if (iface)
    remove_token (self, G_DBUS_PROXY (iface));
}

static void
on_object_manager_ready (GObject      *source,
                         GAsyncResult *res,
                         gpointer      data)
{
  g_autoptr (ShellSmartcardManager) self = data;
  g_autoptr (GError) error = NULL;
  GList *objects;

  self->object_manager = g_dbus_object_manager_client_new_for_bus_finish (res, &error);
  if (!self->object_manager)
    {
      g_debug ("No smartcard service: %s", error->message);
      return;
    }

  objects = g_dbus_object_manager_get_objects (self->object_manager);
  for (GList *l = objects; l; l = l->next)
    on_object_added (self->object_manager, l->data, self);
  g_list_free_full (objects, g_object_unref);

  g_signal_connect_object (self->object_manager, "object-added",
                           G_CALLBACK (on_object_added), self, 0);
  g_signal_connect_object (self->object_manager, "object-removed",
                           G_CALLBACK (on_object_removed), self, 0);
  g_signal_connect_object (self->object_manager, "interface-added",
                           G_CALLBACK (on_interface_added), self, 0);
  g_signal_connect_object (self->object_manager, "interface-removed",
                           G_CALLBACK (on_interface_removed), self, 0);
}

static void
shell_smartcard_manager_finalize (GObject *object)
{
  ShellSmartcardManager *self = SHELL_SMARTCARD_MANAGER (object);

  g_clear_object (&self->object_manager);
  g_clear_object (&self->login_token);
  g_hash_table_unref (self->inserted);
  g_ptr_array_unref (self->tokens);
  g_dbus_node_info_unref (self->token_info);

  G_OBJECT_CLASS (shell_smartcard_manager_parent_class)->finalize (object);
}

static void
shell_smartcard_manager_class_init (ShellSmartcardManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_smartcard_manager_finalize;

  smartcard_signals[SMARTCARD_INSERTED] =
    g_signal_new ("smartcard-inserted", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_DBUS_PROXY);
  smartcard_signals[SMARTCARD_REMOVED] =
    g_signal_new ("smartcard-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_DBUS_PROXY);
}

static void
shell_smartcard_manager_init (ShellSmartcardManager *self)
{
  self->inserted = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  self->tokens = g_ptr_array_new_with_free_func (g_object_unref);
  self->token_info = g_dbus_node_info_new_for_xml (token_xml, NULL);

  g_dbus_object_manager_client_new_for_bus (G_BUS_TYPE_SESSION,
                                            G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
                                            SMARTCARD_NAME, SMARTCARD_PATH,
                                            NULL, NULL, NULL, NULL,
                                            on_object_manager_ready, g_object_ref (self));
}

/**
 * shell_smartcard_manager_get_default:
 *
 * Returns: (transfer none): the smartcard manager
 */
ShellSmartcardManager *
shell_smartcard_manager_get_default (void)
{
  static ShellSmartcardManager *instance;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_SMARTCARD_MANAGER, NULL);
  return instance;
}

gboolean
shell_smartcard_manager_has_inserted_tokens (ShellSmartcardManager *self)
{
  return g_hash_table_size (self->inserted) > 0;
}

gboolean
shell_smartcard_manager_has_inserted_login_token (ShellSmartcardManager *self)
{
  return self->login_token && token_bool (self->login_token, "IsInserted");
}

/* Fingerprint readers */

struct _ShellFingerprintManager
{
  GObject parent_instance;
  GDBusProxy *manager_proxy;
  ShellFingerprintReaderType reader_type;
};

G_DEFINE_FINAL_TYPE (ShellFingerprintManager, shell_fingerprint_manager, G_TYPE_OBJECT)

enum { READER_TYPE_CHANGED, N_FINGERPRINT_SIGNALS };
static guint fingerprint_signals[N_FINGERPRINT_SIGNALS];

static void
set_reader_type (ShellFingerprintManager    *self,
                 ShellFingerprintReaderType  type)
{
  if (self->reader_type == type)
    return;

  self->reader_type = type;
  g_signal_emit (self, fingerprint_signals[READER_TYPE_CHANGED], 0);
}

static void
handle_fingerprint_error (ShellFingerprintManager *self,
                          GError                  *error)
{
  g_autofree char *remote = NULL;

  set_reader_type (self, SHELL_FINGERPRINT_READER_NONE);

  if (g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN))
    return;
  remote = g_dbus_error_get_remote_error (error);
  if (g_strcmp0 (remote, "net.reactivated.Fprint.Error.NoSuchDevice") == 0)
    return;

  g_warning ("Failed to interact with fprintd service: %s", error->message);
}

typedef struct
{
  ShellFingerprintManager *self;
  GCancellable *cancellable;
} CheckData;

static void
check_data_free (CheckData *data)
{
  g_object_unref (data->self);
  g_clear_object (&data->cancellable);
  g_free (data);
}

static void
on_device_ready (GObject      *source,
                 GAsyncResult *res,
                 gpointer      user_data)
{
  CheckData *data = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusProxy) device = g_dbus_proxy_new_finish (res, &error);
  g_autoptr (GVariant) scan_type = NULL;

  if (!device)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        handle_fingerprint_error (data->self, error);
      check_data_free (data);
      return;
    }

  scan_type = g_dbus_proxy_get_cached_property (device, "scan-type");
  if (scan_type && g_str_equal (g_variant_get_string (scan_type, NULL), "press"))
    set_reader_type (data->self, SHELL_FINGERPRINT_READER_PRESS);
  else if (scan_type && g_str_equal (g_variant_get_string (scan_type, NULL), "swipe"))
    set_reader_type (data->self, SHELL_FINGERPRINT_READER_SWIPE);
  else
    {
      set_reader_type (data->self, SHELL_FINGERPRINT_READER_NONE);
      g_warning ("Failed to interact with fprintd service: unexpected fingerprint device type");
    }

  check_data_free (data);
}

static void
on_default_device (GObject      *source,
                   GAsyncResult *res,
                   gpointer      user_data)
{
  CheckData *data = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  const char *path;

  if (!ret)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        handle_fingerprint_error (data->self, error);
      check_data_free (data);
      return;
    }

  g_variant_get (ret, "(&o)", &path);
  g_dbus_proxy_new (g_dbus_proxy_get_connection (G_DBUS_PROXY (source)),
                    G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS,
                    shell_util_lookup_dbus_interface ("net.reactivated.Fprint.Device"),
                    "net.reactivated.Fprint", path, "net.reactivated.Fprint.Device",
                    data->cancellable, on_device_ready, data);
}

/**
 * shell_fingerprint_manager_check_reader_type:
 * @self: the fingerprint manager
 * @cancellable: (nullable): a cancellable
 *
 * Asks fprintd again what kind of reader is plugged in.
 */
void
shell_fingerprint_manager_check_reader_type (ShellFingerprintManager *self,
                                             GCancellable            *cancellable)
{
  CheckData *data;

  if (!self->manager_proxy)
    return;

  data = g_new0 (CheckData, 1);
  data->self = g_object_ref (self);
  data->cancellable = cancellable ? g_object_ref (cancellable) : NULL;
  g_dbus_proxy_call (self->manager_proxy, "GetDefaultDevice", NULL,
                     G_DBUS_CALL_FLAGS_NONE, -1, cancellable, on_default_device, data);
}

static void
on_fprint_manager_ready (GObject      *source,
                         GAsyncResult *res,
                         gpointer      data)
{
  g_autoptr (ShellFingerprintManager) self = data;
  g_autoptr (GError) error = NULL;

  self->manager_proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  if (!self->manager_proxy)
    {
      handle_fingerprint_error (self, error);
      return;
    }
  shell_fingerprint_manager_check_reader_type (self, NULL);
}

static void
shell_fingerprint_manager_finalize (GObject *object)
{
  g_clear_object (&SHELL_FINGERPRINT_MANAGER (object)->manager_proxy);
  G_OBJECT_CLASS (shell_fingerprint_manager_parent_class)->finalize (object);
}

static void
shell_fingerprint_manager_class_init (ShellFingerprintManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_fingerprint_manager_finalize;

  fingerprint_signals[READER_TYPE_CHANGED] =
    g_signal_new ("reader-type-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_fingerprint_manager_init (ShellFingerprintManager *self)
{
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM,
                            G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
                            G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START_AT_CONSTRUCTION |
                            G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS,
                            shell_util_lookup_dbus_interface ("net.reactivated.Fprint.Manager"),
                            "net.reactivated.Fprint", "/net/reactivated/Fprint/Manager",
                            "net.reactivated.Fprint.Manager", NULL,
                            on_fprint_manager_ready, g_object_ref (self));
}

/**
 * shell_fingerprint_manager_get_default:
 *
 * Returns: (transfer none): the fingerprint manager
 */
ShellFingerprintManager *
shell_fingerprint_manager_get_default (void)
{
  static ShellFingerprintManager *instance;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_FINGERPRINT_MANAGER, NULL);
  return instance;
}

ShellFingerprintReaderType
shell_fingerprint_manager_get_reader_type (ShellFingerprintManager *self)
{
  return self->reader_type;
}

gboolean
shell_fingerprint_manager_get_reader_found (ShellFingerprintManager *self)
{
  return self->reader_type != SHELL_FINGERPRINT_READER_NONE;
}

/* FIDO2 keys */

struct _ShellFido2TokenManager
{
  GObject parent_instance;
  GUdevClient *client;
  GHashTable *inserted; /* sysfs path -> device */
};

G_DEFINE_FINAL_TYPE (ShellFido2TokenManager, shell_fido2_token_manager, G_TYPE_OBJECT)

enum { FIDO2_INSERTED, FIDO2_REMOVED, N_FIDO2_SIGNALS };
static guint fido2_signals[N_FIDO2_SIGNALS];

static void
fido2_add (ShellFido2TokenManager *self,
           GUdevDevice            *device)
{
  const char *path = g_udev_device_get_sysfs_path (device);

  if (g_udev_device_get_property_as_int (device, "ID_FIDO_TOKEN") != 1 ||
      g_hash_table_contains (self->inserted, path))
    return;

  g_hash_table_insert (self->inserted, g_strdup (path), g_object_ref (device));
  g_signal_emit (self, fido2_signals[FIDO2_INSERTED], 0, device);
}

static void
fido2_remove (ShellFido2TokenManager *self,
              GUdevDevice            *device)
{
  const char *path = g_udev_device_get_sysfs_path (device);

  if (!g_hash_table_contains (self->inserted, path))
    return;

  g_hash_table_remove (self->inserted, path);
  g_signal_emit (self, fido2_signals[FIDO2_REMOVED], 0, device);
}

static void
on_uevent (GUdevClient            *client,
           const char             *action,
           GUdevDevice            *device,
           ShellFido2TokenManager *self)
{
  if (g_str_equal (action, "add"))
    fido2_add (self, device);
  else if (g_str_equal (action, "remove"))
    fido2_remove (self, device);
}

static void
shell_fido2_token_manager_finalize (GObject *object)
{
  ShellFido2TokenManager *self = SHELL_FIDO2_TOKEN_MANAGER (object);

  g_clear_object (&self->client);
  g_hash_table_unref (self->inserted);
  G_OBJECT_CLASS (shell_fido2_token_manager_parent_class)->finalize (object);
}

static void
shell_fido2_token_manager_class_init (ShellFido2TokenManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_fido2_token_manager_finalize;

  fido2_signals[FIDO2_INSERTED] =
    g_signal_new ("fido2-token-inserted", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_UDEV_TYPE_DEVICE);
  fido2_signals[FIDO2_REMOVED] =
    g_signal_new ("fido2-token-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_UDEV_TYPE_DEVICE);
}

static void
shell_fido2_token_manager_init (ShellFido2TokenManager *self)
{
  const char *subsystems[] = { "hidraw", NULL };
  GList *devices;

  self->inserted = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->client = g_udev_client_new (subsystems);

  devices = g_udev_client_query_by_subsystem (self->client, "hidraw");
  for (GList *l = devices; l; l = l->next)
    fido2_add (self, l->data);
  g_list_free_full (devices, g_object_unref);

  g_signal_connect (self->client, "uevent", G_CALLBACK (on_uevent), self);
}

/**
 * shell_fido2_token_manager_get_default:
 *
 * Returns: (transfer none): the FIDO2 key manager
 */
ShellFido2TokenManager *
shell_fido2_token_manager_get_default (void)
{
  static ShellFido2TokenManager *instance;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_FIDO2_TOKEN_MANAGER, NULL);
  return instance;
}

gboolean
shell_fido2_token_manager_has_inserted_tokens (ShellFido2TokenManager *self)
{
  return g_hash_table_size (self->inserted) > 0;
}

/* Realms */

#define REALMD_NAME "org.freedesktop.realmd"
#define REALMD_PATH "/org/freedesktop/realmd"

struct _ShellRealmManager
{
  GObject parent_instance;
  GDBusProxy *provider;
  GHashTable *realms;   /* object path -> realm proxy, configured ones only */
  GCancellable *cancellable;
  char *login_format;
};

G_DEFINE_FINAL_TYPE (ShellRealmManager, shell_realm_manager, G_TYPE_OBJECT)

enum { LOGIN_FORMAT_CHANGED, N_REALM_SIGNALS };
static guint realm_signals[N_REALM_SIGNALS];

static void
update_login_format (ShellRealmManager *self)
{
  GHashTableIter iter;
  GDBusProxy *realm;
  const char *format = NULL;
  g_autoptr (GVariant) formats = NULL;

  g_hash_table_iter_init (&iter, self->realms);
  while (g_hash_table_iter_next (&iter, NULL, (gpointer *) &realm))
    {
      g_clear_pointer (&formats, g_variant_unref);
      formats = g_dbus_proxy_get_cached_property (realm, "LoginFormats");
      if (formats && g_variant_n_children (formats) > 0)
        {
          g_variant_get_child (formats, 0, "&s", &format);
          break;
        }
    }

  if (g_strcmp0 (self->login_format, format) == 0)
    return;

  g_free (self->login_format);
  self->login_format = g_strdup (format);
  g_signal_emit (self, realm_signals[LOGIN_FORMAT_CHANGED], 0, self->login_format);
}

static void
reload_realm (ShellRealmManager *self,
              GDBusProxy        *realm)
{
  g_autoptr (GVariant) configured = g_dbus_proxy_get_cached_property (realm, "Configured");
  const char *path = g_dbus_proxy_get_object_path (realm);

  if (!configured || !*g_variant_get_string (configured, NULL))
    {
      g_hash_table_remove (self->realms, path);
      return;
    }

  g_hash_table_replace (self->realms, g_strdup (path), g_object_ref (realm));
  update_login_format (self);
}

static void
on_realm_properties_changed (GDBusProxy        *realm,
                             GVariant          *changed,
                             GStrv              invalidated,
                             ShellRealmManager *self)
{
  g_autoptr (GVariant) configured = g_variant_lookup_value (changed, "Configured", NULL);

  if (configured)
    reload_realm (self, realm);
}

static void
on_realm_ready (GObject      *source,
                GAsyncResult *res,
                gpointer      data)
{
  g_autoptr (ShellRealmManager) self = data;
  g_autoptr (GDBusProxy) realm = g_dbus_proxy_new_for_bus_finish (res, NULL);

  if (!realm || !self->provider)
    return;

  reload_realm (self, realm);
  g_signal_connect_object (realm, "g-properties-changed",
                           G_CALLBACK (on_realm_properties_changed), self, 0);
}

static void
reload_realms (ShellRealmManager *self)
{
  g_autoptr (GVariant) paths = g_dbus_proxy_get_cached_property (self->provider, "Realms");
  GVariantIter iter;
  const char *path;

  if (!paths)
    return;

  g_variant_iter_init (&iter, paths);
  while (g_variant_iter_next (&iter, "&o", &path))
    g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                              shell_util_lookup_dbus_interface ("org.freedesktop.realmd.Realm"),
                              REALMD_NAME, path, "org.freedesktop.realmd.Realm",
                              self->cancellable, on_realm_ready, g_object_ref (self));
}

static void
on_provider_properties_changed (GDBusProxy        *provider,
                                GVariant          *changed,
                                GStrv              invalidated,
                                ShellRealmManager *self)
{
  g_autoptr (GVariant) realms = g_variant_lookup_value (changed, "Realms", NULL);

  if (realms)
    reload_realms (self);
}

static void
on_provider_ready (GObject      *source,
                   GAsyncResult *res,
                   gpointer      data)
{
  g_autoptr (ShellRealmManager) self = data;
  GDBusProxy *provider = g_dbus_proxy_new_for_bus_finish (res, NULL);

  if (!provider)
    return;

  self->provider = provider;
  g_signal_connect_object (provider, "g-properties-changed",
                           G_CALLBACK (on_provider_properties_changed), self, 0);
  reload_realms (self);
}

static void
shell_realm_manager_finalize (GObject *object)
{
  ShellRealmManager *self = SHELL_REALM_MANAGER (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->provider);
  g_hash_table_unref (self->realms);
  g_free (self->login_format);

  G_OBJECT_CLASS (shell_realm_manager_parent_class)->finalize (object);
}

static void
shell_realm_manager_class_init (ShellRealmManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_realm_manager_finalize;

  realm_signals[LOGIN_FORMAT_CHANGED] =
    g_signal_new ("login-format-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
shell_realm_manager_init (ShellRealmManager *self)
{
  self->realms = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->cancellable = g_cancellable_new ();

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface ("org.freedesktop.realmd.Provider"),
                            REALMD_NAME, REALMD_PATH, "org.freedesktop.realmd.Provider",
                            self->cancellable, on_provider_ready, g_object_ref (self));
}

ShellRealmManager *
shell_realm_manager_new (void)
{
  return g_object_new (SHELL_TYPE_REALM_MANAGER, NULL);
}

const char *
shell_realm_manager_get_login_format (ShellRealmManager *self)
{
  if (!self->login_format)
    update_login_format (self);
  return self->login_format;
}

static void
on_service_ready (GObject      *source,
                  GAsyncResult *res,
                  gpointer      data)
{
  g_autoptr (GDBusProxy) service = g_dbus_proxy_new_for_bus_finish (res, NULL);

  if (service)
    g_dbus_proxy_call (service, "Release", NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/**
 * shell_realm_manager_release:
 * @self: the realm manager
 *
 * Lets realmd exit, and stops following realms.
 */
void
shell_realm_manager_release (ShellRealmManager *self)
{
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
                            shell_util_lookup_dbus_interface ("org.freedesktop.realmd.Service"),
                            REALMD_NAME, REALMD_PATH, "org.freedesktop.realmd.Service",
                            NULL, on_service_ready, NULL);

  if (self->provider)
    g_signal_handlers_disconnect_by_data (self->provider, self);
  g_clear_object (&self->provider);
  g_cancellable_cancel (self->cancellable);
  g_hash_table_remove_all (self->realms);
  update_login_format (self);
}
