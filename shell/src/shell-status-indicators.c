/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Top bar indicators and their Quick Settings items: camera in use, Do Not
 * Disturb, Night Light, Dark Style, Airplane Mode, power profiles and
 * keyboard backlight.
 */

#include "config.h"

#include <math.h>

#include <glib/gi18n-lib.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>

#include "shell-camera-monitor.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-screen-transition.h"
#include "shell-status-indicators.h"

/* Helpers */

static ShellQuickToggle *
toggle_new (const char *title,
            const char *icon_name,
            gboolean    toggle_mode)
{
  return g_object_new (SHELL_TYPE_QUICK_TOGGLE,
                       "title", title,
                       "icon-name", icon_name,
                       "toggle-mode", toggle_mode,
                       NULL);
}

static void
proxy_new (GBusType             bus_type,
           const char          *name,
           const char          *path,
           const char          *interface,
           GCancellable        *cancellable,
           GAsyncReadyCallback  callback,
           gpointer             user_data)
{
  g_dbus_proxy_new_for_bus (bus_type, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            name, path, interface, cancellable, callback, user_data);
}

static GDBusProxy *
proxy_new_finish (GAsyncResult *result)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);

  if (!proxy && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("%s", error->message);

  return proxy;
}

static gboolean
proxy_get_boolean (GDBusProxy *proxy,
                   const char *property)
{
  g_autoptr (GVariant) value = proxy ? g_dbus_proxy_get_cached_property (proxy, property) : NULL;

  return value && g_variant_is_of_type (value, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean (value);
}

static gboolean
proxy_get_int (GDBusProxy *proxy,
               const char *property,
               int        *out)
{
  g_autoptr (GVariant) value = proxy ? g_dbus_proxy_get_cached_property (proxy, property) : NULL;

  if (!value || !g_variant_is_of_type (value, G_VARIANT_TYPE_INT32))
    return FALSE;

  *out = g_variant_get_int32 (value);
  return TRUE;
}

static char *
proxy_get_string (GDBusProxy *proxy,
                  const char *property)
{
  g_autoptr (GVariant) value = proxy ? g_dbus_proxy_get_cached_property (proxy, property) : NULL;

  if (!value || !g_variant_is_of_type (value, G_VARIANT_TYPE_STRING))
    return NULL;

  return g_variant_dup_string (value, NULL);
}

/* Sets a property on the remote object; the cache follows right away */
static void
proxy_set (GDBusProxy *proxy,
           const char *property,
           GVariant   *value)
{
  g_variant_ref_sink (value);

  if (proxy)
    {
      g_dbus_proxy_set_cached_property (proxy, property, value);
      g_dbus_proxy_call (proxy, "org.freedesktop.DBus.Properties.Set",
                         g_variant_new ("(ssv)", g_dbus_proxy_get_interface_name (proxy),
                                        property, value),
                         G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    }

  g_variant_unref (value);
}

static StIcon *
add_icon (ShellSystemIndicator *self,
          const char           *icon_name)
{
  StIcon *icon = shell_system_indicator_add_indicator (self);

  if (icon_name)
    st_icon_set_icon_name (icon, icon_name);
  return icon;
}

/* Camera */

struct _ShellCameraIndicator
{
  ShellSystemIndicator parent_instance;

  ShellCameraMonitor *monitor;
};

G_DEFINE_FINAL_TYPE (ShellCameraIndicator, shell_camera_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
shell_camera_indicator_dispose (GObject *object)
{
  g_clear_object (&SHELL_CAMERA_INDICATOR (object)->monitor);

  G_OBJECT_CLASS (shell_camera_indicator_parent_class)->dispose (object);
}

static void
shell_camera_indicator_class_init (ShellCameraIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_camera_indicator_dispose;
}

static void
shell_camera_indicator_init (ShellCameraIndicator *self)
{
  StIcon *icon = add_icon (SHELL_SYSTEM_INDICATOR (self), "camera-web-symbolic");

  st_widget_add_style_class_name (ST_WIDGET (icon), "privacy-indicator");

  self->monitor = g_object_new (SHELL_TYPE_CAMERA_MONITOR, NULL);
  g_object_bind_property (self->monitor, "cameras-in-use", icon, "visible", G_BINDING_SYNC_CREATE);
}

ShellCameraIndicator *
shell_camera_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_CAMERA_INDICATOR, NULL);
}

/* Do Not Disturb */

struct _ShellDoNotDisturbIndicator
{
  ShellSystemIndicator parent_instance;

  GSettings *settings;
};

G_DEFINE_FINAL_TYPE (ShellDoNotDisturbIndicator, shell_do_not_disturb_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
shell_do_not_disturb_indicator_dispose (GObject *object)
{
  g_clear_object (&SHELL_DO_NOT_DISTURB_INDICATOR (object)->settings);

  G_OBJECT_CLASS (shell_do_not_disturb_indicator_parent_class)->dispose (object);
}

static void
shell_do_not_disturb_indicator_class_init (ShellDoNotDisturbIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_do_not_disturb_indicator_dispose;
}

static void
shell_do_not_disturb_indicator_init (ShellDoNotDisturbIndicator *self)
{
  StIcon *icon = add_icon (SHELL_SYSTEM_INDICATOR (self), "notifications-disabled-symbolic");
  ShellQuickToggle *toggle = toggle_new (_("Do Not Disturb"), "notifications-disabled-symbolic", TRUE);

  self->settings = g_settings_new ("org.gnome.desktop.notifications");
  g_settings_bind (self->settings, "show-banners", toggle, "checked", G_SETTINGS_BIND_INVERT_BOOLEAN);
  g_object_bind_property (toggle, "checked", icon, "visible", G_BINDING_SYNC_CREATE);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self), CLUTTER_ACTOR (toggle));
}

ShellDoNotDisturbIndicator *
shell_do_not_disturb_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_DO_NOT_DISTURB_INDICATOR, NULL);
}

/* Night Light */

struct _ShellNightLightIndicator
{
  ShellSystemIndicator parent_instance;

  StIcon *icon;
  GSettings *settings;
  GDBusProxy *proxy;
  GCancellable *cancellable;
};

G_DEFINE_FINAL_TYPE (ShellNightLightIndicator, shell_night_light_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
night_light_sync (ShellNightLightIndicator *self)
{
  shell_actor_set_visible (CLUTTER_ACTOR (self->icon), proxy_get_boolean (self->proxy, "NightLightActive"));
}

static void
on_color_proxy (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  GDBusProxy *proxy = proxy_new_finish (result);
  ShellNightLightIndicator *self;

  if (!proxy)
    return;

  self = SHELL_NIGHT_LIGHT_INDICATOR (user_data);
  self->proxy = proxy;
  g_signal_connect_object (proxy, "g-properties-changed", G_CALLBACK (night_light_sync),
                           self, G_CONNECT_SWAPPED);
  night_light_sync (self);
}

static void
shell_night_light_indicator_dispose (GObject *object)
{
  ShellNightLightIndicator *self = SHELL_NIGHT_LIGHT_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->proxy);
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_night_light_indicator_parent_class)->dispose (object);
}

static void
shell_night_light_indicator_class_init (ShellNightLightIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_night_light_indicator_dispose;
}

static void
shell_night_light_indicator_init (ShellNightLightIndicator *self)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  ShellQuickToggle *toggle = toggle_new (_("Night Light"), "night-light-symbolic", TRUE);

  self->icon = add_icon (SHELL_SYSTEM_INDICATOR (self), "night-light-symbolic");

  g_object_bind_property (meta_backend_get_monitor_manager (backend), "night-light-supported",
                          toggle, "visible", G_BINDING_SYNC_CREATE);

  self->settings = g_settings_new ("io.github.bagel55.Nitronic.Daemon.plugins.color");
  g_settings_bind (self->settings, "night-light-enabled", toggle, "checked", G_SETTINGS_BIND_DEFAULT);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self), CLUTTER_ACTOR (toggle));

  self->cancellable = g_cancellable_new ();
  proxy_new (G_BUS_TYPE_SESSION,
             "io.github.bagel55.Nitronic.Daemon.Color",
             "/io/github/bagel55/Nitronic/Daemon/Color",
             "io.github.bagel55.Nitronic.Daemon.Color",
             self->cancellable, on_color_proxy, self);
  night_light_sync (self);
}

ShellNightLightIndicator *
shell_night_light_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_NIGHT_LIGHT_INDICATOR, NULL);
}

/* Dark Style */

struct _ShellDarkModeIndicator
{
  ShellSystemIndicator parent_instance;

  ShellQuickToggle *toggle;
  GSettings *settings;
};

G_DEFINE_FINAL_TYPE (ShellDarkModeIndicator, shell_dark_mode_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
dark_mode_sync (ShellDarkModeIndicator *self)
{
  g_autofree char *scheme = g_settings_get_string (self->settings, "color-scheme");
  gboolean checked = g_strcmp0 (scheme, "prefer-dark") == 0;

  if (st_button_get_checked (ST_BUTTON (self->toggle)) != checked)
    st_button_set_checked (ST_BUTTON (self->toggle), checked);
}

static void
dark_mode_toggle (ShellDarkModeIndicator *self)
{
  gboolean dark = st_button_get_checked (ST_BUTTON (self->toggle));

  shell_screen_transition_run (shell_screen_transition_get_default ());
  g_settings_set_string (self->settings, "color-scheme", dark ? "default" : "prefer-dark");
}

static void
shell_dark_mode_indicator_dispose (GObject *object)
{
  g_clear_object (&SHELL_DARK_MODE_INDICATOR (object)->settings);

  G_OBJECT_CLASS (shell_dark_mode_indicator_parent_class)->dispose (object);
}

static void
shell_dark_mode_indicator_class_init (ShellDarkModeIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_dark_mode_indicator_dispose;
}

static void
shell_dark_mode_indicator_init (ShellDarkModeIndicator *self)
{
  self->toggle = toggle_new (_("Dark Style"), "dark-mode-symbolic", FALSE);
  self->settings = g_settings_new ("org.gnome.desktop.interface");

  g_signal_connect_object (self->settings, "changed::color-scheme", G_CALLBACK (dark_mode_sync),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->toggle, "clicked", G_CALLBACK (dark_mode_toggle),
                           self, G_CONNECT_SWAPPED);
  dark_mode_sync (self);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self), CLUTTER_ACTOR (self->toggle));
}

ShellDarkModeIndicator *
shell_dark_mode_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_DARK_MODE_INDICATOR, NULL);
}

/* Airplane Mode */

struct _ShellRfkillIndicator
{
  ShellSystemIndicator parent_instance;

  StIcon *icon;
  ShellQuickToggle *toggle;
  GDBusProxy *proxy;
  GCancellable *cancellable;
};

G_DEFINE_FINAL_TYPE (ShellRfkillIndicator, shell_rfkill_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
rfkill_sync (ShellRfkillIndicator *self)
{
  gboolean show = proxy_get_boolean (self->proxy, "HasAirplaneMode") &&
                  proxy_get_boolean (self->proxy, "ShouldShowAirplaneMode");
  gboolean on = proxy_get_boolean (self->proxy, "AirplaneMode");

  shell_actor_set_visible (CLUTTER_ACTOR (self->toggle), show);
  st_button_set_checked (ST_BUTTON (self->toggle), on);

  /* The top bar shows it only while on */
  shell_actor_set_visible (CLUTTER_ACTOR (self->icon), show && on);
}

static void
rfkill_toggle (ShellRfkillIndicator *self)
{
  proxy_set (self->proxy, "AirplaneMode",
             g_variant_new_boolean (!proxy_get_boolean (self->proxy, "AirplaneMode")));
  rfkill_sync (self);
}

static void
on_rfkill_proxy (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  GDBusProxy *proxy = proxy_new_finish (result);
  ShellRfkillIndicator *self;

  if (!proxy)
    return;

  self = SHELL_RFKILL_INDICATOR (user_data);
  self->proxy = proxy;
  g_signal_connect_object (proxy, "g-properties-changed", G_CALLBACK (rfkill_sync),
                           self, G_CONNECT_SWAPPED);
  rfkill_sync (self);
}

static void
shell_rfkill_indicator_dispose (GObject *object)
{
  ShellRfkillIndicator *self = SHELL_RFKILL_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->proxy);

  G_OBJECT_CLASS (shell_rfkill_indicator_parent_class)->dispose (object);
}

static void
shell_rfkill_indicator_class_init (ShellRfkillIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_rfkill_indicator_dispose;
}

static void
shell_rfkill_indicator_init (ShellRfkillIndicator *self)
{
  self->icon = add_icon (SHELL_SYSTEM_INDICATOR (self), "airplane-mode-symbolic");
  self->toggle = toggle_new (_("Airplane Mode"), "airplane-mode-symbolic", FALSE);
  g_signal_connect_object (self->toggle, "clicked", G_CALLBACK (rfkill_toggle),
                           self, G_CONNECT_SWAPPED);
  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self), CLUTTER_ACTOR (self->toggle));

  self->cancellable = g_cancellable_new ();
  proxy_new (G_BUS_TYPE_SESSION,
             "io.github.bagel55.Nitronic.Daemon.Rfkill",
             "/io/github/bagel55/Nitronic/Daemon/Rfkill",
             "io.github.bagel55.Nitronic.Daemon.Rfkill",
             self->cancellable, on_rfkill_proxy, self);
  rfkill_sync (self);
}

ShellRfkillIndicator *
shell_rfkill_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_RFKILL_INDICATOR, NULL);
}

/* Power profiles */

#define LAST_PROFILE_KEY "last-selected-power-profile"

typedef struct
{
  const char *profile;
  const char *name;
  const char *icon_name;
} ProfileParams;

static const ProfileParams profile_params[] = {
  { "performance", NC_("Power profile", "Performance"), "power-profile-performance-symbolic" },
  { "balanced", NC_("Power profile", "Balanced"), "power-profile-balanced-symbolic" },
  { "power-saver", NC_("Power profile", "Power Saver"), "power-profile-power-saver-symbolic" },
};

static const ProfileParams fallback_params =
  { NULL, NC_("Power profile", "Custom"), "gnome-power-manager-symbolic" };

static const ProfileParams *
lookup_profile (const char *profile)
{
  for (gsize i = 0; i < G_N_ELEMENTS (profile_params); i++)
    {
      if (g_strcmp0 (profile_params[i].profile, profile) == 0)
        return &profile_params[i];
    }
  return NULL;
}

struct _ShellPowerProfilesIndicator
{
  ShellSystemIndicator parent_instance;

  ShellQuickMenuToggle *toggle;
  ShellPopupMenuSection *section;
  GHashTable *items;   /* profile -> ShellPopupImageMenuItem */
  GDBusProxy *proxy;
  GCancellable *cancellable;
};

G_DEFINE_FINAL_TYPE (ShellPowerProfilesIndicator, shell_power_profiles_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
set_active_profile (ShellPowerProfilesIndicator *self,
                    const char                  *profile)
{
  proxy_set (self->proxy, "ActiveProfile", g_variant_new_string (profile));
}

static void
on_profile_activated (ShellPopupBaseMenuItem      *item,
                      ClutterEvent                *event,
                      ShellPowerProfilesIndicator *self)
{
  set_active_profile (self, g_object_get_data (G_OBJECT (item), "profile"));
}

static void
power_profiles_sync_profiles (ShellPowerProfilesIndicator *self)
{
  g_autoptr (GVariant) profiles = g_dbus_proxy_get_cached_property (self->proxy, "Profiles");
  GPtrArray *names = g_ptr_array_new ();
  GVariantIter iter;
  GVariant *dict;

  shell_popup_menu_base_remove_all (SHELL_POPUP_MENU_BASE (self->section));
  g_hash_table_remove_all (self->items);

  if (profiles && g_variant_is_of_type (profiles, G_VARIANT_TYPE ("aa{sv}")))
    {
      g_variant_iter_init (&iter, profiles);
      while ((dict = g_variant_iter_next_value (&iter)))
        {
          const char *profile = NULL;

          if (g_variant_lookup (dict, "Profile", "&s", &profile))
            g_ptr_array_add (names, (gpointer) g_intern_string (profile));
          g_variant_unref (dict);
        }
    }

  /* Listed from the most performant down */
  for (guint i = names->len; i > 0; i--)
    {
      const char *profile = g_ptr_array_index (names, i - 1);
      const ProfileParams *params = lookup_profile (profile);
      ShellPopupImageMenuItem *item;

      if (!params)
        continue;

      item = shell_popup_image_menu_item_new (g_dpgettext2 (GETTEXT_PACKAGE, "Power profile", params->name),
                                              params->icon_name);
      g_object_set_data (G_OBJECT (item), "profile", (gpointer) params->profile);
      g_signal_connect_object (item, "activate", G_CALLBACK (on_profile_activated), self, 0);
      shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (self->section), G_OBJECT (item), -1);
      g_hash_table_insert (self->items, (gpointer) params->profile, item);
    }

  g_ptr_array_unref (names);
  g_object_set (self->toggle, "menu-enabled", g_hash_table_size (self->items) > 2, NULL);
}

static void
power_profiles_sync (ShellPowerProfilesIndicator *self)
{
  g_autofree char *owner = self->proxy ? g_dbus_proxy_get_name_owner (self->proxy) : NULL;
  g_autofree char *active = NULL;
  const ProfileParams *params;
  GHashTableIter iter;
  gpointer profile, item;
  gboolean checked;

  shell_actor_set_visible (CLUTTER_ACTOR (self->toggle), owner != NULL);
  if (!owner)
    return;

  active = proxy_get_string (self->proxy, "ActiveProfile");

  g_hash_table_iter_init (&iter, self->items);
  while (g_hash_table_iter_next (&iter, &profile, &item))
    shell_popup_base_menu_item_set_ornament (item, g_strcmp0 (profile, active) == 0
                                                   ? SHELL_POPUP_ORNAMENT_CHECK
                                                   : SHELL_POPUP_ORNAMENT_NONE);

  params = lookup_profile (active);
  if (!params)
    params = &fallback_params;
  g_object_set (self->toggle,
                "subtitle", g_dpgettext2 (GETTEXT_PACKAGE, "Power profile", params->name),
                "icon-name", params->icon_name,
                NULL);

  checked = g_strcmp0 (active, "balanced") != 0;
  st_button_set_checked (ST_BUTTON (self->toggle), checked);

  if (checked && active)
    g_settings_set_string (shell_global_get_settings (shell_global_get ()), LAST_PROFILE_KEY, active);
}

static void
on_power_profiles_changed (GDBusProxy                  *proxy,
                           GVariant                    *changed,
                           GStrv                        invalidated,
                           ShellPowerProfilesIndicator *self)
{
  if (g_variant_lookup_value (changed, "Profiles", NULL))
    power_profiles_sync_profiles (self);
  power_profiles_sync (self);
}

static void
on_power_profiles_owner (ShellPowerProfilesIndicator *self)
{
  power_profiles_sync_profiles (self);
  power_profiles_sync (self);
}

static void
on_power_profiles_proxy (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  GDBusProxy *proxy = proxy_new_finish (result);
  ShellPowerProfilesIndicator *self;
  g_autofree char *owner = NULL;

  if (!proxy)
    return;

  self = SHELL_POWER_PROFILES_INDICATOR (user_data);
  self->proxy = proxy;
  g_signal_connect_object (proxy, "g-properties-changed", G_CALLBACK (on_power_profiles_changed), self, 0);
  g_signal_connect_object (proxy, "notify::g-name-owner", G_CALLBACK (on_power_profiles_owner),
                           self, G_CONNECT_SWAPPED);

  owner = g_dbus_proxy_get_name_owner (proxy);
  if (owner)
    power_profiles_sync_profiles (self);
  power_profiles_sync (self);
}

static void
power_profiles_clicked (ShellPowerProfilesIndicator *self)
{
  g_autofree char *last = NULL;

  if (st_button_get_checked (ST_BUTTON (self->toggle)))
    {
      set_active_profile (self, "balanced");
    }
  else
    {
      last = g_settings_get_string (shell_global_get_settings (shell_global_get ()), LAST_PROFILE_KEY);
      set_active_profile (self, last);
    }
  power_profiles_sync (self);
}

static void
shell_power_profiles_indicator_dispose (GObject *object)
{
  ShellPowerProfilesIndicator *self = SHELL_POWER_PROFILES_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->proxy);
  g_clear_pointer (&self->items, g_hash_table_unref);

  G_OBJECT_CLASS (shell_power_profiles_indicator_parent_class)->dispose (object);
}

static void
shell_power_profiles_indicator_class_init (ShellPowerProfilesIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_power_profiles_indicator_dispose;
}

static void
shell_power_profiles_indicator_init (ShellPowerProfilesIndicator *self)
{
  StIcon *icon = add_icon (SHELL_SYSTEM_INDICATOR (self), NULL);
  ShellPopupMenuBase *menu;

  self->items = g_hash_table_new (g_str_hash, g_str_equal);
  self->toggle = g_object_new (SHELL_TYPE_QUICK_MENU_TOGGLE,
                               "title", C_("Quick settings button title", "Power Mode"),
                               "menu-button-accessible-name", _("Open power profiles menu"),
                               NULL);
  g_signal_connect_object (self->toggle, "clicked", G_CALLBACK (power_profiles_clicked),
                           self, G_CONNECT_SWAPPED);

  menu = shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self->toggle));
  self->section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->section), -1);
  g_object_unref (self->section);
  shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu), "power-profile-balanced-symbolic",
                                      C_("Quick settings menu header", "Power Mode"), NULL);
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  shell_popup_menu_base_add_settings_action (menu, _("Power Settings"), "gnome-power-panel.desktop");

  g_object_bind_property (self->toggle, "icon-name", icon, "icon-name", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->toggle, "checked", icon, "visible", G_BINDING_SYNC_CREATE);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self), CLUTTER_ACTOR (self->toggle));

  self->cancellable = g_cancellable_new ();
  proxy_new (G_BUS_TYPE_SYSTEM,
             "org.freedesktop.UPower.PowerProfiles",
             "/org/freedesktop/UPower/PowerProfiles",
             "org.freedesktop.UPower.PowerProfiles",
             self->cancellable, on_power_profiles_proxy, self);
  power_profiles_sync (self);
}

ShellPowerProfilesIndicator *
shell_power_profiles_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_POWER_PROFILES_INDICATOR, NULL);
}

/* Keyboard backlight */

enum {
  LEVEL_OFF,
  LEVEL_LOW,
  LEVEL_HIGH,
  N_LEVELS
};

struct _ShellBacklightIndicator
{
  ShellSystemIndicator parent_instance;

  ShellQuickMenuToggle *toggle;
  ShellPopupBaseMenuItem *slider_item;
  ShellSlider *slider;
  ClutterActor *discrete;
  ClutterActor *level_boxes[N_LEVELS];
  StButton *level_buttons[N_LEVELS];
  int value;      /* 0 to 100 */
  int n_levels;   /* of the discrete item, 1 to 3 */
  GDBusProxy *proxy;
  GCancellable *cancellable;
  gboolean syncing;
};

G_DEFINE_FINAL_TYPE (ShellBacklightIndicator, shell_backlight_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

/* Levels in the order off, low, high; with fewer steps the middle ones go */
static int
value_to_level (ShellBacklightIndicator *self,
                int                      value)
{
  int index;

  if (self->n_levels <= 1)
    return LEVEL_OFF;

  index = (int) round (value * (self->n_levels - 1) / 100.0);
  if (index == self->n_levels - 1)
    return LEVEL_HIGH;
  return index;
}

static int
level_to_value (ShellBacklightIndicator *self,
                int                      level)
{
  if (self->n_levels <= 1)
    return 0;

  return 100 * MIN (level, self->n_levels - 1) / (self->n_levels - 1);
}

static void
backlight_sync_checked (ShellBacklightIndicator *self)
{
  int checked = value_to_level (self, self->value);

  for (int i = 0; i < N_LEVELS; i++)
    st_button_set_checked (self->level_buttons[i], i == checked);
}

static void
backlight_sync_levels (ShellBacklightIndicator *self)
{
  shell_actor_set_visible (self->level_boxes[LEVEL_OFF], self->n_levels > 0);
  shell_actor_set_visible (self->level_boxes[LEVEL_HIGH], self->n_levels > 1);
  shell_actor_set_visible (self->level_boxes[LEVEL_LOW], self->n_levels > 2);
  backlight_sync_checked (self);
}

static void
set_brightness (ShellBacklightIndicator *self,
                int                      brightness)
{
  proxy_set (self->proxy, "Brightness", g_variant_new_int32 (brightness));
}

static void
backlight_sync (ShellBacklightIndicator *self)
{
  int brightness = -1, steps = 0;
  gboolean use_slider;

  if (!proxy_get_int (self->proxy, "Brightness", &brightness) || brightness < 0)
    {
      clutter_actor_hide (CLUTTER_ACTOR (self->toggle));
      return;
    }

  clutter_actor_show (CLUTTER_ACTOR (self->toggle));
  st_button_set_checked (ST_BUTTON (self->toggle), brightness > 0);

  proxy_get_int (self->proxy, "Steps", &steps);
  use_slider = steps >= 4;

  self->syncing = TRUE;
  shell_actor_set_visible (CLUTTER_ACTOR (self->slider_item), use_slider);
  shell_actor_set_visible (self->discrete, !use_slider);
  g_object_set (self->slider, "value", brightness / 100.0, NULL);
  self->value = brightness;
  if (!use_slider)
    self->n_levels = CLAMP (steps, 1, N_LEVELS);
  backlight_sync_levels (self);
  self->syncing = FALSE;
}

static void
on_slider_value (ShellBacklightIndicator *self)
{
  double value;

  if (self->syncing || !clutter_actor_is_visible (CLUTTER_ACTOR (self->slider_item)))
    return;

  g_object_get (self->slider, "value", &value, NULL);
  self->value = (int) round (value * 100);
  set_brightness (self, self->value);
}

static void
on_level_clicked (StButton                *button,
                  ShellBacklightIndicator *self)
{
  for (int i = 0; i < N_LEVELS; i++)
    {
      if (self->level_buttons[i] != button)
        continue;

      self->value = level_to_value (self, i);
      backlight_sync_checked (self);
      set_brightness (self, self->value);
    }
}

static void
backlight_clicked (ShellBacklightIndicator *self)
{
  set_brightness (self, st_button_get_checked (ST_BUTTON (self->toggle)) ? 0 : 100);
  backlight_sync (self);
}

static void
on_backlight_proxy (GObject      *source,
                    GAsyncResult *result,
                    gpointer      user_data)
{
  GDBusProxy *proxy = proxy_new_finish (result);
  ShellBacklightIndicator *self;

  if (!proxy)
    return;

  self = SHELL_BACKLIGHT_INDICATOR (user_data);
  self->proxy = proxy;
  g_signal_connect_object (proxy, "g-properties-changed", G_CALLBACK (backlight_sync),
                           self, G_CONNECT_SWAPPED);
  backlight_sync (self);
}

static void
add_level (ShellBacklightIndicator *self,
           int                      level,
           const char              *label_text,
           const char              *icon_name)
{
  ClutterActor *box, *label;

  box = g_object_new (ST_TYPE_BOX_LAYOUT,
                      "style-class", "keyboard-brightness-level",
                      "orientation", CLUTTER_ORIENTATION_VERTICAL,
                      "x-expand", TRUE,
                      NULL);
  label = g_object_new (ST_TYPE_LABEL,
                        "text", label_text,
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  self->level_buttons[level] = g_object_new (ST_TYPE_BUTTON,
                                             "style-class", "icon-button",
                                             "can-focus", TRUE,
                                             "icon-name", icon_name,
                                             "label-actor", label,
                                             NULL);
  g_signal_connect_object (self->level_buttons[level], "clicked", G_CALLBACK (on_level_clicked), self, 0);

  clutter_actor_add_child (box, CLUTTER_ACTOR (self->level_buttons[level]));
  clutter_actor_add_child (box, label);
  clutter_actor_add_child (self->discrete, box);
  self->level_boxes[level] = box;
}

static void
shell_backlight_indicator_dispose (GObject *object)
{
  ShellBacklightIndicator *self = SHELL_BACKLIGHT_INDICATOR (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->proxy);

  G_OBJECT_CLASS (shell_backlight_indicator_parent_class)->dispose (object);
}

static void
shell_backlight_indicator_class_init (ShellBacklightIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_backlight_indicator_dispose;
}

static void
shell_backlight_indicator_init (ShellBacklightIndicator *self)
{
  ShellPopupMenuBase *menu;
  ClutterActor *box;

  self->n_levels = 1;
  self->toggle = g_object_new (SHELL_TYPE_QUICK_MENU_TOGGLE,
                               "title", _("Keyboard"),
                               "icon-name", "display-brightness-symbolic",
                               "menu-button-accessible-name", _("Open keyboard brightness menu"),
                               NULL);
  g_signal_connect_object (self->toggle, "clicked", G_CALLBACK (backlight_clicked),
                           self, G_CONNECT_SWAPPED);

  menu = shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self->toggle));
  box = CLUTTER_ACTOR (shell_popup_menu_base_get_box (menu));

  /* A slider for many steps; keyboard focus goes straight to it */
  self->slider_item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM,
                                    "activatable", FALSE,
                                    "can-focus", FALSE,
                                    NULL);
  st_widget_add_style_class_name (ST_WIDGET (self->slider_item), "keyboard-brightness-item");
  self->slider = shell_slider_new (0);
  clutter_actor_set_accessible_name (CLUTTER_ACTOR (self->slider), _("Keyboard Brightness"));
  g_signal_connect_object (self->slider, "notify::value", G_CALLBACK (on_slider_value),
                           self, G_CONNECT_SWAPPED);
  clutter_actor_add_child (CLUTTER_ACTOR (self->slider_item), CLUTTER_ACTOR (self->slider));
  clutter_actor_add_child (box, CLUTTER_ACTOR (self->slider_item));

  /* Buttons for up to three levels */
  self->discrete = g_object_new (ST_TYPE_BOX_LAYOUT,
                                 "style-class", "popup-menu-item",
                                 "reactive", TRUE,
                                 NULL);
  add_level (self, LEVEL_OFF, _("Off"), "keyboard-brightness-off-symbolic");
  add_level (self, LEVEL_LOW, _("Low"), "keyboard-brightness-medium-symbolic");
  add_level (self, LEVEL_HIGH, _("High"), "keyboard-brightness-high-symbolic");
  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (self->discrete));
  clutter_actor_add_child (box, self->discrete);
  backlight_sync_levels (self);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self), CLUTTER_ACTOR (self->toggle));

  self->cancellable = g_cancellable_new ();
  proxy_new (G_BUS_TYPE_SESSION,
             "io.github.bagel55.Nitronic.Daemon.Power",
             "/io/github/bagel55/Nitronic/Daemon/Power",
             "io.github.bagel55.Nitronic.Daemon.Power.Keyboard",
             self->cancellable, on_backlight_proxy, self);
  backlight_sync (self);
}

ShellBacklightIndicator *
shell_backlight_indicator_new (void)
{
  return g_object_new (SHELL_TYPE_BACKLIGHT_INDICATOR, NULL);
}
