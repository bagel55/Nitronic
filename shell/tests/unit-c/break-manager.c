/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Tests ShellBreakManager against a simulated clock and idle monitor.
 *
 * The harness keeps a queue of events sorted by time (seconds since an
 * arbitrary epoch; the tests start at 100s to stay clear of zero): the user
 * going idle or active, the manager's own timers, user actions and checks.
 * Each step jumps the clock to the next event, so half an hour of use passes
 * instantly. Settings live in GSettings' memory backend.
 */
#include "config.h"

#define G_SETTINGS_ENABLE_BACKEND
#include <gio/gsettingsbackend.h>

#include "shell-break-manager-private.h"
#include "shell-enum-types.h"

typedef enum
{
  EVENT_TIMEOUT,
  EVENT_IDLE,
  EVENT_ACTIVE,
  EVENT_DELAY,
  EVENT_SKIP,
  EVENT_EXPECT,
} EventType;

typedef struct
{
  EventType type;
  double time;
  guint id;               /* timeouts */
  guint interval;
  GSourceFunc func;
  gpointer func_data;
  /* expectations; a negative time means "don't check" */
  ShellBreakState state;
  gboolean check_details;
  const char *break_type;
  double break_start_time;
  double last_break_end_time;
} Event;

typedef struct
{
  double now;
  guint next_id;
  GList *events;          /* sorted by time, oldest first */
  ShellScreenTimeWatchFunc idle_func;
  gpointer idle_data;
  ShellScreenTimeWatchFunc active_func;
  gpointer active_data;
  ShellBreakManager *manager;
} Harness;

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
add_event (Harness   *harness,
           EventType  type,
           double     time)
{
  Event *event = g_new0 (Event, 1);

  event->type = type;
  event->time = time;
  harness->events = g_list_insert_sorted (harness->events, event, compare_events);
  return event;
}

static double
mock_get_real_time (gpointer data)
{
  return ((Harness *) data)->now;
}

static guint
mock_timeout_add_seconds (guint       seconds,
                          GSourceFunc func,
                          gpointer    func_data,
                          gpointer    data)
{
  Harness *harness = data;
  Event *event = add_event (harness, EVENT_TIMEOUT, harness->now + seconds);

  event->id = ++harness->next_id;
  event->interval = seconds;
  event->func = func;
  event->func_data = func_data;
  return event->id;
}

static void
mock_source_remove (guint    id,
                    gpointer data)
{
  Harness *harness = data;

  for (GList *l = harness->events; l; l = l->next)
    {
      Event *event = l->data;

      if (event->type == EVENT_TIMEOUT && event->id == id)
        {
          harness->events = g_list_delete_link (harness->events, l);
          g_free (event);
          return;
        }
    }

  g_assert_not_reached ();
}

static guint
mock_add_idle_watch (guint64                  msec,
                     ShellScreenTimeWatchFunc func,
                     gpointer                 func_data,
                     gpointer                 data)
{
  Harness *harness = data;

  g_assert_null (harness->idle_func);
  g_assert_cmpuint (msec, ==, SHELL_BREAK_MIN_LENGTH_SECONDS * 1000);
  harness->idle_func = func;
  harness->idle_data = func_data;
  return 1;
}

static guint
mock_add_user_active_watch (ShellScreenTimeWatchFunc func,
                            gpointer                 func_data,
                            gpointer                 data)
{
  Harness *harness = data;

  g_assert_null (harness->active_func);
  harness->active_func = func;
  harness->active_data = func_data;
  return 2;
}

static void
mock_remove_watch (guint    id,
                   gpointer data)
{
  Harness *harness = data;

  g_assert_true (id == 1 || id == 2);
  if (id == 1)
    harness->idle_func = NULL;
  else
    harness->active_func = NULL;
}

static const ShellScreenTimeClock mock_clock = {
  .get_real_time = mock_get_real_time,
  .timeout_add_seconds = mock_timeout_add_seconds,
  .source_remove = mock_source_remove,
  .add_idle_watch = mock_add_idle_watch,
  .add_user_active_watch = mock_add_user_active_watch,
  .remove_watch = mock_remove_watch,
};

static void
expect_state (Harness         *harness,
              double           time,
              ShellBreakState  state)
{
  add_event (harness, EVENT_EXPECT, time)->state = state;
}

static void
expect_details (Harness         *harness,
                double           time,
                ShellBreakState  state,
                const char      *break_type,
                double           break_start_time,
                double           last_break_end_time)
{
  Event *event = add_event (harness, EVENT_EXPECT, time);

  event->state = state;
  event->check_details = TRUE;
  event->break_type = break_type;
  event->break_start_time = break_start_time;
  event->last_break_end_time = last_break_end_time;
}

static void
check (Harness *harness,
       Event   *event)
{
  ShellBreakManager *manager = harness->manager;
  g_autoptr (GEnumClass) klass = g_type_class_ref (SHELL_TYPE_BREAK_STATE);

  g_test_message ("%.0fs: expecting %s", event->time,
                  g_enum_get_value (klass, event->state)->value_nick);
  g_assert_cmpstr (g_enum_get_value (klass, shell_break_manager_get_state (manager))->value_nick, ==,
                   g_enum_get_value (klass, event->state)->value_nick);

  if (!event->check_details)
    return;

  g_assert_cmpstr (shell_break_manager_get_current_break_type (manager), ==, event->break_type);
  g_assert_cmpfloat (shell_break_manager_get_current_break_start_time (manager), ==, event->break_start_time);
  g_assert_cmpfloat (shell_break_manager_get_last_break_end_time (manager), ==, event->last_break_end_time);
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
              continue;
            }
          break;
        case EVENT_IDLE:
          if (harness->idle_func)
            harness->idle_func (harness->idle_data);
          break;
        case EVENT_ACTIVE:
          if (harness->active_func)
            {
              ShellScreenTimeWatchFunc func = harness->active_func;

              /* one-shot */
              func (harness->active_data);
              harness->active_func = NULL;
            }
          break;
        case EVENT_DELAY:
          shell_break_manager_delay_break (harness->manager);
          break;
        case EVENT_SKIP:
          shell_break_manager_skip_break (harness->manager);
          break;
        case EVENT_EXPECT:
          check (harness, event);
          break;
        }

      g_free (event);
    }
}

static void
harness_init (Harness    *harness,
              const char *selected_break)
{
  g_autoptr (GSettings) settings = g_settings_new ("org.gnome.desktop.break-reminders");
  const char *selected[] = { selected_break, NULL };

  memset (harness, 0, sizeof (*harness));
  harness->now = 100;

  g_settings_set_strv (settings, "selected-breaks", selected_break ? selected : NULL);

  if (selected_break)
    {
      g_autofree char *schema = g_strconcat ("org.gnome.desktop.break-reminders.", selected_break, NULL);
      g_autofree char *path = g_strconcat ("/org/gnome/desktop/break-reminders/", selected_break, "/", NULL);
      g_autoptr (GSettings) type = g_settings_new_with_path (schema, path);

      g_settings_set_uint (type, "duration-seconds", 300);  /* 5 minutes */
      g_settings_set_uint (type, "interval-seconds", 1800); /* 30 minutes */
      g_settings_set_uint (type, "delay-seconds", 300);     /* 5 minutes */
      g_settings_set_boolean (type, "notify", TRUE);
      g_settings_set_boolean (type, "play-sound", FALSE);
      g_settings_set_boolean (type, "fade-screen", FALSE);
    }

  harness->manager = shell_break_manager_new_full (&mock_clock, harness);
}

static void
harness_clear (Harness *harness)
{
  g_clear_object (&harness->manager);
  g_list_free_full (harness->events, g_free);
  harness->events = NULL;
}

static void
test_disabled (void)
{
  Harness harness;

  harness_init (&harness, NULL);

  add_event (&harness, EVENT_ACTIVE, 101);
  expect_state (&harness, 102, SHELL_BREAK_STATE_DISABLED);
  add_event (&harness, EVENT_IDLE, 130);
  expect_state (&harness, 135, SHELL_BREAK_STATE_DISABLED);

  run (&harness);
  harness_clear (&harness);
}

/* The user is active briefly, takes a short break before one is due, then is
 * active until the next break is overdue. */
static void
test_single_break_type (void)
{
  Harness harness;

  harness_init (&harness, "movement");

  add_event (&harness, EVENT_ACTIVE, 101);
  expect_state (&harness, 102, SHELL_BREAK_STATE_ACTIVE);
  add_event (&harness, EVENT_IDLE, 130);
  expect_state (&harness, 135, SHELL_BREAK_STATE_IDLE);
  add_event (&harness, EVENT_ACTIVE, 200);  /* cut the break short */
  expect_state (&harness, 201, SHELL_BREAK_STATE_ACTIVE);
  /* a break is due after 30 minutes */
  expect_details (&harness, 2001, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 100);
  add_event (&harness, EVENT_IDLE, 2005);
  expect_details (&harness, 2006, SHELL_BREAK_STATE_IN_BREAK, "movement", 1900, 0);
  expect_state (&harness, 2195, SHELL_BREAK_STATE_IN_BREAK);  /* near the end of the break */
  expect_state (&harness, 2210, SHELL_BREAK_STATE_IDLE);      /* just after it */
  add_event (&harness, EVENT_ACTIVE, 2320);
  expect_details (&harness, 2321, SHELL_BREAK_STATE_ACTIVE, NULL, 0, 2320);
  add_event (&harness, EVENT_IDLE, 4100);  /* start the next break a little early */
  expect_state (&harness, 4101, SHELL_BREAK_STATE_IDLE);
  expect_state (&harness, 4121, SHELL_BREAK_STATE_IN_BREAK);
  add_event (&harness, EVENT_ACTIVE, 4420);
  expect_details (&harness, 4421, SHELL_BREAK_STATE_ACTIVE, NULL, 0, 4420);

  run (&harness);
  harness_clear (&harness);
}

/* Coming back in the middle of a break makes it due again. */
static void
test_interrupted (void)
{
  Harness harness;

  harness_init (&harness, "movement");

  add_event (&harness, EVENT_ACTIVE, 101);
  expect_details (&harness, 1901, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 100);
  add_event (&harness, EVENT_IDLE, 2005);
  expect_details (&harness, 2006, SHELL_BREAK_STATE_IN_BREAK, "movement", 1900, 0);
  add_event (&harness, EVENT_ACTIVE, 2100);  /* back too early */
  expect_details (&harness, 2101, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 100);
  add_event (&harness, EVENT_IDLE, 2105);
  expect_details (&harness, 2106, SHELL_BREAK_STATE_IN_BREAK, "movement", 1900, 0);
  expect_state (&harness, 2210, SHELL_BREAK_STATE_IDLE);
  add_event (&harness, EVENT_ACTIVE, 2400);  /* idle long enough this time */
  expect_details (&harness, 2401, SHELL_BREAK_STATE_ACTIVE, NULL, 0, 2400);

  run (&harness);
  harness_clear (&harness);
}

static void
test_delay (void)
{
  Harness harness;

  harness_init (&harness, "movement");

  add_event (&harness, EVENT_ACTIVE, 101);
  expect_state (&harness, 102, SHELL_BREAK_STATE_ACTIVE);
  expect_details (&harness, 1901, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 100);
  add_event (&harness, EVENT_DELAY, 1902);
  /* delayed by 5 minutes */
  expect_details (&harness, 1903, SHELL_BREAK_STATE_ACTIVE, NULL, 0, 400);
  expect_details (&harness, 2201, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 400);
  add_event (&harness, EVENT_IDLE, 2202);
  expect_state (&harness, 2203, SHELL_BREAK_STATE_IN_BREAK);

  run (&harness);
  harness_clear (&harness);
}

static void
test_skip (void)
{
  Harness harness;

  harness_init (&harness, "movement");

  add_event (&harness, EVENT_ACTIVE, 101);
  expect_state (&harness, 102, SHELL_BREAK_STATE_ACTIVE);
  expect_details (&harness, 1901, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 100);
  add_event (&harness, EVENT_SKIP, 1902);
  /* skipped for 30 minutes */
  expect_details (&harness, 1903, SHELL_BREAK_STATE_ACTIVE, NULL, 0, 1902);
  expect_details (&harness, 3703, SHELL_BREAK_STATE_BREAK_DUE, "movement", 0, 1902);
  add_event (&harness, EVENT_IDLE, 3704);
  expect_state (&harness, 3704, SHELL_BREAK_STATE_IN_BREAK);

  run (&harness);
  harness_clear (&harness);
}

int
main (int    argc,
      char **argv)
{
  g_setenv ("GSETTINGS_BACKEND", "memory", TRUE);
  g_test_init (&argc, &argv, NULL);

  if (!g_settings_schema_source_lookup (g_settings_schema_source_get_default (),
                                        "org.gnome.desktop.break-reminders", TRUE))
    {
      /* A missing schema would turn every case into a silent pass */
      g_printerr ("gsettings-desktop-schemas' break reminder schemas are not on GSETTINGS_SCHEMA_DIR\n");
      return 1;
    }

  g_test_add_func ("/break-manager/disabled", test_disabled);
  g_test_add_func ("/break-manager/single-break-type", test_single_break_type);
  g_test_add_func ("/break-manager/interrupted", test_interrupted);
  g_test_add_func ("/break-manager/delay", test_delay);
  g_test_add_func ("/break-manager/skip", test_skip);

  return g_test_run ();
}
