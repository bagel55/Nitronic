/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Turns ShellTimeLimitsManager's state into what the user sees: a warning
 * before the screen time limit, a notification once it's reached and the
 * screen fading to grayscale, or the session locking for a parental controls
 * limit.
 * Replaces TimeLimitsDispatcher in js/misc/timeLimitsManager.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>

#include "shell-app-system.h"
#include "shell-ease.h"
#include "shell-layout-manager.h"
#include "shell-notification.h"
#include "shell-system-actions.h"
#include "shell-time-limits-dispatcher.h"

/* warn the user this long before their limit */
#define LIMIT_UPCOMING_NOTIFICATION_TIME_SECONDS (10 * 60)
#define PARENTAL_CONTROLS_LIMIT_UPCOMING_NOTIFICATION_TIME_SECONDS 60

#define GRAYSCALE_FADE_TIME_MS 3000
/* desaturation factor once the limit is reached: 1.0 is fully gray */
#define GRAYSCALE_SATURATION 1.0

#define WELLBEING_APP_ID "nitronic-wellbeing-panel.desktop"

/* ------------------------------------------------------------------------ */
/* The notification                                                          */

#define SHELL_TYPE_TIME_LIMITS_NOTIFICATION (shell_time_limits_notification_get_type ())
G_DECLARE_FINAL_TYPE (ShellTimeLimitsNotification, shell_time_limits_notification,
                      SHELL, TIME_LIMITS_NOTIFICATION, ShellNotification)

struct _ShellTimeLimitsNotification
{
  ShellNotification parent_instance;

  ShellApp *app;
};

G_DEFINE_FINAL_TYPE (ShellTimeLimitsNotification, shell_time_limits_notification, SHELL_TYPE_NOTIFICATION)

static void
shell_time_limits_notification_activate (ShellNotification *notification)
{
  ShellTimeLimitsNotification *self = SHELL_TIME_LIMITS_NOTIFICATION (notification);

  if (self->app)
    shell_app_activate (self->app);

  SHELL_NOTIFICATION_CLASS (shell_time_limits_notification_parent_class)->activate (notification);
}

static void
shell_time_limits_notification_finalize (GObject *object)
{
  ShellTimeLimitsNotification *self = SHELL_TIME_LIMITS_NOTIFICATION (object);

  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_time_limits_notification_parent_class)->finalize (object);
}

static void
shell_time_limits_notification_class_init (ShellTimeLimitsNotificationClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellNotificationClass *notification_class = SHELL_NOTIFICATION_CLASS (klass);

  object_class->finalize = shell_time_limits_notification_finalize;
  notification_class->activate = shell_time_limits_notification_activate;
}

static void
shell_time_limits_notification_init (ShellTimeLimitsNotification *self)
{
}

/* ------------------------------------------------------------------------ */
/* The dispatcher                                                            */

struct _ShellTimeLimitsDispatcher
{
  GObject parent_instance;

  ShellTimeLimitsManager *manager;
  ShellApp *app;

  ClutterEffect *desaturate_effect;
  ClutterActor *ui_group;

  /* notifications, while limits are enabled */
  gboolean notifications_enabled;
  ShellTimeLimitsState previous_state;
  gboolean upcoming_notified;
  ShellNotificationSource *source;
  ShellTimeLimitsNotification *notification;
  guint notification_timer_id;
};

G_DEFINE_FINAL_TYPE (ShellTimeLimitsDispatcher, shell_time_limits_dispatcher, G_TYPE_OBJECT)

static void update_notification (ShellTimeLimitsDispatcher *self);

static void
on_source_destroy (ShellTimeLimitsDispatcher *self)
{
  g_clear_object (&self->source);
}

static void
on_notification_destroy (ShellTimeLimitsDispatcher *self)
{
  g_clear_object (&self->notification);
}

static void
show_notification (ShellTimeLimitsDispatcher *self,
                   const char                *title,
                   const char                *body)
{
  ShellNotification *notification;

  if (!self->source)
    {
      g_autoptr (ShellNotificationPolicy) policy = NULL;

      if (self->app)
        {
          self->source = shell_notification_source_new (shell_app_get_name (self->app), NULL);
          shell_message_source_set_icon (SHELL_MESSAGE_SOURCE (self->source),
                                         shell_app_get_icon (self->app));
          policy = shell_notification_policy_new_for_app (self->app);
        }
      else
        {
          self->source = shell_notification_source_new (_("Wellbeing"), "wellbeing-symbolic");
          policy = shell_notification_policy_new_generic ();
        }
      shell_notification_source_set_policy (self->source, policy);
      g_signal_connect_object (self->source, "destroy",
                               G_CALLBACK (on_source_destroy), self, G_CONNECT_SWAPPED);
      shell_notification_manager_add (shell_notification_manager_get_default (), self->source);
    }

  if (!self->notification)
    {
      self->notification = g_object_new (SHELL_TYPE_TIME_LIMITS_NOTIFICATION,
                                         "source", self->source,
                                         "resident", TRUE,
                                         NULL);
      self->notification->app = self->app ? g_object_ref (self->app) : NULL;
      g_signal_connect_object (self->notification, "destroy",
                               G_CALLBACK (on_notification_destroy), self, G_CONNECT_SWAPPED);
    }

  notification = SHELL_NOTIFICATION (self->notification);

  /* an updated notification needs looking at again */
  shell_notification_set_acknowledged (notification, FALSE);
  shell_notification_set_title (notification, title);
  shell_notification_set_body (notification, body);
  shell_notification_set_urgency (notification, SHELL_NOTIFICATION_URGENCY_HIGH);

  shell_notification_source_add_notification (self->source, notification);
}

static void
close_notification (ShellTimeLimitsDispatcher *self)
{
  if (self->notification)
    shell_notification_destroy (SHELL_NOTIFICATION (self->notification),
                                SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static void
disable_notifications (ShellTimeLimitsDispatcher *self)
{
  self->notifications_enabled = FALSE;

  g_clear_handle_id (&self->notification_timer_id, g_source_remove);
  close_notification (self);
  g_clear_object (&self->notification);

  if (self->source)
    {
      g_autoptr (ShellNotificationSource) source = g_object_ref (self->source);

      g_signal_handlers_disconnect_by_data (source, self);
      shell_notification_source_destroy (source, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
    }
  g_clear_object (&self->source);
}

static gboolean
on_notification_timer (gpointer user_data)
{
  ShellTimeLimitsDispatcher *self = user_data;

  self->notification_timer_id = 0;
  update_notification (self);

  return G_SOURCE_REMOVE;
}

static void
schedule_notification_update (ShellTimeLimitsDispatcher *self,
                              gint64                     timeout_secs)
{
  g_clear_handle_id (&self->notification_timer_id, g_source_remove);

  self->notification_timer_id =
    g_timeout_add_seconds ((guint) CLAMP (timeout_secs, 1, G_MAXUINT), on_notification_timer, self);
  g_source_set_name_by_id (self->notification_timer_id, "[nitronic-shell] time limits notification timer");
}

static void
notify_active (ShellTimeLimitsDispatcher *self)
{
  gboolean parental = shell_time_limits_manager_get_parental_controls_session_limits_enabled (self->manager);
  guint64 limit_time = shell_time_limits_manager_get_daily_limit_time (self->manager);
  gint64 now = shell_time_limits_manager_get_current_time (self->manager);
  gint64 warn_secs = parental ? PARENTAL_CONTROLS_LIMIT_UPCOMING_NOTIFICATION_TIME_SECONDS
                              : LIMIT_UPCOMING_NOTIFICATION_TIME_SECONDS;
  gint64 remaining;
  g_autofree char *title = NULL;
  g_autofree char *body = NULL;

  /* the user is inactive */
  if (limit_time == 0)
    return;

  remaining = limit_time > (guint64) G_MAXINT64 ? G_MAXINT64 : (gint64) limit_time - now;
  g_debug ("Time limits: %" G_GINT64_FORMAT "s left before limit is reached", remaining);

  if (remaining > warn_secs)
    {
      close_notification (self);
      self->upcoming_notified = FALSE;

      /* for when the warning is due */
      schedule_notification_update (self, remaining - warn_secs);
      return;
    }

  /* warn once as the limit approaches (even if the timer ran late) */
  if (remaining <= 0 || self->upcoming_notified)
    return;

  self->upcoming_notified = TRUE;

  if (parental)
    {
      int secs = (int) remaining;

      title = g_strdup (_("Screen Time Limit is almost up"));
      body = g_strdup_printf (ngettext ("The computer will lock in %d second.",
                                        "The computer will lock in %d seconds.",
                                        secs), secs);
    }
  else
    {
      int minutes = (int) ((remaining + 59) / 60);

      title = g_strdup_printf (ngettext ("Screen Time Limit in %d Minute",
                                         "Screen Time Limit in %d Minutes",
                                         minutes), minutes);
      body = g_strdup (_("Your screen time limit is approaching"));
    }

  show_notification (self, title, body);
}

static void
update_notification (ShellTimeLimitsDispatcher *self)
{
  ShellTimeLimitsState state = shell_time_limits_manager_get_state (self->manager);

  if (!self->notifications_enabled)
    return;

  switch (state)
    {
    case SHELL_TIME_LIMITS_STATE_DISABLED:
      disable_notifications (self);
      break;

    case SHELL_TIME_LIMITS_STATE_ACTIVE:
      if (!shell_time_limits_manager_get_daily_limit_enabled (self->manager))
        disable_notifications (self);
      else
        notify_active (self);
      break;

    case SHELL_TIME_LIMITS_STATE_LIMIT_REACHED:
      g_clear_handle_id (&self->notification_timer_id, g_source_remove);

      /* on the change to LIMIT_REACHED; with parental controls the session locks instead */
      if (!shell_time_limits_manager_get_parental_controls_session_limits_enabled (self->manager) &&
          self->previous_state != SHELL_TIME_LIMITS_STATE_LIMIT_REACHED)
        show_notification (self, _("Screen Time Limit Reached"),
                           _("It’s time to stop using the device"));
      break;
    }

  self->previous_state = state;
}

static void
on_ui_group_destroy (ShellTimeLimitsDispatcher *self)
{
  self->desaturate_effect = NULL;
  self->ui_group = NULL;
}

static void
ensure_enabled (ShellTimeLimitsDispatcher *self)
{
  if (!self->notifications_enabled)
    {
      self->notifications_enabled = TRUE;
      self->previous_state = SHELL_TIME_LIMITS_STATE_DISABLED;
      self->upcoming_notified = FALSE;
      update_notification (self);
    }

  if (!self->desaturate_effect)
    {
      self->ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
      self->desaturate_effect = clutter_desaturate_effect_new (0.0);
      clutter_actor_meta_set_name (CLUTTER_ACTOR_META (self->desaturate_effect), "desaturate");
      clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->desaturate_effect), FALSE);
      clutter_actor_add_effect (self->ui_group, self->desaturate_effect);
      g_signal_connect_object (self->ui_group, "destroy",
                               G_CALLBACK (on_ui_group_destroy), self, G_CONNECT_SWAPPED);
    }
}

static void
ensure_disabled (ShellTimeLimitsDispatcher *self)
{
  disable_notifications (self);

  if (self->desaturate_effect)
    {
      g_signal_handlers_disconnect_by_data (self->ui_group, self);
      clutter_actor_remove_effect (self->ui_group, self->desaturate_effect);
    }
  self->desaturate_effect = NULL;
  self->ui_group = NULL;
}

static void
grayscale_on (ShellTimeLimitsDispatcher *self)
{
  g_auto (GValue) to = G_VALUE_INIT;

  clutter_desaturate_effect_set_factor (CLUTTER_DESATURATE_EFFECT (self->desaturate_effect), 0.0);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->desaturate_effect), TRUE);

  g_value_init (&to, G_TYPE_DOUBLE);
  g_value_set_double (&to, GRAYSCALE_SATURATION);
  shell_ease_property (self->ui_group, "@effects.desaturate.factor", &to,
                       GRAYSCALE_FADE_TIME_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
update (ShellTimeLimitsDispatcher *self)
{
  switch (shell_time_limits_manager_get_state (self->manager))
    {
    case SHELL_TIME_LIMITS_STATE_DISABLED:
      ensure_disabled (self);
      break;

    case SHELL_TIME_LIMITS_STATE_ACTIVE:
      if (shell_time_limits_manager_get_daily_limit_enabled (self->manager))
        {
          ensure_enabled (self);
          clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->desaturate_effect), FALSE);
        }
      else
        {
          ensure_disabled (self);
        }
      break;

    case SHELL_TIME_LIMITS_STATE_LIMIT_REACHED:
      if (shell_time_limits_manager_get_should_lock_session (self->manager))
        {
          ShellSystemActions *actions = shell_system_actions_get_default ();

          /* Locking fails if the admin disabled it or outside GDM and
           * logind; nothing more can be done then. */
          if (shell_system_actions_get_can_lock_screen (actions))
            shell_system_actions_activate_lock_screen (actions);
          break;
        }

      ensure_enabled (self);

      if (shell_time_limits_manager_get_grayscale_enabled (self->manager))
        {
          if (!clutter_actor_meta_get_enabled (CLUTTER_ACTOR_META (self->desaturate_effect)))
            grayscale_on (self);
        }
      else
        {
          clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->desaturate_effect), FALSE);
        }
      break;
    }
}

static void
on_state_changed (ShellTimeLimitsDispatcher *self)
{
  update (self);
  update_notification (self);
}

static void
shell_time_limits_dispatcher_dispose (GObject *object)
{
  ShellTimeLimitsDispatcher *self = SHELL_TIME_LIMITS_DISPATCHER (object);

  if (self->manager)
    {
      ensure_disabled (self);
      g_signal_handlers_disconnect_by_data (self->manager, self);
    }
  g_clear_object (&self->manager);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_time_limits_dispatcher_parent_class)->dispose (object);
}

static void
shell_time_limits_dispatcher_class_init (ShellTimeLimitsDispatcherClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_time_limits_dispatcher_dispose;
}

static void
shell_time_limits_dispatcher_init (ShellTimeLimitsDispatcher *self)
{
}

/**
 * shell_time_limits_dispatcher_new:
 * @manager: the #ShellTimeLimitsManager to follow
 *
 * Returns: (transfer full): a new #ShellTimeLimitsDispatcher
 */
ShellTimeLimitsDispatcher *
shell_time_limits_dispatcher_new (ShellTimeLimitsManager *manager)
{
  ShellTimeLimitsDispatcher *self;
  ShellApp *app;

  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (manager), NULL);

  self = g_object_new (SHELL_TYPE_TIME_LIMITS_DISPATCHER, NULL);
  self->manager = g_object_ref (manager);

  app = shell_app_system_lookup_app (shell_app_system_get_default (), WELLBEING_APP_ID);
  self->app = app ? g_object_ref (app) : NULL;

  g_signal_connect_swapped (manager, "notify::state",
                            G_CALLBACK (on_state_changed), self);
  g_signal_connect_swapped (manager, "notify::daily-limit-enabled",
                            G_CALLBACK (on_state_changed), self);
  g_signal_connect_swapped (manager, "notify::grayscale-enabled",
                            G_CALLBACK (update), self);
  g_signal_connect_swapped (manager, "notify::daily-limit-time",
                            G_CALLBACK (update_notification), self);

  update (self);

  return self;
}
