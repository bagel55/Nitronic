/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright 2024, 2025 GNOME Foundation, Inc.
 *
 * Tracks how long the user has been actively using the device and says when
 * their screen time limit is reached: the parental controls session limit
 * (worked out by malcontent-timerd) if one is set, otherwise the wellbeing
 * daily limit from org.gnome.desktop.screen-time-limits.
 *
 * Active time is the time the user account spends logged in to at least one
 * active session, not idle (locked is a subset of idle) and not suspended:
 * the `active` state from sd_uid_get_state(), plus logind's `IdleHint` and
 * `PreparingForSleep`. Everything else is inactive.
 *
 * The user's state transitions are kept in a history file. All times are
 * wall clock seconds, rather than monotonic, since time has to keep counting
 * while the shell or the device is suspended. If the wall clock is changed
 * relative to the monotonic clock (for example by an NTP sync), all stored
 * times are adjusted.
 */
#include "config.h"

#include <math.h>
#include <glib/gi18n-lib.h>
#include <json-glib/json-glib.h>

#include "shell-enum-types.h"
#include "shell-global.h"
#include "shell-time-limits-manager-private.h"

#define SCREEN_TIME_LIMITS_SCHEMA "org.gnome.desktop.screen-time-limits"
#define HISTORY_FILE_NAME "session-active-history.json"

/* Values are stored in the history file: don't change them. */
typedef enum
{
  USER_STATE_INACTIVE = 0,
  USER_STATE_ACTIVE = 1,
} UserState;

typedef struct
{
  UserState old_state;
  UserState new_state;
  gint64 wall_time_secs;
} Transition;

struct _ShellTimeLimitsManager
{
  GObject parent_instance;

  const ShellScreenTimeClock *clock;
  gpointer clock_data;
  const ShellTimeLimitsBackend *backend;
  gpointer backend_data;
  GSettings *settings;
  GFile *history_file;

  ShellTimeLimitsState state;
  UserState user_state;
  GArray *transitions;            /* of Transition */
  gint64 last_state_change_time_secs;
  guint timer_id;
  guint time_change_id;
  gint64 clock_offset_secs;
  gboolean ignore_clock_offset_changes;

  /* State machine startup: loading the history file */
  gboolean loading;
  GCancellable *load_cancellable;

  /* malcontent-timerd */
  GCancellable *dbus_cancellable;
  gboolean have_estimated_times;
  guint64 current_session_end_secs;
  guint64 next_session_start_secs;
  guint64 latest_usage_end_secs;
  guint pending_dbus_calls;

  /* History file writes, one at a time; @store_pending holds the next one */
  gboolean store_running;
  gboolean store_pending;
  GBytes *store_contents;         /* NULL: delete the file */
};

enum
{
  PROP_0,
  PROP_STATE,
  PROP_DAILY_LIMIT_TIME,
  PROP_DAILY_LIMIT_ENABLED,
  PROP_GRAYSCALE_ENABLED,
  PROP_SHOULD_LOCK_SESSION,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

enum
{
  DAILY_LIMIT_REACHED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellTimeLimitsManager, shell_time_limits_manager, G_TYPE_OBJECT)

static void update_state (ShellTimeLimitsManager *self);
static void store_transitions (ShellTimeLimitsManager *self);
static void update_estimated_times (ShellTimeLimitsManager *self);

static const char *
state_to_string (ShellTimeLimitsState state)
{
  switch (state)
    {
    case SHELL_TIME_LIMITS_STATE_DISABLED:
      return "DISABLED";
    case SHELL_TIME_LIMITS_STATE_ACTIVE:
      return "ACTIVE";
    case SHELL_TIME_LIMITS_STATE_LIMIT_REACHED:
      return "LIMIT_REACHED";
    }
  return "UNKNOWN";
}

static const char *
user_state_to_string (UserState state)
{
  return state == USER_STATE_ACTIVE ? "ACTIVE" : "INACTIVE";
}

/* ISO 8601, for debug messages */
static char *
unix_to_string (gint64 secs)
{
  g_autoptr (GDateTime) date_time = g_date_time_new_from_unix_local (secs);

  return date_time ? g_date_time_format_iso8601 (date_time) : g_strdup_printf ("%" G_GINT64_FORMAT, secs);
}

gint64
shell_time_limits_manager_get_current_time (ShellTimeLimitsManager *self)
{
  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), 0);

  return (gint64) floor (self->clock->get_real_time (self->clock_data));
}

static gint64
get_clock_offset (ShellTimeLimitsManager *self)
{
  return (gint64) floor (self->clock->get_real_time (self->clock_data)) -
         (gint64) floor (self->clock->get_monotonic_time (self->clock_data));
}

static gboolean
session_limits_enabled (ShellTimeLimitsManager *self)
{
  return self->backend->session_limits_enabled (self->backend_data);
}

static gboolean
wellbeing_daily_limit_enabled (ShellTimeLimitsManager *self)
{
  return g_settings_get_boolean (self->settings, "daily-limit-enabled");
}

static gboolean
storing_transitions_enabled (ShellTimeLimitsManager *self)
{
  return session_limits_enabled (self) ||
         g_settings_get_boolean (self->settings, "history-enabled");
}

static Transition *
last_transition (ShellTimeLimitsManager *self)
{
  if (self->transitions->len == 0)
    return NULL;
  return &g_array_index (self->transitions, Transition, self->transitions->len - 1);
}

/* Start of today and of tomorrow. The day starts at 03:00, to avoid
 * 01:00–02:00 not existing (or existing twice) on daylight saving days. */
static void
get_start_of_today (gint64  now_secs,
                    gint64 *start_of_today_secs,
                    gint64 *start_of_tomorrow_secs)
{
  g_autoptr (GDateTime) now = g_date_time_new_from_unix_local (now_secs);
  g_autoptr (GDateTime) start_of_today = NULL;
  g_autoptr (GDateTime) start_of_tomorrow = NULL;

  start_of_today = g_date_time_new_local (g_date_time_get_year (now),
                                          g_date_time_get_month (now),
                                          g_date_time_get_day_of_month (now),
                                          3, 0, 0);

  /* between 00:00 and 03:00 it's still yesterday */
  if (g_date_time_compare (now, start_of_today) < 0)
    {
      GDateTime *yesterday = g_date_time_add_days (start_of_today, -1);

      g_date_time_unref (start_of_today);
      start_of_today = yesterday;
    }

  start_of_tomorrow = g_date_time_add_days (start_of_today, 1);

  *start_of_today_secs = g_date_time_to_unix (start_of_today);
  if (start_of_tomorrow_secs)
    *start_of_tomorrow_secs = g_date_time_to_unix (start_of_tomorrow);

  g_warn_if_fail (*start_of_today_secs <= now_secs);
}

static int
first_transition_index_since (ShellTimeLimitsManager *self,
                              gint64                  since_secs)
{
  for (guint i = 0; i < self->transitions->len; i++)
    {
      if (g_array_index (self->transitions, Transition, i).wall_time_secs >= since_secs)
        return (int) i;
    }
  return -1;
}

/* Time spent at the screen today. This is probably an under-estimate, as it's
 * based on logind's active user time rather than on input, which also counts
 * time spent in other desktops' sessions. If the clock changes it is wrong
 * until the history catches up, but never negative. */
static gint64
calculate_active_time_today (ShellTimeLimitsManager *self,
                             gint64                  now_secs,
                             gint64                  start_of_today_secs)
{
  int first = first_transition_index_since (self, start_of_today_secs);
  gint64 active_time = 0;
  /* in case the first transition today is active → inactive */
  gint64 active_start = start_of_today_secs;
  Transition *last;

  for (int i = first; first != -1 && i < (int) self->transitions->len; i++)
    {
      Transition *t = &g_array_index (self->transitions, Transition, i);

      if (t->new_state == USER_STATE_ACTIVE)
        active_start = t->wall_time_secs;
      else if (t->old_state == USER_STATE_ACTIVE)
        active_time += MAX (t->wall_time_secs - active_start, 0);
    }

  last = last_transition (self);
  if (last && last->new_state == USER_STATE_ACTIVE)
    active_time += MAX (now_secs - active_start, 0);

  return active_time;
}

/* When the wellbeing daily limit was reached today, or 0 if it hasn't been */
static gint64
calculate_wellbeing_daily_limit_reached_at (ShellTimeLimitsManager *self,
                                            gint64                  now_secs,
                                            gint64                  limit_secs,
                                            gint64                  start_of_today_secs)
{
  int first = first_transition_index_since (self, start_of_today_secs);
  gint64 active_time = 0;
  gint64 active_start = start_of_today_secs;
  Transition *last;

  for (int i = first; first != -1 && i < (int) self->transitions->len; i++)
    {
      Transition *t = &g_array_index (self->transitions, Transition, i);

      if (t->new_state == USER_STATE_ACTIVE)
        active_start = t->wall_time_secs;
      else if (t->old_state == USER_STATE_ACTIVE)
        active_time += MAX (t->wall_time_secs - active_start, 0);

      if (active_time >= limit_secs)
        return t->wall_time_secs - (active_time - limit_secs);
    }

  last = last_transition (self);
  if (last && last->new_state == USER_STATE_ACTIVE)
    active_time += MAX (now_secs - active_start, 0);

  if (active_time >= limit_secs)
    return now_secs - (active_time - limit_secs);

  return 0;
}

static gboolean
on_timer (gpointer user_data)
{
  ShellTimeLimitsManager *self = user_data;

  self->timer_id = 0;
  g_debug ("TimeLimitsManager: Scheduled state update");
  update_state (self);

  return G_SOURCE_REMOVE;
}

static void
schedule_update_state (ShellTimeLimitsManager *self,
                       guint64                 timeout_secs)
{
  if (self->timer_id)
    self->clock->source_remove (self->timer_id, self->clock_data);

  /* at least a second, to avoid spinning */
  timeout_secs = CLAMP (timeout_secs, 1, G_MAXUINT);

  g_debug ("TimeLimitsManager: Scheduling state update in %" G_GUINT64_FORMAT "s", timeout_secs);
  self->timer_id = self->clock->timeout_add_seconds ((guint) timeout_secs, on_timer, self,
                                                     self->clock_data);
}

static void
update_state (ShellTimeLimitsManager *self)
{
  gint64 now_secs, start_of_today_secs, start_of_tomorrow_secs;
  gint64 active_time_today_secs, limit_secs;
  gboolean limits_enabled, wellbeing_enabled;
  ShellTimeLimitsState new_state = self->state;

  if (self->state == SHELL_TIME_LIMITS_STATE_DISABLED || self->loading)
    return;

  now_secs = shell_time_limits_manager_get_current_time (self);
  get_start_of_today (now_secs, &start_of_today_secs, &start_of_tomorrow_secs);

  /* a new day since the state last changed resets the limit */
  if (start_of_today_secs > self->last_state_change_time_secs)
    new_state = SHELL_TIME_LIMITS_STATE_ACTIVE;

  limits_enabled = session_limits_enabled (self);

  /* Limits have just been enabled and the estimated times aren't known yet,
   * or they've been disabled and the backend hasn't said so yet. */
  if (limits_enabled && !self->have_estimated_times)
    return;

  if (limits_enabled)
    {
      g_autofree char *end = unix_to_string ((gint64) MIN (self->current_session_end_secs, G_MAXINT64));
      g_debug ("TimeLimitsManager: Parental controls session limits: current session end: %s", end);
    }

  active_time_today_secs = calculate_active_time_today (self, now_secs, start_of_today_secs);
  limit_secs = g_settings_get_uint (self->settings, "daily-limit-seconds");
  wellbeing_enabled = wellbeing_daily_limit_enabled (self);

  g_debug ("TimeLimitsManager: Wellbeing active time today: %" G_GINT64_FORMAT "s, daily limit %s%" G_GINT64_FORMAT "s",
           active_time_today_secs, wellbeing_enabled ? "" : "(disabled) ", limit_secs);

  /* While the user is inactive there's nothing to schedule until they're back. */
  if (limits_enabled)
    {
      if (self->next_session_start_secs <= (guint64) now_secs)
        {
          /* Just entered the daily schedule or a new day: the updated
           * estimates update the state again. */
          update_estimated_times (self);
          return;
        }

      if ((guint64) now_secs >= self->current_session_end_secs)
        {
          new_state = SHELL_TIME_LIMITS_STATE_LIMIT_REACHED;
          /* for when the session limit resets */
          schedule_update_state (self, self->next_session_start_secs - now_secs);
        }
      else if (self->user_state == USER_STATE_ACTIVE)
        {
          new_state = SHELL_TIME_LIMITS_STATE_ACTIVE;
          /* for when the session limit is expected to be reached */
          schedule_update_state (self, self->current_session_end_secs - now_secs);
        }
    }
  else if (wellbeing_enabled && active_time_today_secs >= limit_secs)
    {
      new_state = SHELL_TIME_LIMITS_STATE_LIMIT_REACHED;
      /* for when the daily limit resets */
      schedule_update_state (self, start_of_tomorrow_secs - now_secs);
    }
  else if (self->user_state == USER_STATE_ACTIVE)
    {
      new_state = SHELL_TIME_LIMITS_STATE_ACTIVE;
      /* for when the daily limit is expected to be reached */
      if (wellbeing_enabled)
        schedule_update_state (self, limit_secs - active_time_today_secs);
    }

  if (new_state != self->state)
    {
      g_debug ("TimeLimitsManager: State changed from %s to %s",
               state_to_string (self->state), state_to_string (new_state));

      self->state = new_state;
      self->last_state_change_time_secs = now_secs;

      g_object_freeze_notify (G_OBJECT (self));
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_STATE]);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_SHOULD_LOCK_SESSION]);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_TIME]);
      g_object_thaw_notify (G_OBJECT (self));

      if (new_state == SHELL_TIME_LIMITS_STATE_LIMIT_REACHED)
        g_signal_emit (self, signals[DAILY_LIMIT_REACHED], 0);
    }
}

static void
add_transition (ShellTimeLimitsManager *self,
                UserState               old_state,
                UserState               new_state,
                gint64                  wall_time_secs,
                gboolean                recalculate_state,
                gboolean                debug_log)
{
  Transition t = { old_state, new_state, wall_time_secs };

  g_array_append_val (self->transitions, t);
  self->user_state = new_state;

  if (debug_log)
    {
      g_autofree char *time = unix_to_string (wall_time_secs);
      g_debug ("TimeLimitsManager: User state changed from %s to %s at %s",
               user_state_to_string (old_state), user_state_to_string (new_state), time);
    }

  /* this may change the limit time and the timeouts */
  if (recalculate_state && self->state != SHELL_TIME_LIMITS_STATE_DISABLED)
    {
      g_object_freeze_notify (G_OBJECT (self));
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_TIME]);
      update_state (self);
      g_object_thaw_notify (G_OBJECT (self));
    }
}

/* ------------------------------------------------------------------------ */
/* malcontent-timerd                                                         */

static void
on_usage_recorded (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  ShellTimeLimitsManager *self = g_task_get_source_object (task);
  guint64 latest_usage_end = GPOINTER_TO_SIZE (g_task_get_task_data (task));
  g_autoptr (GError) error = NULL;

  self->pending_dbus_calls--;

  if (self->backend->record_usage_finish (self->backend_data, result, &error))
    {
      self->latest_usage_end_secs = MAX (self->latest_usage_end_secs, latest_usage_end);
    }
  else if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
    }
  else if (g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN))
    {
      /* limits should only be enabled while the daemon is available */
      if (session_limits_enabled (self))
        g_warning ("Failed to record usage: %s", error->message);
      else
        g_debug ("Parental controls timer daemon not available");
    }
  else
    {
      g_warning ("Failed to record usage: %s", error->message);
    }
}

/* @records: pairs of (start, end) times */
static void
record_usage (ShellTimeLimitsManager *self,
              const gint64           *records,
              guint                   n_records)
{
  g_auto (GVariantBuilder) builder = G_VARIANT_BUILDER_INIT (G_VARIANT_TYPE ("a(ttss)"));
  guint64 latest_usage_end = 0;
  GTask *task;

  for (guint i = 0; i < n_records; i++)
    {
      gint64 start = records[2 * i], end = records[2 * i + 1];
      g_autofree char *start_str = unix_to_string (start);
      g_autofree char *end_str = unix_to_string (end);

      g_debug ("Recording usage to the parental controls daemon: %s %s", start_str, end_str);
      g_variant_builder_add (&builder, "(ttss)", (guint64) start, (guint64) end, "login-session", "");

      /* the records should be in order, but don't rely on it */
      latest_usage_end = MAX (latest_usage_end, (guint64) end);
    }

  /* the task only carries the manager to the callback; the backend's call
   * is cancelled when the manager goes away */
  task = g_task_new (self, NULL, NULL, NULL);
  g_task_set_task_data (task, GSIZE_TO_POINTER (latest_usage_end), NULL);
  self->pending_dbus_calls++;
  self->backend->record_usage (self->backend_data, g_variant_builder_end (&builder),
                               self->dbus_cancellable, on_usage_recorded, task);
}

static void
on_estimated_times (GObject      *source,
                    GAsyncResult *result,
                    gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  ShellTimeLimitsManager *self = g_task_get_source_object (task);
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) times = NULL;
  g_autoptr (GError) error = NULL;
  gboolean limit_reached;
  guint64 current_start, next_end;

  self->pending_dbus_calls--;

  reply = self->backend->get_estimated_times_finish (self->backend_data, result, &error);
  if (!reply)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_debug ("Failed to get estimated screen time: %s", error->message);
      return;
    }

  g_variant_get_child (reply, 1, "@a{s(btttt)}", &times);
  self->have_estimated_times =
    g_variant_lookup (times, "", "(btttt)", &limit_reached, &current_start,
                      &self->current_session_end_secs,
                      &self->next_session_start_secs, &next_end);

  g_object_freeze_notify (G_OBJECT (self));
  update_state (self);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_TIME]);
  g_object_thaw_notify (G_OBJECT (self));
}

static void
update_estimated_times (ShellTimeLimitsManager *self)
{
  self->pending_dbus_calls++;
  self->backend->get_estimated_times (self->backend_data, self->dbus_cancellable,
                                      on_estimated_times,
                                      g_task_new (self, NULL, NULL, NULL));
}

/* ------------------------------------------------------------------------ */
/* The history file                                                          */

/*
 * The history file is a JSON array of objects with exactly these members:
 *  - `oldState`: a UserState
 *  - `newState`: a UserState, different from `oldState`
 *  - `wallTimeSecs`: seconds since the Unix epoch at which the transition
 *    happened, increasing from one element to the next
 */

/* Drop entries older than the threshold, but always keep the last one as the
 * starting point for the future. Always drop entries in the future (even if
 * that drops everything): only file corruption or the clock changing while
 * offline can cause those, and nothing useful can be recovered from them. */
static gboolean
keep_transition (gint64 wall_time_secs,
                 guint  idx,
                 guint  len,
                 gint64 now_secs)
{
  return wall_time_secs <= now_secs &&
         (wall_time_secs >= now_secs - SHELL_TIME_LIMITS_HISTORY_THRESHOLD_SECONDS ||
          idx == len - 1);
}

static gboolean
get_int_member (JsonObject *object,
                const char *name,
                gint64     *value)
{
  JsonNode *node = json_object_get_member (object, name);
  double d;

  if (!node || !JSON_NODE_HOLDS_VALUE (node))
    return FALSE;

  switch (json_node_get_value_type (node))
    {
    case G_TYPE_INT64:
      *value = json_node_get_int (node);
      break;
    case G_TYPE_DOUBLE:
      d = json_node_get_double (node);
      if (d != floor (d) || fabs (d) > 9007199254740991.0)
        return FALSE;
      *value = (gint64) d;
      break;
    default:
      return FALSE;
    }

  /* JavaScript's safe integers, which the format was defined with */
  return *value >= -9007199254740991 && *value <= 9007199254740991;
}

static gboolean
is_user_state (gint64 value)
{
  return value == USER_STATE_INACTIVE || value == USER_STATE_ACTIVE;
}

/* Loads what it can: entries before a malformed one are kept */
static gboolean
parse_history (ShellTimeLimitsManager  *self,
               const char              *contents,
               gsize                    length,
               GError                 **error)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autofree char *path = g_file_get_path (self->history_file);
  gint64 now_secs = shell_time_limits_manager_get_current_time (self);
  gint64 previous_wall_time_secs = 0;
  JsonArray *history;
  guint len;

  if (!json_parser_load_from_data (parser, contents, length, error))
    return FALSE;

  if (!json_parser_get_root (parser) ||
      !JSON_NODE_HOLDS_ARRAY (json_parser_get_root (parser)))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "%s does not contain an array", path);
      return FALSE;
    }

  history = json_node_get_array (json_parser_get_root (parser));
  len = json_array_get_length (history);

  for (guint i = 0; i < len; i++)
    {
      JsonNode *node = json_array_get_element (history, i);
      JsonObject *entry;
      gint64 old_state, new_state, wall_time_secs;

      if (!JSON_NODE_HOLDS_OBJECT (node) ||
          !(entry = json_node_get_object (node)) ||
          !get_int_member (entry, "oldState", &old_state) ||
          !get_int_member (entry, "newState", &new_state) ||
          !get_int_member (entry, "wallTimeSecs", &wall_time_secs) ||
          !is_user_state (old_state) ||
          !is_user_state (new_state) ||
          old_state == new_state ||
          wall_time_secs < previous_wall_time_secs)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "Malformed entry (index %u) in %s", i, path);
          return FALSE;
        }

      if (!keep_transition (wall_time_secs, i, len, now_secs))
        continue;

      add_transition (self, old_state, new_state, wall_time_secs, i == len - 1, FALSE);
      previous_wall_time_secs = wall_time_secs;
    }

  g_debug ("TimeLimitsManager: Loaded %u transitions from history", len);
  return TRUE;
}

static GBytes *
serialize_transitions (ShellTimeLimitsManager *self)
{
  GString *json = g_string_new ("[");

  for (guint i = 0; i < self->transitions->len; i++)
    {
      Transition *t = &g_array_index (self->transitions, Transition, i);

      g_string_append_printf (json, "%s{\"oldState\":%d,\"newState\":%d,\"wallTimeSecs\":%" G_GINT64_FORMAT "}",
                              i > 0 ? "," : "", t->old_state, t->new_state, t->wall_time_secs);
    }
  g_string_append_c (json, ']');

  return g_string_free_to_bytes (json);
}

static void start_store (ShellTimeLimitsManager *self);

static void
finish_store (ShellTimeLimitsManager *self,
              GError                 *error)
{
  if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
    g_warning ("Failed to store screen time limits data: %s", error->message);

  self->store_running = FALSE;
  if (self->store_pending)
    start_store (self);

  g_object_unref (self);
}

static void
on_history_replaced (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  g_file_replace_contents_finish (G_FILE (source), result, NULL, &error);
  finish_store (user_data, error);
}

static void
on_history_deleted (GObject      *source,
                    GAsyncResult *result,
                    gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  g_file_delete_finish (G_FILE (source), result, &error);
  finish_store (user_data, error);
}

static void
start_store (ShellTimeLimitsManager *self)
{
  g_autoptr (GBytes) contents = g_steal_pointer (&self->store_contents);

  self->store_pending = FALSE;
  self->store_running = TRUE;

  if (contents)
    g_file_replace_contents_bytes_async (self->history_file, contents, NULL, FALSE,
                                         G_FILE_CREATE_PRIVATE, NULL,
                                         on_history_replaced, g_object_ref (self));
  else
    g_file_delete_async (self->history_file, G_PRIORITY_DEFAULT, NULL,
                         on_history_deleted, g_object_ref (self));
}

/* Writes @contents (NULL: deletes the file) once the writes before are done */
static void
queue_store (ShellTimeLimitsManager *self,
             GBytes                 *contents)
{
  g_clear_pointer (&self->store_contents, g_bytes_unref);
  self->store_contents = contents;
  self->store_pending = TRUE;

  if (!self->store_running)
    start_store (self);
}

static void
store_transitions (ShellTimeLimitsManager *self)
{
  gint64 now_secs = shell_time_limits_manager_get_current_time (self);
  g_autoptr (GArray) kept = g_array_new (FALSE, FALSE, sizeof (Transition));
  g_autoptr (GArray) filtered = g_array_new (FALSE, FALSE, sizeof (Transition));
  g_autofree char *path = g_file_get_path (self->history_file);

  g_debug ("TimeLimitsManager: Storing screen time limits data to ‘%s’", path);

  /* drop old history */
  for (guint i = 0; i < self->transitions->len; i++)
    {
      Transition *t = &g_array_index (self->transitions, Transition, i);

      if (keep_transition (t->wall_time_secs, i, self->transitions->len, now_secs))
        g_array_append_val (kept, *t);
    }

  /* Drop consecutive pairs at the same time which cancel each other out,
   * from the user rapidly toggling screen time support on and off. */
  for (guint i = 0; i < kept->len; i++)
    {
      Transition *first = &g_array_index (kept, Transition, i);
      Transition *second = i + 1 < kept->len ? &g_array_index (kept, Transition, i + 1) : NULL;

      if (!second ||
          !(first->wall_time_secs == second->wall_time_secs &&
            first->old_state == second->new_state))
        g_array_append_val (filtered, *first);
    }

  g_array_unref (self->transitions);
  self->transitions = g_steal_pointer (&filtered);

  /* With parental controls session limits, record the finished active
   * periods the timer daemon hasn't been sent yet. */
  if (session_limits_enabled (self))
    {
      g_autoptr (GArray) records = g_array_new (FALSE, FALSE, sizeof (gint64));

      for (guint i = 0; i + 1 < self->transitions->len; i++)
        {
          Transition *start = &g_array_index (self->transitions, Transition, i);
          Transition *end = &g_array_index (self->transitions, Transition, i + 1);

          if (start->new_state != USER_STATE_ACTIVE ||
              end->new_state != USER_STATE_INACTIVE)
            continue;

          if ((guint64) end->wall_time_secs <= self->latest_usage_end_secs)
            continue;

          g_array_append_val (records, start->wall_time_secs);
          g_array_append_val (records, end->wall_time_secs);
        }

      if (records->len > 0)
        record_usage (self, (gint64 *) records->data, records->len / 2);
    }

  queue_store (self, self->transitions->len > 0 ? serialize_transitions (self) : NULL);
}

static void
delete_transitions (ShellTimeLimitsManager *self)
{
  g_autofree char *path = g_file_get_path (self->history_file);

  g_debug ("TimeLimitsManager: Deleting screen time limits data in ‘%s’", path);
  queue_store (self, NULL);
}

/* ------------------------------------------------------------------------ */
/* The state machine                                                         */

static UserState
calculate_user_state (ShellTimeLimitsManager *self)
{
  gboolean active = self->backend->get_user_active (self->backend_data) &&
                    !self->backend->get_preparing_for_sleep (self->backend_data);

  return active ? USER_STATE_ACTIVE : USER_STATE_INACTIVE;
}

static void
update_user_state (ShellTimeLimitsManager *self,
                   gboolean                store_updates)
{
  UserState old_state = self->user_state;
  UserState new_state = calculate_user_state (self);

  if (old_state == new_state)
    return;

  add_transition (self, old_state, new_state, shell_time_limits_manager_get_current_time (self),
                  TRUE, TRUE);
  if (store_updates)
    store_transitions (self);
}

/* Adjusts all the stored times by @offset_secs, when the wall clock changes
 * relative to the monotonic clock (for example after an NTP sync): the stored
 * times are then all off by the same amount. If that happens while the shell
 * isn't running, nothing can be done: old wrong history just ages out. */
static void
adjust_all_times (ShellTimeLimitsManager *self,
                  gint64                  offset_secs)
{
  g_debug ("TimeLimitsManager: Adjusting all times by %" G_GINT64_FORMAT "s", offset_secs);

  for (guint i = 0; i < self->transitions->len; i++)
    g_array_index (self->transitions, Transition, i).wall_time_secs += offset_secs;

  if (self->last_state_change_time_secs != 0)
    self->last_state_change_time_secs += offset_secs;

  self->clock_offset_secs += offset_secs;
}

static gboolean
on_time_changed (gpointer user_data)
{
  ShellTimeLimitsManager *self = user_data;
  gint64 new_offset, old_offset;

  if (self->ignore_clock_offset_changes || self->loading)
    return G_SOURCE_CONTINUE;

  new_offset = get_clock_offset (self);
  old_offset = self->clock_offset_secs;

  g_debug ("TimeLimitsManager: System clock changed, old offset %" G_GINT64_FORMAT "s, new offset %" G_GINT64_FORMAT "s",
           old_offset, new_offset);

  if (new_offset == old_offset)
    return G_SOURCE_CONTINUE;

  adjust_all_times (self, new_offset - old_offset);
  self->clock_offset_secs = new_offset;

  store_transitions (self);

  g_object_freeze_notify (G_OBJECT (self));
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_TIME]);
  update_state (self);
  g_object_thaw_notify (G_OBJECT (self));

  return G_SOURCE_CONTINUE;
}

/* Called once the history is loaded */
static void
finish_start (ShellTimeLimitsManager *self)
{
  Transition *last;

  self->loading = FALSE;
  g_clear_object (&self->load_cancellable);

  g_object_freeze_notify (G_OBJECT (self));

  /* a transition showing the startup */
  last = last_transition (self);
  if (!last || self->user_state != USER_STATE_ACTIVE)
    add_transition (self, USER_STATE_INACTIVE, USER_STATE_ACTIVE,
                    shell_time_limits_manager_get_current_time (self), TRUE, TRUE);

  self->clock_offset_secs = get_clock_offset (self);
  self->time_change_id = self->clock->time_change_notify (on_time_changed, self, self->clock_data);
  if (!self->time_change_id)
    g_warning ("Failed to listen for system clock changes");

  /* listening to prepare-for-sleep needs a delay inhibitor, to avoid races */
  self->backend->take_inhibitor (self->backend_data);

  update_user_state (self, FALSE);
  update_state (self);

  g_object_thaw_notify (G_OBJECT (self));
}

static void
on_history_loaded (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  ShellTimeLimitsManager *self = user_data;
  g_autofree char *contents = NULL;
  gsize length;
  g_autoptr (GError) error = NULL;

  if (!g_file_load_contents_finish (G_FILE (source), result, &contents, &length, NULL, &error))
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          g_object_unref (self);
          return;
        }
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        g_warning ("Failed to load screen time limits data: %s", error->message);
    }
  else
    {
      g_object_freeze_notify (G_OBJECT (self));
      /* carry on with whatever loaded */
      if (!parse_history (self, contents, length, &error))
        g_warning ("Failed to load screen time limits data: %s", error->message);
      g_object_thaw_notify (G_OBJECT (self));
    }

  finish_start (self);
  g_object_unref (self);
}

static void
start_state_machine (ShellTimeLimitsManager *self)
{
  /* the shell starts inside the user's session, so they should be active */
  self->user_state = USER_STATE_ACTIVE;
  g_array_set_size (self->transitions, 0);
  self->state = SHELL_TIME_LIMITS_STATE_ACTIVE;
  self->loading = TRUE;

  /* with session limits, also fetch the timer daemon's estimates */
  if (session_limits_enabled (self))
    update_estimated_times (self);

  /* A write still under way means the file is about to hold what's in
   * memory: since the state machine only stops in a running shell when the
   * history is turned off, that's nothing. */
  if (self->store_running || self->store_pending)
    {
      finish_start (self);
      return;
    }

  self->load_cancellable = g_cancellable_new ();
  g_file_load_contents_async (self->history_file, self->load_cancellable,
                              on_history_loaded, g_object_ref (self));
}

static void
stop_state_machine (ShellTimeLimitsManager *self)
{
  gboolean was_loading = self->loading;

  if (self->time_change_id)
    self->clock->source_remove (self->time_change_id, self->clock_data);
  self->time_change_id = 0;
  self->clock_offset_secs = 0;

  if (self->timer_id)
    self->clock->source_remove (self->timer_id, self->clock_data);
  self->timer_id = 0;

  g_cancellable_cancel (self->load_cancellable);
  g_clear_object (&self->load_cancellable);
  self->loading = FALSE;

  self->backend->release_inhibitor (self->backend_data);

  self->state = SHELL_TIME_LIMITS_STATE_DISABLED;
  self->last_state_change_time_secs = 0;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_STATE]);

  if (storing_transitions_enabled (self))
    {
      /* nothing to store if the history never got loaded */
      if (was_loading)
        return;

      /* a transition showing the shutdown */
      if (self->user_state != USER_STATE_INACTIVE)
        add_transition (self, USER_STATE_ACTIVE, USER_STATE_INACTIVE,
                        shell_time_limits_manager_get_current_time (self), TRUE, TRUE);

      store_transitions (self);
    }
  else
    {
      /* the transitions stay in memory until the next start, so the period
       * the user was active for can still be sent to the timer daemon */
      delete_transitions (self);
    }
}

static void
update_state_machine (ShellTimeLimitsManager *self)
{
  if (!storing_transitions_enabled (self))
    {
      if (self->state != SHELL_TIME_LIMITS_STATE_DISABLED)
        stop_state_machine (self);
      return;
    }

  if (self->state == SHELL_TIME_LIMITS_STATE_DISABLED)
    start_state_machine (self);
  else
    update_state (self);
}

/* ------------------------------------------------------------------------ */
/* Backend events                                                            */

void
shell_time_limits_manager_user_changed (ShellTimeLimitsManager *self)
{
  g_return_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self));

  if (self->state == SHELL_TIME_LIMITS_STATE_DISABLED || self->loading)
    return;

  update_user_state (self, TRUE);
}

void
shell_time_limits_manager_prepare_for_sleep (ShellTimeLimitsManager *self,
                                             gboolean                preparing_for_sleep)
{
  g_return_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self));

  if (self->state == SHELL_TIME_LIMITS_STATE_DISABLED || self->loading)
    return;

  /* Back from sleep: take another inhibitor, and update the clock offset
   * for the monotonic clock not having advanced while asleep. */
  if (!preparing_for_sleep)
    {
      self->backend->take_inhibitor (self->backend_data);
      self->clock_offset_secs = get_clock_offset (self);
      self->ignore_clock_offset_changes = FALSE;
    }

  update_user_state (self, TRUE);

  /* Going to sleep: let it happen, and ignore clock offset changes from the
   * monotonic clock stopping until the offset is updated on resume. */
  if (preparing_for_sleep)
    {
      self->ignore_clock_offset_changes = TRUE;
      self->backend->release_inhibitor (self->backend_data);
    }
}

void
shell_time_limits_manager_session_limits_changed (ShellTimeLimitsManager *self)
{
  Transition *last;

  g_return_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self));

  g_object_freeze_notify (G_OBJECT (self));

  /* the state machine may need to start or stop */
  update_state_machine (self);

  /* Send the timer daemon the active period so far, so its estimate of the
   * remaining time is right: it only stores periods once they've finished.
   * Its EstimatedTimesChanged then updates the state. */
  last = last_transition (self);
  if (last && last->new_state == USER_STATE_ACTIVE)
    {
      gint64 record[2] = { last->wall_time_secs, shell_time_limits_manager_get_current_time (self) };

      record_usage (self, record, 1);
    }

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_TIME]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_ENABLED]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_SHOULD_LOCK_SESSION]);
  g_object_thaw_notify (G_OBJECT (self));
}

void
shell_time_limits_manager_estimated_times_changed (ShellTimeLimitsManager *self)
{
  g_return_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self));

  update_estimated_times (self);
}

gboolean
shell_time_limits_manager_is_busy (ShellTimeLimitsManager *self)
{
  return self->loading || self->store_running || self->pending_dbus_calls > 0;
}

/* ------------------------------------------------------------------------ */

static void
on_settings_changed (ShellTimeLimitsManager *self,
                     const char             *key)
{
  g_object_freeze_notify (G_OBJECT (self));

  update_state_machine (self);

  if (g_str_equal (key, "daily-limit-seconds"))
    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_TIME]);
  else if (g_str_equal (key, "daily-limit-enabled"))
    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DAILY_LIMIT_ENABLED]);
  else if (g_str_equal (key, "grayscale"))
    g_object_notify_by_pspec (G_OBJECT (self), props[PROP_GRAYSCALE_ENABLED]);

  g_object_thaw_notify (G_OBJECT (self));
}

/**
 * shell_time_limits_manager_shutdown:
 * @self: a #ShellTimeLimitsManager
 *
 * Stops tracking and writes out the history, blocking until it's written.
 */
void
shell_time_limits_manager_shutdown (ShellTimeLimitsManager *self)
{
  g_return_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self));

  if (self->state != SHELL_TIME_LIMITS_STATE_DISABLED)
    stop_state_machine (self);

  while (self->store_running || self->pending_dbus_calls > 0)
    g_main_context_iteration (NULL, TRUE);
}

ShellTimeLimitsState
shell_time_limits_manager_get_state (ShellTimeLimitsManager *self)
{
  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), SHELL_TIME_LIMITS_STATE_DISABLED);

  return self->state;
}

gboolean
shell_time_limits_manager_get_parental_controls_session_limits_enabled (ShellTimeLimitsManager *self)
{
  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), FALSE);

  return session_limits_enabled (self);
}

/**
 * shell_time_limits_manager_get_daily_limit_time:
 * @self: a #ShellTimeLimitsManager
 *
 * When the daily limit will be reached, considering both the parental
 * controls and the wellbeing limits: in the future if the user is active and
 * hasn't reached it yet, when it was reached if they have, and 0 if the user
 * is inactive without having reached it, or limits are disabled.
 *
 * Returns: wall clock seconds since the Unix epoch
 */
guint64
shell_time_limits_manager_get_daily_limit_time (ShellTimeLimitsManager *self)
{
  gint64 now_secs, start_of_today_secs, limit_secs;

  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), 0);

  if (session_limits_enabled (self))
    {
      if (self->state == SHELL_TIME_LIMITS_STATE_DISABLED ||
          self->user_state == USER_STATE_INACTIVE ||
          !self->have_estimated_times)
        return 0;

      return self->current_session_end_secs;
    }

  if (self->state == SHELL_TIME_LIMITS_STATE_DISABLED)
    return 0;

  now_secs = shell_time_limits_manager_get_current_time (self);
  get_start_of_today (now_secs, &start_of_today_secs, NULL);
  limit_secs = g_settings_get_uint (self->settings, "daily-limit-seconds");

  if (self->state == SHELL_TIME_LIMITS_STATE_ACTIVE)
    {
      gint64 active_time_today_secs;

      if (!wellbeing_daily_limit_enabled (self) ||
          self->user_state != USER_STATE_ACTIVE)
        return 0;

      active_time_today_secs = calculate_active_time_today (self, now_secs, start_of_today_secs);
      return now_secs + MAX (limit_secs - active_time_today_secs, 0);
    }

  return calculate_wellbeing_daily_limit_reached_at (self, now_secs, limit_secs, start_of_today_secs);
}

gboolean
shell_time_limits_manager_get_daily_limit_enabled (ShellTimeLimitsManager *self)
{
  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), FALSE);

  return session_limits_enabled (self) || wellbeing_daily_limit_enabled (self);
}

/* Whether the screen turns grayscale once the daily limit is reached */
gboolean
shell_time_limits_manager_get_grayscale_enabled (ShellTimeLimitsManager *self)
{
  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), FALSE);

  return g_settings_get_boolean (self->settings, "grayscale");
}

/* Whether the session should be locked: the parental controls limit is reached */
gboolean
shell_time_limits_manager_get_should_lock_session (ShellTimeLimitsManager *self)
{
  g_return_val_if_fail (SHELL_IS_TIME_LIMITS_MANAGER (self), FALSE);

  return self->state == SHELL_TIME_LIMITS_STATE_LIMIT_REACHED &&
         session_limits_enabled (self);
}

static void
shell_time_limits_manager_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  ShellTimeLimitsManager *self = SHELL_TIME_LIMITS_MANAGER (object);

  switch (prop_id)
    {
    case PROP_STATE:
      g_value_set_enum (value, self->state);
      break;
    case PROP_DAILY_LIMIT_TIME:
      g_value_set_uint64 (value, shell_time_limits_manager_get_daily_limit_time (self));
      break;
    case PROP_DAILY_LIMIT_ENABLED:
      g_value_set_boolean (value, shell_time_limits_manager_get_daily_limit_enabled (self));
      break;
    case PROP_GRAYSCALE_ENABLED:
      g_value_set_boolean (value, shell_time_limits_manager_get_grayscale_enabled (self));
      break;
    case PROP_SHOULD_LOCK_SESSION:
      g_value_set_boolean (value, shell_time_limits_manager_get_should_lock_session (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_time_limits_manager_dispose (GObject *object)
{
  ShellTimeLimitsManager *self = SHELL_TIME_LIMITS_MANAGER (object);

  g_cancellable_cancel (self->dbus_cancellable);
  g_cancellable_cancel (self->load_cancellable);

  if (self->timer_id)
    self->clock->source_remove (self->timer_id, self->clock_data);
  self->timer_id = 0;
  if (self->time_change_id)
    self->clock->source_remove (self->time_change_id, self->clock_data);
  self->time_change_id = 0;

  if (self->backend_data)
    {
      self->backend->release_inhibitor (self->backend_data);
      self->backend->detach (self->backend_data);
      self->backend_data = NULL;
    }

  if (self->settings)
    g_signal_handlers_disconnect_by_data (self->settings, self);
  g_clear_object (&self->settings);

  G_OBJECT_CLASS (shell_time_limits_manager_parent_class)->dispose (object);
}

static void
shell_time_limits_manager_finalize (GObject *object)
{
  ShellTimeLimitsManager *self = SHELL_TIME_LIMITS_MANAGER (object);

  g_clear_object (&self->dbus_cancellable);
  g_clear_object (&self->load_cancellable);
  g_clear_object (&self->history_file);
  g_clear_pointer (&self->store_contents, g_bytes_unref);
  g_clear_pointer (&self->transitions, g_array_unref);

  G_OBJECT_CLASS (shell_time_limits_manager_parent_class)->finalize (object);
}

static void
shell_time_limits_manager_class_init (ShellTimeLimitsManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_time_limits_manager_get_property;
  object_class->dispose = shell_time_limits_manager_dispose;
  object_class->finalize = shell_time_limits_manager_finalize;

  props[PROP_STATE] =
    g_param_spec_enum ("state", NULL, NULL,
                       SHELL_TYPE_TIME_LIMITS_STATE, SHELL_TIME_LIMITS_STATE_DISABLED,
                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_DAILY_LIMIT_TIME] =
    g_param_spec_uint64 ("daily-limit-time", NULL, NULL,
                         0, G_MAXUINT64, 0,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_DAILY_LIMIT_ENABLED] =
    g_param_spec_boolean ("daily-limit-enabled", NULL, NULL, TRUE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_GRAYSCALE_ENABLED] =
    g_param_spec_boolean ("grayscale-enabled", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_SHOULD_LOCK_SESSION] =
    g_param_spec_boolean ("should-lock-session", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);

  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[DAILY_LIMIT_REACHED] =
    g_signal_new ("daily-limit-reached", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_time_limits_manager_init (ShellTimeLimitsManager *self)
{
  self->transitions = g_array_new (FALSE, FALSE, sizeof (Transition));
  self->dbus_cancellable = g_cancellable_new ();
}

ShellTimeLimitsManager *
shell_time_limits_manager_new_full (const ShellScreenTimeClock   *clock,
                                    gpointer                      clock_data,
                                    const ShellTimeLimitsBackend *backend,
                                    gpointer                      backend_data,
                                    GSettings                    *settings,
                                    GFile                        *history_file)
{
  ShellTimeLimitsManager *self = g_object_new (SHELL_TYPE_TIME_LIMITS_MANAGER, NULL);

  self->clock = clock;
  self->clock_data = clock_data;
  self->backend = backend;
  self->backend_data = backend_data;
  self->settings = g_object_ref (settings);
  self->history_file = g_object_ref (history_file);

  g_signal_connect_swapped (self->settings, "changed",
                            G_CALLBACK (on_settings_changed), self);

  self->backend->attach (self->backend_data, self);

  /* start tracking */
  update_state_machine (self);

  return self;
}

/**
 * shell_time_limits_manager_new:
 *
 * Returns: (transfer full): a new #ShellTimeLimitsManager
 */
ShellTimeLimitsManager *
shell_time_limits_manager_new (void)
{
  g_autoptr (GSettings) settings = g_settings_new (SCREEN_TIME_LIMITS_SCHEMA);
  g_autofree char *path = g_build_filename (shell_global_get_userdatadir (shell_global_get ()),
                                            HISTORY_FILE_NAME, NULL);
  g_autoptr (GFile) history_file = g_file_new_for_path (path);

  return shell_time_limits_manager_new_full (shell_screen_time_clock_get_default (), NULL,
                                             shell_time_limits_system_backend (),
                                             shell_time_limits_system_backend_data_new (),
                                             settings, history_file);
}
