/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Bluetooth: a Quick Settings toggle listing paired devices to connect and
 * disconnect, and a top bar icon while any is connected. Talks to BlueZ
 * over D-Bus, following the same rules as gnome-bluetooth's client (which
 * adapter is the default one, device icons, which devices can connect).
 * Replaces js/ui/status/bluetooth.js.
 */

#include "config.h"

#include <string.h>

#include <atk/atk.h>
#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#ifdef HAVE_SD_HWDB
#include <systemd/sd-hwdb.h>
#endif

#include "shell-bluetooth.h"
#include "shell-ease.h"
#include "shell-spinner.h"
#include "shell-util.h"

#define BLUEZ_NAME "org.bluez"
#define BLUEZ_ADAPTER_IFACE "org.bluez.Adapter1"
#define BLUEZ_DEVICE_IFACE "org.bluez.Device1"

#define RFKILL_NAME "io.github.bagel55.Nitronic.Daemon.Rfkill"
#define RFKILL_PATH "/io/github/bagel55/Nitronic/Daemon/Rfkill"
#define RFKILL_IFACE "io.github.bagel55.Nitronic.Daemon.Rfkill"

#define STATE_CHANGE_FAILED_TIMEOUT_SECONDS 30
#define DEVICE_REMOVAL_TIMEOUT_MSECS 50

typedef enum
{
  ADAPTER_STATE_ABSENT,
  ADAPTER_STATE_ON,
  ADAPTER_STATE_TURNING_ON,
  ADAPTER_STATE_TURNING_OFF,
  ADAPTER_STATE_OFF,
} AdapterState;

/* The device types that matter for picking an icon */
typedef enum
{
  TYPE_UNKNOWN,
  TYPE_OTHER,
  TYPE_PHONE,
  TYPE_HEADSET,
  TYPE_HEADPHONES,
  TYPE_OTHER_AUDIO,
  TYPE_DISPLAY,
  TYPE_SCANNER,
  TYPE_MOUSE,
  TYPE_TABLET,
} DeviceType;

static gboolean
proxy_get_bool (GDBusProxy *proxy,
                const char *name)
{
  g_autoptr (GVariant) value = proxy ? shell_util_dbus_proxy_get_property (proxy, name, G_VARIANT_TYPE_BOOLEAN) : NULL;

  return value && g_variant_get_boolean (value);
}

static char *
proxy_get_string (GDBusProxy *proxy,
                  const char *name)
{
  g_autoptr (GVariant) value = shell_util_dbus_proxy_get_property (proxy, name, G_VARIANT_TYPE_STRING);

  return value ? g_variant_dup_string (value, NULL) : NULL;
}

static void
proxy_set_remote (GDBusProxy *proxy,
                  const char *name,
                  GVariant   *value)
{
  g_dbus_connection_call (g_dbus_proxy_get_connection (proxy),
                          g_dbus_proxy_get_name (proxy),
                          g_dbus_proxy_get_object_path (proxy),
                          "org.freedesktop.DBus.Properties", "Set",
                          g_variant_new ("(ssv)",
                                         g_dbus_proxy_get_interface_name (proxy),
                                         name, value),
                          NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* Device types and icons, as gnome-bluetooth works them out */

static DeviceType
class_to_type (guint32 class)
{
  switch ((class & 0x1f00) >> 8)
    {
    case 0x02:
      switch ((class & 0xfc) >> 2)
        {
        case 0x01:
        case 0x02:
        case 0x03:
        case 0x05:
          return TYPE_PHONE;
        }
      return TYPE_OTHER;
    case 0x04:
      switch ((class & 0xfc) >> 2)
        {
        case 0x01:
        case 0x02:
          return TYPE_HEADSET;
        case 0x05: /* speakers */
        case 0x0b: /* VCR */
        case 0x0c: /* video camera */
        case 0x0d: /* camcorder */
          return TYPE_OTHER;
        case 0x06:
          return TYPE_HEADPHONES;
        default:
          return TYPE_OTHER_AUDIO;
        }
    case 0x05:
      if (((class & 0xc0) >> 6) == 0x02)
        return ((class & 0x1e) >> 2) == 0x05 ? TYPE_TABLET : TYPE_MOUSE;
      return TYPE_OTHER;
    case 0x06:
      if (class & 0x80)
        return TYPE_OTHER; /* printer */
      if (class & 0x40)
        return TYPE_SCANNER;
      if (class & 0x20)
        return TYPE_OTHER; /* camera */
      if (class & 0x10)
        return TYPE_DISPLAY;
      return TYPE_UNKNOWN;
    case 0x01:
    case 0x03:
    case 0x07:
    case 0x08:
      return TYPE_OTHER;
    }

  return TYPE_UNKNOWN;
}

static DeviceType
appearance_to_type (guint16 appearance)
{
  switch ((appearance & 0xffc0) >> 6)
    {
    case 0x01:
      return TYPE_PHONE;
    case 0x05:
      return TYPE_DISPLAY;
    case 0x0a:
      return TYPE_OTHER_AUDIO;
    case 0x0b:
      return TYPE_SCANNER;
    case 0x0f: /* HID */
      switch (appearance & 0x3f)
        {
        case 0x02:
          return TYPE_MOUSE;
        case 0x05:
          return TYPE_TABLET;
        case 0x08:
          return TYPE_SCANNER;
        case 0x01:
        case 0x03:
        case 0x04:
          return TYPE_OTHER;
        }
      return TYPE_UNKNOWN;
    case 0x21: /* speakers */
    case 0x02:
      return TYPE_OTHER;
    case 0x25: /* audio */
      switch (appearance & 0x3f)
        {
        case 0x01:
        case 0x02:
        case 0x04:
          return TYPE_HEADSET;
        case 0x03:
          return TYPE_HEADPHONES;
        default:
          return TYPE_OTHER_AUDIO;
        }
    }

  return TYPE_UNKNOWN;
}

static const char *
phone_icon_for_address (const char *address)
{
#ifdef HAVE_SD_HWDB
  g_autofree char *modalias = NULL;
  sd_hwdb *hwdb = NULL;
  const char *vendor = NULL;
  const char *icon = NULL;

  if (!address || strlen (address) < 8)
    return NULL;

  if (sd_hwdb_new (&hwdb) < 0)
    return NULL;

  modalias = g_strdup_printf ("OUI:%c%c%c%c%c%c",
                              g_ascii_toupper (address[0]), g_ascii_toupper (address[1]),
                              g_ascii_toupper (address[3]), g_ascii_toupper (address[4]),
                              g_ascii_toupper (address[6]), g_ascii_toupper (address[7]));

  if (sd_hwdb_get (hwdb, modalias, "ID_OUI_FROM_DATABASE", &vendor) >= 0 && vendor)
    {
      if (strstr (vendor, "Apple"))
        icon = "phone-apple-iphone";
      else if (strstr (vendor, "Samsung"))
        icon = "phone-samsung-galaxy-s";
      else if (strstr (vendor, "Google"))
        icon = "phone-google-nexus-one";
    }

  sd_hwdb_unref (hwdb);
  return icon;
#else
  return NULL;
#endif
}

static char *
device_icon (GDBusProxy *proxy)
{
  g_autofree char *name = proxy_get_string (proxy, "Name");
  g_autofree char *address = proxy_get_string (proxy, "Address");
  g_autofree char *icon = NULL;
  g_autoptr (GVariant) appearance = shell_util_dbus_proxy_get_property (proxy, "Appearance", G_VARIANT_TYPE_UINT16);
  g_autoptr (GVariant) class = shell_util_dbus_proxy_get_property (proxy, "Class", G_VARIANT_TYPE_UINT32);
  DeviceType type = TYPE_UNKNOWN;
  const char *override = NULL;

  if (g_strcmp0 (name, "ION iCade Game Controller") == 0 ||
      g_strcmp0 (name, "8Bitdo Zero GamePad") == 0)
    return g_strdup ("input-gaming");

  if (appearance)
    type = appearance_to_type (g_variant_get_uint16 (appearance));
  if (type == TYPE_UNKNOWN && class)
    type = class_to_type (g_variant_get_uint32 (class));

  /* audio-card, you're ugly */
  switch (type)
    {
    case TYPE_HEADSET:
      override = "audio-headset";
      break;
    case TYPE_HEADPHONES:
      override = "audio-headphones";
      break;
    case TYPE_OTHER_AUDIO:
      override = "audio-speakers";
      break;
    case TYPE_PHONE:
      override = phone_icon_for_address (address);
      break;
    case TYPE_DISPLAY:
      override = "video-display";
      break;
    case TYPE_SCANNER:
      override = "scanner";
      break;
    case TYPE_MOUSE:
      if (name && strcasestr (name, "tablet"))
        override = "input-tablet";
      break;
    default:
      break;
    }

  if (override)
    return g_strdup (override);

  icon = proxy_get_string (proxy, "Icon");
  if (icon && *icon)
    return g_steal_pointer (&icon);

  return g_strdup ("bluetooth");
}

/* Whether the device offers a service that connecting brings up */
static gboolean
device_connectable (GDBusProxy *proxy)
{
  static const guint connectable_uuid16[] = {
    0x1108, /* HSP */
    0x110a, /* A2DP source */
    0x110b, /* A2DP sink */
    0x110c, /* AVRCP target */
    0x110e, /* AVRCP control */
    0x1112, /* HSP AG */
    0x111e, /* HFP */
    0x111f, /* HFP AG */
    0x1124, /* HID */
    0x1812, /* LE HID */
  };
  g_autoptr (GVariant) uuids = shell_util_dbus_proxy_get_property (proxy, "UUIDs", G_VARIANT_TYPE_STRING_ARRAY);
  g_autofree const char **strv = NULL;
  guint i, j;

  if (!uuids)
    return FALSE;

  strv = g_variant_get_strv (uuids, NULL);
  for (i = 0; strv[i]; i++)
    {
      const char *uuid = strv[i];
      guint64 uuid16;

      if (g_ascii_strcasecmp (uuid, "03B80E5A-EDE8-4B33-A751-6CE34EC4C700") == 0)
        return TRUE; /* MIDI */

      /* Vendor-specific UUIDs reuse 16-bit values for other things */
      if (g_str_has_suffix (uuid, "-0000-1000-8000-0002ee000002"))
        continue;

      uuid16 = g_ascii_strtoull (uuid, NULL, 16);
      for (j = 0; j < G_N_ELEMENTS (connectable_uuid16); j++)
        {
          if (uuid16 == connectable_uuid16[j])
            return TRUE;
        }
    }

  return FALSE;
}

/* BtDevice: one device of the default adapter */

#define BT_TYPE_DEVICE (bt_device_get_type ())
G_DECLARE_FINAL_TYPE (ShellBtDevice, bt_device, BT, DEVICE, GObject)

struct _ShellBtDevice
{
  GObject parent_instance;

  GDBusProxy *proxy;
  char *alias;
  char *icon;
  gboolean paired;
  gboolean trusted;
  gboolean connected;
  gboolean connectable;
};

G_DEFINE_FINAL_TYPE (ShellBtDevice, bt_device, G_TYPE_OBJECT)

enum
{
  DEV_PROP_0,
  DEV_PROP_ALIAS,
  DEV_PROP_ICON,
  DEV_PROP_CONNECTED,
  DEV_PROP_CONNECTABLE,
  DEV_N_PROPS
};

static GParamSpec *dev_props[DEV_N_PROPS];

static void
bt_device_finalize (GObject *object)
{
  ShellBtDevice *device = BT_DEVICE (object);

  g_clear_object (&device->proxy);
  g_free (device->alias);
  g_free (device->icon);

  G_OBJECT_CLASS (bt_device_parent_class)->finalize (object);
}

static void
bt_device_get_property (GObject    *object,
                        guint       prop_id,
                        GValue     *value,
                        GParamSpec *pspec)
{
  ShellBtDevice *device = BT_DEVICE (object);

  switch (prop_id)
    {
    case DEV_PROP_ALIAS:
      g_value_set_string (value, device->alias);
      break;
    case DEV_PROP_ICON:
      g_value_set_string (value, device->icon);
      break;
    case DEV_PROP_CONNECTED:
      g_value_set_boolean (value, device->connected);
      break;
    case DEV_PROP_CONNECTABLE:
      g_value_set_boolean (value, device->connectable);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
bt_device_class_init (ShellBtDeviceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = bt_device_finalize;
  object_class->get_property = bt_device_get_property;

  dev_props[DEV_PROP_ALIAS] =
    g_param_spec_string ("alias", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  dev_props[DEV_PROP_ICON] =
    g_param_spec_string ("icon", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  dev_props[DEV_PROP_CONNECTED] =
    g_param_spec_boolean ("connected", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  dev_props[DEV_PROP_CONNECTABLE] =
    g_param_spec_boolean ("connectable", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, DEV_N_PROPS, dev_props);
}

static void
bt_device_init (ShellBtDevice *device)
{
}

static const char *
bt_device_get_path (ShellBtDevice *device)
{
  return g_dbus_proxy_get_object_path (device->proxy);
}

/* Returns whether anything the device list cares about changed */
static gboolean
bt_device_update (ShellBtDevice *device)
{
  GObject *object = G_OBJECT (device);
  g_autofree char *alias = proxy_get_string (device->proxy, "Alias");
  g_autofree char *icon = device_icon (device->proxy);
  gboolean paired = proxy_get_bool (device->proxy, "Paired");
  gboolean trusted = proxy_get_bool (device->proxy, "Trusted");
  gboolean connected = proxy_get_bool (device->proxy, "Connected");
  gboolean connectable = device_connectable (device->proxy);
  gboolean changed = FALSE;

  g_object_freeze_notify (object);

  if (g_set_str (&device->alias, alias ? alias : ""))
    {
      g_object_notify_by_pspec (object, dev_props[DEV_PROP_ALIAS]);
      changed = TRUE;
    }
  if (g_set_str (&device->icon, icon))
    g_object_notify_by_pspec (object, dev_props[DEV_PROP_ICON]);
  if (device->connected != connected)
    {
      device->connected = connected;
      g_object_notify_by_pspec (object, dev_props[DEV_PROP_CONNECTED]);
      changed = TRUE;
    }
  if (device->connectable != connectable)
    {
      device->connectable = connectable;
      g_object_notify_by_pspec (object, dev_props[DEV_PROP_CONNECTABLE]);
    }
  if (device->paired != paired || device->trusted != trusted)
    {
      device->paired = paired;
      device->trusted = trusted;
      changed = TRUE;
    }

  g_object_thaw_notify (object);
  return changed;
}

static ShellBtDevice *
bt_device_new (GDBusProxy *proxy)
{
  ShellBtDevice *device = g_object_new (BT_TYPE_DEVICE, NULL);

  device->proxy = g_object_ref (proxy);
  bt_device_update (device);
  return device;
}

/* BtClient: the default adapter, its devices, and the rfkill switch */

#define BT_TYPE_CLIENT (bt_client_get_type ())
G_DECLARE_FINAL_TYPE (ShellBtClient, bt_client, BT, CLIENT, GObject)

struct _ShellBtClient
{
  GObject parent_instance;

  GCancellable *cancellable;
  GDBusObjectManager *manager;
  GDBusProxy *adapter;
  GDBusProxy *rfkill;

  GPtrArray *devices; /* BtDevice, in the order they appeared */
  GPtrArray *removed_paths;
  guint removal_id;
  guint devices_changed_id;

  gboolean have_predicted_state;
  AdapterState predicted_state;
  guint state_timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellBtClient, bt_client, G_TYPE_OBJECT)

enum
{
  CLIENT_PROP_0,
  CLIENT_PROP_AVAILABLE,
  CLIENT_PROP_ACTIVE,
  CLIENT_PROP_ADAPTER_STATE,
  CLIENT_N_PROPS
};

static GParamSpec *client_props[CLIENT_N_PROPS];

enum
{
  CLIENT_DEVICES_CHANGED,
  CLIENT_DEVICE_REMOVED,
  CLIENT_N_SIGNALS
};

static guint client_signals[CLIENT_N_SIGNALS];

static gboolean
bt_client_get_available (ShellBtClient *client)
{
  /* With an rfkill switch, it must not be a hardware one, as there is
   * no getting out of that in software */
  return proxy_get_bool (client->rfkill, "BluetoothHasAirplaneMode") &&
         !proxy_get_bool (client->rfkill, "BluetoothHardwareAirplaneMode");
}

static gboolean
bt_client_get_active (ShellBtClient *client)
{
  return proxy_get_bool (client->adapter, "Powered");
}

static AdapterState
bt_client_get_adapter_state (ShellBtClient *client)
{
  g_autofree char *state = NULL;

  if (client->have_predicted_state)
    return client->predicted_state;

  if (!client->adapter)
    return ADAPTER_STATE_ABSENT;

  state = proxy_get_string (client->adapter, "PowerState");
  if (state)
    {
      if (g_str_equal (state, "on"))
        return ADAPTER_STATE_ON;
      if (g_str_equal (state, "off") || g_str_equal (state, "off-blocked"))
        return ADAPTER_STATE_OFF;
      if (g_str_equal (state, "off-enabling"))
        return ADAPTER_STATE_TURNING_ON;
      if (g_str_equal (state, "on-disabling"))
        return ADAPTER_STATE_TURNING_OFF;
    }

  return bt_client_get_active (client) ? ADAPTER_STATE_ON : ADAPTER_STATE_OFF;
}

static void
bt_client_queue_devices_changed_cb (gpointer data)
{
  ShellBtClient *client = data;

  client->devices_changed_id = 0;
  g_signal_emit (client, client_signals[CLIENT_DEVICES_CHANGED], 0);
}

static void
bt_client_queue_devices_changed (ShellBtClient *client)
{
  if (client->devices_changed_id)
    return;

  client->devices_changed_id =
    g_idle_add_once (bt_client_queue_devices_changed_cb, client);
  g_source_set_name_by_id (client->devices_changed_id, "[nitronic-shell] bluetooth devices changed");
}

static ShellBtDevice *
bt_client_find_device (ShellBtClient *client,
                       const char    *path,
                       guint         *index)
{
  guint i;

  for (i = 0; i < client->devices->len; i++)
    {
      ShellBtDevice *device = client->devices->pdata[i];

      if (g_str_equal (bt_device_get_path (device), path))
        {
          if (index)
            *index = i;
          return device;
        }
    }

  return NULL;
}

static void
bt_client_remove_device_now (ShellBtClient *client,
                             const char    *path)
{
  guint index;

  if (!bt_client_find_device (client, path, &index))
    return;

  g_ptr_array_remove_index (client->devices, index);
  g_signal_emit (client, client_signals[CLIENT_DEVICE_REMOVED], 0, path);
  g_signal_emit (client, client_signals[CLIENT_DEVICES_CHANGED], 0);
}

static void
bt_client_unqueue_removals (gpointer data)
{
  ShellBtClient *client = data;
  g_autoptr (GPtrArray) paths = g_steal_pointer (&client->removed_paths);
  guint i;

  client->removal_id = 0;
  client->removed_paths = g_ptr_array_new_with_free_func (g_free);

  for (i = 0; i < paths->len; i++)
    bt_client_remove_device_now (client, paths->pdata[i]);
}

/* Removals wait a moment, so a device whose proxy is merely replaced
 * (e.g. when bluetoothd restarts) doesn't flicker */
static void
bt_client_queue_removal (ShellBtClient *client,
                         const char    *path)
{
  g_ptr_array_add (client->removed_paths, g_strdup (path));
  g_clear_handle_id (&client->removal_id, g_source_remove);
  client->removal_id = g_timeout_add_once (DEVICE_REMOVAL_TIMEOUT_MSECS,
                                           bt_client_unqueue_removals, client);
  g_source_set_name_by_id (client->removal_id, "[nitronic-shell] bluetooth device removals");
}

static void
bt_client_cancel_removal (ShellBtClient *client,
                          const char    *path)
{
  guint i;

  for (i = 0; i < client->removed_paths->len; i++)
    {
      if (g_str_equal (client->removed_paths->pdata[i], path))
        {
          g_ptr_array_remove_index (client->removed_paths, i);
          return;
        }
    }
}

static void
bt_client_add_device (ShellBtClient *client,
                      GDBusProxy    *proxy)
{
  g_autofree char *adapter_path = NULL;
  g_autoptr (GVariant) value = NULL;
  const char *path = g_dbus_proxy_get_object_path (proxy);
  ShellBtDevice *device;

  if (!client->adapter)
    return;

  value = shell_util_dbus_proxy_get_property (proxy, "Adapter", G_VARIANT_TYPE_OBJECT_PATH);
  if (!value ||
      g_strcmp0 (g_variant_get_string (value, NULL),
                 g_dbus_proxy_get_object_path (client->adapter)) != 0)
    return;

  bt_client_cancel_removal (client, path);

  device = bt_client_find_device (client, path, NULL);
  if (device)
    {
      g_set_object (&device->proxy, proxy);
      if (bt_device_update (device))
        bt_client_queue_devices_changed (client);
      return;
    }

  g_ptr_array_add (client->devices, bt_device_new (proxy));
  g_signal_emit (client, client_signals[CLIENT_DEVICES_CHANGED], 0);
}

static void
bt_client_add_all_devices (ShellBtClient *client)
{
  GList *objects, *l;

  objects = g_dbus_object_manager_get_objects (client->manager);
  for (l = objects; l; l = l->next)
    {
      g_autoptr (GDBusInterface) iface =
        g_dbus_object_get_interface (l->data, BLUEZ_DEVICE_IFACE);

      if (iface)
        bt_client_add_device (client, G_DBUS_PROXY (iface));
    }
  g_list_free_full (objects, g_object_unref);
}

static void
bt_client_notify_adapter (ShellBtClient *client)
{
  client->have_predicted_state = FALSE;
  g_object_notify_by_pspec (G_OBJECT (client), client_props[CLIENT_PROP_ACTIVE]);
  g_object_notify_by_pspec (G_OBJECT (client), client_props[CLIENT_PROP_ADAPTER_STATE]);
}

static void
bt_client_set_adapter (ShellBtClient *client,
                       GDBusProxy    *adapter)
{
  if (client->adapter == adapter)
    return;

  /* Devices belong to their adapter */
  if (client->adapter)
    {
      g_clear_handle_id (&client->removal_id, g_source_remove);
      g_ptr_array_set_size (client->removed_paths, 0);
      g_ptr_array_set_size (client->devices, 0);
    }

  g_set_object (&client->adapter, adapter);

  if (client->adapter)
    bt_client_add_all_devices (client);

  g_signal_emit (client, client_signals[CLIENT_DEVICES_CHANGED], 0);
  bt_client_notify_adapter (client);
}

/* The default adapter is the one with the greatest object path */
static void
bt_client_pick_adapter (ShellBtClient *client)
{
  GDBusProxy *best = NULL;
  GList *objects, *l;

  objects = g_dbus_object_manager_get_objects (client->manager);
  for (l = objects; l; l = l->next)
    {
      GDBusInterface *iface = g_dbus_object_get_interface (l->data, BLUEZ_ADAPTER_IFACE);

      if (!iface)
        continue;

      if (!best ||
          g_strcmp0 (g_dbus_proxy_get_object_path (G_DBUS_PROXY (iface)),
                     g_dbus_proxy_get_object_path (best)) > 0)
        {
          g_clear_object (&best);
          best = G_DBUS_PROXY (iface);
        }
      else
        {
          g_object_unref (iface);
        }
    }
  g_list_free_full (objects, g_object_unref);

  bt_client_set_adapter (client, best);
  g_clear_object (&best);
}

static void
on_interface_added (GDBusObjectManager *manager,
                    GDBusObject        *object,
                    GDBusInterface     *iface,
                    ShellBtClient      *client)
{
  const char *name = g_dbus_proxy_get_interface_name (G_DBUS_PROXY (iface));

  if (g_str_equal (name, BLUEZ_ADAPTER_IFACE))
    bt_client_pick_adapter (client);
  else if (g_str_equal (name, BLUEZ_DEVICE_IFACE))
    bt_client_add_device (client, G_DBUS_PROXY (iface));
}

static void
on_interface_removed (GDBusObjectManager *manager,
                      GDBusObject        *object,
                      GDBusInterface     *iface,
                      ShellBtClient      *client)
{
  GDBusProxy *proxy = G_DBUS_PROXY (iface);
  const char *name = g_dbus_proxy_get_interface_name (proxy);

  if (g_str_equal (name, BLUEZ_ADAPTER_IFACE))
    {
      if (client->adapter == proxy)
        bt_client_pick_adapter (client);
    }
  else if (g_str_equal (name, BLUEZ_DEVICE_IFACE))
    {
      if (bt_client_find_device (client, g_dbus_proxy_get_object_path (proxy), NULL))
        bt_client_queue_removal (client, g_dbus_proxy_get_object_path (proxy));
    }
}

static void
on_object_added (GDBusObjectManager *manager,
                 GDBusObject        *object,
                 ShellBtClient      *client)
{
  GList *ifaces = g_dbus_object_get_interfaces (object), *l;

  for (l = ifaces; l; l = l->next)
    on_interface_added (manager, object, l->data, client);
  g_list_free_full (ifaces, g_object_unref);
}

static void
on_object_removed (GDBusObjectManager *manager,
                   GDBusObject        *object,
                   ShellBtClient      *client)
{
  GList *ifaces = g_dbus_object_get_interfaces (object), *l;

  for (l = ifaces; l; l = l->next)
    on_interface_removed (manager, object, l->data, client);
  g_list_free_full (ifaces, g_object_unref);
}

static void
on_proxy_properties_changed (GDBusObjectManagerClient *manager,
                             GDBusObjectProxy         *object,
                             GDBusProxy               *proxy,
                             GVariant                 *changed,
                             GStrv                    invalidated,
                             ShellBtClient            *client)
{
  const char *name = g_dbus_proxy_get_interface_name (proxy);

  if (g_str_equal (name, BLUEZ_ADAPTER_IFACE))
    {
      if (proxy != client->adapter)
        return;

      g_autoptr (GVariant) powered = g_variant_lookup_value (changed, "Powered", NULL);
      g_autoptr (GVariant) power_state = g_variant_lookup_value (changed, "PowerState", NULL);

      if (powered || power_state)
        {
          /* Device lists are empty while turned off */
          bt_client_notify_adapter (client);
          bt_client_queue_devices_changed (client);
        }
    }
  else if (g_str_equal (name, BLUEZ_DEVICE_IFACE))
    {
      ShellBtDevice *device = bt_client_find_device (client, g_dbus_proxy_get_object_path (proxy), NULL);

      if (!device)
        {
          /* The adapter of a device can show up late */
          bt_client_add_device (client, proxy);
          return;
        }

      if (bt_device_update (device))
        bt_client_queue_devices_changed (client);
    }
}

static void
on_manager (GObject      *source,
            GAsyncResult *result,
            gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusObjectManager *manager;
  ShellBtClient *client;

  manager = g_dbus_object_manager_client_new_for_bus_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  client = BT_CLIENT (user_data);
  if (!manager)
    {
      g_warning ("Bluetooth: failed to talk to BlueZ: %s", error->message);
      return;
    }

  client->manager = manager;
  g_signal_connect_object (manager, "object-added",
                           G_CALLBACK (on_object_added), client, 0);
  g_signal_connect_object (manager, "object-removed",
                           G_CALLBACK (on_object_removed), client, 0);
  g_signal_connect_object (manager, "interface-added",
                           G_CALLBACK (on_interface_added), client, 0);
  g_signal_connect_object (manager, "interface-removed",
                           G_CALLBACK (on_interface_removed), client, 0);
  g_signal_connect_object (manager, "interface-proxy-properties-changed",
                           G_CALLBACK (on_proxy_properties_changed), client, 0);

  bt_client_pick_adapter (client);
}

static void
on_rfkill_properties_changed (GDBusProxy    *proxy,
                              GVariant      *changed,
                              GStrv         invalidated,
                              ShellBtClient *client)
{
  g_object_notify_by_pspec (G_OBJECT (client), client_props[CLIENT_PROP_AVAILABLE]);
}

static void
on_rfkill (GObject      *source,
           GAsyncResult *result,
           gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy;
  ShellBtClient *client;

  proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  client = BT_CLIENT (user_data);
  if (!proxy)
    {
      g_warning ("Bluetooth: no rfkill proxy: %s", error->message);
      return;
    }

  client->rfkill = proxy;
  g_signal_connect_object (proxy, "g-properties-changed",
                           G_CALLBACK (on_rfkill_properties_changed), client, 0);
  g_object_notify_by_pspec (G_OBJECT (client), client_props[CLIENT_PROP_AVAILABLE]);
}

static void
bt_client_dispose (GObject *object)
{
  ShellBtClient *client = BT_CLIENT (object);

  g_cancellable_cancel (client->cancellable);
  g_clear_object (&client->cancellable);
  g_clear_handle_id (&client->removal_id, g_source_remove);
  g_clear_handle_id (&client->devices_changed_id, g_source_remove);
  g_clear_handle_id (&client->state_timeout_id, g_source_remove);
  if (client->manager)
    g_signal_handlers_disconnect_by_data (client->manager, client);
  g_clear_object (&client->manager);
  g_clear_object (&client->adapter);
  if (client->rfkill)
    g_signal_handlers_disconnect_by_data (client->rfkill, client);
  g_clear_object (&client->rfkill);
  g_clear_pointer (&client->devices, g_ptr_array_unref);
  g_clear_pointer (&client->removed_paths, g_ptr_array_unref);

  G_OBJECT_CLASS (bt_client_parent_class)->dispose (object);
}

static void
bt_client_get_property (GObject    *object,
                        guint       prop_id,
                        GValue     *value,
                        GParamSpec *pspec)
{
  ShellBtClient *client = BT_CLIENT (object);

  switch (prop_id)
    {
    case CLIENT_PROP_AVAILABLE:
      g_value_set_boolean (value, bt_client_get_available (client));
      break;
    case CLIENT_PROP_ACTIVE:
      g_value_set_boolean (value, bt_client_get_active (client));
      break;
    case CLIENT_PROP_ADAPTER_STATE:
      g_value_set_int (value, bt_client_get_adapter_state (client));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
bt_client_class_init (ShellBtClientClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = bt_client_dispose;
  object_class->get_property = bt_client_get_property;

  client_props[CLIENT_PROP_AVAILABLE] =
    g_param_spec_boolean ("available", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  client_props[CLIENT_PROP_ACTIVE] =
    g_param_spec_boolean ("active", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  client_props[CLIENT_PROP_ADAPTER_STATE] =
    g_param_spec_int ("adapter-state", NULL, NULL,
                      ADAPTER_STATE_ABSENT, ADAPTER_STATE_OFF, ADAPTER_STATE_ABSENT,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, CLIENT_N_PROPS, client_props);

  client_signals[CLIENT_DEVICES_CHANGED] =
    g_signal_new ("devices-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  client_signals[CLIENT_DEVICE_REMOVED] =
    g_signal_new ("device-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
bt_client_init (ShellBtClient *client)
{
  client->cancellable = g_cancellable_new ();
  client->devices = g_ptr_array_new_with_free_func (g_object_unref);
  client->removed_paths = g_ptr_array_new_with_free_func (g_free);

  g_dbus_object_manager_client_new_for_bus (G_BUS_TYPE_SYSTEM,
                                            G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
                                            BLUEZ_NAME, "/", NULL, NULL, NULL,
                                            client->cancellable, on_manager, client);
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            RFKILL_NAME, RFKILL_PATH, RFKILL_IFACE,
                            client->cancellable, on_rfkill, client);
}

static void
on_state_timeout (gpointer data)
{
  ShellBtClient *client = data;

  /* Toggling should change the adapter state eventually, even on error;
   * don't stay stuck with the predicted state if it didn't */
  client->state_timeout_id = 0;
  client->have_predicted_state = FALSE;
  g_object_notify_by_pspec (G_OBJECT (client), client_props[CLIENT_PROP_ADAPTER_STATE]);
}

static void
bt_client_toggle_active (ShellBtClient *client)
{
  gboolean active = bt_client_get_active (client);

  /* There often is a delay before the rfkill state reaches the adapter;
   * show the expected transition right away */
  client->predicted_state = active ? ADAPTER_STATE_TURNING_OFF : ADAPTER_STATE_TURNING_ON;
  client->have_predicted_state = TRUE;
  g_object_notify_by_pspec (G_OBJECT (client), client_props[CLIENT_PROP_ADAPTER_STATE]);

  g_clear_handle_id (&client->state_timeout_id, g_source_remove);
  client->state_timeout_id = g_timeout_add_seconds_once (STATE_CHANGE_FAILED_TIMEOUT_SECONDS,
                                                         on_state_timeout, client);
  g_source_set_name_by_id (client->state_timeout_id, "[nitronic-shell] bluetooth state change failed");

  if (client->rfkill)
    proxy_set_remote (client->rfkill, "BluetoothAirplaneMode", g_variant_new_boolean (active));
  if (client->adapter && !active)
    proxy_set_remote (client->adapter, "Powered", g_variant_new_boolean (TRUE));
}

/* Paired or trusted devices of the powered default adapter */
static GPtrArray *
bt_client_get_devices (ShellBtClient *client)
{
  GPtrArray *devices = g_ptr_array_new ();
  guint i;

  if (!bt_client_get_active (client))
    return devices;

  for (i = 0; i < client->devices->len; i++)
    {
      ShellBtDevice *device = client->devices->pdata[i];

      if (device->paired || device->trusted)
        g_ptr_array_add (devices, device);
    }

  return devices;
}

static int
compare_devices (gconstpointer a,
                 gconstpointer b)
{
  ShellBtDevice *dev_a = *(ShellBtDevice **) a;
  ShellBtDevice *dev_b = *(ShellBtDevice **) b;

  if (dev_a->connected != dev_b->connected)
    return dev_b->connected - dev_a->connected;

  return g_utf8_collate (dev_a->alias, dev_b->alias);
}

static GPtrArray *
bt_client_get_sorted_devices (ShellBtClient *client)
{
  GPtrArray *devices = bt_client_get_devices (client);

  g_ptr_array_sort (devices, compare_devices);
  return devices;
}

/* Device menu items */

typedef struct
{
  ShellBtDevice *device;
  StLabel *subtitle;
  ShellSpinner *spinner;
  GCancellable *cancellable;
} DeviceItem;

static void
device_item_free (gpointer data)
{
  DeviceItem *item = data;

  g_cancellable_cancel (item->cancellable);
  g_clear_object (&item->cancellable);
  g_signal_handlers_disconnect_by_data (item->device, item);
  g_clear_object (&item->device);
  g_free (item);
}

static void
device_item_sync (DeviceItem *item)
{
  ClutterActor *actor = clutter_actor_get_parent (CLUTTER_ACTOR (item->subtitle));
  g_autofree char *accessible_name = NULL;

  st_label_set_text (item->subtitle,
                     item->device->connected ? _("Disconnect") : _("Connect"));

  if (item->device->connected)
    /* Translators: %s is a device name like "MyPhone" */
    accessible_name = g_strdup_printf (_("Disconnect %s"), item->device->alias);
  else
    /* Translators: %s is a device name like "MyPhone" */
    accessible_name = g_strdup_printf (_("Connect to %s"), item->device->alias);

  clutter_actor_set_accessible_name (actor, accessible_name);
}

static void
on_device_toggled (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = NULL;
  DeviceItem *item;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  item = user_data;
  if (error)
    g_warning ("Bluetooth: failed to %s device \"%s\": %s",
               item->device->connected ? "disconnect" : "connect",
               item->device->alias, error->message);

  shell_spinner_stop (item->spinner);
}

static void
on_device_item_activate (ShellPopupBaseMenuItem *menu_item,
                         ClutterEvent           *event,
                         DeviceItem             *item)
{
  gboolean connect = !item->device->connected;

  shell_spinner_play (item->spinner);

  g_cancellable_cancel (item->cancellable);
  g_clear_object (&item->cancellable);
  item->cancellable = g_cancellable_new ();

  g_dbus_proxy_call (item->device->proxy, connect ? "Connect" : "Disconnect",
                     NULL, G_DBUS_CALL_FLAGS_NONE, G_MAXINT, item->cancellable,
                     on_device_toggled, item);
}

static ShellPopupBaseMenuItem *
device_item_new (ShellBtDevice *device)
{
  ShellPopupBaseMenuItem *menu_item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM, NULL);
  ClutterActor *actor = CLUTTER_ACTOR (menu_item);
  DeviceItem *item = g_new0 (DeviceItem, 1);
  StIcon *icon;
  StLabel *label;

  item->device = g_object_ref (device);
  g_object_set_data_full (G_OBJECT (menu_item), "shell-bt-device", item, device_item_free);

  st_widget_add_style_class_name (ST_WIDGET (menu_item), "bt-device-item");

  icon = g_object_new (ST_TYPE_ICON, "style-class", "popup-menu-icon", NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (icon));

  label = g_object_new (ST_TYPE_LABEL, "x-expand", TRUE, NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (label));

  item->subtitle = g_object_new (ST_TYPE_LABEL, "style-class", "device-subtitle", NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (item->subtitle));

  item->spinner = shell_spinner_new (16, FALSE, TRUE);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (item->spinner));

  g_object_bind_property (item->spinner, "visible", item->subtitle, "visible",
                          G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN);
  g_object_bind_property (device, "connectable", menu_item, "visible", G_BINDING_SYNC_CREATE);
  g_object_bind_property (device, "icon", icon, "icon-name", G_BINDING_SYNC_CREATE);
  g_object_bind_property (device, "alias", label, "text", G_BINDING_SYNC_CREATE);

  g_signal_connect_swapped (device, "notify::alias", G_CALLBACK (device_item_sync), item);
  g_signal_connect_swapped (device, "notify::connected", G_CALLBACK (device_item_sync), item);
  device_item_sync (item);

  g_signal_connect (menu_item, "activate", G_CALLBACK (on_device_item_activate), item);

  return menu_item;
}

/* Toggle */

typedef struct
{
  ShellQuickMenuToggle *toggle;
  ShellPopupMenuSection *section;
  ShellPopupMenuItem *placeholder;
  GHashTable *items; /* path → ShellPopupBaseMenuItem */
} BluetoothToggle;

/* Indicator */

struct _ShellBluetoothIndicator
{
  ShellSystemIndicator parent_instance;

  ShellBtClient *client;
  StIcon *indicator;
  BluetoothToggle toggle;
};

G_DEFINE_FINAL_TYPE (ShellBluetoothIndicator, shell_bluetooth_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static ShellPopupMenuBase *
toggle_menu (ShellBluetoothIndicator *self)
{
  return shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self->toggle.toggle));
}

static ClutterActor *
section_actor (ShellBluetoothIndicator *self)
{
  return shell_popup_menu_base_get_actor (SHELL_POPUP_MENU_BASE (self->toggle.section));
}

static void
update_placeholder (ShellBluetoothIndicator *self)
{
  st_label_set_text (shell_popup_menu_item_get_label (self->toggle.placeholder),
                     bt_client_get_active (self->client)
                     ? _("No available or connected devices")
                     : _("Turn on Bluetooth to connect to devices"));
}

static void
update_device_visibility (ShellBluetoothIndicator *self)
{
  AtkObject *accessible = clutter_actor_get_accessible (CLUTTER_ACTOR (self->toggle.toggle));
  AtkObject *placeholder =
    clutter_actor_get_accessible (CLUTTER_ACTOR (self->toggle.placeholder));
  gboolean any_visible = FALSE;
  GHashTableIter iter;
  gpointer item;

  g_hash_table_iter_init (&iter, self->toggle.items);
  while (g_hash_table_iter_next (&iter, NULL, &item))
    {
      if (clutter_actor_is_visible (item))
        {
          any_visible = TRUE;
          break;
        }
    }

  shell_actor_set_visible (section_actor (self), any_visible);

  if (accessible && placeholder)
    {
      if (any_visible)
        atk_object_remove_relationship (accessible, ATK_RELATION_DESCRIBED_BY, placeholder);
      else
        atk_object_add_relationship (accessible, ATK_RELATION_DESCRIBED_BY, placeholder);
    }
}

static void
reorder_device_items (ShellBluetoothIndicator *self)
{
  g_autoptr (GPtrArray) devices = bt_client_get_sorted_devices (self->client);
  guint i;

  for (i = 0; i < devices->len; i++)
    {
      ShellBtDevice *device = devices->pdata[i];
      GObject *item = g_hash_table_lookup (self->toggle.items, bt_device_get_path (device));

      if (item)
        shell_popup_menu_base_move_menu_item (SHELL_POPUP_MENU_BASE (self->toggle.section),
                                              item, i);
    }
}

static void
bluetooth_sync (ShellBluetoothIndicator *self)
{
  g_autoptr (GPtrArray) devices = bt_client_get_sorted_devices (self->client);
  ShellBtDevice *first_connected = NULL;
  guint n_connected = 0;
  guint i;

  for (i = 0; i < devices->len; i++)
    {
      ShellBtDevice *device = devices->pdata[i];
      const char *path = bt_device_get_path (device);
      ShellPopupBaseMenuItem *item;

      if (device->connected)
        {
          if (!first_connected)
            first_connected = device;
          n_connected++;
        }

      if (g_hash_table_contains (self->toggle.items, path))
        continue;

      item = device_item_new (device);
      g_signal_connect_object (item, "notify::visible",
                               G_CALLBACK (update_device_visibility), self, G_CONNECT_SWAPPED);
      shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (self->toggle.section),
                                           G_OBJECT (item), -1);
      g_hash_table_insert (self->toggle.items, g_strdup (path), item);
    }

  if (n_connected > 1)
    {
      g_autofree char *subtitle =
        /* Translators: This is the number of connected bluetooth devices */
        g_strdup_printf (ngettext ("%d Connected", "%d Connected", n_connected), n_connected);

      g_object_set (self->toggle.toggle, "subtitle", subtitle, NULL);
    }
  else
    {
      g_object_set (self->toggle.toggle,
                    "subtitle", first_connected ? first_connected->alias : NULL,
                    NULL);
    }

  update_device_visibility (self);

  shell_actor_set_visible (CLUTTER_ACTOR (self->indicator), n_connected > 0);
}

static void
remove_device_item (ShellBluetoothIndicator *self,
                    const char              *path)
{
  ClutterActor *item = g_hash_table_lookup (self->toggle.items, path);

  if (item)
    {
      g_hash_table_remove (self->toggle.items, path);
      clutter_actor_destroy (item);
    }

  update_device_visibility (self);
}

static void
on_active_changed (ShellBluetoothIndicator *self)
{
  GHashTableIter iter;
  gpointer item;

  update_placeholder (self);

  g_hash_table_iter_init (&iter, self->toggle.items);
  while (g_hash_table_iter_next (&iter, NULL, &item))
    {
      g_hash_table_iter_remove (&iter);
      clutter_actor_destroy (item);
    }

  bluetooth_sync (self);
}

static void
on_device_removed (ShellBtClient           *client,
                   const char              *path,
                   ShellBluetoothIndicator *self)
{
  remove_device_item (self, path);
}

static void
on_menu_open_state_changed (ShellPopupMenuBase      *menu,
                            gboolean                 open,
                            ShellBluetoothIndicator *self)
{
  /* The list isn't reordered while the menu is open, so start with the
   * right order */
  if (open)
    reorder_device_items (self);
}

static gboolean
state_to_icon_name (GBinding     *binding,
                    const GValue *from,
                    GValue       *to,
                    gpointer      user_data)
{
  switch (g_value_get_int (from))
    {
    case ADAPTER_STATE_ON:
      g_value_set_string (to, "bluetooth-active-symbolic");
      break;
    case ADAPTER_STATE_OFF:
    case ADAPTER_STATE_ABSENT:
      g_value_set_string (to, "bluetooth-disabled-symbolic");
      break;
    case ADAPTER_STATE_TURNING_ON:
    case ADAPTER_STATE_TURNING_OFF:
      g_value_set_string (to, "bluetooth-acquiring-symbolic");
      break;
    default:
      g_value_set_string (to, "");
      break;
    }

  return TRUE;
}

static void
on_toggle_clicked (ShellBluetoothIndicator *self)
{
  bt_client_toggle_active (self->client);
}

static void
shell_bluetooth_indicator_dispose (GObject *object)
{
  ShellBluetoothIndicator *self = SHELL_BLUETOOTH_INDICATOR (object);

  if (self->client)
    g_signal_handlers_disconnect_by_data (self->client, self);
  g_clear_object (&self->client);
  g_clear_pointer (&self->toggle.items, g_hash_table_unref);

  G_OBJECT_CLASS (shell_bluetooth_indicator_parent_class)->dispose (object);
}

static void
shell_bluetooth_indicator_class_init (ShellBluetoothIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_bluetooth_indicator_dispose;
}

static void
shell_bluetooth_indicator_init (ShellBluetoothIndicator *self)
{
  ShellPopupMenuBase *menu;
  ClutterText *text;

  self->client = g_object_new (BT_TYPE_CLIENT, NULL);
  self->toggle.items = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  self->indicator = shell_system_indicator_add_indicator (SHELL_SYSTEM_INDICATOR (self));
  st_icon_set_icon_name (self->indicator, "bluetooth-active-symbolic");

  self->toggle.toggle = g_object_new (SHELL_TYPE_QUICK_MENU_TOGGLE,
                                      "title", _("Bluetooth"),
                                      "menu-button-accessible-name", _("Open Bluetooth menu"),
                                      NULL);
  menu = toggle_menu (self);
  shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu),
                                      "bluetooth-active-symbolic", _("Bluetooth"), NULL);

  self->toggle.section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->toggle.section), -1);

  self->toggle.placeholder = g_object_new (SHELL_TYPE_POPUP_MENU_ITEM,
                                           "text", "",
                                           "interactive", FALSE,
                                           "can-focus", FALSE,
                                           NULL);
  st_widget_add_style_class_name (ST_WIDGET (self->toggle.placeholder), "bt-menu-placeholder");
  text = st_label_get_clutter_text (shell_popup_menu_item_get_label (self->toggle.placeholder));
  clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (text, TRUE);
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->toggle.placeholder), -1);

  g_object_bind_property (section_actor (self), "visible",
                          self->toggle.placeholder, "visible",
                          G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN);

  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  shell_popup_menu_base_add_settings_action (menu, _("Bluetooth Settings"),
                                             "nitronic-bluetooth-panel.desktop");

  g_object_bind_property (self->client, "available", self->toggle.toggle, "visible",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->client, "active", self->toggle.toggle, "checked",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property_full (self->client, "adapter-state", self->toggle.toggle, "icon-name",
                               G_BINDING_SYNC_CREATE, state_to_icon_name, NULL, NULL, NULL);

  g_signal_connect_swapped (self->client, "notify::active", G_CALLBACK (on_active_changed), self);
  g_signal_connect_swapped (self->client, "devices-changed", G_CALLBACK (bluetooth_sync), self);
  g_signal_connect (self->client, "device-removed", G_CALLBACK (on_device_removed), self);

  g_signal_connect_object (menu, "open-state-changed",
                           G_CALLBACK (on_menu_open_state_changed), self, 0);
  g_signal_connect_object (self->toggle.toggle, "clicked",
                           G_CALLBACK (on_toggle_clicked), self, G_CONNECT_SWAPPED);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self),
                                                  CLUTTER_ACTOR (self->toggle.toggle));

  update_placeholder (self);
  bluetooth_sync (self);
}

ShellBluetoothIndicator *
shell_bluetooth_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_BLUETOOTH_INDICATOR, NULL);
}
