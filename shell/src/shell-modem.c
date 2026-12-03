/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Mobile broadband modems (GSM and CDMA through ModemManager): the operator
 * name and signal strength the network menu shows.
 * Replaces js/misc/modemManager.js.
 */

#include "config.h"

#include <stdlib.h>
#include <string.h>

#include <nma-mobile-providers.h>

#include "shell-modem-private.h"

#define MM_LEGACY_NAME "org.freedesktop.ModemManager"
#define MM_NAME "org.freedesktop.ModemManager1"

typedef enum
{
  MODEM_GSM,
  MODEM_CDMA,
  MODEM_BROADBAND,
} ModemKind;

struct _ShellModem
{
  GObject parent_instance;

  ModemKind kind;
  GCancellable *cancellable;
  GDBusProxy *proxy;
  GDBusProxy *proxy_3gpp;
  GDBusProxy *proxy_cdma;

  char *operator_name;
  char *operator_name_3gpp;
  char *operator_name_cdma;
  int signal_quality;
};

G_DEFINE_FINAL_TYPE (ShellModem, shell_modem, G_TYPE_OBJECT)

enum
{
  PROP_0,
  PROP_OPERATOR_NAME,
  PROP_SIGNAL_QUALITY,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

static NMAMobileProvidersDatabase *
get_providers_database (void)
{
  static NMAMobileProvidersDatabase *database = NULL;
  static gboolean tried = FALSE;

  if (!tried)
    {
      g_autoptr (GError) error = NULL;

      tried = TRUE;
      database = nma_mobile_providers_database_new_sync (NULL, NULL, NULL, &error);
      if (!database)
        g_message ("Modem: no mobile providers database: %s", error->message);
    }

  return database;
}

static gboolean
is_number (const char *str)
{
  char *end;

  if (!str || !*str)
    return FALSE;

  strtol (str, &end, 10);
  return end != str;
}

/* Operator names may be an MCC/MNC code, to look up in the database */
static char *
find_provider_for_mcc_mnc (const char *operator_name,
                           const char *operator_code)
{
  NMAMobileProvidersDatabase *database;
  NMAMobileProvider *provider;
  const char *needle;
  gsize name_len = operator_name ? strlen (operator_name) : 0;

  if (operator_name)
    {
      if (name_len != 0 && (name_len > 6 || name_len < 5))
        return g_strdup (operator_name);

      if (!is_number (operator_name))
        return g_strdup (operator_name);
    }

  if (name_len == 0 && operator_code)
    needle = operator_code;
  else if (name_len == 6 || name_len == 5)
    needle = operator_name;
  else
    return NULL;

  database = get_providers_database ();
  if (!database)
    return NULL;

  provider = nma_mobile_providers_database_lookup_3gpp_mcc_mnc (database, needle);
  return provider ? g_strdup (nma_mobile_provider_get_name (provider)) : NULL;
}

static char *
find_provider_for_sid (guint sid)
{
  NMAMobileProvidersDatabase *database;
  NMAMobileProvider *provider;

  if (sid == 0)
    return NULL;

  database = get_providers_database ();
  if (!database)
    return NULL;

  provider = nma_mobile_providers_database_lookup_cdma_sid (database, sid);
  return provider ? g_strdup (nma_mobile_provider_get_name (provider)) : NULL;
}

static void
set_operator_name (ShellModem *modem,
                   char       *name)
{
  if (g_strcmp0 (modem->operator_name, name) == 0)
    {
      g_free (name);
      return;
    }

  g_free (modem->operator_name);
  modem->operator_name = name;
  g_object_notify_by_pspec (G_OBJECT (modem), props[PROP_OPERATOR_NAME]);
}

static void
set_signal_quality (ShellModem *modem,
                    int         quality)
{
  if (modem->signal_quality == quality)
    return;

  modem->signal_quality = quality;
  g_object_notify_by_pspec (G_OBJECT (modem), props[PROP_SIGNAL_QUALITY]);
}

/* Legacy GSM */

static void
on_gsm_registration (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;
  const char *code, *name;
  guint status;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!ret)
    {
      set_signal_quality (SHELL_MODEM (user_data), 0);
      return;
    }

  g_variant_get (ret, "((u&s&s))", &status, &code, &name);
  set_operator_name (SHELL_MODEM (user_data), find_provider_for_mcc_mnc (name, code));
}

static void
on_signal_quality (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;
  guint quality = 0;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (ret)
    g_variant_get (ret, "(u)", &quality);
  set_signal_quality (SHELL_MODEM (user_data), quality);
}

static void
on_cdma_serving_system (GObject      *source,
                        GAsyncResult *result,
                        gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;
  guint band_class, sid;
  const char *band;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!ret)
    {
      set_operator_name (SHELL_MODEM (user_data), NULL);
      return;
    }

  g_variant_get (ret, "((u&su))", &band_class, &band, &sid);
  set_operator_name (SHELL_MODEM (user_data), find_provider_for_sid (sid));
}

static void
on_legacy_signal (GDBusProxy *proxy,
                  const char *sender_name,
                  const char *signal_name,
                  GVariant   *parameters,
                  ShellModem *modem)
{
  if (g_str_equal (signal_name, "SignalQuality") &&
      g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(u)")))
    {
      guint quality;

      g_variant_get (parameters, "(u)", &quality);
      set_signal_quality (modem, quality);

      if (modem->kind == MODEM_CDMA && !modem->operator_name)
        g_dbus_proxy_call (proxy, "GetServingSystem", NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           modem->cancellable, on_cdma_serving_system, modem);
    }
  else if (g_str_equal (signal_name, "RegistrationInfo") &&
           g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(uss)")))
    {
      const char *code, *name;
      guint status;

      g_variant_get (parameters, "(u&s&s)", &status, &code, &name);
      set_operator_name (modem, find_provider_for_mcc_mnc (name, code));
    }
}

/* Broadband (ModemManager1) */

static void
reload_operator_name (ShellModem *modem)
{
  GString *name = g_string_new (NULL);

  if (modem->operator_name_3gpp && *modem->operator_name_3gpp)
    g_string_append (name, modem->operator_name_3gpp);

  if (modem->operator_name_cdma && *modem->operator_name_cdma)
    {
      if (name->len > 0)
        g_string_append (name, ", ");
      g_string_append (name, modem->operator_name_cdma);
    }

  set_operator_name (modem, g_string_free (name, FALSE));
}

static void
reload_signal_quality (ShellModem *modem)
{
  g_autoptr (GVariant) value = g_dbus_proxy_get_cached_property (modem->proxy, "SignalQuality");
  guint quality = 0;
  gboolean recent;

  if (value && g_variant_is_of_type (value, G_VARIANT_TYPE ("(ub)")))
    g_variant_get (value, "(ub)", &quality, &recent);
  set_signal_quality (modem, quality);
}

static void
reload_3gpp_operator_name (ShellModem *modem)
{
  g_autoptr (GVariant) name = g_dbus_proxy_get_cached_property (modem->proxy_3gpp, "OperatorName");
  g_autoptr (GVariant) code = g_dbus_proxy_get_cached_property (modem->proxy_3gpp, "OperatorCode");

  g_free (modem->operator_name_3gpp);
  modem->operator_name_3gpp =
    find_provider_for_mcc_mnc (name && g_variant_is_of_type (name, G_VARIANT_TYPE_STRING)
                               ? g_variant_get_string (name, NULL) : NULL,
                               code && g_variant_is_of_type (code, G_VARIANT_TYPE_STRING)
                               ? g_variant_get_string (code, NULL) : NULL);
  reload_operator_name (modem);
}

static void
reload_cdma_operator_name (ShellModem *modem)
{
  g_autoptr (GVariant) sid = g_dbus_proxy_get_cached_property (modem->proxy_cdma, "Sid");

  g_free (modem->operator_name_cdma);
  modem->operator_name_cdma =
    find_provider_for_sid (sid && g_variant_is_of_type (sid, G_VARIANT_TYPE_UINT32)
                           ? g_variant_get_uint32 (sid) : 0);
  reload_operator_name (modem);
}

static gboolean
changed_has (GVariant   *changed,
             const char *name)
{
  g_autoptr (GVariant) value = g_variant_lookup_value (changed, name, NULL);

  return value != NULL;
}

static void
on_broadband_properties_changed (GDBusProxy *proxy,
                                 GVariant   *changed,
                                 GStrv       invalidated,
                                 ShellModem *modem)
{
  if (proxy == modem->proxy)
    {
      if (changed_has (changed, "SignalQuality"))
        reload_signal_quality (modem);
    }
  else if (proxy == modem->proxy_3gpp)
    {
      if (changed_has (changed, "OperatorName") || changed_has (changed, "OperatorCode"))
        reload_3gpp_operator_name (modem);
    }
  else if (proxy == modem->proxy_cdma)
    {
      if (changed_has (changed, "Nid") || changed_has (changed, "Sid"))
        reload_cdma_operator_name (modem);
    }
}

static void
on_proxy (GObject      *source,
          GAsyncResult *result,
          gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  const char *iface;
  ShellModem *modem;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  modem = SHELL_MODEM (user_data);
  if (!proxy)
    {
      g_warning ("Modem: failed to talk to ModemManager: %s", error->message);
      if (modem->kind != MODEM_BROADBAND)
        set_signal_quality (modem, 0);
      return;
    }

  iface = g_dbus_proxy_get_interface_name (proxy);
  if (modem->kind != MODEM_BROADBAND)
    {
      modem->proxy = proxy;
      g_signal_connect_object (proxy, "g-signal", G_CALLBACK (on_legacy_signal), modem, 0);

      if (modem->kind == MODEM_GSM)
        g_dbus_proxy_call (proxy, "GetRegistrationInfo", NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           modem->cancellable, on_gsm_registration, modem);
      g_dbus_proxy_call (proxy, "GetSignalQuality", NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                         modem->cancellable, on_signal_quality, modem);
      return;
    }

  g_signal_connect_object (proxy, "g-properties-changed",
                           G_CALLBACK (on_broadband_properties_changed), modem, 0);

  if (g_str_has_suffix (iface, ".Modem3gpp"))
    {
      modem->proxy_3gpp = proxy;
      reload_3gpp_operator_name (modem);
    }
  else if (g_str_has_suffix (iface, ".ModemCdma"))
    {
      modem->proxy_cdma = proxy;
      reload_cdma_operator_name (modem);
    }
  else
    {
      modem->proxy = proxy;
      reload_signal_quality (modem);
    }
}

static void
shell_modem_dispose (GObject *object)
{
  ShellModem *self = SHELL_MODEM (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->proxy)
    g_signal_handlers_disconnect_by_data (self->proxy, self);
  if (self->proxy_3gpp)
    g_signal_handlers_disconnect_by_data (self->proxy_3gpp, self);
  if (self->proxy_cdma)
    g_signal_handlers_disconnect_by_data (self->proxy_cdma, self);
  g_clear_object (&self->proxy);
  g_clear_object (&self->proxy_3gpp);
  g_clear_object (&self->proxy_cdma);

  G_OBJECT_CLASS (shell_modem_parent_class)->dispose (object);
}

static void
shell_modem_finalize (GObject *object)
{
  ShellModem *self = SHELL_MODEM (object);

  g_free (self->operator_name);
  g_free (self->operator_name_3gpp);
  g_free (self->operator_name_cdma);

  G_OBJECT_CLASS (shell_modem_parent_class)->finalize (object);
}

static void
shell_modem_get_property (GObject    *object,
                          guint       prop_id,
                          GValue     *value,
                          GParamSpec *pspec)
{
  ShellModem *self = SHELL_MODEM (object);

  switch (prop_id)
    {
    case PROP_OPERATOR_NAME:
      g_value_set_string (value, self->operator_name);
      break;
    case PROP_SIGNAL_QUALITY:
      g_value_set_int (value, self->signal_quality);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_modem_class_init (ShellModemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_modem_dispose;
  object_class->finalize = shell_modem_finalize;
  object_class->get_property = shell_modem_get_property;

  props[PROP_OPERATOR_NAME] =
    g_param_spec_string ("operator-name", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_SIGNAL_QUALITY] =
    g_param_spec_int ("signal-quality", NULL, NULL, 0, 100, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_modem_init (ShellModem *self)
{
  self->cancellable = g_cancellable_new ();
}

static void
modem_proxy_new (ShellModem *modem,
                 const char *name,
                 const char *path,
                 const char *iface)
{
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SYSTEM, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            name, path, iface, modem->cancellable, on_proxy, modem);
}

/**
 * shell_modem_new_for_device: (skip)
 * @device: a modem device
 *
 * Returns: (transfer full) (nullable): the modem behind @device, or %NULL
 *   if its kind isn't known
 */
ShellModem *
shell_modem_new_for_device (NMDeviceModem *device)
{
  NMDeviceModemCapabilities caps = nm_device_modem_get_current_capabilities (device);
  const char *udi = nm_device_get_udi (NM_DEVICE (device));
  ShellModem *modem;

  if (!udi)
    return NULL;

  modem = g_object_new (SHELL_TYPE_MODEM, NULL);

  if (g_str_has_prefix (udi, "/org/freedesktop/ModemManager1/Modem"))
    {
      modem->kind = MODEM_BROADBAND;
      modem_proxy_new (modem, MM_NAME, udi, "org.freedesktop.ModemManager1.Modem");
      modem_proxy_new (modem, MM_NAME, udi, "org.freedesktop.ModemManager1.Modem.Modem3gpp");
      modem_proxy_new (modem, MM_NAME, udi, "org.freedesktop.ModemManager1.Modem.ModemCdma");
    }
  else if ((caps & NM_DEVICE_MODEM_CAPABILITY_GSM_UMTS) ||
           (!(caps & NM_DEVICE_MODEM_CAPABILITY_CDMA_EVDO) && (caps & NM_DEVICE_MODEM_CAPABILITY_LTE)))
    {
      modem->kind = MODEM_GSM;
      modem_proxy_new (modem, MM_LEGACY_NAME, udi, "org.freedesktop.ModemManager.Modem.Gsm.Network");
    }
  else if (caps & NM_DEVICE_MODEM_CAPABILITY_CDMA_EVDO)
    {
      modem->kind = MODEM_CDMA;
      modem_proxy_new (modem, MM_LEGACY_NAME, udi, "org.freedesktop.ModemManager.Modem.Cdma");
    }
  else
    {
      g_clear_object (&modem);
    }

  return modem;
}

const char *
shell_modem_get_operator_name (ShellModem *self)
{
  return self->operator_name;
}

int
shell_modem_get_signal_quality (ShellModem *self)
{
  return self->signal_quality;
}
