/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The message tray's data model: per-app notification policy, sounds,
 * actions, notifications, the sources that post them, and the manager that
 * tracks which sources are enabled.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/meta-sound-player.h>

#include "shell-enum-types.h"
#include "shell-global.h"
#include "shell-notification.h"

#define MAX_NOTIFICATIONS_PER_SOURCE 10

#define NOTIFICATIONS_SCHEMA "org.gnome.desktop.notifications"
#define APP_NOTIFICATIONS_SCHEMA "org.gnome.desktop.notifications.application"
#define APP_NOTIFICATIONS_PATH "/org/gnome/desktop/notifications/application/"

/* ShellMessageSource */

typedef struct
{
  char *title;
  GIcon *icon;
} ShellMessageSourcePrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellMessageSource, shell_message_source, G_TYPE_OBJECT)

enum
{
  MS_PROP_0,
  MS_PROP_TITLE,
  MS_PROP_ICON,
  MS_PROP_ICON_NAME,
  MS_N_PROPS
};

static GParamSpec *ms_props[MS_N_PROPS];

static void
shell_message_source_finalize (GObject *object)
{
  ShellMessageSourcePrivate *priv =
    shell_message_source_get_instance_private (SHELL_MESSAGE_SOURCE (object));

  g_free (priv->title);
  g_clear_object (&priv->icon);

  G_OBJECT_CLASS (shell_message_source_parent_class)->finalize (object);
}

static void
shell_message_source_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellMessageSource *source = SHELL_MESSAGE_SOURCE (object);

  switch (prop_id)
    {
    case MS_PROP_TITLE:
      g_value_set_string (value, shell_message_source_get_title (source));
      break;
    case MS_PROP_ICON:
      g_value_set_object (value, shell_message_source_get_icon (source));
      break;
    case MS_PROP_ICON_NAME:
      g_value_set_string (value, shell_message_source_get_icon_name (source));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_source_set_property (GObject      *object,
                                   guint         prop_id,
                                   const GValue *value,
                                   GParamSpec   *pspec)
{
  ShellMessageSource *source = SHELL_MESSAGE_SOURCE (object);

  switch (prop_id)
    {
    case MS_PROP_TITLE:
      shell_message_source_set_title (source, g_value_get_string (value));
      break;
    case MS_PROP_ICON:
      shell_message_source_set_icon (source, g_value_get_object (value));
      break;
    case MS_PROP_ICON_NAME:
      shell_message_source_set_icon_name (source, g_value_get_string (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_message_source_class_init (ShellMessageSourceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_message_source_finalize;
  object_class->get_property = shell_message_source_get_property;
  object_class->set_property = shell_message_source_set_property;

  ms_props[MS_PROP_TITLE] =
    g_param_spec_string ("title", NULL, NULL, NULL,
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY |
                         G_PARAM_STATIC_STRINGS);
  ms_props[MS_PROP_ICON] =
    g_param_spec_object ("icon", NULL, NULL, G_TYPE_ICON,
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY |
                         G_PARAM_STATIC_STRINGS);
  ms_props[MS_PROP_ICON_NAME] =
    g_param_spec_string ("icon-name", NULL, NULL, NULL,
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY |
                         G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, MS_N_PROPS, ms_props);
}

static void
shell_message_source_init (ShellMessageSource *source)
{
}

/**
 * shell_message_source_new:
 *
 * Returns: (transfer full): a new message source
 */
ShellMessageSource *
shell_message_source_new (void)
{
  return g_object_new (SHELL_TYPE_MESSAGE_SOURCE, NULL);
}

const char *
shell_message_source_get_title (ShellMessageSource *source)
{
  ShellMessageSourcePrivate *priv;

  g_return_val_if_fail (SHELL_IS_MESSAGE_SOURCE (source), NULL);

  priv = shell_message_source_get_instance_private (source);
  return priv->title;
}

/**
 * shell_message_source_set_title:
 * @source: a #ShellMessageSource
 * @title: (nullable): the title
 */
void
shell_message_source_set_title (ShellMessageSource *source,
                                const char         *title)
{
  ShellMessageSourcePrivate *priv;

  g_return_if_fail (SHELL_IS_MESSAGE_SOURCE (source));

  priv = shell_message_source_get_instance_private (source);
  if (g_set_str (&priv->title, title))
    g_object_notify_by_pspec (G_OBJECT (source), ms_props[MS_PROP_TITLE]);
}

/**
 * shell_message_source_get_icon:
 * @source: a #ShellMessageSource
 *
 * Returns: (transfer none) (nullable): the icon
 */
GIcon *
shell_message_source_get_icon (ShellMessageSource *source)
{
  ShellMessageSourcePrivate *priv;

  g_return_val_if_fail (SHELL_IS_MESSAGE_SOURCE (source), NULL);

  priv = shell_message_source_get_instance_private (source);
  return priv->icon;
}

/**
 * shell_message_source_set_icon:
 * @source: a #ShellMessageSource
 * @icon: (nullable): the icon
 */
void
shell_message_source_set_icon (ShellMessageSource *source,
                               GIcon              *icon)
{
  ShellMessageSourcePrivate *priv;

  g_return_if_fail (SHELL_IS_MESSAGE_SOURCE (source));

  priv = shell_message_source_get_instance_private (source);
  if (priv->icon == icon || (priv->icon && icon && g_icon_equal (priv->icon, icon)))
    return;

  g_set_object (&priv->icon, icon);
  g_object_notify_by_pspec (G_OBJECT (source), ms_props[MS_PROP_ICON]);
  g_object_notify_by_pspec (G_OBJECT (source), ms_props[MS_PROP_ICON_NAME]);
}

/**
 * shell_message_source_get_icon_name:
 * @source: a #ShellMessageSource
 *
 * Returns: (nullable): the icon's name if it is a themed icon
 */
const char *
shell_message_source_get_icon_name (ShellMessageSource *source)
{
  ShellMessageSourcePrivate *priv;
  const char * const *names;

  g_return_val_if_fail (SHELL_IS_MESSAGE_SOURCE (source), NULL);

  priv = shell_message_source_get_instance_private (source);
  if (!G_IS_THEMED_ICON (priv->icon))
    return NULL;

  names = g_themed_icon_get_names (G_THEMED_ICON (priv->icon));
  return names ? names[0] : NULL;
}

/**
 * shell_message_source_set_icon_name:
 * @source: a #ShellMessageSource
 * @icon_name: (nullable): a themed icon name
 */
void
shell_message_source_set_icon_name (ShellMessageSource *source,
                                    const char         *icon_name)
{
  g_autoptr (GIcon) icon = NULL;

  g_return_if_fail (SHELL_IS_MESSAGE_SOURCE (source));

  if (icon_name)
    icon = g_themed_icon_new (icon_name);
  shell_message_source_set_icon (source, icon);
}

/* ShellNotificationPolicy */

typedef enum
{
  POLICY_DEFAULT,
  POLICY_GENERIC,
  POLICY_APPLICATION,
} PolicyKind;

struct _ShellNotificationPolicy
{
  GObject parent_instance;

  PolicyKind kind;
  char *id;
  char *canonical_id;
  GSettings *master_settings;
  GSettings *settings;
};

G_DEFINE_FINAL_TYPE (ShellNotificationPolicy, shell_notification_policy, G_TYPE_OBJECT)

enum
{
  POL_PROP_0,
  POL_PROP_ID,
  POL_PROP_ENABLE,
  POL_PROP_ENABLE_SOUND,
  POL_PROP_SHOW_BANNERS,
  POL_PROP_FORCE_EXPANDED,
  POL_PROP_SHOW_IN_LOCK_SCREEN,
  POL_PROP_DETAILS_IN_LOCK_SCREEN,
  POL_N_PROPS
};

static GParamSpec *pol_props[POL_N_PROPS];

static void
policy_settings_changed (GSettings               *settings,
                         const char              *key,
                         ShellNotificationPolicy *policy)
{
  GObject *object = G_OBJECT (policy);
  gboolean is_master = settings == policy->master_settings;

  if (g_str_equal (key, "show-banners"))
    g_object_notify_by_pspec (object, pol_props[POL_PROP_SHOW_BANNERS]);
  else if (g_str_equal (key, "show-in-lock-screen"))
    g_object_notify_by_pspec (object, pol_props[POL_PROP_SHOW_IN_LOCK_SCREEN]);
  else if (is_master)
    return;
  else if (g_str_equal (key, "enable"))
    g_object_notify_by_pspec (object, pol_props[POL_PROP_ENABLE]);
  else if (g_str_equal (key, "enable-sound-alerts"))
    g_object_notify_by_pspec (object, pol_props[POL_PROP_ENABLE_SOUND]);
  else if (g_str_equal (key, "force-expanded"))
    g_object_notify_by_pspec (object, pol_props[POL_PROP_FORCE_EXPANDED]);
  else if (g_str_equal (key, "details-in-lock-screen"))
    g_object_notify_by_pspec (object, pol_props[POL_PROP_DETAILS_IN_LOCK_SCREEN]);
}

static void
shell_notification_policy_dispose (GObject *object)
{
  ShellNotificationPolicy *policy = SHELL_NOTIFICATION_POLICY (object);

  if (policy->master_settings)
    g_signal_handlers_disconnect_by_data (policy->master_settings, policy);
  if (policy->settings)
    g_signal_handlers_disconnect_by_data (policy->settings, policy);
  g_clear_object (&policy->master_settings);
  g_clear_object (&policy->settings);

  G_OBJECT_CLASS (shell_notification_policy_parent_class)->dispose (object);
}

static void
shell_notification_policy_finalize (GObject *object)
{
  ShellNotificationPolicy *policy = SHELL_NOTIFICATION_POLICY (object);

  g_free (policy->id);
  g_free (policy->canonical_id);

  G_OBJECT_CLASS (shell_notification_policy_parent_class)->finalize (object);
}

static void
shell_notification_policy_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  ShellNotificationPolicy *policy = SHELL_NOTIFICATION_POLICY (object);

  switch (prop_id)
    {
    case POL_PROP_ID:
      g_value_set_string (value, policy->id);
      break;
    case POL_PROP_ENABLE:
      g_value_set_boolean (value, shell_notification_policy_get_enable (policy));
      break;
    case POL_PROP_ENABLE_SOUND:
      g_value_set_boolean (value, shell_notification_policy_get_enable_sound (policy));
      break;
    case POL_PROP_SHOW_BANNERS:
      g_value_set_boolean (value, shell_notification_policy_get_show_banners (policy));
      break;
    case POL_PROP_FORCE_EXPANDED:
      g_value_set_boolean (value, shell_notification_policy_get_force_expanded (policy));
      break;
    case POL_PROP_SHOW_IN_LOCK_SCREEN:
      g_value_set_boolean (value, shell_notification_policy_get_show_in_lock_screen (policy));
      break;
    case POL_PROP_DETAILS_IN_LOCK_SCREEN:
      g_value_set_boolean (value, shell_notification_policy_get_details_in_lock_screen (policy));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_policy_class_init (ShellNotificationPolicyClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_notification_policy_dispose;
  object_class->finalize = shell_notification_policy_finalize;
  object_class->get_property = shell_notification_policy_get_property;

  pol_props[POL_PROP_ID] =
    g_param_spec_string ("id", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  pol_props[POL_PROP_ENABLE] =
    g_param_spec_boolean ("enable", NULL, NULL, TRUE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  pol_props[POL_PROP_ENABLE_SOUND] =
    g_param_spec_boolean ("enable-sound", NULL, NULL, TRUE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  pol_props[POL_PROP_SHOW_BANNERS] =
    g_param_spec_boolean ("show-banners", NULL, NULL, TRUE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  pol_props[POL_PROP_FORCE_EXPANDED] =
    g_param_spec_boolean ("force-expanded", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  pol_props[POL_PROP_SHOW_IN_LOCK_SCREEN] =
    g_param_spec_boolean ("show-in-lock-screen", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  pol_props[POL_PROP_DETAILS_IN_LOCK_SCREEN] =
    g_param_spec_boolean ("details-in-lock-screen", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, POL_N_PROPS, pol_props);
}

static void
shell_notification_policy_init (ShellNotificationPolicy *policy)
{
}

static ShellNotificationPolicy *
policy_new (PolicyKind  kind,
            const char *id)
{
  ShellNotificationPolicy *policy =
    g_object_new (SHELL_TYPE_NOTIFICATION_POLICY, NULL);

  policy->kind = kind;
  policy->id = g_strdup (id);

  if (kind == POLICY_DEFAULT)
    return policy;

  policy->master_settings = g_settings_new (NOTIFICATIONS_SCHEMA);
  g_signal_connect (policy->master_settings, "changed",
                    G_CALLBACK (policy_settings_changed), policy);

  if (kind == POLICY_APPLICATION)
    {
      g_autofree char *path = NULL;
      GString *canonical = g_string_new (NULL);
      const char *p;

      /* Keys are restricted to lowercase alphanumeric characters and dash,
       * and two dashes cannot be in succession. */
      for (p = id; *p; p++)
        {
          char c = g_ascii_tolower (*p);

          if (!g_ascii_isalnum (c))
            c = '-';
          if (c == '-' && canonical->len > 0 &&
              canonical->str[canonical->len - 1] == '-')
            continue;
          g_string_append_c (canonical, c);
        }
      policy->canonical_id = g_string_free (canonical, FALSE);

      path = g_strconcat (APP_NOTIFICATIONS_PATH, policy->canonical_id, "/", NULL);
      policy->settings = g_settings_new_with_path (APP_NOTIFICATIONS_SCHEMA, path);
      g_signal_connect (policy->settings, "changed",
                        G_CALLBACK (policy_settings_changed), policy);
    }

  return policy;
}

/**
 * shell_notification_policy_new_generic:
 *
 * Returns: (transfer full): a policy following only the global
 *   notification settings
 */
ShellNotificationPolicy *
shell_notification_policy_new_generic (void)
{
  return policy_new (POLICY_GENERIC, "generic");
}

/**
 * shell_notification_policy_new_for_application:
 * @id: an application ID, without the .desktop suffix
 *
 * Returns: (transfer full): a policy following the per-app settings of @id
 */
ShellNotificationPolicy *
shell_notification_policy_new_for_application (const char *id)
{
  g_return_val_if_fail (id != NULL, NULL);

  return policy_new (POLICY_APPLICATION, id);
}

/**
 * shell_notification_policy_new_for_app:
 * @app: (nullable): a #ShellApp
 *
 * Returns: (transfer full): the per-app policy of @app, or a generic
 *   policy if @app has no desktop file
 */
ShellNotificationPolicy *
shell_notification_policy_new_for_app (ShellApp *app)
{
  g_autofree char *id = NULL;
  const char *app_id;

  if (!app || !shell_app_get_app_info (app))
    return shell_notification_policy_new_generic ();

  app_id = shell_app_get_id (app);
  if (g_str_has_suffix (app_id, ".desktop"))
    id = g_strndup (app_id, strlen (app_id) - strlen (".desktop"));
  else
    id = g_strdup (app_id);

  return shell_notification_policy_new_for_application (id);
}

const char *
shell_notification_policy_get_id (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), NULL);
  return policy->id;
}

static gboolean
policy_app_bool (ShellNotificationPolicy *policy,
                 const char              *key,
                 gboolean                 fallback)
{
  return policy->settings ? g_settings_get_boolean (policy->settings, key) : fallback;
}

static gboolean
policy_master_bool (ShellNotificationPolicy *policy,
                    const char              *key,
                    gboolean                 fallback)
{
  return policy->master_settings
    ? g_settings_get_boolean (policy->master_settings, key) : fallback;
}

gboolean
shell_notification_policy_get_enable (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), TRUE);
  return policy_app_bool (policy, "enable", TRUE);
}

gboolean
shell_notification_policy_get_enable_sound (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), TRUE);
  return policy_app_bool (policy, "enable-sound-alerts", TRUE);
}

gboolean
shell_notification_policy_get_show_banners (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), TRUE);
  return policy_master_bool (policy, "show-banners", TRUE) &&
         policy_app_bool (policy, "show-banners", TRUE);
}

gboolean
shell_notification_policy_get_force_expanded (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), FALSE);
  return policy_app_bool (policy, "force-expanded", FALSE);
}

gboolean
shell_notification_policy_get_show_in_lock_screen (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), FALSE);

  if (policy->kind == POLICY_DEFAULT)
    return FALSE;

  return policy_master_bool (policy, "show-in-lock-screen", FALSE) &&
         policy_app_bool (policy, "show-in-lock-screen", TRUE);
}

gboolean
shell_notification_policy_get_details_in_lock_screen (ShellNotificationPolicy *policy)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy), FALSE);
  return policy_app_bool (policy, "details-in-lock-screen", FALSE);
}

/**
 * shell_notification_policy_store:
 * @policy: a #ShellNotificationPolicy
 *
 * Records that the policy's app sent a notification, so it shows up in
 * the notification settings.
 */
void
shell_notification_policy_store (ShellNotificationPolicy *policy)
{
  g_autofree char *desktop_id = NULL;
  g_auto (GStrv) apps = NULL;

  g_return_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy));

  if (policy->kind != POLICY_APPLICATION || !policy->settings)
    return;

  desktop_id = g_strconcat (policy->id, ".desktop", NULL);
  g_settings_set_string (policy->settings, "application-id", desktop_id);

  apps = g_settings_get_strv (policy->master_settings, "application-children");
  if (!g_strv_contains ((const char * const *) apps, policy->canonical_id))
    {
      g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();
      g_auto (GStrv) new_apps = NULL;

      g_strv_builder_addv (builder, (const char **) apps);
      g_strv_builder_add (builder, policy->canonical_id);
      new_apps = g_strv_builder_end (builder);
      g_settings_set_strv (policy->master_settings, "application-children",
                           (const char * const *) new_apps);
    }
}

/**
 * shell_notification_policy_destroy:
 * @policy: a #ShellNotificationPolicy
 *
 * Stops following the notification settings.
 */
void
shell_notification_policy_destroy (ShellNotificationPolicy *policy)
{
  g_return_if_fail (SHELL_IS_NOTIFICATION_POLICY (policy));
  g_object_run_dispose (G_OBJECT (policy));
}

/* ShellNotificationSound */

struct _ShellNotificationSound
{
  GObject parent_instance;

  GFile *file;
  char *theme_name;
};

G_DEFINE_FINAL_TYPE (ShellNotificationSound, shell_notification_sound, G_TYPE_OBJECT)

static void
shell_notification_sound_finalize (GObject *object)
{
  ShellNotificationSound *sound = SHELL_NOTIFICATION_SOUND (object);

  g_clear_object (&sound->file);
  g_free (sound->theme_name);

  G_OBJECT_CLASS (shell_notification_sound_parent_class)->finalize (object);
}

static void
shell_notification_sound_class_init (ShellNotificationSoundClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_notification_sound_finalize;
}

static void
shell_notification_sound_init (ShellNotificationSound *sound)
{
}

/**
 * shell_notification_sound_new:
 * @file: (nullable): a sound file
 * @theme_name: (nullable): a sound theme name, preferred over @file
 *
 * Returns: (transfer full): a new sound
 */
ShellNotificationSound *
shell_notification_sound_new (GFile      *file,
                              const char *theme_name)
{
  ShellNotificationSound *sound =
    g_object_new (SHELL_TYPE_NOTIFICATION_SOUND, NULL);

  g_set_object (&sound->file, file);
  sound->theme_name = g_strdup (theme_name);

  return sound;
}

void
shell_notification_sound_play (ShellNotificationSound *sound)
{
  MetaDisplay *display;
  MetaSoundPlayer *player;

  g_return_if_fail (SHELL_IS_NOTIFICATION_SOUND (sound));

  display = shell_global_get_display (shell_global_get ());
  player = meta_display_get_sound_player (display);

  if (sound->theme_name)
    meta_sound_player_play_from_theme (player, sound->theme_name,
                                       _("Notification sound"), NULL);
  else if (sound->file)
    meta_sound_player_play_from_file (player, sound->file,
                                      _("Notification sound"), NULL);
}

/* ShellNotificationAction */

struct _ShellNotificationAction
{
  GObject parent_instance;

  char *label;
  ShellNotification *notification; /* weak */
  ShellNotificationActionFunc callback;
  gpointer user_data;
  GDestroyNotify notify;
};

G_DEFINE_FINAL_TYPE (ShellNotificationAction, shell_notification_action, G_TYPE_OBJECT)

enum
{
  ACT_PROP_0,
  ACT_PROP_LABEL,
  ACT_N_PROPS
};

static GParamSpec *act_props[ACT_N_PROPS];

static void
action_release_callback (ShellNotificationAction *action)
{
  GDestroyNotify notify = action->notify;
  gpointer user_data = action->user_data;

  action->callback = NULL;
  action->notify = NULL;
  action->user_data = NULL;

  if (notify)
    notify (user_data);
}

static void
shell_notification_action_dispose (GObject *object)
{
  ShellNotificationAction *action = SHELL_NOTIFICATION_ACTION (object);

  action_release_callback (action);
  g_clear_weak_pointer (&action->notification);

  G_OBJECT_CLASS (shell_notification_action_parent_class)->dispose (object);
}

static void
shell_notification_action_finalize (GObject *object)
{
  g_free (SHELL_NOTIFICATION_ACTION (object)->label);

  G_OBJECT_CLASS (shell_notification_action_parent_class)->finalize (object);
}

static void
shell_notification_action_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  switch (prop_id)
    {
    case ACT_PROP_LABEL:
      g_value_set_string (value, SHELL_NOTIFICATION_ACTION (object)->label);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_action_class_init (ShellNotificationActionClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_notification_action_dispose;
  object_class->finalize = shell_notification_action_finalize;
  object_class->get_property = shell_notification_action_get_property;

  act_props[ACT_PROP_LABEL] =
    g_param_spec_string ("label", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, ACT_N_PROPS, act_props);
}

static void
shell_notification_action_init (ShellNotificationAction *action)
{
}

const char *
shell_notification_action_get_label (ShellNotificationAction *action)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_ACTION (action), NULL);
  return action->label;
}

/**
 * shell_notification_action_activate:
 * @action: a #ShellNotificationAction
 *
 * Runs the action's callback, then destroys its notification unless the
 * notification is resident.
 */
void
shell_notification_action_activate (ShellNotificationAction *action)
{
  g_autoptr (ShellNotification) notification = NULL;

  g_return_if_fail (SHELL_IS_NOTIFICATION_ACTION (action));

  g_object_ref (action);
  if (action->notification)
    notification = g_object_ref (action->notification);

  if (action->callback)
    action->callback (action->user_data);

  /* Resident notifications usually update themselves in response to an
   * action, so they stay to show the update in place. */
  if (notification && !shell_notification_get_resident (notification))
    shell_notification_destroy (notification,
                                SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);

  g_object_unref (action);
}

/* ShellNotification */

typedef struct
{
  ShellNotificationSource *source;
  char *title;
  char *body;
  gboolean use_body_markup;
  GIcon *gicon;
  ShellNotificationSound *sound;
  GDateTime *datetime;
  ShellNotificationPrivacyScope privacy_scope;
  ShellNotificationUrgency urgency;
  gboolean acknowledged;
  gboolean resident;
  gboolean for_feedback;
  gboolean is_transient;

  GPtrArray *actions;
  guint update_datetime_id;
  gboolean posted;
  gboolean destroyed;
} ShellNotificationPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNotification, shell_notification, G_TYPE_OBJECT)

enum
{
  N_PROP_0,
  N_PROP_SOURCE,
  N_PROP_TITLE,
  N_PROP_BODY,
  N_PROP_USE_BODY_MARKUP,
  N_PROP_GICON,
  N_PROP_ICON_NAME,
  N_PROP_SOUND,
  N_PROP_DATETIME,
  N_PROP_PRIVACY_SCOPE,
  N_PROP_URGENCY,
  N_PROP_ACKNOWLEDGED,
  N_PROP_RESIDENT,
  N_PROP_FOR_FEEDBACK,
  N_PROP_IS_TRANSIENT,
  N_N_PROPS
};

static GParamSpec *n_props[N_N_PROPS];

enum
{
  N_ACTION_ADDED,
  N_ACTION_REMOVED,
  N_ACTIVATED,
  N_DESTROY,
  N_N_SIGNALS
};

static guint n_signals[N_N_SIGNALS];

static void
notification_update_datetime (gpointer data)
{
  ShellNotification *notification = data;
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();

  priv->update_datetime_id = 0;

  g_clear_pointer (&priv->datetime, g_date_time_unref);
  priv->datetime = g_steal_pointer (&now);
  g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_DATETIME]);
}

/* Updates to a posted notification bump its time stamp. */
static void
shell_notification_notify (GObject    *object,
                           GParamSpec *pspec)
{
  ShellNotification *notification = SHELL_NOTIFICATION (object);
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  if (!priv->posted || pspec == n_props[N_PROP_ACKNOWLEDGED])
    return;

  if (pspec == n_props[N_PROP_DATETIME])
    {
      g_clear_handle_id (&priv->update_datetime_id, g_source_remove);
      return;
    }

  if (!priv->update_datetime_id && !priv->destroyed)
    priv->update_datetime_id =
      g_idle_add_once (notification_update_datetime, notification);
}

static void
shell_notification_real_activate (ShellNotification *notification)
{
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  g_signal_emit (notification, n_signals[N_ACTIVATED], 0);

  /* Avoid double destruction after activation */
  if (priv->destroyed)
    return;

  /* Resident notifications usually update themselves in response to an
   * action, so they stay to show the update in place. */
  if (priv->resident)
    return;

  shell_notification_destroy (notification,
                              SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static void
shell_notification_constructed (GObject *object)
{
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (SHELL_NOTIFICATION (object));

  G_OBJECT_CLASS (shell_notification_parent_class)->constructed (object);

  if (!priv->datetime)
    priv->datetime = g_date_time_new_now_local ();
}

static void
notification_set_posted (ShellNotification *notification)
{
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  priv->posted = TRUE;
}

static void
notification_clear_actions (ShellNotification *notification,
                            gboolean           emit)
{
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);
  g_autoptr (GPtrArray) actions = NULL;
  guint i;

  if (!priv->actions || priv->actions->len == 0)
    return;

  actions = g_steal_pointer (&priv->actions);
  priv->actions = g_ptr_array_new_with_free_func (g_object_unref);

  for (i = 0; i < actions->len; i++)
    {
      ShellNotificationAction *action = actions->pdata[i];

      if (emit)
        g_signal_emit (notification, n_signals[N_ACTION_REMOVED], 0, action);
      g_object_run_dispose (G_OBJECT (action));
    }
}

static void
shell_notification_dispose (GObject *object)
{
  ShellNotification *notification = SHELL_NOTIFICATION (object);
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  g_clear_handle_id (&priv->update_datetime_id, g_source_remove);
  notification_clear_actions (notification, FALSE);
  g_clear_object (&priv->source);
  g_clear_object (&priv->sound);

  G_OBJECT_CLASS (shell_notification_parent_class)->dispose (object);
}

static void
shell_notification_finalize (GObject *object)
{
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (SHELL_NOTIFICATION (object));

  g_free (priv->title);
  g_free (priv->body);
  g_clear_object (&priv->gicon);
  g_clear_pointer (&priv->datetime, g_date_time_unref);
  g_clear_pointer (&priv->actions, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_notification_parent_class)->finalize (object);
}

static void
notification_set_bool (ShellNotification *notification,
                       gboolean          *field,
                       gboolean           value,
                       int                prop)
{
  value = !!value;
  if (*field == value)
    return;

  *field = value;
  g_object_notify_by_pspec (G_OBJECT (notification), n_props[prop]);
}

static void
shell_notification_set_property (GObject      *object,
                                 guint         prop_id,
                                 const GValue *value,
                                 GParamSpec   *pspec)
{
  ShellNotification *notification = SHELL_NOTIFICATION (object);
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  switch (prop_id)
    {
    case N_PROP_SOURCE:
      priv->source = g_value_dup_object (value);
      break;
    case N_PROP_TITLE:
      shell_notification_set_title (notification, g_value_get_string (value));
      break;
    case N_PROP_BODY:
      shell_notification_set_body (notification, g_value_get_string (value));
      break;
    case N_PROP_USE_BODY_MARKUP:
      notification_set_bool (notification, &priv->use_body_markup,
                             g_value_get_boolean (value), N_PROP_USE_BODY_MARKUP);
      break;
    case N_PROP_GICON:
      shell_notification_set_gicon (notification, g_value_get_object (value));
      break;
    case N_PROP_ICON_NAME:
      shell_notification_set_icon_name (notification, g_value_get_string (value));
      break;
    case N_PROP_SOUND:
      if (g_set_object (&priv->sound, g_value_get_object (value)))
        g_object_notify_by_pspec (object, pspec);
      break;
    case N_PROP_DATETIME:
      {
        GDateTime *datetime = g_value_get_boxed (value);

        if (priv->datetime == datetime ||
            (priv->datetime && datetime && g_date_time_equal (priv->datetime, datetime)))
          break;

        g_clear_pointer (&priv->datetime, g_date_time_unref);
        priv->datetime = datetime ? g_date_time_ref (datetime) : NULL;
        g_object_notify_by_pspec (object, pspec);
      }
      break;
    case N_PROP_PRIVACY_SCOPE:
      shell_notification_set_privacy_scope (notification, g_value_get_enum (value));
      break;
    case N_PROP_URGENCY:
      shell_notification_set_urgency (notification, g_value_get_enum (value));
      break;
    case N_PROP_ACKNOWLEDGED:
      shell_notification_set_acknowledged (notification, g_value_get_boolean (value));
      break;
    case N_PROP_RESIDENT:
      shell_notification_set_resident (notification, g_value_get_boolean (value));
      break;
    case N_PROP_FOR_FEEDBACK:
      notification_set_bool (notification, &priv->for_feedback,
                             g_value_get_boolean (value), N_PROP_FOR_FEEDBACK);
      break;
    case N_PROP_IS_TRANSIENT:
      shell_notification_set_is_transient (notification, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellNotification *notification = SHELL_NOTIFICATION (object);
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  switch (prop_id)
    {
    case N_PROP_SOURCE:
      g_value_set_object (value, priv->source);
      break;
    case N_PROP_TITLE:
      g_value_set_string (value, priv->title);
      break;
    case N_PROP_BODY:
      g_value_set_string (value, priv->body);
      break;
    case N_PROP_USE_BODY_MARKUP:
      g_value_set_boolean (value, priv->use_body_markup);
      break;
    case N_PROP_GICON:
      g_value_set_object (value, priv->gicon);
      break;
    case N_PROP_ICON_NAME:
      if (G_IS_THEMED_ICON (priv->gicon))
        g_value_set_string (value,
                            g_themed_icon_get_names (G_THEMED_ICON (priv->gicon))[0]);
      else
        g_value_set_string (value, NULL);
      break;
    case N_PROP_SOUND:
      g_value_set_object (value, priv->sound);
      break;
    case N_PROP_DATETIME:
      g_value_set_boxed (value, priv->datetime);
      break;
    case N_PROP_PRIVACY_SCOPE:
      g_value_set_enum (value, priv->privacy_scope);
      break;
    case N_PROP_URGENCY:
      g_value_set_enum (value, priv->urgency);
      break;
    case N_PROP_ACKNOWLEDGED:
      g_value_set_boolean (value, priv->acknowledged);
      break;
    case N_PROP_RESIDENT:
      g_value_set_boolean (value, priv->resident);
      break;
    case N_PROP_FOR_FEEDBACK:
      g_value_set_boolean (value, priv->for_feedback);
      break;
    case N_PROP_IS_TRANSIENT:
      g_value_set_boolean (value, priv->is_transient);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_class_init (ShellNotificationClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags rw = G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS;

  object_class->constructed = shell_notification_constructed;
  object_class->dispose = shell_notification_dispose;
  object_class->finalize = shell_notification_finalize;
  object_class->set_property = shell_notification_set_property;
  object_class->get_property = shell_notification_get_property;
  object_class->notify = shell_notification_notify;

  klass->activate = shell_notification_real_activate;

  n_props[N_PROP_SOURCE] =
    g_param_spec_object ("source", NULL, NULL, SHELL_TYPE_NOTIFICATION_SOURCE,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY |
                         G_PARAM_STATIC_STRINGS);
  n_props[N_PROP_TITLE] = g_param_spec_string ("title", NULL, NULL, NULL, rw);
  n_props[N_PROP_BODY] = g_param_spec_string ("body", NULL, NULL, NULL, rw);
  n_props[N_PROP_USE_BODY_MARKUP] =
    g_param_spec_boolean ("use-body-markup", NULL, NULL, FALSE, rw);
  n_props[N_PROP_GICON] =
    g_param_spec_object ("gicon", NULL, NULL, G_TYPE_ICON, rw);
  n_props[N_PROP_ICON_NAME] =
    g_param_spec_string ("icon-name", NULL, NULL, NULL, rw);
  n_props[N_PROP_SOUND] =
    g_param_spec_object ("sound", NULL, NULL, SHELL_TYPE_NOTIFICATION_SOUND, rw);
  n_props[N_PROP_DATETIME] =
    g_param_spec_boxed ("datetime", NULL, NULL, G_TYPE_DATE_TIME, rw);
  n_props[N_PROP_PRIVACY_SCOPE] =
    g_param_spec_enum ("privacy-scope", NULL, NULL,
                       SHELL_TYPE_NOTIFICATION_PRIVACY_SCOPE,
                       SHELL_NOTIFICATION_PRIVACY_SCOPE_USER, rw);
  n_props[N_PROP_URGENCY] =
    g_param_spec_enum ("urgency", NULL, NULL,
                       SHELL_TYPE_NOTIFICATION_URGENCY,
                       SHELL_NOTIFICATION_URGENCY_NORMAL, rw);
  n_props[N_PROP_ACKNOWLEDGED] =
    g_param_spec_boolean ("acknowledged", NULL, NULL, FALSE, rw);
  n_props[N_PROP_RESIDENT] =
    g_param_spec_boolean ("resident", NULL, NULL, FALSE, rw);
  n_props[N_PROP_FOR_FEEDBACK] =
    g_param_spec_boolean ("for-feedback", NULL, NULL, FALSE, rw);
  n_props[N_PROP_IS_TRANSIENT] =
    g_param_spec_boolean ("is-transient", NULL, NULL, FALSE, rw);

  g_object_class_install_properties (object_class, N_N_PROPS, n_props);

  n_signals[N_ACTION_ADDED] =
    g_signal_new ("action-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_ACTION);
  n_signals[N_ACTION_REMOVED] =
    g_signal_new ("action-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_ACTION);
  n_signals[N_ACTIVATED] =
    g_signal_new ("activated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  n_signals[N_DESTROY] =
    g_signal_new ("destroy", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
}

static void
shell_notification_init (ShellNotification *notification)
{
  ShellNotificationPrivate *priv =
    shell_notification_get_instance_private (notification);

  priv->urgency = SHELL_NOTIFICATION_URGENCY_NORMAL;
  priv->privacy_scope = SHELL_NOTIFICATION_PRIVACY_SCOPE_USER;
  priv->actions = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * shell_notification_new:
 * @source: the source posting the notification
 *
 * Returns: (transfer full): a new notification
 */
ShellNotification *
shell_notification_new (ShellNotificationSource *source)
{
  return g_object_new (SHELL_TYPE_NOTIFICATION, "source", source, NULL);
}

/**
 * shell_notification_get_source:
 * @notification: a #ShellNotification
 *
 * Returns: (transfer none) (nullable): the source
 */
ShellNotificationSource *
shell_notification_get_source (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), NULL);

  priv = shell_notification_get_instance_private (notification);
  return priv->source;
}

const char *
shell_notification_get_title (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), NULL);

  priv = shell_notification_get_instance_private (notification);
  return priv->title;
}

/**
 * shell_notification_set_title:
 * @notification: a #ShellNotification
 * @title: (nullable): the title
 */
void
shell_notification_set_title (ShellNotification *notification,
                              const char        *title)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  if (g_set_str (&priv->title, title))
    g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_TITLE]);
}

const char *
shell_notification_get_body (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), NULL);

  priv = shell_notification_get_instance_private (notification);
  return priv->body;
}

/**
 * shell_notification_set_body:
 * @notification: a #ShellNotification
 * @body: (nullable): the body text
 */
void
shell_notification_set_body (ShellNotification *notification,
                             const char        *body)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  if (g_set_str (&priv->body, body))
    g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_BODY]);
}

/**
 * shell_notification_get_gicon:
 * @notification: a #ShellNotification
 *
 * Returns: (transfer none) (nullable): the icon
 */
GIcon *
shell_notification_get_gicon (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), NULL);

  priv = shell_notification_get_instance_private (notification);
  return priv->gicon;
}

/**
 * shell_notification_set_gicon:
 * @notification: a #ShellNotification
 * @gicon: (nullable): the icon
 */
void
shell_notification_set_gicon (ShellNotification *notification,
                              GIcon             *gicon)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  if (g_set_object (&priv->gicon, gicon))
    {
      g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_GICON]);
      g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_ICON_NAME]);
    }
}

/**
 * shell_notification_set_icon_name:
 * @notification: a #ShellNotification
 * @icon_name: (nullable): a themed icon name
 */
void
shell_notification_set_icon_name (ShellNotification *notification,
                                  const char        *icon_name)
{
  g_autoptr (GIcon) icon = NULL;

  if (icon_name)
    icon = g_themed_icon_new (icon_name);
  shell_notification_set_gicon (notification, icon);
}

ShellNotificationUrgency
shell_notification_get_urgency (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification),
                        SHELL_NOTIFICATION_URGENCY_NORMAL);

  priv = shell_notification_get_instance_private (notification);
  return priv->urgency;
}

void
shell_notification_set_urgency (ShellNotification        *notification,
                                ShellNotificationUrgency  urgency)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));
  g_return_if_fail (urgency <= SHELL_NOTIFICATION_URGENCY_CRITICAL);

  priv = shell_notification_get_instance_private (notification);
  if (priv->urgency == urgency)
    return;

  priv->urgency = urgency;
  g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_URGENCY]);
}

ShellNotificationPrivacyScope
shell_notification_get_privacy_scope (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification),
                        SHELL_NOTIFICATION_PRIVACY_SCOPE_USER);

  priv = shell_notification_get_instance_private (notification);
  return priv->privacy_scope;
}

void
shell_notification_set_privacy_scope (ShellNotification             *notification,
                                      ShellNotificationPrivacyScope  scope)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));
  g_return_if_fail (scope <= SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM);

  priv = shell_notification_get_instance_private (notification);
  if (priv->privacy_scope == scope)
    return;

  priv->privacy_scope = scope;
  g_object_notify_by_pspec (G_OBJECT (notification), n_props[N_PROP_PRIVACY_SCOPE]);
}

gboolean
shell_notification_get_acknowledged (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), FALSE);

  priv = shell_notification_get_instance_private (notification);
  return priv->acknowledged;
}

void
shell_notification_set_acknowledged (ShellNotification *notification,
                                     gboolean           acknowledged)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  notification_set_bool (notification, &priv->acknowledged, acknowledged,
                         N_PROP_ACKNOWLEDGED);
}

gboolean
shell_notification_get_resident (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), FALSE);

  priv = shell_notification_get_instance_private (notification);
  return priv->resident;
}

void
shell_notification_set_resident (ShellNotification *notification,
                                 gboolean           resident)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  notification_set_bool (notification, &priv->resident, resident, N_PROP_RESIDENT);
}

void
shell_notification_set_is_transient (ShellNotification *notification,
                                     gboolean           is_transient)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  notification_set_bool (notification, &priv->is_transient, is_transient,
                         N_PROP_IS_TRANSIENT);
}

/**
 * shell_notification_add_action:
 * @notification: a #ShellNotification
 * @label: the label of the action's button
 * @callback: (scope notified) (closure user_data) (destroy notify): called
 *   when the action is activated
 * @user_data: data for @callback
 * @notify: frees @user_data
 *
 * Adds an action. Activating it runs @callback and then destroys the
 * notification, unless it is resident.
 *
 * Returns: (transfer none): the new action
 */
ShellNotificationAction *
shell_notification_add_action (ShellNotification           *notification,
                               const char                  *label,
                               ShellNotificationActionFunc  callback,
                               gpointer                     user_data,
                               GDestroyNotify               notify)
{
  ShellNotificationPrivate *priv;
  ShellNotificationAction *action;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), NULL);

  priv = shell_notification_get_instance_private (notification);

  action = g_object_new (SHELL_TYPE_NOTIFICATION_ACTION, NULL);
  action->label = g_strdup (label);
  action->callback = callback;
  action->user_data = user_data;
  action->notify = notify;
  g_set_weak_pointer (&action->notification, notification);

  g_ptr_array_add (priv->actions, action);
  g_signal_emit (notification, n_signals[N_ACTION_ADDED], 0, action);

  return action;
}

void
shell_notification_remove_action (ShellNotification       *notification,
                                  ShellNotificationAction *action)
{
  ShellNotificationPrivate *priv;
  guint index;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));
  g_return_if_fail (SHELL_IS_NOTIFICATION_ACTION (action));

  priv = shell_notification_get_instance_private (notification);
  if (!g_ptr_array_find (priv->actions, action, &index))
    {
      g_warning ("Notification action was already removed");
      return;
    }

  g_object_ref (action);
  g_ptr_array_remove_index (priv->actions, index);
  g_signal_emit (notification, n_signals[N_ACTION_REMOVED], 0, action);
  g_object_run_dispose (G_OBJECT (action));
  g_object_unref (action);
}

void
shell_notification_clear_actions (ShellNotification *notification)
{
  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  notification_clear_actions (notification, TRUE);
}

/**
 * shell_notification_get_actions:
 * @notification: a #ShellNotification
 *
 * Returns: (transfer container) (element-type ShellNotificationAction): the
 *   actions, in the order they were added
 */
GList *
shell_notification_get_actions (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;
  GList *list = NULL;
  guint i;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION (notification), NULL);

  priv = shell_notification_get_instance_private (notification);
  for (i = priv->actions->len; i > 0; i--)
    list = g_list_prepend (list, priv->actions->pdata[i - 1]);

  return list;
}

/**
 * shell_notification_play_sound:
 * @notification: a #ShellNotification
 *
 * Plays the notification's sound if its source's policy allows it.
 */
void
shell_notification_play_sound (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;
  ShellNotificationPolicy *policy;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  if (!priv->sound || !priv->source)
    return;

  policy = shell_notification_source_get_policy (priv->source);
  if (policy && !shell_notification_policy_get_enable_sound (policy))
    return;

  shell_notification_sound_play (priv->sound);
}

/**
 * shell_notification_activate:
 * @notification: a #ShellNotification
 *
 * Activates the notification. Unless it is resident, it is destroyed.
 */
void
shell_notification_activate (ShellNotification *notification)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  if (priv->destroyed)
    {
      g_warning ("Activating a destroyed notification");
      return;
    }

  g_object_ref (notification);
  SHELL_NOTIFICATION_GET_CLASS (notification)->activate (notification);
  g_object_unref (notification);
}

/**
 * shell_notification_destroy:
 * @notification: a #ShellNotification
 * @reason: why the notification goes away
 */
void
shell_notification_destroy (ShellNotification                *notification,
                            ShellNotificationDestroyedReason  reason)
{
  ShellNotificationPrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_get_instance_private (notification);
  if (priv->destroyed)
    return;

  priv->destroyed = TRUE;

  g_object_ref (notification);
  g_signal_emit (notification, n_signals[N_DESTROY], 0, (guint) reason);
  g_object_run_dispose (G_OBJECT (notification));
  g_object_unref (notification);
}

/* ShellNotificationSource */

typedef struct
{
  ShellNotificationPolicy *policy;
  GPtrArray *notifications;
  int adding;
  gboolean in_destruction;
  gboolean destroyed;
} ShellNotificationSourcePrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellNotificationSource, shell_notification_source,
                            SHELL_TYPE_MESSAGE_SOURCE)

enum
{
  S_PROP_0,
  S_PROP_POLICY,
  S_PROP_COUNT,
  S_PROP_UNSEEN_COUNT,
  S_PROP_NARROWEST_PRIVACY_SCOPE,
  S_N_PROPS
};

static GParamSpec *s_props[S_N_PROPS];

enum
{
  S_DESTROY,
  S_NOTIFICATION_ADDED,
  S_NOTIFICATION_REMOVED,
  S_NOTIFICATION_REQUEST_BANNER,
  S_N_SIGNALS
};

static guint s_signals[S_N_SIGNALS];

static void
source_count_updated (ShellNotificationSource *source)
{
  g_object_notify_by_pspec (G_OBJECT (source), s_props[S_PROP_COUNT]);
  g_object_notify_by_pspec (G_OBJECT (source), s_props[S_PROP_UNSEEN_COUNT]);
  g_object_notify_by_pspec (G_OBJECT (source), s_props[S_PROP_NARROWEST_PRIVACY_SCOPE]);
}

static void
on_notification_destroy (ShellNotification       *notification,
                         guint                    reason,
                         ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv =
    shell_notification_source_get_instance_private (source);
  guint index;

  if (!g_ptr_array_find (priv->notifications, notification, &index))
    return;

  g_signal_handlers_disconnect_by_data (notification, source);

  g_object_ref (source);
  g_ptr_array_steal_index (priv->notifications, index);
  g_signal_emit (source, s_signals[S_NOTIFICATION_REMOVED], 0, notification);
  g_object_unref (notification);
  source_count_updated (source);

  /* A source lives as long as it has notifications, except while adding
   * one, which may replace the last one. */
  if (!priv->in_destruction && !priv->adding && priv->notifications->len == 0)
    shell_notification_source_destroy (source,
                                       SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
  g_object_unref (source);
}

static void
on_notification_acknowledged (ShellNotification       *notification,
                              GParamSpec              *pspec,
                              ShellNotificationSource *source)
{
  source_count_updated (source);

  /* Un-acknowledging a notification shows it again */
  if (!shell_notification_get_acknowledged (notification))
    g_signal_emit (source, s_signals[S_NOTIFICATION_REQUEST_BANNER], 0, notification);
}

static void
on_notification_privacy_scope (ShellNotification       *notification,
                               GParamSpec              *pspec,
                               ShellNotificationSource *source)
{
  g_object_notify_by_pspec (G_OBJECT (source), s_props[S_PROP_NARROWEST_PRIVACY_SCOPE]);
}

static void
shell_notification_source_real_add_notification (ShellNotificationSource *source,
                                                 ShellNotification       *notification)
{
  ShellNotificationSourcePrivate *priv =
    shell_notification_source_get_instance_private (source);

  if (g_ptr_array_find (priv->notifications, notification, NULL))
    return;

  while (priv->notifications->len >= MAX_NOTIFICATIONS_PER_SOURCE)
    shell_notification_destroy (priv->notifications->pdata[0],
                                SHELL_NOTIFICATION_DESTROYED_REASON_EXPIRED);

  g_signal_connect_object (notification, "destroy",
                           G_CALLBACK (on_notification_destroy), source, 0);
  g_signal_connect_object (notification, "notify::acknowledged",
                           G_CALLBACK (on_notification_acknowledged), source, 0);
  g_signal_connect_object (notification, "notify::privacy-scope",
                           G_CALLBACK (on_notification_privacy_scope), source, 0);
  g_ptr_array_add (priv->notifications, g_object_ref (notification));
  notification_set_posted (notification);

  g_signal_emit (source, s_signals[S_NOTIFICATION_ADDED], 0, notification);
  g_signal_emit (source, s_signals[S_NOTIFICATION_REQUEST_BANNER], 0, notification);
  source_count_updated (source);
}

static void
shell_notification_source_real_open (ShellNotificationSource *source)
{
}

static void
shell_notification_source_constructed (GObject *object)
{
  ShellNotificationSourcePrivate *priv =
    shell_notification_source_get_instance_private (SHELL_NOTIFICATION_SOURCE (object));

  G_OBJECT_CLASS (shell_notification_source_parent_class)->constructed (object);

  if (!priv->policy)
    priv->policy = shell_notification_policy_new_generic ();
}

static void
shell_notification_source_dispose (GObject *object)
{
  ShellNotificationSourcePrivate *priv =
    shell_notification_source_get_instance_private (SHELL_NOTIFICATION_SOURCE (object));

  if (priv->notifications)
    {
      guint i;

      for (i = 0; i < priv->notifications->len; i++)
        g_signal_handlers_disconnect_by_data (priv->notifications->pdata[i], object);
      g_ptr_array_set_size (priv->notifications, 0);
    }

  if (priv->policy)
    shell_notification_policy_destroy (priv->policy);
  g_clear_object (&priv->policy);

  G_OBJECT_CLASS (shell_notification_source_parent_class)->dispose (object);
}

static void
shell_notification_source_finalize (GObject *object)
{
  ShellNotificationSourcePrivate *priv =
    shell_notification_source_get_instance_private (SHELL_NOTIFICATION_SOURCE (object));

  g_clear_pointer (&priv->notifications, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_notification_source_parent_class)->finalize (object);
}

static void
shell_notification_source_set_property (GObject      *object,
                                        guint         prop_id,
                                        const GValue *value,
                                        GParamSpec   *pspec)
{
  ShellNotificationSource *source = SHELL_NOTIFICATION_SOURCE (object);

  switch (prop_id)
    {
    case S_PROP_POLICY:
      shell_notification_source_set_policy (source, g_value_get_object (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_source_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  ShellNotificationSource *source = SHELL_NOTIFICATION_SOURCE (object);

  switch (prop_id)
    {
    case S_PROP_POLICY:
      g_value_set_object (value, shell_notification_source_get_policy (source));
      break;
    case S_PROP_COUNT:
      g_value_set_int (value, shell_notification_source_get_count (source));
      break;
    case S_PROP_UNSEEN_COUNT:
      g_value_set_int (value, shell_notification_source_get_unseen_count (source));
      break;
    case S_PROP_NARROWEST_PRIVACY_SCOPE:
      g_value_set_enum (value,
                        shell_notification_source_get_narrowest_privacy_scope (source));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_notification_source_class_init (ShellNotificationSourceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_notification_source_constructed;
  object_class->dispose = shell_notification_source_dispose;
  object_class->finalize = shell_notification_source_finalize;
  object_class->set_property = shell_notification_source_set_property;
  object_class->get_property = shell_notification_source_get_property;

  klass->open = shell_notification_source_real_open;
  klass->add_notification = shell_notification_source_real_add_notification;

  s_props[S_PROP_POLICY] =
    g_param_spec_object ("policy", NULL, NULL, SHELL_TYPE_NOTIFICATION_POLICY,
                         G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY |
                         G_PARAM_STATIC_STRINGS);
  s_props[S_PROP_COUNT] =
    g_param_spec_int ("count", NULL, NULL, 0, G_MAXINT32, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  s_props[S_PROP_UNSEEN_COUNT] =
    g_param_spec_int ("unseen-count", NULL, NULL, 0, G_MAXINT32, 0,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  s_props[S_PROP_NARROWEST_PRIVACY_SCOPE] =
    g_param_spec_enum ("narrowest-privacy-scope", NULL, NULL,
                       SHELL_TYPE_NOTIFICATION_PRIVACY_SCOPE,
                       SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM,
                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, S_N_PROPS, s_props);

  s_signals[S_DESTROY] =
    g_signal_new ("destroy", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
  s_signals[S_NOTIFICATION_ADDED] =
    g_signal_new ("notification-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION);
  s_signals[S_NOTIFICATION_REMOVED] =
    g_signal_new ("notification-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION);
  s_signals[S_NOTIFICATION_REQUEST_BANNER] =
    g_signal_new ("notification-request-banner", G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION);
}

static void
shell_notification_source_init (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv =
    shell_notification_source_get_instance_private (source);

  priv->notifications = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * shell_notification_source_new:
 * @title: (nullable): the title
 * @icon_name: (nullable): a themed icon name
 *
 * Returns: (transfer full): a new source with a generic policy
 */
ShellNotificationSource *
shell_notification_source_new (const char *title,
                               const char *icon_name)
{
  return g_object_new (SHELL_TYPE_NOTIFICATION_SOURCE,
                       "title", title,
                       "icon-name", icon_name,
                       NULL);
}

/**
 * shell_notification_source_get_policy:
 * @source: a #ShellNotificationSource
 *
 * Returns: (transfer none): the policy
 */
ShellNotificationPolicy *
shell_notification_source_get_policy (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source), NULL);

  priv = shell_notification_source_get_instance_private (source);
  return priv->policy;
}

/**
 * shell_notification_source_set_policy:
 * @source: a #ShellNotificationSource
 * @policy: (nullable): the new policy; the old one is destroyed
 */
void
shell_notification_source_set_policy (ShellNotificationSource *source,
                                      ShellNotificationPolicy *policy)
{
  ShellNotificationSourcePrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source));

  priv = shell_notification_source_get_instance_private (source);
  if (priv->policy == policy)
    return;

  if (priv->policy)
    shell_notification_policy_destroy (priv->policy);
  g_set_object (&priv->policy, policy);
  g_object_notify_by_pspec (G_OBJECT (source), s_props[S_PROP_POLICY]);
}

int
shell_notification_source_get_count (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source), 0);

  priv = shell_notification_source_get_instance_private (source);
  return priv->notifications->len;
}

int
shell_notification_source_get_unseen_count (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv;
  int count = 0;
  guint i;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source), 0);

  priv = shell_notification_source_get_instance_private (source);
  for (i = 0; i < priv->notifications->len; i++)
    {
      if (!shell_notification_get_acknowledged (priv->notifications->pdata[i]))
        count++;
    }

  return count;
}

/**
 * shell_notification_source_get_narrowest_privacy_scope:
 * @source: a #ShellNotificationSource
 *
 * Returns: %SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM if every notification
 *   is about the system, else %SHELL_NOTIFICATION_PRIVACY_SCOPE_USER
 */
ShellNotificationPrivacyScope
shell_notification_source_get_narrowest_privacy_scope (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv;
  guint i;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source),
                        SHELL_NOTIFICATION_PRIVACY_SCOPE_USER);

  priv = shell_notification_source_get_instance_private (source);
  for (i = 0; i < priv->notifications->len; i++)
    {
      if (shell_notification_get_privacy_scope (priv->notifications->pdata[i]) !=
          SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM)
        return SHELL_NOTIFICATION_PRIVACY_SCOPE_USER;
    }

  return SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM;
}

/**
 * shell_notification_source_get_notifications:
 * @source: a #ShellNotificationSource
 *
 * Returns: (transfer container) (element-type ShellNotification): the
 *   notifications, oldest first
 */
GList *
shell_notification_source_get_notifications (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv;
  GList *list = NULL;
  guint i;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source), NULL);

  priv = shell_notification_source_get_instance_private (source);
  for (i = priv->notifications->len; i > 0; i--)
    list = g_list_prepend (list, priv->notifications->pdata[i - 1]);

  return list;
}

/**
 * shell_notification_source_add_notification:
 * @source: a #ShellNotificationSource
 * @notification: a notification of @source
 *
 * Adds @notification and requests a banner for it. The oldest
 * notifications expire when the source holds too many.
 */
void
shell_notification_source_add_notification (ShellNotificationSource *source,
                                            ShellNotification       *notification)
{
  ShellNotificationSourcePrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source));
  g_return_if_fail (SHELL_IS_NOTIFICATION (notification));

  priv = shell_notification_source_get_instance_private (source);
  if (priv->destroyed)
    return;

  g_object_ref (source);
  priv->adding++;
  SHELL_NOTIFICATION_SOURCE_GET_CLASS (source)->add_notification (source, notification);
  priv->adding--;

  if (!priv->adding && !priv->in_destruction && priv->notifications->len == 0)
    shell_notification_source_destroy (source,
                                       SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
  g_object_unref (source);
}

/**
 * shell_notification_source_open:
 * @source: a #ShellNotificationSource
 *
 * Opens whatever the source stands for, e.g. its app.
 */
void
shell_notification_source_open (ShellNotificationSource *source)
{
  g_return_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source));

  SHELL_NOTIFICATION_SOURCE_GET_CLASS (source)->open (source);
}

/**
 * shell_notification_source_destroy:
 * @source: a #ShellNotificationSource
 * @reason: passed on to the source's notifications
 *
 * Destroys all notifications, then the source.
 */
void
shell_notification_source_destroy (ShellNotificationSource          *source,
                                   ShellNotificationDestroyedReason  reason)
{
  ShellNotificationSourcePrivate *priv;

  g_return_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source));

  priv = shell_notification_source_get_instance_private (source);
  if (priv->destroyed)
    return;

  priv->in_destruction = TRUE;
  g_object_ref (source);

  while (priv->notifications->len > 0)
    shell_notification_destroy (priv->notifications->pdata[0], reason);

  priv->destroyed = TRUE;
  g_signal_emit (source, s_signals[S_DESTROY], 0, (guint) reason);
  g_object_run_dispose (G_OBJECT (source));
  g_object_unref (source);
}

void
shell_notification_source_destroy_non_resident_notifications (ShellNotificationSource *source)
{
  ShellNotificationSourcePrivate *priv;
  int i;

  g_return_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source));

  priv = shell_notification_source_get_instance_private (source);
  g_object_ref (source);
  for (i = (int) priv->notifications->len - 1; i >= 0; i--)
    {
      /* Destroying the last notification destroys the source */
      if (priv->destroyed || i >= (int) priv->notifications->len)
        break;

      if (!shell_notification_get_resident (priv->notifications->pdata[i]))
        shell_notification_destroy (priv->notifications->pdata[i],
                                    SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
    }
  g_object_unref (source);
}

/* ShellNotificationManager */

struct _ShellNotificationManager
{
  GObject parent_instance;

  GPtrArray *known;   /* sources added, enabled or not */
  GPtrArray *enabled; /* sources whose policy allows them */
  ShellNotificationSource *system_source;
};

G_DEFINE_FINAL_TYPE (ShellNotificationManager, shell_notification_manager, G_TYPE_OBJECT)

enum
{
  M_SOURCE_ADDED,
  M_SOURCE_REMOVED,
  M_POLICY_CHANGED,
  M_N_SIGNALS
};

static guint m_signals[M_N_SIGNALS];

static void
manager_disable (ShellNotificationManager *manager,
                 ShellNotificationSource  *source)
{
  if (!g_ptr_array_remove (manager->enabled, source))
    return;

  g_signal_emit (manager, m_signals[M_SOURCE_REMOVED], 0, source);
}

static void
manager_sync_enabled (ShellNotificationManager *manager,
                      ShellNotificationSource  *source)
{
  ShellNotificationPolicy *policy = shell_notification_source_get_policy (source);
  gboolean was_enabled = g_ptr_array_find (manager->enabled, source, NULL);
  gboolean should_be_enabled = policy && shell_notification_policy_get_enable (policy);

  if (was_enabled == should_be_enabled)
    return;

  if (should_be_enabled)
    {
      g_ptr_array_add (manager->enabled, source);
      g_signal_emit (manager, m_signals[M_SOURCE_ADDED], 0, source);
    }
  else
    {
      manager_disable (manager, source);
    }
}

static void
on_source_policy_notify (ShellNotificationPolicy  *policy,
                         GParamSpec               *pspec,
                         ShellNotificationManager *manager)
{
  guint i;

  for (i = 0; i < manager->known->len; i++)
    {
      ShellNotificationSource *source = manager->known->pdata[i];

      if (shell_notification_source_get_policy (source) != policy)
        continue;

      if (pspec == pol_props[POL_PROP_ENABLE])
        manager_sync_enabled (manager, source);
      g_signal_emit (manager, m_signals[M_POLICY_CHANGED], 0, source);
      break;
    }
}

static void
manager_watch_policy (ShellNotificationManager *manager,
                      ShellNotificationSource  *source)
{
  ShellNotificationPolicy *policy = shell_notification_source_get_policy (source);

  if (!policy)
    return;

  shell_notification_policy_store (policy);
  g_signal_connect_object (policy, "notify",
                           G_CALLBACK (on_source_policy_notify), manager, 0);
}

static void
on_source_policy_replaced (ShellNotificationSource  *source,
                           GParamSpec               *pspec,
                           ShellNotificationManager *manager)
{
  manager_watch_policy (manager, source);
  manager_sync_enabled (manager, source);
  g_signal_emit (manager, m_signals[M_POLICY_CHANGED], 0, source);
}

static void
on_source_destroy (ShellNotificationSource  *source,
                   guint                     reason,
                   ShellNotificationManager *manager)
{
  ShellNotificationPolicy *policy = shell_notification_source_get_policy (source);

  g_object_ref (source);

  if (policy)
    g_signal_handlers_disconnect_by_data (policy, manager);
  g_signal_handlers_disconnect_by_data (source, manager);

  manager_disable (manager, source);
  g_ptr_array_remove (manager->known, source);

  g_object_unref (source);
}

static void
shell_notification_manager_dispose (GObject *object)
{
  ShellNotificationManager *manager = SHELL_NOTIFICATION_MANAGER (object);

  g_clear_pointer (&manager->enabled, g_ptr_array_unref);
  g_clear_pointer (&manager->known, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_notification_manager_parent_class)->dispose (object);
}

static void
shell_notification_manager_class_init (ShellNotificationManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_notification_manager_dispose;

  /**
   * ShellNotificationManager::source-added:
   * @manager: the manager
   * @source: a source that became enabled
   */
  m_signals[M_SOURCE_ADDED] =
    g_signal_new ("source-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_SOURCE);
  /**
   * ShellNotificationManager::source-removed:
   * @manager: the manager
   * @source: a source that was destroyed or disabled
   */
  m_signals[M_SOURCE_REMOVED] =
    g_signal_new ("source-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_SOURCE);
  /**
   * ShellNotificationManager::policy-changed:
   * @manager: the manager
   * @source: the source whose policy changed
   */
  m_signals[M_POLICY_CHANGED] =
    g_signal_new ("policy-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 1, SHELL_TYPE_NOTIFICATION_SOURCE);
}

static void
shell_notification_manager_init (ShellNotificationManager *manager)
{
  manager->known = g_ptr_array_new_with_free_func (g_object_unref);
  manager->enabled = g_ptr_array_new ();
}

/**
 * shell_notification_manager_get_default:
 *
 * Returns: (transfer none): the notification manager
 */
ShellNotificationManager *
shell_notification_manager_get_default (void)
{
  static ShellNotificationManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_NOTIFICATION_MANAGER, NULL);

  return instance;
}

/**
 * shell_notification_manager_add:
 * @manager: a #ShellNotificationManager
 * @source: a source
 *
 * Starts showing @source's notifications, as long as its policy allows.
 * The source is kept until it is destroyed.
 */
void
shell_notification_manager_add (ShellNotificationManager *manager,
                                ShellNotificationSource  *source)
{
  g_return_if_fail (SHELL_IS_NOTIFICATION_MANAGER (manager));
  g_return_if_fail (SHELL_IS_NOTIFICATION_SOURCE (source));

  if (g_ptr_array_find (manager->known, source, NULL))
    {
      g_warning ("Trying to re-add source %s",
                 shell_message_source_get_title (SHELL_MESSAGE_SOURCE (source)));
      return;
    }

  g_ptr_array_add (manager->known, g_object_ref (source));
  g_signal_connect_object (source, "destroy",
                           G_CALLBACK (on_source_destroy), manager, 0);
  g_signal_connect_object (source, "notify::policy",
                           G_CALLBACK (on_source_policy_replaced), manager, 0);

  manager_watch_policy (manager, source);
  manager_sync_enabled (manager, source);
}

/**
 * shell_notification_manager_contains:
 * @manager: a #ShellNotificationManager
 * @source: a source
 *
 * Returns: whether @source is added and enabled
 */
gboolean
shell_notification_manager_contains (ShellNotificationManager *manager,
                                     ShellNotificationSource  *source)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_MANAGER (manager), FALSE);

  return g_ptr_array_find (manager->enabled, source, NULL);
}

/**
 * shell_notification_manager_get_sources:
 * @manager: a #ShellNotificationManager
 *
 * Returns: (transfer container) (element-type ShellNotificationSource): the
 *   enabled sources
 */
GList *
shell_notification_manager_get_sources (ShellNotificationManager *manager)
{
  GList *list = NULL;
  guint i;

  g_return_val_if_fail (SHELL_IS_NOTIFICATION_MANAGER (manager), NULL);

  for (i = manager->enabled->len; i > 0; i--)
    list = g_list_prepend (list, manager->enabled->pdata[i - 1]);

  return list;
}

static void
on_system_source_destroy (ShellNotificationSource  *source,
                          guint                     reason,
                          ShellNotificationManager *manager)
{
  if (manager->system_source == source)
    g_clear_object (&manager->system_source);
}

/**
 * shell_notification_manager_get_system_source:
 * @manager: a #ShellNotificationManager
 *
 * Returns: (transfer none): the source for system notifications, created
 *   on demand
 */
ShellNotificationSource *
shell_notification_manager_get_system_source (ShellNotificationManager *manager)
{
  g_return_val_if_fail (SHELL_IS_NOTIFICATION_MANAGER (manager), NULL);

  if (!manager->system_source)
    {
      manager->system_source =
        shell_notification_source_new (_("System"), "cog-wheel-symbolic");
      g_signal_connect_object (manager->system_source, "destroy",
                               G_CALLBACK (on_system_source_destroy), manager, 0);
      shell_notification_manager_add (manager, manager->system_source);
    }

  return manager->system_source;
}
