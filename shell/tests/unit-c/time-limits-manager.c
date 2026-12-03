/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright 2024, 2025 GNOME Foundation, Inc.
 *
 * Tests ShellTimeLimitsManager against a simulated clock and system.
 *
 * The harness keeps a queue of events sorted by wall clock time: the user's
 * logind state changing, sleep and resume, the wall clock being changed,
 * parental controls and settings changes, the timer daemon's estimates
 * changing, the manager's own timers, and checks. Each step jumps the clock to
 * the next event, so hours of use pass instantly; after each one, the
 * manager's file and D-Bus work is allowed to finish. Times are written in
 * ISO 8601 (the test runs in UTC) since the daily limit resets at 03:00.
 */
#include "config.h"

#include <glib/gstdio.h>
#include <json-glib/json-glib.h>

#include "shell-enum-types.h"
#include "shell-time-limits-manager-private.h"

#define SCHEMA "org.gnome.desktop.screen-time-limits"
#define NO_LIMIT_TIME G_MAXUINT64

typedef struct _Harness Harness;
typedef void (*HarnessFunc) (Harness *harness);

typedef enum
{
  EVENT_TIMEOUT,
  EVENT_TIME_CHANGE,
  EVENT_PREPARING_FOR_SLEEP,
  EVENT_USER_STATE,
  EVENT_SESSION_LIMITS,
  EVENT_ESTIMATED_TIMES,
  EVENT_SETTING,
  EVENT_EXPECT,
  EVENT_EXPECT_USAGE,
  EVENT_SHUTDOWN,
  EVENT_CALL,
} EventType;

typedef struct
{
  EventType type;
  gint64 time;

  /* timeouts */
  guint id;
  guint interval;
  GSourceFunc func;
  gpointer func_data;

  /* time changes */
  gint64 new_time;
  HarnessFunc callback;      /* also EVENT_CALL */

  gboolean flag;             /* preparing for sleep, idle hint, session limits */
  const char *user_state;

  /* estimated times */
  guint64 times[5];          /* limit reached, current start, current end, next start, next end */

  /* settings */
  const char *key;
  GVariant *value;

  /* expectations */
  ShellTimeLimitsState state;
  gboolean check_limit_time;
  guint64 limit_time;
  gint64 usage_start, usage_end;
} Event;

struct _Harness
{
  gint64 now;
  gint64 clock_offset;       /* the monotonic clock lags by this */
  guint next_id;
  GList *events;             /* sorted by time, oldest first */
  GSourceFunc time_change_func;
  gpointer time_change_data;
  guint time_change_id;

  /* logind */
  const char *user_state;
  gboolean idle_hint;
  gboolean preparing_for_sleep;

  /* parental controls and malcontent-timerd */
  gboolean session_limits_enabled;
  guint64 times[5];
  gint64 usage_start, usage_end;

  GSettings *settings;
  GFile *history_file;
  ShellTimeLimitsManager *manager;
};

static gint64
T (const char *iso8601)
{
  g_autoptr (GDateTime) date_time = g_date_time_new_from_iso8601 (iso8601, NULL);

  g_assert_nonnull (date_time);
  return g_date_time_to_unix (date_time);
}

/* Called as (new, queued): events at the same time keep the order they were
 * added in. */
static int
compare_events (gconstpointer a,
                gconstpointer b)
{
  const Event *ea = a, *eb = b;

  return ea->time < eb->time ? -1 : 1;
}

static Event *
add_event_at (Harness   *harness,
              EventType  type,
              gint64     time)
{
  Event *event = g_new0 (Event, 1);

  g_assert_cmpint (time, >=, harness->now);
  event->type = type;
  event->time = time;
  harness->events = g_list_insert_sorted (harness->events, event, compare_events);
  return event;
}

static Event *
add_event (Harness    *harness,
           EventType   type,
           const char *time)
{
  return add_event_at (harness, type, T (time));
}

static void
free_event (Event *event)
{
  g_clear_pointer (&event->value, g_variant_unref);
  g_free (event);
}

/* ------------------------------------------------------------------------ */
/* The simulated clock                                                       */

static double
mock_get_real_time (gpointer data)
{
  return ((Harness *) data)->now;
}

static double
mock_get_monotonic_time (gpointer data)
{
  Harness *harness = data;

  return harness->now - harness->clock_offset;
}

static guint
mock_timeout_add_seconds (guint       seconds,
                          GSourceFunc func,
                          gpointer    func_data,
                          gpointer    data)
{
  Harness *harness = data;
  Event *event = add_event_at (harness, EVENT_TIMEOUT, harness->now + seconds);

  event->id = ++harness->next_id;
  event->interval = seconds;
  event->func = func;
  event->func_data = func_data;
  return event->id;
}

static guint
mock_time_change_notify (GSourceFunc func,
                         gpointer    func_data,
                         gpointer    data)
{
  Harness *harness = data;

  g_assert_null (harness->time_change_func);
  harness->time_change_func = func;
  harness->time_change_data = func_data;
  harness->time_change_id = ++harness->next_id;
  return harness->time_change_id;
}

static void
mock_source_remove (guint    id,
                    gpointer data)
{
  Harness *harness = data;

  if (harness->time_change_func && id == harness->time_change_id)
    {
      harness->time_change_func = NULL;
      harness->time_change_id = 0;
      return;
    }

  for (GList *l = harness->events; l; l = l->next)
    {
      Event *event = l->data;

      if (event->type == EVENT_TIMEOUT && event->id == id)
        {
          harness->events = g_list_delete_link (harness->events, l);
          free_event (event);
          return;
        }
    }

  g_assert_not_reached ();
}

static const ShellScreenTimeClock mock_clock = {
  .get_real_time = mock_get_real_time,
  .get_monotonic_time = mock_get_monotonic_time,
  .timeout_add_seconds = mock_timeout_add_seconds,
  .time_change_notify = mock_time_change_notify,
  .source_remove = mock_source_remove,
};

/* ------------------------------------------------------------------------ */
/* The simulated system                                                      */

static void
mock_attach (gpointer                data,
             ShellTimeLimitsManager *manager)
{
  Harness *harness = data;

  harness->manager = manager;
}

static void
mock_detach (gpointer data)
{
}

static gboolean
mock_session_limits_enabled (gpointer data)
{
  return ((Harness *) data)->session_limits_enabled;
}

static gboolean
mock_get_user_active (gpointer data)
{
  Harness *harness = data;

  return g_str_equal (harness->user_state, "active") && !harness->idle_hint;
}

static gboolean
mock_get_preparing_for_sleep (gpointer data)
{
  return ((Harness *) data)->preparing_for_sleep;
}

static void
mock_inhibitor (gpointer data)
{
}

static void
mock_record_usage (gpointer             data,
                   GVariant            *entries,
                   GCancellable        *cancellable,
                   GAsyncReadyCallback  callback,
                   gpointer             user_data)
{
  Harness *harness = data;
  g_autoptr (GVariant) owned = g_variant_ref_sink (entries);
  g_autoptr (GTask) task = g_task_new (NULL, cancellable, callback, user_data);
  guint64 start, end;

  /* the first entry is enough for the tests */
  g_variant_get_child (owned, 0, "(ttss)", &start, &end, NULL, NULL);
  harness->usage_start = start;
  harness->usage_end = end;

  g_task_return_boolean (task, TRUE);
}

static gboolean
mock_record_usage_finish (gpointer       data,
                          GAsyncResult  *result,
                          GError       **error)
{
  return g_task_propagate_boolean (G_TASK (result), error);
}

static void
mock_get_estimated_times (gpointer             data,
                          GCancellable        *cancellable,
                          GAsyncReadyCallback  callback,
                          gpointer             user_data)
{
  Harness *harness = data;
  g_autoptr (GTask) task = g_task_new (NULL, cancellable, callback, user_data);
  g_auto (GVariantBuilder) builder = G_VARIANT_BUILDER_INIT (G_VARIANT_TYPE ("a{s(btttt)}"));
  GVariant *reply;

  g_variant_builder_add (&builder, "{s(btttt)}", "", (gboolean) harness->times[0],
                         harness->times[1], harness->times[2], harness->times[3], harness->times[4]);
  reply = g_variant_ref_sink (g_variant_new ("(ta{s(btttt)})", (guint64) harness->now, &builder));

  g_task_return_pointer (task, reply, (GDestroyNotify) g_variant_unref);
}

static GVariant *
mock_get_estimated_times_finish (gpointer       data,
                                 GAsyncResult  *result,
                                 GError       **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

static const ShellTimeLimitsBackend mock_backend = {
  .attach = mock_attach,
  .detach = mock_detach,
  .session_limits_enabled = mock_session_limits_enabled,
  .get_user_active = mock_get_user_active,
  .get_preparing_for_sleep = mock_get_preparing_for_sleep,
  .take_inhibitor = mock_inhibitor,
  .release_inhibitor = mock_inhibitor,
  .record_usage = mock_record_usage,
  .record_usage_finish = mock_record_usage_finish,
  .get_estimated_times = mock_get_estimated_times,
  .get_estimated_times_finish = mock_get_estimated_times_finish,
};

/* ------------------------------------------------------------------------ */
/* Setting up                                                                */

/* @history: the history file's contents, or NULL for no file */
static void
harness_init (Harness    *harness,
              gboolean    history_enabled,
              gboolean    daily_limit_enabled,
              guint       daily_limit_seconds,
              gboolean    session_limits_enabled,
              const char *history)
{
  g_autoptr (GFileIOStream) stream = NULL;
  g_autoptr (GError) error = NULL;

  memset (harness, 0, sizeof (*harness));
  harness->clock_offset = 100;   /* arbitrary */
  harness->user_state = "active";
  harness->session_limits_enabled = session_limits_enabled;
  harness->times[1] = 0;
  harness->times[2] = NO_LIMIT_TIME;
  harness->times[3] = NO_LIMIT_TIME;
  harness->times[4] = NO_LIMIT_TIME;

  harness->settings = g_settings_new (SCHEMA);
  g_settings_set_boolean (harness->settings, "history-enabled", history_enabled);
  g_settings_set_boolean (harness->settings, "daily-limit-enabled", daily_limit_enabled);
  g_settings_set_uint (harness->settings, "daily-limit-seconds", daily_limit_seconds);
  g_settings_set_boolean (harness->settings, "grayscale", FALSE);

  harness->history_file = g_file_new_tmp ("nitronic-time-limits-manager-test-XXXXXX.json",
                                          &stream, &error);
  g_assert_no_error (error);
  if (history)
    g_output_stream_write_all (g_io_stream_get_output_stream (G_IO_STREAM (stream)),
                               history, strlen (history), NULL, NULL, &error);
  g_assert_no_error (error);
  g_io_stream_close (G_IO_STREAM (stream), NULL, &error);
  g_assert_no_error (error);
  if (!history)
    g_file_delete (harness->history_file, NULL, &error);
  g_assert_no_error (error);
}

static void
settle (Harness *harness)
{
  for (;;)
    {
      while (g_main_context_pending (NULL))
        g_main_context_iteration (NULL, FALSE);

      if (!harness->manager || !shell_time_limits_manager_is_busy (harness->manager))
        break;

      g_main_context_iteration (NULL, TRUE);
    }
}

static void
create_manager (Harness    *harness,
                const char *time)
{
  ShellTimeLimitsManager *manager;

  harness->now = T (time);
  manager = shell_time_limits_manager_new_full (&mock_clock, harness, &mock_backend, harness,
                                                harness->settings, harness->history_file);
  g_assert_true (harness->manager == manager);
  settle (harness);
}

static void
harness_clear (Harness *harness)
{
  g_clear_object (&harness->manager);
  g_file_delete (harness->history_file, NULL, NULL);
  g_clear_object (&harness->history_file);
  g_clear_object (&harness->settings);
  g_list_free_full (harness->events, (GDestroyNotify) free_event);
  harness->events = NULL;
}

/* ------------------------------------------------------------------------ */
/* Events                                                                    */

static void
add_user_state_change (Harness    *harness,
                       const char *time,
                       const char *state,
                       gboolean    idle_hint)
{
  Event *event = add_event (harness, EVENT_USER_STATE, time);

  event->user_state = state;
  event->flag = idle_hint;
}

/* The wall clock changes from @time to @new_time; @callback adds the events
 * after it, which are in the new epoch. */
static void
add_time_change (Harness     *harness,
                 const char  *time,
                 const char  *new_time,
                 HarnessFunc  callback)
{
  Event *event = add_event (harness, EVENT_TIME_CHANGE, time);

  event->new_time = T (new_time);
  event->callback = callback;
}

/* Sleeps at @time for @duration seconds; add no events in between */
static void
add_sleep_and_resume (Harness    *harness,
                      const char *time,
                      gint64      duration)
{
  gint64 start = T (time);
  Event *event;

  add_event_at (harness, EVENT_PREPARING_FOR_SLEEP, start)->flag = TRUE;
  event = add_event_at (harness, EVENT_TIME_CHANGE, start + 1);
  event->new_time = start + duration - 1;
  add_event_at (harness, EVENT_PREPARING_FOR_SLEEP, start + duration)->flag = FALSE;
}

static void
add_session_limits_change (Harness    *harness,
                           const char *time,
                           gboolean    enabled)
{
  add_event (harness, EVENT_SESSION_LIMITS, time)->flag = enabled;
}

static void
add_estimated_times_change (Harness    *harness,
                            const char *time,
                            gboolean    limit_reached,
                            const char *current_start,
                            const char *current_end,
                            const char *next_start,
                            const char *next_end)
{
  Event *event = add_event (harness, EVENT_ESTIMATED_TIMES, time);

  event->times[0] = limit_reached;
  event->times[1] = T (current_start);
  event->times[2] = T (current_end);
  event->times[3] = T (next_start);
  event->times[4] = T (next_end);
}

static void
add_setting_change (Harness    *harness,
                    const char *time,
                    const char *key,
                    GVariant   *value)
{
  Event *event = add_event (harness, EVENT_SETTING, time);

  event->key = key;
  event->value = g_variant_ref_sink (value);
}

static void
expect_state (Harness              *harness,
              const char           *time,
              ShellTimeLimitsState  state)
{
  add_event (harness, EVENT_EXPECT, time)->state = state;
}

static void
expect_limit (Harness              *harness,
              const char           *time,
              ShellTimeLimitsState  state,
              guint64               limit_time)
{
  Event *event = add_event (harness, EVENT_EXPECT, time);

  event->state = state;
  event->check_limit_time = TRUE;
  event->limit_time = limit_time;
}

static void
expect_usage (Harness    *harness,
              const char *time,
              const char *start,
              const char *end)
{
  Event *event = add_event (harness, EVENT_EXPECT_USAGE, time);

  event->usage_start = T (start);
  event->usage_end = T (end);
}

static void
shutdown_manager (Harness    *harness,
                  const char *time)
{
  add_event (harness, EVENT_SHUTDOWN, time);
}

static void
add_call (Harness     *harness,
          const char  *time,
          HarnessFunc  callback)
{
  add_event (harness, EVENT_CALL, time)->callback = callback;
}

static void
check_state (Harness *harness,
             Event   *event)
{
  g_autoptr (GEnumClass) klass = g_type_class_ref (SHELL_TYPE_TIME_LIMITS_STATE);
  g_autoptr (GDateTime) date_time = g_date_time_new_from_unix_utc (event->time);
  g_autofree char *time = g_date_time_format_iso8601 (date_time);

  g_test_message ("%s: expecting %s", time, g_enum_get_value (klass, event->state)->value_nick);
  g_assert_cmpstr (g_enum_get_value (klass, shell_time_limits_manager_get_state (harness->manager))->value_nick, ==,
                   g_enum_get_value (klass, event->state)->value_nick);

  if (event->check_limit_time)
    g_assert_cmpuint (shell_time_limits_manager_get_daily_limit_time (harness->manager), ==,
                      event->limit_time);
}

static void
run (Harness *harness)
{
  while (harness->events)
    {
      Event *event = harness->events->data;

      harness->events = g_list_delete_link (harness->events, harness->events);
      harness->now = event->time;

      switch (event->type)
        {
        case EVENT_TIMEOUT:
          if (event->func (event->func_data))
            {
              event->time += event->interval;
              harness->events = g_list_insert_sorted (harness->events, event, compare_events);
              settle (harness);
              continue;
            }
          break;
        case EVENT_TIME_CHANGE:
          harness->clock_offset += event->new_time - harness->now;
          harness->now = event->new_time;
          if (event->callback)
            event->callback (harness);
          if (harness->time_change_func)
            harness->time_change_func (harness->time_change_data);
          break;
        case EVENT_PREPARING_FOR_SLEEP:
          harness->preparing_for_sleep = event->flag;
          shell_time_limits_manager_prepare_for_sleep (harness->manager, event->flag);
          break;
        case EVENT_USER_STATE:
          harness->user_state = event->user_state;
          harness->idle_hint = event->flag;
          shell_time_limits_manager_user_changed (harness->manager);
          break;
        case EVENT_SESSION_LIMITS:
          harness->session_limits_enabled = event->flag;
          shell_time_limits_manager_session_limits_changed (harness->manager);
          break;
        case EVENT_ESTIMATED_TIMES:
          memcpy (harness->times, event->times, sizeof (harness->times));
          shell_time_limits_manager_estimated_times_changed (harness->manager);
          break;
        case EVENT_SETTING:
          g_settings_set_value (harness->settings, event->key, event->value);
          break;
        case EVENT_EXPECT:
          check_state (harness, event);
          break;
        case EVENT_EXPECT_USAGE:
          g_assert_cmpint (harness->usage_start, ==, event->usage_start);
          g_assert_cmpint (harness->usage_end, ==, event->usage_end);
          break;
        case EVENT_SHUTDOWN:
          {
            Event *check;

            shell_time_limits_manager_shutdown (harness->manager);
            check = add_event_at (harness, EVENT_EXPECT, event->time + 1);
            check->state = SHELL_TIME_LIMITS_STATE_DISABLED;
            check->check_limit_time = TRUE;
            check->limit_time = 0;
          }
          break;
        case EVENT_CALL:
          event->callback (harness);
          break;
        }

      free_event (event);
      settle (harness);
    }
}

/* ------------------------------------------------------------------------ */
/* History files                                                             */

typedef struct
{
  int old_state;
  int new_state;
  const char *time;
} Entry;

static char *
history_json (const Entry *entries,
              gsize        n_entries,
              gint64       time_shift)
{
  GString *json = g_string_new ("[");

  for (gsize i = 0; i < n_entries; i++)
    g_string_append_printf (json, "%s{\"oldState\": %d, \"newState\": %d, \"wallTimeSecs\": %" G_GINT64_FORMAT "}",
                            i > 0 ? ", " : "", entries[i].old_state, entries[i].new_state,
                            T (entries[i].time) + time_shift);
  g_string_append_c (json, ']');

  return g_string_free (json, FALSE);
}

static JsonArray *
load_history (Harness *harness)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autofree char *path = g_file_get_path (harness->history_file);
  g_autoptr (GError) error = NULL;

  json_parser_load_from_file (parser, path, &error);
  g_assert_no_error (error);
  g_assert_true (JSON_NODE_HOLDS_ARRAY (json_parser_get_root (parser)));

  return json_array_ref (json_node_get_array (json_parser_get_root (parser)));
}

static gboolean
entry_matches (JsonArray   *history,
               guint        i,
               const Entry *entry)
{
  JsonObject *object = json_array_get_object_element (history, i);

  return json_object_get_size (object) == 3 &&
         json_object_get_int_member (object, "oldState") == entry->old_state &&
         json_object_get_int_member (object, "newState") == entry->new_state &&
         json_object_get_int_member (object, "wallTimeSecs") == T (entry->time);
}

/* ------------------------------------------------------------------------ */
/* The tests                                                                 */

static void
test_disabled (void)
{
  Harness harness;

  harness_init (&harness, FALSE, FALSE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_DISABLED);
  expect_state (&harness, "2024-06-01T15:00:00Z", SHELL_TIME_LIMITS_STATE_DISABLED);
  add_user_state_change (&harness, "2024-06-01T15:00:10Z", "active", FALSE);
  add_user_state_change (&harness, "2024-06-01T15:00:20Z", "lingering", TRUE);
  expect_limit (&harness, "2024-06-01T15:00:30Z", SHELL_TIME_LIMITS_STATE_DISABLED, 0);
  shutdown_manager (&harness, "2024-06-01T15:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_parental_controls_keep_enabled (void)
{
  Harness harness;

  harness_init (&harness, FALSE, FALSE, 4 * 60 * 60, TRUE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T15:00:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  add_user_state_change (&harness, "2024-06-01T15:00:10Z", "active", FALSE);
  add_user_state_change (&harness, "2024-06-01T15:00:20Z", "lingering", TRUE);
  expect_state (&harness, "2024-06-01T15:00:30Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  shutdown_manager (&harness, "2024-06-01T15:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_toggle (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  add_setting_change (&harness, "2024-06-01T11:00:00Z", "history-enabled", g_variant_new_boolean (FALSE));
  expect_limit (&harness, "2024-06-01T11:00:01Z", SHELL_TIME_LIMITS_STATE_DISABLED, 0);

  /* toggling it on and off fast */
  for (int i = 0; i < 3; i++)
    {
      add_setting_change (&harness, "2024-06-01T11:00:02Z", "history-enabled", g_variant_new_boolean (TRUE));
      add_setting_change (&harness, "2024-06-01T11:00:02Z", "history-enabled", g_variant_new_boolean (FALSE));
    }

  add_setting_change (&harness, "2024-06-01T11:00:03Z", "history-enabled", g_variant_new_boolean (TRUE));
  expect_state (&harness, "2024-06-01T11:00:04Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  shutdown_manager (&harness, "2024-06-01T15:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_single_day (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T13:59:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));
  expect_state (&harness, "2024-06-01T14:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  shutdown_manager (&harness, "2024-06-01T14:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_single_day_parental_controls (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, TRUE, NULL);
  harness.now = T ("2024-06-01T10:00:00Z");
  add_estimated_times_change (&harness, "2024-06-01T10:00:01Z", FALSE,
                              "2024-06-01T10:00:00Z", "2024-06-01T13:00:00Z",
                              "2024-06-02T00:00:00Z", "2024-06-02T03:00:00Z");
  add_session_limits_change (&harness, "2024-06-01T10:00:02Z", TRUE);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:03Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T12:59:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T13:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  shutdown_manager (&harness, "2024-06-01T13:00:02Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_early_morning (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 1 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T00:30:00Z");

  expect_state (&harness, "2024-06-01T00:30:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T01:29:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T01:30:00Z"));
  expect_state (&harness, "2024-06-01T01:30:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  shutdown_manager (&harness, "2024-06-01T01:40:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_limit_disabled (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T13:59:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));
  expect_state (&harness, "2024-06-01T14:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);

  /* disabling the limit goes back to ACTIVE */
  add_setting_change (&harness, "2024-06-01T14:10:00Z", "daily-limit-enabled", g_variant_new_boolean (FALSE));
  expect_state (&harness, "2024-06-01T14:10:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);

  /* and enabling it again */
  add_setting_change (&harness, "2024-06-01T14:20:00Z", "daily-limit-enabled", g_variant_new_boolean (TRUE));
  expect_state (&harness, "2024-06-01T14:20:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);

  shutdown_manager (&harness, "2024-06-01T14:30:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_reset_end_of_day (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T15:00:00Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-01T14:00:00Z"));
  add_user_state_change (&harness, "2024-06-01T15:00:10Z", "offline", TRUE);

  /* the next day (after 03:00) usage is reset */
  expect_limit (&harness, "2024-06-02T13:59:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE, 0);
  add_user_state_change (&harness, "2024-06-02T14:00:00Z", "active", FALSE);
  expect_limit (&harness, "2024-06-02T14:00:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-02T18:00:00Z"));

  /* and the limit is reached again */
  expect_limit (&harness, "2024-06-02T18:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-02T18:00:00Z"));

  shutdown_manager (&harness, "2024-06-02T18:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_reset_limit_changed (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T15:00:00Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-01T14:00:00Z"));

  /* a higher limit */
  add_setting_change (&harness, "2024-06-01T15:10:00Z", "daily-limit-seconds", g_variant_new_uint32 (8 * 60 * 60));
  expect_limit (&harness, "2024-06-01T15:10:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T18:00:00Z"));

  /* is reached eventually */
  expect_limit (&harness, "2024-06-01T18:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-01T18:00:00Z"));

  shutdown_manager (&harness, "2024-06-01T18:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
change_session_limits (Harness    *harness,
                       const char *time,
                       const char *time_after,
                       gboolean    limit_reached,
                       const char *current_end,
                       const char *next_end)
{
  add_estimated_times_change (harness, time, limit_reached,
                              "2024-06-01T10:00:00Z", current_end,
                              "2024-06-02T00:00:00Z", next_end);
  add_session_limits_change (harness, time_after, TRUE);
}

static void
test_reset_parental_controls_changed (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, TRUE, NULL);
  harness.now = T ("2024-06-01T10:00:00Z");
  change_session_limits (&harness, "2024-06-01T10:00:01Z", "2024-06-01T10:00:02Z", FALSE,
                         "2024-06-01T13:00:00Z", "2024-06-02T03:00:00Z");
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:03Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T12:00:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE);

  /* changed part-way through the day, with time left */
  change_session_limits (&harness, "2024-06-01T12:30:00Z", "2024-06-01T12:30:01Z", FALSE,
                         "2024-06-01T14:00:00Z", "2024-06-02T04:00:00Z");
  expect_state (&harness, "2024-06-01T12:30:02Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T13:30:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE);

  /* changed part-way through the day, with no time left */
  change_session_limits (&harness, "2024-06-01T13:45:00Z", "2024-06-01T13:45:01Z", TRUE,
                         "2024-06-01T13:00:00Z", "2024-06-02T03:00:00Z");
  expect_state (&harness, "2024-06-01T13:45:02Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  expect_state (&harness, "2024-06-01T14:00:00Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);

  /* changed after running out, still out */
  change_session_limits (&harness, "2024-06-01T14:30:00Z", "2024-06-01T14:30:01Z", TRUE,
                         "2024-06-01T14:00:00Z", "2024-06-02T04:00:00Z");
  expect_state (&harness, "2024-06-01T14:30:02Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  expect_state (&harness, "2024-06-01T15:00:00Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);

  /* changed after running out, with more time */
  change_session_limits (&harness, "2024-06-01T15:30:00Z", "2024-06-01T15:30:01Z", TRUE,
                         "2024-06-01T16:00:00Z", "2024-06-02T06:00:00Z");
  expect_state (&harness, "2024-06-01T15:30:02Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T16:00:05Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  expect_state (&harness, "2024-06-01T16:00:06Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  expect_state (&harness, "2024-06-01T23:59:59Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);

  /* the next day the daemon estimates new sessions */
  add_estimated_times_change (&harness, "2024-06-02T00:00:00Z", FALSE,
                              "2024-06-02T00:00:00Z", "2024-06-02T06:00:00Z",
                              "2024-06-03T00:00:00Z", "2024-06-03T06:00:00Z");
  add_session_limits_change (&harness, "2024-06-02T00:00:01Z", TRUE);
  expect_state (&harness, "2024-06-02T00:00:02Z", SHELL_TIME_LIMITS_STATE_ACTIVE);

  shutdown_manager (&harness, "2024-06-02T01:00:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_records_usage (void)
{
  Harness harness;

  harness_init (&harness, FALSE, TRUE, 4 * 60 * 60, TRUE, NULL);
  harness.now = T ("2024-06-01T10:00:00Z");
  add_estimated_times_change (&harness, "2024-06-01T10:00:01Z", FALSE,
                              "2024-06-01T10:00:00Z", "2024-06-01T20:00:00Z",
                              "2024-06-02T00:00:00Z", "2024-06-02T10:00:00Z");
  add_session_limits_change (&harness, "2024-06-01T10:00:02Z", TRUE);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* session limits changed */
  add_session_limits_change (&harness, "2024-06-01T11:00:00Z", TRUE);
  expect_usage (&harness, "2024-06-01T11:00:01Z", "2024-06-01T10:00:00Z", "2024-06-01T11:00:00Z");

  /* user state changed */
  add_user_state_change (&harness, "2024-06-01T12:00:00Z", "lingering", TRUE);
  expect_usage (&harness, "2024-06-01T12:00:01Z", "2024-06-01T10:00:00Z", "2024-06-01T12:00:00Z");

  add_user_state_change (&harness, "2024-06-01T13:00:00Z", "active", FALSE);
  expect_usage (&harness, "2024-06-01T13:00:01Z", "2024-06-01T10:00:00Z", "2024-06-01T12:00:00Z");

  add_user_state_change (&harness, "2024-06-01T14:00:00Z", "offline", TRUE);
  expect_usage (&harness, "2024-06-01T14:00:01Z", "2024-06-01T13:00:00Z", "2024-06-01T14:00:00Z");

  add_user_state_change (&harness, "2024-06-01T15:00:00Z", "active", FALSE);
  expect_usage (&harness, "2024-06-01T15:00:01Z", "2024-06-01T13:00:00Z", "2024-06-01T14:00:00Z");

  /* parental controls disabled, with wellbeing history disabled too */
  add_session_limits_change (&harness, "2024-06-01T16:00:00Z", FALSE);
  expect_usage (&harness, "2024-06-01T16:00:01Z", "2024-06-01T15:00:00Z", "2024-06-01T16:00:00Z");

  add_session_limits_change (&harness, "2024-06-01T17:00:00Z", TRUE);
  expect_usage (&harness, "2024-06-01T17:00:01Z", "2024-06-01T15:00:00Z", "2024-06-01T16:00:00Z");

  shutdown_manager (&harness, "2024-06-01T18:00:00Z");
  expect_usage (&harness, "2024-06-01T18:00:00Z", "2024-06-01T17:00:00Z", "2024-06-01T18:00:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_existing_history (void)
{
  const Entry entries[] = {
    { 0, 1, "2024-06-01T07:30:00Z" },
    { 1, 0, "2024-06-01T08:00:00Z" },
    { 0, 1, "2024-06-01T08:30:00Z" },
    { 1, 0, "2024-06-01T09:30:00Z" },
  };
  g_autofree char *history = history_json (entries, G_N_ELEMENTS (entries), 0);
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, history);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* 07:30–08:00 and 08:30–09:30 were used already: 2.5h are left */
  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T12:29:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T12:30:00Z"));
  expect_state (&harness, "2024-06-01T12:30:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);
  shutdown_manager (&harness, "2024-06-01T12:40:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_existing_history_limit_reached (void)
{
  const Entry entries[] = {
    { 0, 1, "2024-06-01T04:30:00Z" },
    { 1, 0, "2024-06-01T08:50:00Z" },
  };
  g_autofree char *history = history_json (entries, G_N_ELEMENTS (entries), 0);
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, history);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* 04:30–08:50 was used already: no time is left */
  expect_limit (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-01T08:30:00Z"));
  shutdown_manager (&harness, "2024-06-01T10:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static const char *invalid_histories[] = {
  "",
  "not valid JSON",
  "[]",
  "[{}]",
  "[{\"newState\": 1, \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"newState\": 1}]",
  "[{\"oldState\": \"not a number\", \"newState\": 1, \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"newState\": \"not a number\", \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"newState\": 1, \"wallTimeSecs\": \"not a number\"}]",
  "[{\"oldState\": 0, \"newState\": 1, \"wallTimeSecs\": 123.456}]",
  "[{\"oldState\": 666, \"newState\": 1, \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"newState\": 666, \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"newState\": 0, \"wallTimeSecs\": 123}]",
  "[{\"oldState\": 0, \"newState\": 1, \"wallTimeSecs\": 123},{\"oldState\": 1, \"newState\": 0, \"wallTimeSecs\": 1}]",
};

static void
test_invalid_history (gconstpointer data)
{
  Harness harness;
  /* corrupt history files are warned about, which isn't a failure here */
  GLogLevelFlags fatal = g_log_set_always_fatal (G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, data);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* the history is invalid or empty, and ignored */
  expect_limit (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));
  shutdown_manager (&harness, "2024-06-01T10:10:00Z");

  run (&harness);
  harness_clear (&harness);

  g_log_set_always_fatal (fatal);
}

static void
check_old_entries_expired (Harness *harness)
{
  const Entry expected[] = {
    /* recent */
    { 0, 1, "2024-06-01T08:30:00Z" },
    { 1, 0, "2024-06-01T09:30:00Z" },
    /* new */
    { 0, 1, "2024-06-01T10:00:00Z" },
    { 1, 0, "2024-06-01T12:40:00Z" },
  };
  g_autoptr (JsonArray) history = load_history (harness);

  g_assert_cmpuint (json_array_get_length (history), ==, G_N_ELEMENTS (expected));
  for (guint i = 0; i < G_N_ELEMENTS (expected); i++)
    g_assert_true (entry_matches (history, i, &expected[i]));
}

static void
test_expire_old_history (void)
{
  const Entry old_entries[] = {
    { 0, 1, "2024-06-01T07:30:00Z" },
    { 1, 0, "2024-06-01T08:00:00Z" },
  };
  const Entry recent_entries[] = {
    { 0, 1, "2024-06-01T08:30:00Z" },
    { 1, 0, "2024-06-01T09:30:00Z" },
  };
  g_autofree char *old = history_json (old_entries, G_N_ELEMENTS (old_entries),
                                       -2 * SHELL_TIME_LIMITS_HISTORY_THRESHOLD_SECONDS);
  g_autofree char *recent = history_json (recent_entries, G_N_ELEMENTS (recent_entries), 0);
  /* join the two arrays */
  g_autofree char *history = g_strdup_printf ("%.*s, %s", (int) strlen (old) - 1, old, recent + 1);
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, history);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* the old entries are expired when the history is stored again */
  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T12:29:59Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T13:00:00Z"));
  shutdown_manager (&harness, "2024-06-01T12:40:00Z");
  add_call (&harness, "2024-06-01T12:50:00Z", check_old_entries_expired);

  run (&harness);
  harness_clear (&harness);
}

static void
test_expire_future_history (void)
{
  const Entry entries[] = {
    { 0, 1, "3000-06-01T04:30:00Z" },
    { 1, 0, "3000-06-01T08:50:00Z" },
  };
  g_autofree char *history = history_json (entries, G_N_ELEMENTS (entries), 0);
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, history);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* Usage IN THE YEAR 3000, as left by the clock changing while offline,
   * is ignored: the whole limit is left. */
  expect_limit (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));
  shutdown_manager (&harness, "2024-06-01T10:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
check_history_deleted (Harness *harness)
{
  g_assert_false (g_file_query_exists (harness->history_file, NULL));
}

static const Entry recent_history[] = {
  { 0, 1, "2024-06-01T08:30:00Z" },
  { 1, 0, "2024-06-01T09:30:00Z" },
};

static void
test_history_disabled_removes_file (void)
{
  g_autofree char *history = history_json (recent_history, G_N_ELEMENTS (recent_history), 0);
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, history);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  add_setting_change (&harness, "2024-06-01T10:00:02Z", "history-enabled", g_variant_new_boolean (FALSE));
  expect_state (&harness, "2024-06-01T10:00:03Z", SHELL_TIME_LIMITS_STATE_DISABLED);
  add_call (&harness, "2024-06-01T10:00:04Z", check_history_deleted);
  shutdown_manager (&harness, "2024-06-01T10:10:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
test_history_disabled_after_limit (void)
{
  g_autofree char *history = history_json (recent_history, G_N_ELEMENTS (recent_history), 0);
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, history);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_state (&harness, "2024-06-01T14:00:01Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED);

  /* disabling the history removes the file and disables the manager */
  add_setting_change (&harness, "2024-06-01T14:00:02Z", "history-enabled", g_variant_new_boolean (FALSE));
  expect_state (&harness, "2024-06-01T14:00:03Z", SHELL_TIME_LIMITS_STATE_DISABLED);
  add_call (&harness, "2024-06-01T14:00:04Z", check_history_deleted);

  /* enabling it again starts afresh */
  add_setting_change (&harness, "2024-06-01T14:10:02Z", "history-enabled", g_variant_new_boolean (TRUE));
  expect_limit (&harness, "2024-06-01T14:10:03Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T18:10:02Z"));

  shutdown_manager (&harness, "2024-06-01T14:20:00Z");

  run (&harness);
  harness_clear (&harness);
}

static void
after_time_change_forwards (Harness *harness)
{
  /* in the new epoch, with 2h left */
  expect_limit (harness, "2024-06-01T16:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T17:59:59Z"));
  expect_limit (harness, "2024-06-01T18:00:00Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-01T17:59:59Z"));
  shutdown_manager (harness, "2024-06-01T18:10:00Z");
}

static void
test_time_change_forwards (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* use up 2h */
  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T12:00:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));
  add_time_change (&harness, "2024-06-01T12:00:01Z", "2024-06-01T16:00:00Z", after_time_change_forwards);

  run (&harness);
  harness_clear (&harness);
}

static void
after_time_change_backwards (Harness *harness)
{
  /* in the new epoch, with 2h left */
  expect_limit (harness, "2024-06-01T09:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T10:59:59Z"));
  expect_limit (harness, "2024-06-01T11:00:00Z", SHELL_TIME_LIMITS_STATE_LIMIT_REACHED, T ("2024-06-01T10:59:59Z"));
  shutdown_manager (harness, "2024-06-01T11:10:00Z");
}

static void
test_time_change_backwards (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* use up 2h */
  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T12:00:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));
  add_time_change (&harness, "2024-06-01T12:00:01Z", "2024-06-01T09:00:00Z", after_time_change_backwards);

  run (&harness);
  harness_clear (&harness);
}

static void
check_sleep_recorded (Harness *harness)
{
  const Entry expected = { 1, 0, "2024-06-01T12:00:01Z" };
  g_autoptr (JsonArray) history = load_history (harness);
  gboolean found = FALSE;

  for (guint i = 0; i < json_array_get_length (history); i++)
    found |= entry_matches (history, i, &expected);

  g_assert_true (found);
}

static void
test_sleep (void)
{
  Harness harness;

  harness_init (&harness, TRUE, TRUE, 4 * 60 * 60, FALSE, NULL);
  create_manager (&harness, "2024-06-01T10:00:00Z");

  /* use up 2h */
  expect_state (&harness, "2024-06-01T10:00:01Z", SHELL_TIME_LIMITS_STATE_ACTIVE);
  expect_limit (&harness, "2024-06-01T12:00:00Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T14:00:00Z"));

  /* sleeping for 3h doesn't use any */
  add_sleep_and_resume (&harness, "2024-06-01T12:00:01Z", 3 * 60 * 60);
  expect_limit (&harness, "2024-06-01T15:00:02Z", SHELL_TIME_LIMITS_STATE_ACTIVE, T ("2024-06-01T17:00:00Z"));

  /* suspending was recorded as the user going inactive, at a time not
   * adjusted by the clock offset changing on resume */
  add_call (&harness, "2024-06-01T15:00:02Z", check_sleep_recorded);

  shutdown_manager (&harness, "2024-06-01T15:20:00Z");

  run (&harness);
  harness_clear (&harness);
}

int
main (int    argc,
      char **argv)
{
  g_setenv ("GSETTINGS_BACKEND", "memory", TRUE);
  g_setenv ("TZ", "UTC", TRUE);
  g_test_init (&argc, &argv, NULL);

  if (!g_settings_schema_source_lookup (g_settings_schema_source_get_default (), SCHEMA, TRUE))
    {
      /* A missing schema would turn every case into a silent pass */
      g_printerr ("gsettings-desktop-schemas' screen time limits schema is not on GSETTINGS_SCHEMA_DIR\n");
      return 1;
    }

  g_test_add_func ("/time-limits-manager/disabled", test_disabled);
  g_test_add_func ("/time-limits-manager/parental-controls-keep-enabled", test_parental_controls_keep_enabled);
  g_test_add_func ("/time-limits-manager/toggle", test_toggle);
  g_test_add_func ("/time-limits-manager/single-day", test_single_day);
  g_test_add_func ("/time-limits-manager/single-day-parental-controls", test_single_day_parental_controls);
  g_test_add_func ("/time-limits-manager/early-morning", test_early_morning);
  g_test_add_func ("/time-limits-manager/limit-disabled", test_limit_disabled);
  g_test_add_func ("/time-limits-manager/reset-end-of-day", test_reset_end_of_day);
  g_test_add_func ("/time-limits-manager/reset-limit-changed", test_reset_limit_changed);
  g_test_add_func ("/time-limits-manager/reset-parental-controls-changed", test_reset_parental_controls_changed);
  g_test_add_func ("/time-limits-manager/records-usage", test_records_usage);
  g_test_add_func ("/time-limits-manager/existing-history", test_existing_history);
  g_test_add_func ("/time-limits-manager/existing-history-limit-reached", test_existing_history_limit_reached);
  for (guint i = 0; i < G_N_ELEMENTS (invalid_histories); i++)
    {
      g_autofree char *path = g_strdup_printf ("/time-limits-manager/invalid-history/%u", i + 1);

      g_test_add_data_func (path, invalid_histories[i], test_invalid_history);
    }
  g_test_add_func ("/time-limits-manager/expire-old-history", test_expire_old_history);
  g_test_add_func ("/time-limits-manager/expire-future-history", test_expire_future_history);
  g_test_add_func ("/time-limits-manager/history-disabled-removes-file", test_history_disabled_removes_file);
  g_test_add_func ("/time-limits-manager/history-disabled-after-limit", test_history_disabled_after_limit);
  g_test_add_func ("/time-limits-manager/time-change-forwards", test_time_change_forwards);
  g_test_add_func ("/time-limits-manager/time-change-backwards", test_time_change_backwards);
  g_test_add_func ("/time-limits-manager/sleep", test_sleep);

  return g_test_run ();
}
