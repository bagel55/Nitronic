/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Turns ShellBreakManager's state into what the user sees and hears:
 * notifications about upcoming, due, running and overdue breaks, a countdown
 * before a break, the screen fading or locking during one and a sound when it
 * ends, following the user's settings for each break type. Also exports the
 * break state on the screen time D-Bus interface.
 * Replaces BreakDispatcher in js/misc/breakManager.js.
 */

#include "config.h"

#include <math.h>
#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/meta-sound-player.h>
#include <meta/compositor.h>

#include "shell-app-system.h"
#include "shell-break-dispatcher.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-notification.h"
#include "shell-system-actions.h"
#include "shell-util.h"

/* when a due break counts as overdue */
#define BREAK_OVERDUE_TIME_SECONDS 60
/* tell the user this long before a break is due */
#define BREAK_UPCOMING_NOTIFICATION_TIME_SECONDS 120
#define BREAK_COUNTDOWN_TIME_SECONDS 60

#define BRIGHTNESS_FADE_TIME_MS 3000
#define BRIGHTNESS_FACTOR 0.6

#define WELLBEING_APP_ID "nitronic-wellbeing-panel.desktop"

/* ------------------------------------------------------------------------ */
/* The notification                                                          */

#define SHELL_TYPE_BREAK_NOTIFICATION (shell_break_notification_get_type ())
G_DECLARE_FINAL_TYPE (ShellBreakNotification, shell_break_notification,
                      SHELL, BREAK_NOTIFICATION, ShellNotification)

struct _ShellBreakNotification
{
  ShellNotification parent_instance;

  ShellBreakManager *manager;
  ShellApp *app;

  ShellNotificationAction *delay_action;
  ShellNotificationAction *skip_action;
  ShellNotificationAction *take_action;
};

G_DEFINE_FINAL_TYPE (ShellBreakNotification, shell_break_notification, SHELL_TYPE_NOTIFICATION)

static void
shell_break_notification_activate (ShellNotification *notification)
{
  ShellBreakNotification *self = SHELL_BREAK_NOTIFICATION (notification);

  if (self->app)
    shell_app_activate (self->app);

  SHELL_NOTIFICATION_CLASS (shell_break_notification_parent_class)->activate (notification);
}

static void
on_notification_destroy (ShellBreakNotification           *self,
                         ShellNotificationDestroyedReason  reason)
{
  /* closed by the user: skip the break */
  if (reason == SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED && self->manager)
    shell_break_manager_skip_break (self->manager);

  g_clear_object (&self->manager);
}

static void
shell_break_notification_dispose (GObject *object)
{
  ShellBreakNotification *self = SHELL_BREAK_NOTIFICATION (object);

  g_clear_object (&self->manager);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_break_notification_parent_class)->dispose (object);
}

static void
shell_break_notification_class_init (ShellBreakNotificationClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ShellNotificationClass *notification_class = SHELL_NOTIFICATION_CLASS (klass);

  object_class->dispose = shell_break_notification_dispose;
  notification_class->activate = shell_break_notification_activate;
}

static void
shell_break_notification_init (ShellBreakNotification *self)
{
  g_signal_connect (self, "destroy", G_CALLBACK (on_notification_destroy), NULL);
}

static void
on_delay (gpointer user_data)
{
  ShellBreakNotification *self = user_data;

  if (self->manager)
    shell_break_manager_delay_break (self->manager);
  shell_notification_destroy (SHELL_NOTIFICATION (self), SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
}

static void
on_skip (gpointer user_data)
{
  ShellBreakNotification *self = user_data;

  if (self->manager)
    shell_break_manager_skip_break (self->manager);
  shell_notification_destroy (SHELL_NOTIFICATION (self), SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
}

static void
on_take (gpointer user_data)
{
  ShellBreakNotification *self = user_data;

  if (self->manager)
    shell_break_manager_take_break (self->manager);
  shell_notification_destroy (SHELL_NOTIFICATION (self), SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
}

static void
set_action (ShellBreakNotification       *self,
            ShellNotificationAction     **action,
            gboolean                      allow,
            const char                   *label,
            ShellNotificationActionFunc   func)
{
  if (allow == (*action != NULL))
    return;

  if (allow)
    {
      *action = shell_notification_add_action (SHELL_NOTIFICATION (self), label, func, self, NULL);
    }
  else
    {
      shell_notification_remove_action (SHELL_NOTIFICATION (self), *action);
      *action = NULL;
    }
}

/* ------------------------------------------------------------------------ */
/* The countdown before a break                                              */

#define SHELL_TYPE_BREAK_COUNTDOWN (shell_break_countdown_get_type ())
G_DECLARE_FINAL_TYPE (ShellBreakCountdown, shell_break_countdown,
                      SHELL, BREAK_COUNTDOWN, StWidget)

struct _ShellBreakCountdown
{
  StWidget parent_instance;

  ShellBreakManager *manager;
  ClutterActor *box;
  ClutterActor *label;
  guint timer_id;
  gboolean unredirect_disabled;
};

G_DEFINE_FINAL_TYPE (ShellBreakCountdown, shell_break_countdown, ST_TYPE_WIDGET)

/* Returns whether the countdown is still running */
static gboolean
countdown_update (ShellBreakCountdown *self)
{
  double current_time = shell_break_manager_get_current_time (self->manager);
  double due = shell_break_manager_get_next_break_due (self->manager, current_time, NULL);
  int due_in = (int) (due - current_time);
  g_autofree char *text = NULL;

  if (due - current_time < 1)
    {
      self->timer_id = 0;
      clutter_actor_destroy (CLUTTER_ACTOR (self));
      return FALSE;
    }

  /* Translators: This is a notification to warn the user that a screen
   * time break will start shortly. */
  text = g_strdup_printf (ngettext ("Break in %d second", "Break in %d seconds", due_in), due_in);
  st_label_set_text (ST_LABEL (self->label), text);
  return TRUE;
}

static gboolean
on_countdown_tick (gpointer user_data)
{
  return countdown_update (user_data) ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static void
countdown_position (ShellBreakCountdown *self)
{
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  MtkRectangle work_area;
  float x = 0;

  shell_layout_manager_get_work_area_for_monitor (layout,
                                                  shell_layout_manager_get_primary_index (layout),
                                                  &work_area);
  x = work_area.x;
  if (shell_util_is_rtl (NULL))
    x = work_area.x + work_area.width - clutter_actor_get_width (self->box);

  clutter_actor_set_position (self->box, x, work_area.y);
}

static void
shell_break_countdown_dispose (GObject *object)
{
  ShellBreakCountdown *self = SHELL_BREAK_COUNTDOWN (object);

  g_clear_handle_id (&self->timer_id, g_source_remove);

  if (self->unredirect_disabled)
    {
      meta_compositor_enable_unredirect (shell_global_get_compositor (shell_global_get ()));
      self->unredirect_disabled = FALSE;
    }

  g_clear_object (&self->manager);

  G_OBJECT_CLASS (shell_break_countdown_parent_class)->dispose (object);
}

static void
shell_break_countdown_class_init (ShellBreakCountdownClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_break_countdown_dispose;
}

static void
shell_break_countdown_init (ShellBreakCountdown *self)
{
}

static ShellBreakCountdown *
shell_break_countdown_new (ShellBreakManager *manager)
{
  ShellBreakCountdown *self = g_object_new (SHELL_TYPE_BREAK_COUNTDOWN,
                                            "x-expand", TRUE,
                                            "y-expand", TRUE,
                                            NULL);
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());

  self->manager = g_object_ref (manager);

  self->box = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->box);

  self->label = g_object_new (ST_TYPE_LABEL,
                              "style-class", "osd-break-countdown-label",
                              NULL);
  clutter_actor_add_child (self->box, self->label);

  /* keep the box at the work area's start edge as its width changes */
  g_signal_connect_object (self->box, "notify::width",
                           G_CALLBACK (countdown_position), self, G_CONNECT_SWAPPED);

  clutter_actor_add_child (ui_group, CLUTTER_ACTOR (self));
  clutter_actor_set_child_above_sibling (ui_group, CLUTTER_ACTOR (self), NULL);

  meta_compositor_disable_unredirect (shell_global_get_compositor (shell_global_get ()));
  self->unredirect_disabled = TRUE;

  /* the break may be due already */
  if (!countdown_update (self))
    return NULL;

  countdown_position (self);
  self->timer_id = g_timeout_add_seconds (1, on_countdown_tick, self);
  g_source_set_name_by_id (self->timer_id, "[nitronic-shell] break countdown tick");
  return self;
}

/* ------------------------------------------------------------------------ */
/* The dispatcher                                                            */

struct _ShellBreakDispatcher
{
  GObject parent_instance;

  ShellBreakManager *manager;
  ShellApp *app;

  /* UI state */
  ShellBreakState previous_state;
  char *previous_break_type;
  ClutterEffect *brightness_effect;
  ClutterActor *ui_group;
  ShellBreakCountdown *countdown;
  guint countdown_timer_id;

  /* notifications; the source goes away by itself when emptied */
  ShellNotificationSource *source;
  ShellBreakNotification *notification;
  guint notification_timer_id;

  /* D-Bus */
  GDBusConnection *bus;
  guint dbus_id;
  ShellBreakState dbus_state;
  guint64 dbus_last_break_end_time;
};

G_DEFINE_FINAL_TYPE (ShellBreakDispatcher, shell_break_dispatcher, G_TYPE_OBJECT)

static void update_notification (ShellBreakDispatcher *self);

/* Formats a time span with its unit; *value is the number deciding the plural
 * of a sentence embedding it, *update_secs how long until the text changes. */
static char *
format_time_span (double  seconds,
                  int    *value,
                  double *update_secs)
{
  double minutes = seconds / 60;
  double hours = minutes / 60;
  double days = hours / 24;
  double update;
  int n;
  char *text;

  if (seconds < 60)
    {
      n = (int) seconds;
      text = g_strdup_printf (ngettext ("%d second", "%d seconds", n), n);
      update = 1;
    }
  else if (minutes < 60)
    {
      n = (int) minutes;
      text = g_strdup_printf (ngettext ("%d minute", "%d minutes", n), n);
      update = 60 - fmod (seconds, 60);
    }
  else if (hours < 24)
    {
      n = (int) hours;
      text = g_strdup_printf (ngettext ("%d hour", "%d hours", n), n);
      update = (60 - fmod (minutes, 60)) * 60;
    }
  else
    {
      n = (int) days;
      text = g_strdup_printf (ngettext ("%d day", "%d days", n), n);
      update = (24 - fmod (hours, 24)) * 60 * 60;
    }

  if (value)
    *value = n;
  if (update_secs)
    *update_secs = update;
  return text;
}

static ShellNotificationUrgency
urgency_for_break_type (ShellBreakDispatcher *self,
                        const char           *break_type)
{
  /* There is one notification, updated for whichever break comes next, so
   * break types which shouldn't notify still update it, just quietly: it
   * stays in the message list without popping up. */
  if (shell_break_manager_break_type_should_notify (self->manager, break_type))
    return SHELL_NOTIFICATION_URGENCY_HIGH;
  else
    return SHELL_NOTIFICATION_URGENCY_LOW;
}

static void
on_source_destroy (ShellBreakDispatcher *self)
{
  g_clear_object (&self->source);
}

static void
on_break_notification_destroy (ShellBreakDispatcher *self)
{
  g_clear_object (&self->notification);
}

static void
show_notification (ShellBreakDispatcher *self,
                   const char           *title,
                   const char           *body,
                   const char           *break_type,
                   gboolean              allow_delay,
                   gboolean              allow_skip,
                   gboolean              allow_take)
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
      self->notification = g_object_new (SHELL_TYPE_BREAK_NOTIFICATION,
                                         "source", self->source,
                                         "resident", TRUE,
                                         NULL);
      self->notification->manager = g_object_ref (self->manager);
      self->notification->app = self->app ? g_object_ref (self->app) : NULL;
      g_signal_connect_object (self->notification, "destroy",
                               G_CALLBACK (on_break_notification_destroy), self, G_CONNECT_SWAPPED);
    }

  notification = SHELL_NOTIFICATION (self->notification);

  /* an updated notification needs looking at again */
  shell_notification_set_acknowledged (notification, FALSE);
  shell_notification_set_title (notification, title);
  shell_notification_set_body (notification, body);
  shell_notification_set_urgency (notification, urgency_for_break_type (self, break_type));
  /* Translators: As in "Delay the break" */
  set_action (self->notification, &self->notification->delay_action, allow_delay, _("Delay"), on_delay);
  /* Translators: As in "Skip the break" */
  set_action (self->notification, &self->notification->skip_action, allow_skip, _("Skip"), on_skip);
  /* Translators: As in "Take the break" */
  set_action (self->notification, &self->notification->take_action, allow_take, _("Take"), on_take);

  shell_notification_source_add_notification (self->source, notification);
}

static void
close_notification (ShellBreakDispatcher *self)
{
  if (self->notification)
    shell_notification_destroy (SHELL_NOTIFICATION (self->notification),
                                SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED);
}

static gboolean
on_notification_timer (gpointer user_data)
{
  ShellBreakDispatcher *self = user_data;

  self->notification_timer_id = 0;
  g_debug ("Break reminders: scheduled notification update");
  update_notification (self);
  return G_SOURCE_REMOVE;
}

static void
schedule_notification_update (ShellBreakDispatcher *self,
                              double                timeout)
{
  /* round up to avoid spinning */
  guint seconds = (guint) ceil (timeout);

  g_clear_handle_id (&self->notification_timer_id, g_source_remove);
  g_debug ("Break reminders: scheduling notification update in %us", seconds);
  self->notification_timer_id = g_timeout_add_seconds (seconds, on_notification_timer, self);
  g_source_set_name_by_id (self->notification_timer_id, "[nitronic-shell] break notification timer");
}

static void
notify_active (ShellBreakDispatcher *self,
               double                current_time)
{
  const char *next_type;
  double next_due, remaining;

  if (self->previous_state == SHELL_BREAK_STATE_IN_BREAK)
    {
      /* the break is complete */
      close_notification (self);
      return;
    }

  next_due = shell_break_manager_get_next_break_due (self->manager, current_time, &next_type);
  remaining = next_due - current_time;
  g_debug ("Break reminders: %fs left before next break", remaining);

  if (!shell_break_manager_break_type_should_notify_upcoming (self->manager, next_type))
    return;

  if (remaining > BREAK_UPCOMING_NOTIFICATION_TIME_SECONDS)
    {
      schedule_notification_update (self, remaining - BREAK_UPCOMING_NOTIFICATION_TIME_SECONDS);
    }
  else if (ceil (remaining) == BREAK_UPCOMING_NOTIFICATION_TIME_SECONDS)
    {
      int value;
      g_autofree char *span = format_time_span (remaining, &value, NULL);
      g_autofree char *body = NULL;
      const char *title;

      /* Translators: %s is a time interval, such as “2 minutes”, “40 seconds” or “1 hour” */
      body = g_strdup_printf (ngettext ("It will be time for a break in %s",
                                        "It will be time for a break in %s", value), span);

      if (g_strcmp0 (next_type, "movement") == 0)
        title = _("Movement Break Soon");
      else if (g_strcmp0 (next_type, "eyesight") == 0)
        title = _("Eyesight Break Soon");
      else
        title = _("Break Soon");

      show_notification (self, title, body, next_type, TRUE, TRUE, FALSE);
    }
}

static void
notify_in_break (ShellBreakDispatcher *self,
                 double                current_time)
{
  const char *type = shell_break_manager_get_current_break_type (self->manager);
  double remaining = shell_break_manager_get_duration_for_break_type (self->manager, type) -
                     (current_time - shell_break_manager_get_current_break_start_time (self->manager));
  g_autofree char *span = NULL;
  g_autofree char *body = NULL;
  const char *title;
  double update;
  int value;

  /* The manager can stay in a break past its end while the user stays idle:
   * say nothing more until they are back, then the break is over. Saying
   * "0 seconds left" would be odd, hence the 1s minimum. */
  if (remaining < 1)
    {
      close_notification (self);
      return;
    }

  span = format_time_span (remaining, &value, &update);

  /* Translators: %s is a time interval, such as “2 minutes”, “40 seconds” or “1 hour” */
  if (g_strcmp0 (type, "movement") == 0)
    {
      title = _("Movement Break in Progress");
      body = g_strdup_printf (ngettext ("Continue moving around for %s",
                                        "Continue moving around for %s", value), span);
    }
  else if (g_strcmp0 (type, "eyesight") == 0)
    {
      title = _("Eyesight Break in Progress");
      body = g_strdup_printf (ngettext ("Continue looking away for %s",
                                        "Continue looking away for %s", value), span);
    }
  else
    {
      title = _("Break in Progress");
      body = g_strdup_printf (ngettext ("%s left in your break",
                                        "%s left in your break", value), span);
    }

  show_notification (self, title, body, type, FALSE, FALSE, FALSE);
  schedule_notification_update (self, update);
}

static void
notify_break_due (ShellBreakDispatcher *self,
                  double                current_time)
{
  const char *type;
  double due = shell_break_manager_get_next_break_due (self->manager, current_time, &type);
  double due_ago = current_time - due;
  g_autofree char *span = NULL;
  g_autofree char *body = NULL;
  double update;
  int value;

  g_warn_if_fail (due_ago >= 0);

  if ((self->previous_state == SHELL_BREAK_STATE_ACTIVE ||
       self->previous_state == SHELL_BREAK_STATE_DISABLED) &&
      due_ago < BREAK_OVERDUE_TIME_SECONDS)
    {
      const char *title;

      span = format_time_span (shell_break_manager_get_duration_for_break_type (self->manager, type),
                               &value, NULL);

      /* Translators: %s is a time interval, such as “2 minutes”, “40 seconds” or “1 hour” */
      if (g_strcmp0 (type, "movement") == 0)
        {
          title = _("Time for a Movement Break");
          body = g_strdup_printf (ngettext ("Take a break from the device and move around for %s",
                                            "Take a break from the device and move around for %s",
                                            value), span);
        }
      else if (g_strcmp0 (type, "eyesight") == 0)
        {
          title = _("Time for an Eyesight Break");
          body = g_strdup_printf (ngettext ("Take a break from the screen. Look at least 6 meters away for at least %s",
                                            "Take a break from the screen. Look at least 6 meters away for at least %s",
                                            value), span);
        }
      else
        {
          title = _("Time for a Break");
          body = g_strdup_printf (ngettext ("It’s time to take a break. Get away from the device for %s!",
                                            "It’s time to take a break. Get away from the device for %s!",
                                            value), span);
        }

      show_notification (self, title, body, type, TRUE, FALSE, TRUE);
      schedule_notification_update (self, BREAK_OVERDUE_TIME_SECONDS);
    }
  else if (due_ago >= BREAK_OVERDUE_TIME_SECONDS &&
           shell_break_manager_break_type_should_notify_overdue (self->manager, type))
    {
      span = format_time_span (due_ago, &value, &update);
      /* Translators: %s is a time interval, such as “2 minutes”, “40 seconds” or “1 hour” */
      body = g_strdup_printf (ngettext ("You were due to take a break %s ago",
                                        "You were due to take a break %s ago", value), span);

      show_notification (self, _("Break Overdue"), body, type, TRUE, FALSE, TRUE);
      schedule_notification_update (self, update);
    }
  else if (self->previous_state == SHELL_BREAK_STATE_IN_BREAK)
    {
      double remaining = shell_break_manager_get_duration_for_break_type (self->manager, type) - due_ago;

      /* nothing worth mentioning left of it */
      if (remaining < 1)
        {
          close_notification (self);
          return;
        }

      span = format_time_span (remaining, &value, &update);
      /* Translators: %s is a time interval, such as “2 minutes”, “40 seconds” or “1 hour” */
      body = g_strdup_printf (ngettext ("There is %s remaining in your break",
                                        "There are %s remaining in your break", value), span);

      show_notification (self, _("Break Interrupted"), body, type, FALSE, FALSE, FALSE);
      schedule_notification_update (self, update);
    }
}

static void
clear_notifications (ShellBreakDispatcher *self)
{
  g_clear_handle_id (&self->notification_timer_id, g_source_remove);

  if (self->notification)
    {
      g_autoptr (ShellBreakNotification) notification = g_object_ref (self->notification);

      /* not the user dismissing it: don't skip the break */
      g_clear_object (&notification->manager);
      shell_notification_destroy (SHELL_NOTIFICATION (notification),
                                  SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
    }
  g_clear_object (&self->notification);

  if (self->source)
    {
      g_autoptr (ShellNotificationSource) source = g_object_ref (self->source);

      g_signal_handlers_disconnect_by_data (source, self);
      shell_notification_source_destroy (source,
                                    SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
    }
  g_clear_object (&self->source);

}

static void
update_notification (ShellBreakDispatcher *self)
{
  ShellBreakState state = shell_break_manager_get_state (self->manager);
  double current_time = shell_break_manager_get_current_time (self->manager);

  switch (state)
    {
    case SHELL_BREAK_STATE_DISABLED:
      clear_notifications (self);
      return;
    case SHELL_BREAK_STATE_ACTIVE:
      notify_active (self, current_time);
      break;
    case SHELL_BREAK_STATE_IDLE:
      break;
    case SHELL_BREAK_STATE_IN_BREAK:
      notify_in_break (self, current_time);
      break;
    case SHELL_BREAK_STATE_BREAK_DUE:
      notify_break_due (self, current_time);
      break;
    }
}

static void
on_ui_group_destroy (ShellBreakDispatcher *self)
{
  self->brightness_effect = NULL;
  self->ui_group = NULL;
}

static void
remove_countdown (ShellBreakDispatcher *self)
{
  g_clear_handle_id (&self->countdown_timer_id, g_source_remove);

  if (self->countdown)
    clutter_actor_destroy (CLUTTER_ACTOR (self->countdown));
}

static void
ensure_enabled (ShellBreakDispatcher *self)
{
  if (!self->brightness_effect)
    {
      self->ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
      self->brightness_effect = clutter_brightness_contrast_effect_new ();
      clutter_actor_meta_set_name (CLUTTER_ACTOR_META (self->brightness_effect), "brightness");
      clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->brightness_effect), FALSE);
      clutter_actor_add_effect (self->ui_group, self->brightness_effect);
      g_signal_connect_object (self->ui_group, "destroy",
                               G_CALLBACK (on_ui_group_destroy), self, G_CONNECT_SWAPPED);
    }
}

static void
ensure_disabled (ShellBreakDispatcher *self)
{
  clear_notifications (self);

  if (self->brightness_effect)
    {
      g_signal_handlers_disconnect_by_data (self->ui_group, self);
      clutter_actor_remove_effect (self->ui_group, self->brightness_effect);
    }
  self->brightness_effect = NULL;
  self->ui_group = NULL;

  remove_countdown (self);

  self->previous_state = SHELL_BREAK_STATE_DISABLED;
  g_clear_pointer (&self->previous_break_type, g_free);
}

static void
maybe_play_complete_sound (ShellBreakDispatcher *self)
{
  ShellGlobal *global = shell_global_get ();
  g_autofree char *path = NULL;
  g_autoptr (GFile) file = NULL;

  if (!shell_break_manager_break_type_should_play_sound (self->manager, self->previous_break_type))
    return;

  path = g_build_filename (shell_global_get_datadir (global), "sounds", "complete.oga", NULL);
  file = g_file_new_for_path (path);
  meta_sound_player_play_from_file (meta_display_get_sound_player (shell_global_get_display (global)),
                                    file, _("Break complete sound"), NULL);
}

static void
brightness_effect_on (ShellBreakDispatcher *self)
{
  /* the effect's range is [0, 255], with 127 as no change */
  CoglColor start = { 127, 127, 127, 255 };
  guint8 finish = (guint8) (127 * BRIGHTNESS_FACTOR);
  CoglColor finish_color = { finish, finish, finish, 255 };
  g_auto (GValue) to = G_VALUE_INIT;

  g_object_set (self->brightness_effect, "brightness", &start, NULL);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->brightness_effect), TRUE);

  g_value_init (&to, COGL_TYPE_COLOR);
  g_value_set_boxed (&to, &finish_color);
  shell_ease_property (self->ui_group, "@effects.brightness.brightness", &to,
                       BRIGHTNESS_FADE_TIME_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_countdown_destroy (ShellBreakDispatcher *self)
{
  self->countdown = NULL;
}

static gboolean
on_countdown_timer (gpointer user_data)
{
  ShellBreakDispatcher *self = user_data;

  self->countdown_timer_id = 0;

  if (!self->countdown)
    {
      self->countdown = shell_break_countdown_new (self->manager);
      if (self->countdown)
        g_signal_connect_object (self->countdown, "destroy",
                               G_CALLBACK (on_countdown_destroy), self, G_CONNECT_SWAPPED);
    }

  return G_SOURCE_REMOVE;
}

static void
on_state_changed (ShellBreakDispatcher *self)
{
  ShellBreakState state = shell_break_manager_get_state (self->manager);
  const char *break_type = shell_break_manager_get_current_break_type (self->manager);

  if (state == SHELL_BREAK_STATE_DISABLED)
    {
      ensure_disabled (self);
      return;
    }

  ensure_enabled (self);

  switch (state)
    {
    case SHELL_BREAK_STATE_ACTIVE:
      {
        double current_time = shell_break_manager_get_current_time (self->manager);
        const char *next_type;
        double next_due = shell_break_manager_get_next_break_due (self->manager, current_time, &next_type);

        if (self->previous_state == SHELL_BREAK_STATE_IN_BREAK)
          maybe_play_complete_sound (self);
        clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->brightness_effect), FALSE);

        if (shell_break_manager_break_type_should_countdown (self->manager, next_type))
          {
            double start = MAX (next_due - current_time - BREAK_COUNTDOWN_TIME_SECONDS, 0);

            g_debug ("Break reminders: scheduling break countdown to start in %fs", start);
            g_clear_handle_id (&self->countdown_timer_id, g_source_remove);
            self->countdown_timer_id = g_timeout_add_seconds ((guint) start, on_countdown_timer, self);
            g_source_set_name_by_id (self->countdown_timer_id, "[nitronic-shell] break countdown");
          }
        break;
      }
    case SHELL_BREAK_STATE_IDLE:
      if (self->previous_state == SHELL_BREAK_STATE_IN_BREAK)
        maybe_play_complete_sound (self);
      clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->brightness_effect), FALSE);
      break;
    case SHELL_BREAK_STATE_IN_BREAK:
      if (shell_break_manager_break_type_should_lock_screen (self->manager, break_type) &&
          self->previous_state != SHELL_BREAK_STATE_IN_BREAK)
        shell_system_actions_activate_lock_screen (shell_system_actions_get_default ());
      else if (shell_break_manager_break_type_should_fade_screen (self->manager, break_type))
        brightness_effect_on (self);
      remove_countdown (self);
      break;
    case SHELL_BREAK_STATE_BREAK_DUE:
      /* the user is back at the screen, maybe in the middle of a break */
      clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->brightness_effect), FALSE);
      remove_countdown (self);
      break;
    case SHELL_BREAK_STATE_DISABLED:
      g_assert_not_reached ();
    }

  update_notification (self);

  self->previous_state = state;
  g_free (self->previous_break_type);
  self->previous_break_type = g_strdup (break_type);
}

static void
on_take_break (ShellBreakDispatcher *self)
{
  const char *break_type = shell_break_manager_get_current_break_type (self->manager);

  if (shell_break_manager_break_type_should_lock_screen (self->manager, break_type))
    shell_system_actions_activate_lock_screen (shell_system_actions_get_default ());
  else if (shell_break_manager_break_type_should_fade_screen (self->manager, break_type))
    brightness_effect_on (self);
}

/* ------------------------------------------------------------------------ */
/* io.github.bagel55.Nitronic.Shell.ScreenTime                               */

#define SCREEN_TIME_PATH "/io/github/bagel55/Nitronic/Shell/ScreenTime"
#define SCREEN_TIME_IFACE "io.github.bagel55.Nitronic.Shell.ScreenTime"

static GVariant *
screen_time_get_property (GDBusConnection  *connection,
                          const char       *sender,
                          const char       *object_path,
                          const char       *interface_name,
                          const char       *property_name,
                          GError          **error,
                          gpointer          user_data)
{
  ShellBreakDispatcher *self = user_data;

  if (g_str_equal (property_name, "State"))
    return g_variant_new_uint32 (shell_break_manager_get_state (self->manager));
  if (g_str_equal (property_name, "LastBreakEndTime"))
    return g_variant_new_uint64 ((guint64) shell_break_manager_get_last_break_end_time (self->manager));

  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
               "No such property %s", property_name);
  return NULL;
}

static const GDBusInterfaceVTable screen_time_vtable = {
  .get_property = screen_time_get_property,
};

static void
emit_screen_time_changed (ShellBreakDispatcher *self)
{
  ShellBreakState state = shell_break_manager_get_state (self->manager);
  guint64 last_end = (guint64) shell_break_manager_get_last_break_end_time (self->manager);
  GVariantBuilder changed;

  if (!self->dbus_id || (state == self->dbus_state && last_end == self->dbus_last_break_end_time))
    return;

  self->dbus_state = state;
  self->dbus_last_break_end_time = last_end;

  /* clients need both values together */
  g_variant_builder_init (&changed, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&changed, "{sv}", "State", g_variant_new_uint32 (state));
  g_variant_builder_add (&changed, "{sv}", "LastBreakEndTime", g_variant_new_uint64 (last_end));

  g_dbus_connection_emit_signal (self->bus, NULL, SCREEN_TIME_PATH,
                                 "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                 g_variant_new ("(sa{sv}as)", SCREEN_TIME_IFACE, &changed, NULL),
                                 NULL);
}

/* ------------------------------------------------------------------------ */

static void
shell_break_dispatcher_dispose (GObject *object)
{
  ShellBreakDispatcher *self = SHELL_BREAK_DISPATCHER (object);

  if (self->manager)
    {
      ensure_disabled (self);
      g_signal_handlers_disconnect_by_data (self->manager, self);
    }

  if (self->dbus_id)
    g_dbus_connection_unregister_object (self->bus, self->dbus_id);
  self->dbus_id = 0;
  g_clear_object (&self->bus);

  g_clear_object (&self->manager);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_break_dispatcher_parent_class)->dispose (object);
}

static void
shell_break_dispatcher_class_init (ShellBreakDispatcherClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_break_dispatcher_dispose;
}

static void
shell_break_dispatcher_init (ShellBreakDispatcher *self)
{
}

/**
 * shell_break_dispatcher_new:
 * @manager: the break manager to follow
 *
 * Returns: (transfer full): a dispatcher showing @manager's breaks to the
 *   user, also exporting them on the screen time D-Bus interface
 */
ShellBreakDispatcher *
shell_break_dispatcher_new (ShellBreakManager *manager)
{
  ShellBreakDispatcher *self;
  g_autoptr (GError) error = NULL;

  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (manager), NULL);

  self = g_object_new (SHELL_TYPE_BREAK_DISPATCHER, NULL);
  self->manager = g_object_ref (manager);
  self->previous_state = SHELL_BREAK_STATE_DISABLED;

  self->app = shell_app_system_lookup_app (shell_app_system_get_default (), WELLBEING_APP_ID);
  if (self->app)
    g_object_ref (self->app);

  g_signal_connect_object (manager, "take-break",
                           G_CALLBACK (on_take_break), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (manager, "notify::state",
                           G_CALLBACK (on_state_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (manager, "notify::next-break-due-time",
                           G_CALLBACK (on_state_changed), self, G_CONNECT_SWAPPED);

  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (self->bus)
    {
      self->dbus_state = shell_break_manager_get_state (manager);
      self->dbus_last_break_end_time = (guint64) shell_break_manager_get_last_break_end_time (manager);
      self->dbus_id = g_dbus_connection_register_object (self->bus, SCREEN_TIME_PATH,
                                                         shell_util_lookup_dbus_interface (SCREEN_TIME_IFACE),
                                                         &screen_time_vtable, self, NULL, &error);
    }
  if (!self->dbus_id)
    g_warning ("Break reminders: cannot export the screen time interface: %s", error->message);

  g_signal_connect_object (manager, "notify::state",
                           G_CALLBACK (emit_screen_time_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (manager, "notify::last-break-end-time",
                           G_CALLBACK (emit_screen_time_changed), self, G_CONNECT_SWAPPED);

  if (shell_break_manager_get_state (manager) != SHELL_BREAK_STATE_DISABLED)
    on_state_changed (self);

  return self;
}
