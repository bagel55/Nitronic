/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The top bar's clock: it shows the time in the local time zone, follows a
 * time zone change at once, and turns over on the minute. A check can't
 * change /etc/localtime, so TZ points the shell at a zone file the test owns
 * (written before the UI is set up), which the clock then watches. GLib
 * caches a zone by its TZ name for the life of the process, so the change
 * points TZ at a second file and rewrites the watched one: this tests the
 * shell's half (a change of the watched file re-reads the zone and redraws
 * at once), while GLib re-resolves /etc/localtime's link by itself. */
#include <glib/gstdio.h>
#define GNOME_DESKTOP_USE_UNSTABLE_API
#include <libgnome-desktop/gnome-wall-clock.h>

#include "shell-main.h"
#include "shell-panel.h"
#include "shell-wall-clock.h"
#include "test-util.h"

static char *zone_path;

/* A TZif file with one fixed offset and no transitions */
static gboolean
write_zone (const char *path, int offset, const char *abbrev, const char *posix, GError **error)
{
  g_autoptr (GByteArray) data = g_byte_array_new ();
  g_autofree char *tmp = g_strconcat (path, ".new", NULL);
  guint32 counts[6] = { 0, 0, 0, 0, GUINT32_TO_BE (1), GUINT32_TO_BE (strlen (abbrev) + 1) };
  gint32 utoff = GINT32_TO_BE (offset);
  guint8 type[2] = { 0, 0 };

  for (int version = 1; version <= 2; version++)
    {
      g_byte_array_append (data, (const guint8 *) "TZif2", 5);
      g_byte_array_append (data, (const guint8 *) "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 15);
      g_byte_array_append (data, (const guint8 *) counts, sizeof counts);
      g_byte_array_append (data, (const guint8 *) &utoff, 4);
      g_byte_array_append (data, type, 2);
      g_byte_array_append (data, (const guint8 *) abbrev, strlen (abbrev) + 1);
    }
  g_byte_array_append (data, (const guint8 *) "\n", 1);
  g_byte_array_append (data, (const guint8 *) posix, strlen (posix));
  g_byte_array_append (data, (const guint8 *) "\n", 1);

  /* Replaced in one step, as a time zone change replaces the link */
  if (!g_file_set_contents (tmp, (const char *) data->data, data->len, error))
    return FALSE;
  if (g_rename (tmp, path) < 0)
    return test_fail (error, "can't replace the zone file: %s", g_strerror (errno));
  return TRUE;
}

G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  g_autofree char *dir = g_dir_make_tmp ("wallclock-XXXXXX", NULL);

  zone_path = g_build_filename (dir, "localtime", NULL);
  if (write_zone (zone_path, 0, "UTC", "UTC0", NULL))
    g_setenv ("TZ", zone_path, TRUE);
}

static StLabel *
clock_label (void)
{
  ClutterActor *button = shell_panel_get_indicator (shell_main_get_panel (), "dateMenu");

  return button ? ST_LABEL (st_widget_get_label_actor (ST_WIDGET (button))) : NULL;
}

typedef struct
{
  StLabel *label;
  GTimeZone *tz;
  char *expected;
} Expect;

/* The label shows the time now in @tz */
static gboolean
shows_time (gpointer data)
{
  Expect *e = data;
  g_autoptr (GDateTime) now = g_date_time_new_now (e->tz);

  g_free (e->expected);
  e->expected = shell_wall_clock_format (shell_wall_clock_get_default (), now, FALSE);
  return g_strcmp0 (st_label_get_text (e->label), e->expected) == 0;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  Expect e = { 0 };
  g_autoptr (GTimeZone) utc = g_time_zone_new_utc ();
  g_autoptr (GTimeZone) india = g_time_zone_new_offset (19800);
  g_autoptr (GDateTime) now = NULL;
  g_autofree char *second = NULL;
  gboolean ok;

  shell_automation_wait_leisure ();
  if (!zone_path || g_strcmp0 (g_getenv ("TZ"), zone_path) != 0)
    return test_fail (error, "couldn't write the test's zone file");
  e.label = clock_label ();
  if (!e.label)
    return test_fail (error, "no clock in the top bar");

  /* The same text as GnomeWallClock's, whose formats and translations the
   * shell's clock keeps */
  {
    g_autoptr (GSettings) settings = g_settings_new ("org.gnome.desktop.interface");
    g_autoptr (GDateTime) then = g_date_time_new_utc (2026, 12, 3, 9, 5, 7);
    g_autofree char *ours = shell_wall_clock_format (shell_wall_clock_get_default (), then, FALSE);
    g_autofree char *gnome =
      gnome_wall_clock_string_for_datetime (NULL, then,
                                            g_settings_get_enum (settings, "clock-format"),
                                            g_settings_get_boolean (settings, "clock-show-weekday"),
                                            g_settings_get_boolean (settings, "clock-show-date"),
                                            g_settings_get_boolean (settings, "clock-show-seconds"));
    if (g_strcmp0 (ours, gnome) != 0)
      return test_fail (error, "the clock formats '%s' where GNOME's showed '%s'", ours, gnome);
  }

  e.tz = utc;
  if (!shell_automation_wait_for (shows_time, &e, 2000))
    return test_fail (error, "the clock shows '%s' at start, not '%s'",
                      st_label_get_text (e.label), e.expected);

  /* A time zone change shows at once, with no tick in between */
  second = g_strconcat (zone_path, "-india", NULL);
  if (!write_zone (second, 19800, "+0530", "<+0530>-5:30", error))
    return FALSE;
  g_setenv ("TZ", second, TRUE);
  if (!write_zone (zone_path, 19800, "+0530", "<+0530>-5:30", error))
    return FALSE;
  e.tz = india;
  if (!shell_automation_wait_for (shows_time, &e, 3000))
    return test_fail (error, "the clock shows '%s' after the time zone changed, not '%s'",
                      st_label_get_text (e.label), e.expected);

  /* The minute turns over on time: just past the next boundary the label
   * already shows it */
  now = g_date_time_new_now (india);
  shell_automation_sleep ((60 - g_date_time_get_second (now)) * 1000 -
                          g_date_time_get_microsecond (now) / 1000 + 300);
  ok = shows_time (&e);
  if (!ok)
    {
      g_autofree char *text = g_strdup (st_label_get_text (e.label));
      g_autofree char *expected = g_strdup (e.expected);
      g_free (e.expected);
      return test_fail (error, "the clock shows '%s' 300 ms into a new minute, not '%s'",
                        text, expected);
    }

  g_free (e.expected);
  return TRUE;
}
