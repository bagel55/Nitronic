/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * System actions: power off, restart, suspend, lock, log out, switch user,
 * screen rotation lock and the screenshot UI. Tracks whether each one is
 * available (session mode, lockdown settings, polkit through the session
 * manager, accounts) for the system menu and the search results, and carries
 * them out.
 *
 * Locking and the screenshot UI are carried out by whoever handles the
 * ::lock-screen and ::open-screenshot-ui signals.
 * Replaces js/misc/systemActions.js.
 */

#include "config.h"

#include <act/act.h>
#include <clutter/clutter.h>
#include <gio/gio.h>
#include <gdm/gdm-sessions.h>
#include <gdm/gdm-user-switching.h>
#include <glib/gi18n-lib.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>

#include "shell-global.h"
#include "shell-login-manager.h"
#include "shell-session-mode.h"
#include "shell-system-actions.h"
#include "shell-schemas.h"

#define LOGIN_SCREEN_SCHEMA "io.github.bagel55.Nitronic.Greeter"
#define TOUCHSCREEN_SCHEMA "io.github.bagel55.Nitronic.Daemon.peripherals.touchscreen"

#define DISABLE_USER_SWITCH_KEY "disable-user-switching"
#define DISABLE_LOCK_SCREEN_KEY "disable-lock-screen"
#define DISABLE_LOG_OUT_KEY "disable-log-out"
#define DISABLE_RESTART_KEY "disable-restart-buttons"
#define RESTART_ENABLED_KEY "restart-enabled"
#define ALWAYS_SHOW_LOG_OUT_KEY "always-show-log-out"
#define ORIENTATION_LOCK_KEY "orientation-lock"

/* logind's answers also rest on what never notifies (masked suspend or
 * power off targets, sleep.conf, the kernel's sleep states): an answer older
 * than this is asked again at the next showing */
#define CAPABILITIES_MAX_AGE_US (10 * 60 * G_USEC_PER_SEC)

/* org.gnome.SessionManager availability */
enum
{
  AVAILABILITY_UNAVAILABLE = 0,
  AVAILABILITY_BLOCKED = 1,
  AVAILABILITY_CHALLENGE = 2,
  AVAILABILITY_AVAILABLE = 3,
};

typedef enum
{
  ACTION_POWER_OFF,
  ACTION_RESTART,
  ACTION_LOCK_SCREEN,
  ACTION_LOGOUT,
  ACTION_SUSPEND,
  ACTION_SWITCH_USER,
  ACTION_LOCK_ORIENTATION,
  ACTION_SCREENSHOT_UI,
  N_ACTIONS
} ActionId;

static const char * const action_ids[N_ACTIONS] = {
  SHELL_SYSTEM_ACTION_POWER_OFF,
  SHELL_SYSTEM_ACTION_RESTART,
  SHELL_SYSTEM_ACTION_LOCK_SCREEN,
  SHELL_SYSTEM_ACTION_LOGOUT,
  SHELL_SYSTEM_ACTION_SUSPEND,
  SHELL_SYSTEM_ACTION_SWITCH_USER,
  SHELL_SYSTEM_ACTION_LOCK_ORIENTATION,
  SHELL_SYSTEM_ACTION_SCREENSHOT_UI,
};

typedef struct
{
  const char *name;
  const char *icon_name;
  GPtrArray *keywords; /* folded tokens */
  gboolean available;
} Action;

typedef struct
{
  gboolean can_have;
  gboolean needs_auth;
} Capability;

struct _ShellSystemActions
{
  GObject parent_instance;

  Action actions[N_ACTIONS];

  Capability power_off;
  Capability reboot;
  Capability suspend;

  GSettings *login_screen_settings;
  GSettings *lockdown_settings;
  GSettings *orientation_settings;
  GSettings *screensaver_settings;

  GDBusConnection *session;      /* the session manager's bus */
  GDBusConnection *system_bus;
  guint logind_subscription;
  guint polkit_subscription;
  guint session_watch;
  char *session_manager_owner;   /* its unique name when last seen */
  guint queries_pending;
  gboolean answered;             /* the session manager has answered once */
  gboolean capabilities_stale;   /* asked again at the next force_update */
  gint64 capabilities_asked;     /* monotonic time they were last asked */
  GCancellable *cancellable;
  ActUserManager *user_manager;
  ActUser *user;
  MetaMonitorManager *monitor_manager;
  ShellSessionMode *session_mode;

  gboolean can_lock;
};

enum
{
  PROP_0,
  PROP_CAN_POWER_OFF,
  PROP_CAN_RESTART,
  PROP_CAN_SUSPEND,
  PROP_CAN_LOCK_SCREEN,
  PROP_CAN_SWITCH_USER,
  PROP_CAN_LOGOUT,
  PROP_CAN_LOCK_ORIENTATION,
  PROP_ORIENTATION_LOCK_ICON,
  N_PROPS
};

enum
{
  ACTIVATED,
  LOCK_SCREEN,
  OPEN_SCREENSHOT_UI,
  N_SIGNALS
};

static GParamSpec *props[N_PROPS];
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellSystemActions, shell_system_actions, G_TYPE_OBJECT)

static const int action_props[N_ACTIONS] = {
  [ACTION_POWER_OFF] = PROP_CAN_POWER_OFF,
  [ACTION_RESTART] = PROP_CAN_RESTART,
  [ACTION_LOCK_SCREEN] = PROP_CAN_LOCK_SCREEN,
  [ACTION_LOGOUT] = PROP_CAN_LOGOUT,
  [ACTION_SUSPEND] = PROP_CAN_SUSPEND,
  [ACTION_SWITCH_USER] = PROP_CAN_SWITCH_USER,
  [ACTION_LOCK_ORIENTATION] = PROP_CAN_LOCK_ORIENTATION,
  [ACTION_SCREENSHOT_UI] = PROP_0,
};

static void
set_available (ShellSystemActions *self,
               ActionId            action,
               gboolean            available)
{
  self->actions[action].available = available;

  if (action_props[action] != PROP_0)
    g_object_notify_by_pspec (G_OBJECT (self), props[action_props[action]]);
}

static GPtrArray *
tokenize_keywords (const char *keywords)
{
  GPtrArray *tokens = g_ptr_array_new_with_free_func (g_free);
  g_auto (GStrv) split = g_strsplit (keywords, ";", -1);

  for (int i = 0; split[i]; i++)
    {
      g_auto (GStrv) ascii = NULL;
      g_auto (GStrv) folded = g_str_tokenize_and_fold (split[i], NULL, &ascii);

      for (int j = 0; folded[j]; j++)
        g_ptr_array_add (tokens, g_strdup (folded[j]));
      for (int j = 0; ascii && ascii[j]; j++)
        g_ptr_array_add (tokens, g_strdup (ascii[j]));
    }

  return tokens;
}

/* Availability */

static gboolean
is_locked (ShellSystemActions *self)
{
  return shell_session_mode_get_is_locked (self->session_mode);
}

static gboolean
is_greeter (ShellSystemActions *self)
{
  return shell_session_mode_get_is_greeter (self->session_mode);
}

static void
update_lock_screen (ShellSystemActions *self)
{
  gboolean show = !is_locked (self) && !is_greeter (self);
  gboolean allow = !g_settings_get_boolean (self->lockdown_settings, DISABLE_LOCK_SCREEN_KEY);

  set_available (self, ACTION_LOCK_SCREEN, show && allow && self->can_lock);
}

static gboolean
restart_disabled (ShellSystemActions *self,
                  gboolean            needs_auth)
{
  return (is_locked (self) &&
          !g_settings_get_boolean (self->screensaver_settings, RESTART_ENABLED_KEY)) ||
         (is_locked (self) && needs_auth) ||
         (is_greeter (self) &&
          g_settings_get_boolean (self->login_screen_settings, DISABLE_RESTART_KEY));
}

static void
update_power_off (ShellSystemActions *self)
{
  set_available (self, ACTION_POWER_OFF,
                 self->power_off.can_have && !restart_disabled (self, self->power_off.needs_auth));
}

static void
update_reboot (ShellSystemActions *self)
{
  set_available (self, ACTION_RESTART,
                 self->reboot.can_have && !restart_disabled (self, self->reboot.needs_auth));
}

static void
update_suspend (ShellSystemActions *self)
{
  gboolean disabled = (is_locked (self) && self->suspend.needs_auth) ||
                      (is_greeter (self) &&
                       g_settings_get_boolean (self->login_screen_settings, DISABLE_RESTART_KEY));

  set_available (self, ACTION_SUSPEND, self->suspend.can_have && !disabled);
}

static gboolean
user_manager_has_multiple_users (ShellSystemActions *self)
{
  gboolean multiple = FALSE;

  g_object_get (self->user_manager, "has-multiple-users", &multiple, NULL);
  return multiple;
}

static void
update_switch_user (ShellSystemActions *self)
{
  gboolean allow = !g_settings_get_boolean (self->lockdown_settings, DISABLE_USER_SWITCH_KEY);
  gboolean multi_user = act_user_manager_can_switch (self->user_manager) &&
                        user_manager_has_multiple_users (self);
  gboolean show = !is_locked (self) && !is_greeter (self);

  set_available (self, ACTION_SWITCH_USER, allow && multi_user && show);
}

static void
update_logout (ShellSystemActions *self)
{
  gboolean allow = !g_settings_get_boolean (self->lockdown_settings, DISABLE_LOG_OUT_KEY);
  gboolean always = g_settings_get_boolean (shell_global_get_settings (shell_global_get ()),
                                            ALWAYS_SHOW_LOG_OUT_KEY);
  gboolean system_account = act_user_is_system_account (self->user);
  gboolean local_account = act_user_is_local_account (self->user);
  gboolean multi_user = user_manager_has_multiple_users (self);
  g_auto (GStrv) sessions = gdm_get_session_ids ();
  gboolean multi_session = sessions && g_strv_length (sessions) > 1;
  gboolean show = !is_locked (self) && !is_greeter (self);

  set_available (self, ACTION_LOGOUT,
                 allow && show &&
                 (always || multi_user || multi_session || system_account || !local_account));
}

static void
update_multi_user (ShellSystemActions *self)
{
  update_logout (self);
  update_switch_user (self);
}

static void
update_orientation_lock (ShellSystemActions *self)
{
  set_available (self, ACTION_LOCK_ORIENTATION,
                 meta_monitor_manager_get_panel_orientation_managed (self->monitor_manager));
}

static void
update_orientation_lock_status (ShellSystemActions *self)
{
  Action *action = &self->actions[ACTION_LOCK_ORIENTATION];
  gboolean locked = g_settings_get_boolean (self->orientation_settings, ORIENTATION_LOCK_KEY);

  /* Translators: The name of the lock orientation action in search and in
   * the system status menu */
  action->name = locked ? C_("search-result", "Unlock Screen Rotation")
                        : C_("search-result", "Lock Screen Rotation");
  action->icon_name = locked ? "rotation-locked-symbolic" : "rotation-allowed-symbolic";

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ORIENTATION_LOCK_ICON]);
}

static void
session_updated (ShellSystemActions *self)
{
  update_lock_screen (self);
  update_power_off (self);
  update_reboot (self);
  update_suspend (self);
  update_multi_user (self);
}

typedef struct
{
  ShellSystemActions *self;
  Capability *capability;
  void (*update) (ShellSystemActions *self);
} CapabilityQuery;

static void
on_capability (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  CapabilityQuery *query = user_data;
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;

  ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_free (query);
      return;
    }

  query->self->queries_pending--;
  /* A failed answer is asked again at the next showing; a session manager
   * not running yet when asked, when it comes (on_session_manager_appeared,
   * or here if it came while the call was failing) */
  if (ret)
    query->self->answered = TRUE;
  else if (!g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) ||
           query->self->session_manager_owner)
    query->self->capabilities_stale = TRUE;

  if (ret)
    {
      guint32 availability;

      g_variant_get (ret, "(u)", &availability);
      query->capability->can_have = availability != AVAILABILITY_UNAVAILABLE;
      query->capability->needs_auth = availability == AVAILABILITY_CHALLENGE;
    }
  else
    {
      query->capability->can_have = FALSE;
      query->capability->needs_auth = FALSE;
    }

  query->update (query->self);
  g_free (query);
}

static void
query_capability (ShellSystemActions *self,
                  const char         *method,
                  Capability         *capability,
                  void              (*update) (ShellSystemActions *self))
{
  CapabilityQuery *query;

  if (!self->session)
    {
      capability->can_have = FALSE;
      capability->needs_auth = FALSE;
      update (self);
      return;
    }

  query = g_new0 (CapabilityQuery, 1);
  query->self = self;
  query->capability = capability;
  query->update = update;
  self->queries_pending++;
  g_dbus_connection_call (self->session, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                          "org.gnome.SessionManager", method, NULL, G_VARIANT_TYPE ("(u)"),
                          G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable, on_capability, query);
}

static gboolean
changes_block_inhibited (GVariant *parameters)
{
  g_autoptr (GVariant) changed = NULL;
  g_autoptr (GVariant) value = NULL;
  g_autofree const char **invalidated = NULL;

  if (!g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(sa{sv}as)")))
    return FALSE;
  g_variant_get (parameters, "(&s@a{sv}^a&s)", NULL, &changed, &invalidated);
  value = g_variant_lookup_value (changed, "BlockInhibited", NULL);
  return value || g_strv_contains (invalidated, "BlockInhibited");
}

/* What logind's answers rest on changed: polkit's authorizations (its
 * Changed also relays logind's session changes), the sessions and users
 * logged in (power off with another user's session needs authentication),
 * or the block inhibitors. logind's other property changes (idle hints,
 * at every break) leave them as they were. */
static void
on_capabilities_changed (GDBusConnection *connection,
                         const char      *sender_name,
                         const char      *object_path,
                         const char      *interface_name,
                         const char      *signal_name,
                         GVariant        *parameters,
                         gpointer         user_data)
{
  ShellSystemActions *self = user_data;

  if (g_strcmp0 (interface_name, "org.freedesktop.DBus.Properties") == 0)
    {
      if (!changes_block_inhibited (parameters))
        return;
    }
  else if (g_strcmp0 (interface_name, "org.freedesktop.login1.Manager") == 0 &&
           !g_str_has_prefix (signal_name, "Session") && !g_str_has_prefix (signal_name, "User"))
    return;
  self->capabilities_stale = TRUE;
}

/* Another session manager than the one that answered (a restart), or the
 * first one after an answer that found none */
static void
on_session_manager_appeared (GDBusConnection *connection,
                             const char      *name,
                             const char      *name_owner,
                             gpointer         user_data)
{
  ShellSystemActions *self = user_data;

  if (self->session_manager_owner ? g_strcmp0 (self->session_manager_owner, name_owner) != 0
                                  : !self->answered && self->queries_pending == 0)
    self->capabilities_stale = TRUE;
  g_free (self->session_manager_owner);
  self->session_manager_owner = g_strdup (name_owner);
}

static void
update_have_shutdown (ShellSystemActions *self)
{
  query_capability (self, "CanShutdown", &self->power_off, update_power_off);
}

static void
update_have_reboot (ShellSystemActions *self)
{
  query_capability (self, "CanReboot", &self->reboot, update_reboot);
}

static void
update_have_suspend (ShellSystemActions *self)
{
  query_capability (self, "CanSuspend", &self->suspend, update_suspend);
}

static void
update_have_restart (ShellSystemActions *self)
{
  update_have_shutdown (self);
  update_have_reboot (self);
}

/**
 * shell_system_actions_force_update:
 * @self: a #ShellSystemActions
 *
 * Brings up to date whether power off, restart and suspend are available,
 * for callers about to show them. The session manager answers from
 * logind, whose answers change with polkit's authorizations and with the
 * sessions logged in (another user's session makes power off need
 * authentication): both notify, so the session manager is asked again
 * after one of them changed, after a failed answer, or once the answer is
 * ten minutes old, for what logind reads that never notifies.
 */
void
shell_system_actions_force_update (ShellSystemActions *self)
{
  gint64 now;

  g_return_if_fail (SHELL_IS_SYSTEM_ACTIONS (self));

  now = g_get_monotonic_time ();
  if (!self->capabilities_stale && now - self->capabilities_asked < CAPABILITIES_MAX_AGE_US)
    return;
  self->capabilities_stale = FALSE;
  self->capabilities_asked = now;

  update_have_shutdown (self);
  update_have_reboot (self);
  update_have_suspend (self);
}

/* GObject */

static void
shell_system_actions_dispose (GObject *object)
{
  ShellSystemActions *self = SHELL_SYSTEM_ACTIONS (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_handle_id (&self->session_watch, g_bus_unwatch_name);
  g_clear_pointer (&self->session_manager_owner, g_free);
  if (self->logind_subscription)
    g_dbus_connection_signal_unsubscribe (self->system_bus, self->logind_subscription);
  if (self->polkit_subscription)
    g_dbus_connection_signal_unsubscribe (self->system_bus, self->polkit_subscription);
  self->logind_subscription = self->polkit_subscription = 0;
  g_clear_object (&self->system_bus);
  g_clear_object (&self->session);
  g_clear_object (&self->login_screen_settings);
  g_clear_object (&self->lockdown_settings);
  g_clear_object (&self->orientation_settings);
  g_clear_object (&self->screensaver_settings);
  if (self->user)
    g_signal_handlers_disconnect_by_data (self->user, self);
  g_clear_object (&self->user);
  if (self->user_manager)
    g_signal_handlers_disconnect_by_data (self->user_manager, self);
  g_clear_object (&self->user_manager);

  for (int i = 0; i < N_ACTIONS; i++)
    g_clear_pointer (&self->actions[i].keywords, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_system_actions_parent_class)->dispose (object);
}

static void
shell_system_actions_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellSystemActions *self = SHELL_SYSTEM_ACTIONS (object);

  switch (prop_id)
    {
    case PROP_CAN_POWER_OFF:
      g_value_set_boolean (value, self->actions[ACTION_POWER_OFF].available);
      break;
    case PROP_CAN_RESTART:
      g_value_set_boolean (value, self->actions[ACTION_RESTART].available);
      break;
    case PROP_CAN_SUSPEND:
      g_value_set_boolean (value, self->actions[ACTION_SUSPEND].available);
      break;
    case PROP_CAN_LOCK_SCREEN:
      g_value_set_boolean (value, self->actions[ACTION_LOCK_SCREEN].available);
      break;
    case PROP_CAN_SWITCH_USER:
      g_value_set_boolean (value, self->actions[ACTION_SWITCH_USER].available);
      break;
    case PROP_CAN_LOGOUT:
      g_value_set_boolean (value, self->actions[ACTION_LOGOUT].available);
      break;
    case PROP_CAN_LOCK_ORIENTATION:
      g_value_set_boolean (value, self->actions[ACTION_LOCK_ORIENTATION].available);
      break;
    case PROP_ORIENTATION_LOCK_ICON:
      g_value_set_string (value, self->actions[ACTION_LOCK_ORIENTATION].icon_name);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_system_actions_class_init (ShellSystemActionsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  const GParamFlags flags = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY;

  object_class->dispose = shell_system_actions_dispose;
  object_class->get_property = shell_system_actions_get_property;

  props[PROP_CAN_POWER_OFF] = g_param_spec_boolean ("can-power-off", NULL, NULL, FALSE, flags);
  props[PROP_CAN_RESTART] = g_param_spec_boolean ("can-restart", NULL, NULL, FALSE, flags);
  props[PROP_CAN_SUSPEND] = g_param_spec_boolean ("can-suspend", NULL, NULL, FALSE, flags);
  props[PROP_CAN_LOCK_SCREEN] = g_param_spec_boolean ("can-lock-screen", NULL, NULL, FALSE, flags);
  props[PROP_CAN_SWITCH_USER] = g_param_spec_boolean ("can-switch-user", NULL, NULL, FALSE, flags);
  props[PROP_CAN_LOGOUT] = g_param_spec_boolean ("can-logout", NULL, NULL, FALSE, flags);
  props[PROP_CAN_LOCK_ORIENTATION] = g_param_spec_boolean ("can-lock-orientation", NULL, NULL, FALSE, flags);
  props[PROP_ORIENTATION_LOCK_ICON] = g_param_spec_string ("orientation-lock-icon", NULL, NULL, NULL, flags);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellSystemActions::activated:
   * @self: the #ShellSystemActions
   * @id: the action's id
   *
   * Emitted when an available action is carried out, before it is. The
   * detail is the action id.
   */
  signals[ACTIVATED] =
    g_signal_new ("activated", G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST | G_SIGNAL_DETAILED,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);

  /**
   * ShellSystemActions::lock-screen:
   * @self: the #ShellSystemActions
   * @animate: whether to animate the shield
   *
   * Asks the screen shield to lock the screen.
   */
  signals[LOCK_SCREEN] =
    g_signal_new ("lock-screen", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);

  /**
   * ShellSystemActions::open-screenshot-ui:
   * @self: the #ShellSystemActions
   * @after_overview: open it once the overview has finished hiding
   *
   * Asks for the screenshot UI.
   */
  signals[OPEN_SCREENSHOT_UI] =
    g_signal_new ("open-screenshot-ui", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
set_action (ShellSystemActions *self,
            ActionId            id,
            const char         *name,
            const char         *icon_name,
            const char         *keywords,
            gboolean            available)
{
  Action *action = &self->actions[id];

  action->name = name;
  action->icon_name = icon_name;
  action->keywords = tokenize_keywords (keywords);
  action->available = available;
}

static void
shell_system_actions_init (ShellSystemActions *self)
{
  self->power_off.can_have = TRUE;
  self->reboot.can_have = TRUE;
  self->suspend.can_have = TRUE;

  set_action (self, ACTION_POWER_OFF,
              /* Translators: The name of the power-off action in search */
              C_("search-result", "Power Off"), "system-shutdown-symbolic",
              /* Translators: A list of keywords that match the power-off action, separated by semicolons */
              _("power off;poweroff;shutdown;halt;stop"), FALSE);
  set_action (self, ACTION_RESTART,
              /* Translators: The name of the restart action in search */
              C_("search-result", "Restart"), "system-reboot-symbolic",
              /* Translators: A list of keywords that match the restart action, separated by semicolons */
              _("reboot;restart;"), FALSE);
  set_action (self, ACTION_LOCK_SCREEN,
              /* Translators: The name of the lock screen action in search */
              C_("search-result", "Lock Screen"), "system-lock-screen-symbolic",
              /* Translators: A list of keywords that match the lock screen action, separated by semicolons */
              _("lock screen"), FALSE);
  set_action (self, ACTION_LOGOUT,
              /* Translators: The name of the logout action in search */
              C_("search-result", "Log Out"), "system-log-out-symbolic",
              /* Translators: A list of keywords that match the logout action, separated by semicolons */
              _("logout;log out;sign off"), FALSE);
  set_action (self, ACTION_SUSPEND,
              /* Translators: The name of the suspend action in search */
              C_("search-result", "Suspend"), "media-playback-pause-symbolic",
              /* Translators: A list of keywords that match the suspend action, separated by semicolons */
              _("suspend;sleep"), FALSE);
  set_action (self, ACTION_SWITCH_USER,
              /* Translators: The name of the switch user action in search */
              C_("search-result", "Switch User"), "system-switch-user-symbolic",
              /* Translators: A list of keywords that match the switch user action, separated by semicolons */
              _("switch user"), FALSE);
  set_action (self, ACTION_LOCK_ORIENTATION, "", "",
              /* Translators: A list of keywords that match the lock orientation action, separated by semicolons */
              _("lock orientation;unlock orientation;screen;rotation"), FALSE);
  set_action (self, ACTION_SCREENSHOT_UI,
              /* Translators: The name of the screenshot UI action in search */
              C_("search-result", "Take a Screenshot"), "record-screen-symbolic",
              /* Translators: A list of keywords that match the screenshot UI action, separated by semicolons */
              _("screenshot;screencast;snip;capture;record"), TRUE);
}

static ShellSystemActions *
system_actions_new (void)
{
  ShellSystemActions *self = g_object_new (SHELL_TYPE_SYSTEM_ACTIONS, NULL);
  ShellGlobal *global = shell_global_get ();
  g_autoptr (GError) error = NULL;

  self->cancellable = g_cancellable_new ();
  self->can_lock = shell_login_manager_can_lock ();

  self->login_screen_settings = g_settings_new (LOGIN_SCREEN_SCHEMA);
  self->lockdown_settings = g_settings_new (LOCKDOWN_SCHEMA);
  self->orientation_settings = g_settings_new (TOUCHSCREEN_SCHEMA);
  self->screensaver_settings = g_settings_new (SCREENSAVER_SCHEMA);

  /* Calls straight on the bus: a proxy would ask for the name's owner,
   * synchronously, at startup */
  self->session = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->session)
    g_warning ("System actions: no session bus: %s", error->message);
  self->capabilities_stale = TRUE;
  if (self->session)
    self->session_watch = g_bus_watch_name_on_connection (self->session, "org.gnome.SessionManager",
                                                          G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                          on_session_manager_appeared, NULL,
                                                          self, NULL);

  self->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
  if (self->system_bus)
    {
      self->logind_subscription =
        g_dbus_connection_signal_subscribe (self->system_bus, "org.freedesktop.login1",
                                            NULL, NULL,
                                            "/org/freedesktop/login1", NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                            on_capabilities_changed, self, NULL);
      self->polkit_subscription =
        g_dbus_connection_signal_subscribe (self->system_bus, "org.freedesktop.PolicyKit1",
                                            "org.freedesktop.PolicyKit1.Authority", "Changed",
                                            "/org/freedesktop/PolicyKit1/Authority", NULL,
                                            G_DBUS_SIGNAL_FLAGS_NONE,
                                            on_capabilities_changed, self, NULL);
    }

  self->monitor_manager = meta_backend_get_monitor_manager (shell_global_get_backend (global));
  self->session_mode = shell_session_mode_get_default ();

  self->user_manager = g_object_ref (act_user_manager_get_default ());
  g_signal_connect_object (self->user_manager, "notify::is-loaded",
                           G_CALLBACK (update_multi_user), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->user_manager, "notify::has-multiple-users",
                           G_CALLBACK (update_multi_user), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->user_manager, "user-added",
                           G_CALLBACK (update_multi_user), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->user_manager, "user-removed",
                           G_CALLBACK (update_multi_user), self, G_CONNECT_SWAPPED);

  self->user = g_object_ref (act_user_manager_get_user (self->user_manager, g_get_user_name ()));
  g_signal_connect_object (self->user, "notify::is-loaded",
                           G_CALLBACK (update_logout), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (self->lockdown_settings, "changed::" DISABLE_USER_SWITCH_KEY,
                           G_CALLBACK (update_switch_user), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->lockdown_settings, "changed::" DISABLE_LOG_OUT_KEY,
                           G_CALLBACK (update_logout), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_settings (global), "changed::" ALWAYS_SHOW_LOG_OUT_KEY,
                           G_CALLBACK (update_logout), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->lockdown_settings, "changed::" DISABLE_LOCK_SCREEN_KEY,
                           G_CALLBACK (update_lock_screen), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->lockdown_settings, "changed::" DISABLE_LOG_OUT_KEY,
                           G_CALLBACK (update_have_restart), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->screensaver_settings, "changed::" RESTART_ENABLED_KEY,
                           G_CALLBACK (update_have_restart), self, G_CONNECT_SWAPPED);

  shell_system_actions_force_update (self);

  g_signal_connect_object (self->orientation_settings, "changed::" ORIENTATION_LOCK_KEY,
                           G_CALLBACK (update_orientation_lock), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->orientation_settings, "changed::" ORIENTATION_LOCK_KEY,
                           G_CALLBACK (update_orientation_lock_status), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->monitor_manager, "monitors-changed",
                           G_CALLBACK (update_orientation_lock), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->monitor_manager, "notify::panel-orientation-managed",
                           G_CALLBACK (update_orientation_lock), self, G_CONNECT_SWAPPED);
  update_orientation_lock (self);
  update_orientation_lock_status (self);

  g_signal_connect_object (self->session_mode, "updated",
                           G_CALLBACK (session_updated), self, G_CONNECT_SWAPPED);
  session_updated (self);

  return self;
}

/**
 * shell_system_actions_get_default:
 *
 * Returns: (transfer none): the #ShellSystemActions singleton
 */
ShellSystemActions *
shell_system_actions_get_default (void)
{
  static ShellSystemActions *instance = NULL;

  if (!instance)
    instance = system_actions_new ();

  return instance;
}

gboolean
shell_system_actions_get_can_lock_screen (ShellSystemActions *self)
{
  return self->actions[ACTION_LOCK_SCREEN].available;
}

static int
lookup_action (const char *id)
{
  for (int i = 0; i < N_ACTIONS; i++)
    {
      if (g_strcmp0 (action_ids[i], id) == 0)
        return i;
    }

  return -1;
}

static gboolean
keywords_match (GPtrArray  *keywords,
                const char *term)
{
  for (guint i = 0; i < keywords->len; i++)
    {
      if (g_str_has_prefix (keywords->pdata[i], term))
        return TRUE;
    }

  return FALSE;
}

/**
 * shell_system_actions_get_matching_actions:
 * @self: a #ShellSystemActions
 * @terms: (array zero-terminated=1): the search terms
 *
 * Returns: (transfer full) (array zero-terminated=1): the ids of the
 *   available actions all of whose terms match a keyword
 */
char **
shell_system_actions_get_matching_actions (ShellSystemActions *self,
                                           const char * const *terms)
{
  g_autoptr (GPtrArray) folded = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *results = g_ptr_array_new ();

  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), NULL);

  for (int i = 0; terms && terms[i]; i++)
    {
      g_auto (GStrv) tokens = g_str_tokenize_and_fold (terms[i], NULL, NULL);

      for (int j = 0; tokens[j]; j++)
        g_ptr_array_add (folded, g_strdup (tokens[j]));
    }

  /* Tokenizing may leave nothing to match */
  if (folded->len > 0)
    {
      for (int i = 0; i < N_ACTIONS; i++)
        {
          Action *action = &self->actions[i];
          gboolean all = action->available;

          for (guint j = 0; all && j < folded->len; j++)
            all = keywords_match (action->keywords, folded->pdata[j]);

          if (all)
            g_ptr_array_add (results, g_strdup (action_ids[i]));
        }
    }

  g_ptr_array_add (results, NULL);
  return (char **) g_ptr_array_free (results, FALSE);
}

const char *
shell_system_actions_get_name (ShellSystemActions *self,
                               const char         *id)
{
  int action = lookup_action (id);

  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), NULL);

  return action >= 0 ? self->actions[action].name : NULL;
}

const char *
shell_system_actions_get_icon_name (ShellSystemActions *self,
                                    const char         *id)
{
  int action = lookup_action (id);

  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), NULL);

  return action >= 0 ? self->actions[action].icon_name : NULL;
}

/* Activation */

static gboolean
begin_action (ShellSystemActions *self,
              ActionId            action)
{
  if (!self->actions[action].available)
    {
      g_warning ("System actions: the %s action is not available!", action_ids[action]);
      return FALSE;
    }

  g_signal_emit (self, signals[ACTIVATED], g_quark_from_static_string (action_ids[action]),
                 action_ids[action]);
  return TRUE;
}

static void
on_session_call (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;

  ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!ret && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("System actions: session call failed: %s", error->message);
}

static void
session_call (ShellSystemActions *self,
              const char         *method,
              GVariant           *parameters)
{
  if (!self->session)
    {
      g_clear_pointer (&parameters, g_variant_unref);
      return;
    }

  g_dbus_connection_call (self->session, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                          "org.gnome.SessionManager", method, parameters, NULL,
                          G_DBUS_CALL_FLAGS_NONE, G_MAXINT, self->cancellable, on_session_call, NULL);
}

gboolean
shell_system_actions_activate_power_off (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_POWER_OFF))
    return FALSE;

  session_call (self, "Shutdown", NULL);
  return TRUE;
}

gboolean
shell_system_actions_activate_restart (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_RESTART))
    return FALSE;

  session_call (self, "Reboot", NULL);
  return TRUE;
}

gboolean
shell_system_actions_activate_suspend (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_SUSPEND))
    return FALSE;

  session_call (self, "Suspend", NULL);
  return TRUE;
}

gboolean
shell_system_actions_activate_logout (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_LOGOUT))
    return FALSE;

  session_call (self, "Logout", g_variant_new ("(u)", 0));
  return TRUE;
}

gboolean
shell_system_actions_activate_lock_screen (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_LOCK_SCREEN))
    return FALSE;

  g_signal_emit (self, signals[LOCK_SCREEN], 0, TRUE);
  return TRUE;
}

static gboolean
goto_login_session (gpointer user_data)
{
  g_autoptr (GError) error = NULL;

  if (!gdm_goto_login_session_sync (NULL, &error))
    g_warning ("System actions: switching to the login screen failed: %s", error->message);

  return G_SOURCE_REMOVE;
}

gboolean
shell_system_actions_activate_switch_user (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_SWITCH_USER))
    return FALSE;

  g_signal_emit (self, signals[LOCK_SCREEN], 0, FALSE);

  /* Switch once the shield has been painted */
  clutter_threads_add_repaint_func (CLUTTER_REPAINT_FLAGS_POST_PAINT,
                                    goto_login_session, NULL, NULL);
  return TRUE;
}

gboolean
shell_system_actions_activate_lock_orientation (ShellSystemActions *self)
{
  gboolean locked;

  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_LOCK_ORIENTATION))
    return FALSE;

  locked = g_settings_get_boolean (self->orientation_settings, ORIENTATION_LOCK_KEY);
  g_settings_set_boolean (self->orientation_settings, ORIENTATION_LOCK_KEY, !locked);
  return TRUE;
}

gboolean
shell_system_actions_activate_screenshot_ui (ShellSystemActions *self)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  if (!begin_action (self, ACTION_SCREENSHOT_UI))
    return FALSE;

  g_signal_emit (self, signals[OPEN_SCREENSHOT_UI], 0, TRUE);
  return TRUE;
}

/**
 * shell_system_actions_activate_action:
 * @self: a #ShellSystemActions
 * @id: an action id
 *
 * Returns: whether the action was available and carried out
 */
gboolean
shell_system_actions_activate_action (ShellSystemActions *self,
                                      const char         *id)
{
  g_return_val_if_fail (SHELL_IS_SYSTEM_ACTIONS (self), FALSE);

  switch (lookup_action (id))
    {
    case ACTION_POWER_OFF:
      return shell_system_actions_activate_power_off (self);
    case ACTION_RESTART:
      return shell_system_actions_activate_restart (self);
    case ACTION_LOCK_SCREEN:
      return shell_system_actions_activate_lock_screen (self);
    case ACTION_LOGOUT:
      return shell_system_actions_activate_logout (self);
    case ACTION_SUSPEND:
      return shell_system_actions_activate_suspend (self);
    case ACTION_SWITCH_USER:
      return shell_system_actions_activate_switch_user (self);
    case ACTION_LOCK_ORIENTATION:
      return shell_system_actions_activate_lock_orientation (self);
    case ACTION_SCREENSHOT_UI:
      return shell_system_actions_activate_screenshot_ui (self);
    default:
      return FALSE;
    }
}
