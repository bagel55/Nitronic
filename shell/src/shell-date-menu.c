/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The clock in the top bar and its menu: notifications, the calendar with
 * the day's events, world clocks and the weather.
 * Replaces js/ui/dateMenu.js.
 */

#include "config.h"

#define GNOME_DESKTOP_USE_UNSTABLE_API
#include <math.h>

#include <geoclue.h>
#include <gio/gdesktopappinfo.h>
#include <glib/gi18n-lib.h>
#include <libgweather/gweather.h>
#include <clutter/clutter-pango.h>

#include "shell-date-menu.h"

#include "shell-app-system.h"
#include "shell-calendar-private.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-message-list.h"
#include "shell-schemas.h"
#include "shell-session-mode.h"
#include "shell-util.h"
#include "shell-wall-clock.h"

#undef NC_
#define NC_(context, string) context "\004" string

#define MAX_FORECASTS 5
#define EN_DASH "–"

static void
launching_from_menu (void)
{
  /* Hides the overview and closes this menu */
  shell_global_launching_from_menu (shell_global_get ());
}

static gboolean
is_today (GDateTime *date)
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();

  return shell_calendar_same_day (now, date);
}

static void
no_ellipsize (ClutterActor *label)
{
  clutter_text_set_ellipsize (st_label_get_clutter_text (ST_LABEL (label)), PANGO_ELLIPSIZE_NONE);
}

static ClutterActor *
make_grid (const char *style_class)
{
  ClutterLayoutManager *layout = clutter_grid_layout_new ();
  ClutterActor *grid;

  clutter_grid_layout_set_orientation (CLUTTER_GRID_LAYOUT (layout), CLUTTER_ORIENTATION_VERTICAL);
  grid = g_object_new (ST_TYPE_WIDGET,
                       "style-class", style_class,
                       "layout-manager", layout,
                       NULL);
  g_signal_connect (grid, "style-changed", G_CALLBACK (shell_util_sync_grid_spacing), layout);
  return grid;
}

static void
grid_attach (ClutterActor *grid, ClutterActor *child, int col, int row, int width)
{
  clutter_grid_layout_attach (CLUTTER_GRID_LAYOUT (clutter_actor_get_layout_manager (grid)),
                              child, col, row, width, 1);
}

/* TodayButton: the selected day's name and date; goes back to today */

#define DATE_TYPE_TODAY_BUTTON (date_today_button_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateTodayButton, date_today_button, DATE, TODAY_BUTTON, StButton)

struct _ShellDateTodayButton
{
  StButton parent_instance;

  ShellCalendar *calendar;
  ClutterActor *day_label;
  ClutterActor *date_label;
};

G_DEFINE_FINAL_TYPE (ShellDateTodayButton, date_today_button, ST_TYPE_BUTTON)

static void
date_today_button_clicked (StButton *button, int clicked_button)
{
  ShellDateTodayButton *self = DATE_TODAY_BUTTON (button);
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();

  shell_calendar_set_date (self->calendar, now);
}

static void
date_today_button_class_init (ShellDateTodayButtonClass *klass)
{
  ST_BUTTON_CLASS (klass)->clicked = date_today_button_clicked;
}

static void
date_today_button_init (ShellDateTodayButton *self)
{
}

static void
on_today_selected_date_changed (ShellDateTodayButton *self, GDateTime *date)
{
  /* Going to today from today would only confuse */
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), !is_today (date));
}

static ShellDateTodayButton *
date_today_button_new (ShellCalendar *calendar)
{
  ShellDateTodayButton *self = g_object_new (DATE_TYPE_TODAY_BUTTON,
                                        "style-class", "datemenu-today-button",
                                        "x-expand", TRUE,
                                        "can-focus", TRUE,
                                        "reactive", FALSE,
                                        NULL);
  ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    "x-expand", TRUE,
                                    NULL);

  st_bin_set_child (ST_BIN (self), box);

  self->day_label = g_object_new (ST_TYPE_LABEL,
                                  "style-class", "day-label",
                                  "x-align", CLUTTER_ACTOR_ALIGN_START,
                                  NULL);
  clutter_actor_add_child (box, self->day_label);
  self->date_label = g_object_new (ST_TYPE_LABEL, "style-class", "date-label", NULL);
  clutter_actor_add_child (box, self->date_label);

  self->calendar = calendar;
  g_signal_connect_object (calendar, "selected-date-changed",
                           G_CALLBACK (on_today_selected_date_changed), self, G_CONNECT_SWAPPED);
  return self;
}

static void
date_today_button_set_date (ShellDateTodayButton *self, GDateTime *date)
{
  g_autofree char *day = shell_util_format_date (date, "%A");
  g_autofree char *text = NULL;
  g_autofree char *accessible = NULL;

  st_label_set_text (ST_LABEL (self->day_label), day);

  /* Translators: This is the date format to use when the calendar popup is
   * shown - it is shown just below the time in the top bar (e.g.,
   * "Tue 9:29 AM").  The string itself should become a full date, e.g.,
   * "February 17 2015".
   */
  text = shell_util_format_date (date, shell_util_translate_time_string (N_("%B %-d %Y")));
  st_label_set_text (ST_LABEL (self->date_label), text);

  /* Translators: This is the accessible name of the date button shown
   * below the time in the shell; it should combine the weekday and the
   * date, e.g. "Tuesday February 17 2015".
   */
  accessible = shell_util_format_date (date, shell_util_translate_time_string (N_("%A %B %e %Y")));
  clutter_actor_set_accessible_name (CLUTTER_ACTOR (self), accessible);
}

/* EventsSection: the selected day's events; opens the calendar app */

#define DATE_TYPE_EVENTS_SECTION (date_events_section_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateEventsSection, date_events_section, DATE, EVENTS_SECTION, StButton)

struct _ShellDateEventsSection
{
  StButton parent_instance;

  GDateTime *start_date;
  GDateTime *end_date;
  ShellEventSource *event_source;
  GAppInfo *calendar_app;
  ClutterActor *title;
  ClutterActor *events_list;
  gboolean reloading;
};

G_DEFINE_FINAL_TYPE (ShellDateEventsSection, date_events_section, ST_TYPE_BUTTON)

static void
events_section_sync (ShellDateEventsSection *self)
{
  shell_actor_set_visible (CLUTTER_ACTOR (self),
                           self->event_source &&
                           shell_event_source_get_has_calendars (self->event_source));
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), self->calendar_app != NULL);
}

static void
events_section_update_title (ShellDateEventsSection *self)
{
  /* Translators: Shown on calendar heading when selected day occurs on current year */
  const char *same_year = shell_util_translate_time_string (NC_ ("calendar heading", "%B %-d"));
  /* Translators: Shown on calendar heading when selected day occurs on different year */
  const char *other_year = shell_util_translate_time_string (NC_ ("calendar heading", "%B %-d %Y"));
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  g_autofree char *text = NULL;

  if (g_date_time_compare (self->start_date, now) <= 0 &&
      g_date_time_compare (now, self->end_date) < 0)
    text = g_strdup (_("Today"));
  else if (g_date_time_compare (self->end_date, now) <= 0 &&
           g_date_time_difference (now, self->end_date) < G_TIME_SPAN_DAY)
    text = g_strdup (_("Yesterday"));
  else if (g_date_time_compare (self->start_date, now) > 0 &&
           g_date_time_difference (self->start_date, now) <= G_TIME_SPAN_DAY)
    text = g_strdup (_("Tomorrow"));
  else if (g_date_time_get_year (self->start_date) == g_date_time_get_year (now))
    text = shell_util_format_date (self->start_date, same_year);
  else
    text = shell_util_format_date (self->start_date, other_year);

  st_label_set_text (ST_LABEL (self->title), text);
}

static gboolean
is_at_midnight (GDateTime *time)
{
  return g_date_time_get_hour (time) == 0 && g_date_time_get_minute (time) == 0 &&
         g_date_time_get_second (time) == 0;
}

static char *
events_section_format_event_time (ShellDateEventsSection *self,
                                  ShellCalendarEvent     *event)
{
  g_autoptr (GDateTime) start = g_date_time_new_from_unix_local (event->start);
  g_autoptr (GDateTime) end = g_date_time_new_from_unix_local (event->end);
  gint64 day_start = g_date_time_to_unix (self->start_date);
  gint64 day_end = g_date_time_to_unix (self->end_date);
  gboolean rtl = shell_util_is_rtl (NULL);
  g_autofree char *start_time = shell_util_format_time (start, TRUE, TRUE);
  g_autofree char *end_time = shell_util_format_time (end, TRUE, TRUE);

  if (event->start == day_start && event->end == day_end)
    {
      /* Translators: Shown in calendar event list for all day events
       * Keep it short, best if you can use less then 10 characters
       */
      return g_strdup (C_("event list time", "All Day"));
    }

  if (event->start < day_start || event->end > day_end)
    {
      g_autoptr (GDateTime) now = g_date_time_new_now_local ();
      g_autoptr (GDateTime) shown_end = NULL;
      g_autofree char *start_date = NULL;
      g_autofree char *end_date = NULL;
      gboolean starts_at_midnight = is_at_midnight (start);
      gboolean ends_at_midnight = is_at_midnight (end);
      int this_year = g_date_time_get_year (now);
      const char *format;

      /* An event ending at midnight ends on the day before */
      shown_end = ends_at_midnight ? g_date_time_add_days (end, -1) : g_date_time_ref (end);

      if (g_date_time_get_year (start) == this_year &&
          g_date_time_get_year (shown_end) == this_year)
        /* Translators: Shown in calendar event list as the start/end of events
         * that only show day and month
         */
        format = shell_util_translate_time_string (N_("%m/%d"));
      else
        format = "%x";

      start_date = shell_util_format_date (start, format);
      end_date = shell_util_format_date (shown_end, format);

      if (starts_at_midnight && ends_at_midnight)
        return g_strdup_printf ("%s " EN_DASH " %s",
                                rtl ? end_date : start_date, rtl ? start_date : end_date);
      if (rtl)
        return g_strdup_printf ("%s %s " EN_DASH " %s %s",
                                end_time, end_date, start_time, start_date);
      return g_strdup_printf ("%s %s " EN_DASH " %s %s",
                              start_date, start_time, end_date, end_time);
    }

  if (event->start == event->end)
    return g_strdup (start_time);

  return g_strdup_printf ("%s " EN_DASH " %s",
                          rtl ? end_time : start_time, rtl ? start_time : end_time);
}

static void
events_section_reload (ShellDateEventsSection *self)
{
  g_autoptr (GPtrArray) events = NULL;

  if (!self->event_source || !self->start_date || self->reloading)
    return;

  self->reloading = TRUE;

  clutter_actor_destroy_all_children (self->events_list);

  events = shell_event_source_get_events (self->event_source,
                                          g_date_time_to_unix (self->start_date),
                                          g_date_time_to_unix (self->end_date));
  for (guint i = 0; i < events->len; i++)
    {
      ShellCalendarEvent *event = g_ptr_array_index (events, i);
      g_autofree char *time = events_section_format_event_time (self, event);
      ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                        "style-class", "event-box",
                                        "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                        NULL);

      clutter_actor_add_child (box, g_object_new (ST_TYPE_LABEL,
                                                  "text", event->summary,
                                                  "style-class", "event-summary",
                                                  NULL));
      clutter_actor_add_child (box, g_object_new (ST_TYPE_LABEL,
                                                  "text", time,
                                                  "style-class", "event-time",
                                                  NULL));
      clutter_actor_add_child (self->events_list, box);
    }

  if (clutter_actor_get_n_children (self->events_list) == 0)
    clutter_actor_add_child (self->events_list,
                             g_object_new (ST_TYPE_LABEL,
                                           "text", _("No Events"),
                                           "style-class", "event-placeholder",
                                           NULL));

  self->reloading = FALSE;
  events_section_sync (self);
}

static void
events_section_set_date (ShellDateEventsSection *self, GDateTime *date)
{
  g_autoptr (GDateTime) next = NULL;

  g_clear_pointer (&self->start_date, g_date_time_unref);
  g_clear_pointer (&self->end_date, g_date_time_unref);
  self->start_date = shell_calendar_day_start (date);
  next = g_date_time_add_days (self->start_date, 1);
  self->end_date = shell_calendar_day_start (next);

  events_section_update_title (self);
  events_section_reload (self);
}

static void
events_section_set_event_source (ShellDateEventsSection *self, ShellEventSource *source)
{
  if (self->event_source)
    g_signal_handlers_disconnect_by_data (self->event_source, self);
  g_set_object (&self->event_source, source);

  g_signal_connect_object (source, "changed",
                           G_CALLBACK (events_section_reload), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (source, "notify::has-calendars",
                           G_CALLBACK (events_section_sync), self, G_CONNECT_SWAPPED);
  events_section_sync (self);
}

static void
events_section_app_installed_changed (ShellDateEventsSection *self)
{
  GList *apps = g_app_info_get_recommended_for_type ("text/calendar");

  g_clear_object (&self->calendar_app);
  if (apps)
    {
      g_autoptr (GAppInfo) app = g_app_info_get_default_for_type ("text/calendar", FALSE);
      GAppInfo *chosen = apps->data;

      for (GList *l = apps; app && l; l = l->next)
        if (g_app_info_equal (l->data, app))
          chosen = app;

      self->calendar_app = g_object_ref (chosen);
    }
  g_list_free_full (apps, g_object_unref);

  events_section_sync (self);
}

static void
date_events_section_clicked (StButton *button, int clicked_button)
{
  ShellDateEventsSection *self = DATE_EVENTS_SECTION (button);
  g_autoptr (GAppLaunchContext) context = NULL;
  g_autoptr (GError) error = NULL;

  launching_from_menu ();

  if (!self->calendar_app)
    return;

  context = G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));
  if (g_strcmp0 (g_app_info_get_id (self->calendar_app), "org.gnome.Evolution.desktop") == 0 &&
      G_IS_DESKTOP_APP_INFO (self->calendar_app))
    g_desktop_app_info_launch_action (G_DESKTOP_APP_INFO (self->calendar_app), "calendar", context);
  else if (!g_app_info_launch (self->calendar_app, NULL, context, &error))
    g_warning ("Date menu: failed to launch the calendar: %s", error->message);
}

static void
date_events_section_dispose (GObject *object)
{
  ShellDateEventsSection *self = DATE_EVENTS_SECTION (object);

  if (self->event_source)
    g_signal_handlers_disconnect_by_data (self->event_source, self);
  g_clear_object (&self->event_source);
  g_clear_object (&self->calendar_app);

  G_OBJECT_CLASS (date_events_section_parent_class)->dispose (object);
}

static void
date_events_section_finalize (GObject *object)
{
  ShellDateEventsSection *self = DATE_EVENTS_SECTION (object);

  g_clear_pointer (&self->start_date, g_date_time_unref);
  g_clear_pointer (&self->end_date, g_date_time_unref);

  G_OBJECT_CLASS (date_events_section_parent_class)->finalize (object);
}

static void
date_events_section_class_init (ShellDateEventsSectionClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = date_events_section_dispose;
  G_OBJECT_CLASS (klass)->finalize = date_events_section_finalize;
  ST_BUTTON_CLASS (klass)->clicked = date_events_section_clicked;
}

static void
date_events_section_init (ShellDateEventsSection *self)
{
}

static ShellDateEventsSection *
date_events_section_new (void)
{
  ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "events-box",
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    "x-expand", TRUE,
                                    NULL);
  ShellDateEventsSection *self = g_object_new (DATE_TYPE_EVENTS_SECTION,
                                          "style-class", "events-button",
                                          "can-focus", TRUE,
                                          "x-expand", TRUE,
                                          "child", box,
                                          NULL);

  self->title = g_object_new (ST_TYPE_LABEL, "style-class", "events-title", NULL);
  clutter_actor_add_child (box, self->title);
  st_widget_set_label_actor (ST_WIDGET (self), self->title);

  self->events_list = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "events-list",
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    "x-expand", TRUE,
                                    NULL);
  clutter_actor_add_child (box, self->events_list);

  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (events_section_app_installed_changed), self,
                           G_CONNECT_SWAPPED);
  events_section_app_installed_changed (self);
  return self;
}

/* WorldClocksSection: the time in other places, from Clocks */

#define DATE_TYPE_WORLD_CLOCKS (date_world_clocks_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateWorldClocks, date_world_clocks, DATE, WORLD_CLOCKS, StButton)

typedef struct
{
  GWeatherLocation *location;
  ClutterActor *time_label;
  ClutterActor *tz_label;
} WorldClock;

struct _ShellDateWorldClocks
{
  StButton parent_instance;

  GPtrArray *locations; /* WorldClock */
  ClutterActor *grid;
  ShellApp *clocks_app;
  GDBusProxy *clocks_proxy;
  GSettings *settings;
  GCancellable *cancellable;
  gint64 shown_minute;  /* the minute the labels show, or -1 */
};

G_DEFINE_FINAL_TYPE (ShellDateWorldClocks, date_world_clocks, ST_TYPE_BUTTON)

static void
world_clock_free (WorldClock *clock)
{
  g_clear_object (&clock->location);
  g_free (clock);
}

static void
world_clocks_clicked (StButton *button, int clicked_button)
{
  ShellDateWorldClocks *self = DATE_WORLD_CLOCKS (button);

  if (self->clocks_app)
    shell_app_activate (self->clocks_app);

  launching_from_menu ();
}

static void
world_clocks_sync (ShellDateWorldClocks *self)
{
  self->clocks_app = shell_app_system_lookup_app (shell_app_system_get_default (),
                                                  "org.gnome.clocks.desktop");
  shell_actor_set_visible (CLUTTER_ACTOR (self), self->clocks_app != NULL);
}

static char *
timezone_offset_text (GDateTime *local, GDateTime *there)
{
  GTimeSpan offset = g_date_time_get_utc_offset (there) - g_date_time_get_utc_offset (local);
  GTimeSpan magnitude = ABS (offset);
  int hours = magnitude / G_TIME_SPAN_HOUR;
  int minutes = (magnitude % G_TIME_SPAN_HOUR) / G_TIME_SPAN_MINUTE;
  char prefix = offset >= 0 ? '+' : '-';

  if (minutes == 0)
    return g_strdup_printf ("%c%d", prefix, hours);
  return g_strdup_printf ("%c%d:%d", prefix, hours, minutes);
}

/* While the menu shows them (the clock follows this actor's mapping), once
 * a minute even when the top bar shows seconds */
static void
world_clocks_update (gpointer data, GDateTime *local)
{
  ShellDateWorldClocks *self = data;
  gint64 minute = g_date_time_to_unix (local) / 60;

  if (minute == self->shown_minute)
    return;
  self->shown_minute = minute;

  for (guint i = 0; i < self->locations->len; i++)
    {
      WorldClock *clock = g_ptr_array_index (self->locations, i);
      g_autoptr (GDateTime) now = g_date_time_to_timezone (local, gweather_location_get_timezone (clock->location));
      g_autofree char *time = shell_util_format_time (now, TRUE, TRUE);
      g_autofree char *offset = timezone_offset_text (local, now);

      st_label_set_text (ST_LABEL (clock->time_label), time);
      st_label_set_text (ST_LABEL (clock->tz_label), offset);
    }
}

static void
world_clocks_forget_minute (ShellDateWorldClocks *self)
{
  self->shown_minute = -1;
}

static gint
compare_clocks (gconstpointer a, gconstpointer b)
{
  const WorldClock *ca = *(WorldClock **) a, *cb = *(WorldClock **) b;
  gint64 now = g_get_real_time () / G_USEC_PER_SEC;
  GTimeZone *ta = gweather_location_get_timezone (ca->location);
  GTimeZone *tb = gweather_location_get_timezone (cb->location);
  int ia = g_time_zone_find_interval (ta, G_TIME_TYPE_STANDARD, now);
  int ib = g_time_zone_find_interval (tb, G_TIME_TYPE_STANDARD, now);

  return g_time_zone_get_offset (ta, ia) - g_time_zone_get_offset (tb, ib);
}

static void
world_clocks_changed (ShellDateWorldClocks *self)
{
  g_autoptr (GWeatherLocation) world = gweather_location_get_world ();
  g_autoptr (GVariant) value = g_settings_get_value (self->settings, "locations");
  gboolean rtl = shell_util_is_rtl (self->grid);
  ClutterActor *header;
  GVariantIter iter;
  GVariant *child;

  clutter_actor_destroy_all_children (self->grid);
  g_ptr_array_set_size (self->locations, 0);

  g_variant_iter_init (&iter, value);
  while (world && g_variant_iter_next (&iter, "v", &child))
    {
      GWeatherLocation *location = gweather_location_deserialize (world, child);

      if (location && gweather_location_get_timezone (location))
        {
          WorldClock *clock = g_new0 (WorldClock, 1);

          clock->location = location;
          g_ptr_array_add (self->locations, clock);
        }
      else
        {
          g_clear_object (&location);
        }
      g_variant_unref (child);
    }

  g_ptr_array_sort (self->locations, compare_clocks);

  header = g_object_new (ST_TYPE_LABEL,
                         "style-class", "world-clocks-header",
                         "x-align", CLUTTER_ACTOR_ALIGN_START,
                         "text", self->locations->len == 0 ? _("Add World Clocks…") : _("World Clocks"),
                         NULL);
  if (self->locations->len == 0)
    st_widget_add_style_class_name (ST_WIDGET (header), "no-world-clocks");

  if (rtl)
    grid_attach (self->grid, header, 2, 0, 1);
  else
    grid_attach (self->grid, header, 0, 0, 2);
  st_widget_set_label_actor (ST_WIDGET (self), header);

  for (guint i = 0; i < self->locations->len; i++)
    {
      WorldClock *clock = g_ptr_array_index (self->locations, i);
      g_autofree char *city = gweather_location_get_city_name (clock->location);
      ClutterActor *label = g_object_new (ST_TYPE_LABEL,
                                          "style-class", "world-clocks-city",
                                          "text", city ? city : gweather_location_get_name (clock->location),
                                          "x-align", CLUTTER_ACTOR_ALIGN_START,
                                          "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                          "x-expand", TRUE,
                                          NULL);

      clock->time_label = g_object_new (ST_TYPE_LABEL, "style-class", "world-clocks-time", NULL);
      clock->tz_label = g_object_new (ST_TYPE_LABEL,
                                      "style-class", "world-clocks-timezone",
                                      "x-align", CLUTTER_ACTOR_ALIGN_END,
                                      "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                      NULL);
      no_ellipsize (clock->time_label);
      no_ellipsize (clock->tz_label);

      if (rtl)
        {
          grid_attach (self->grid, clock->tz_label, 0, i + 1, 1);
          grid_attach (self->grid, clock->time_label, 1, i + 1, 1);
          grid_attach (self->grid, label, 2, i + 1, 1);
        }
      else
        {
          grid_attach (self->grid, label, 0, i + 1, 1);
          grid_attach (self->grid, clock->time_label, 1, i + 1, 1);
          grid_attach (self->grid, clock->tz_label, 2, i + 1, 1);
        }
    }

  self->shown_minute = -1;
  if (clutter_actor_is_mapped (CLUTTER_ACTOR (self)))
    {
      ShellWallClock *wall_clock = shell_wall_clock_get_default ();
      g_autoptr (GDateTime) now = g_date_time_new_now (shell_wall_clock_get_timezone (wall_clock));

      world_clocks_update (self, now);
    }
}

static void
on_clocks_properties_changed (ShellDateWorldClocks *self)
{
  g_autofree char *owner = g_dbus_proxy_get_name_owner (self->clocks_proxy);
  g_autoptr (GVariant) locations = NULL;

  if (!owner)
    return;

  locations = g_dbus_proxy_get_cached_property (self->clocks_proxy, "Locations");
  if (locations && g_variant_is_of_type (locations, G_VARIANT_TYPE ("av")))
    g_settings_set_value (self->settings, "locations", locations);
}

static void
on_clocks_proxy_ready (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  ShellDateWorldClocks *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_debug ("Date menu: no Clocks integration: %s", error->message);
      return;
    }

  self = data;
  self->clocks_proxy = proxy;
  g_signal_connect_swapped (proxy, "g-properties-changed",
                            G_CALLBACK (on_clocks_properties_changed), self);
  on_clocks_properties_changed (self);
}

static void
date_world_clocks_dispose (GObject *object)
{
  ShellDateWorldClocks *self = DATE_WORLD_CLOCKS (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->clocks_proxy)
    g_signal_handlers_disconnect_by_data (self->clocks_proxy, self);
  g_clear_object (&self->clocks_proxy);
  g_clear_object (&self->settings);
  g_clear_pointer (&self->locations, g_ptr_array_unref);

  G_OBJECT_CLASS (date_world_clocks_parent_class)->dispose (object);
}

static void
date_world_clocks_class_init (ShellDateWorldClocksClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = date_world_clocks_dispose;
  ST_BUTTON_CLASS (klass)->clicked = world_clocks_clicked;
}

static void
date_world_clocks_init (ShellDateWorldClocks *self)
{
  self->locations = g_ptr_array_new_with_free_func ((GDestroyNotify) world_clock_free);
  self->shown_minute = -1;
  self->cancellable = g_cancellable_new ();
}

static ShellDateWorldClocks *
date_world_clocks_new (void)
{
  ShellDateWorldClocks *self = g_object_new (DATE_TYPE_WORLD_CLOCKS,
                                        "style-class", "world-clocks-button",
                                        "can-focus", TRUE,
                                        "x-expand", TRUE,
                                        NULL);

  self->grid = make_grid ("world-clocks-grid");
  clutter_actor_set_x_expand (self->grid, TRUE);
  st_bin_set_child (ST_BIN (self), self->grid);

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION,
                            G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START |
                            G_DBUS_PROXY_FLAGS_GET_INVALIDATED_PROPERTIES,
                            NULL, "org.gnome.clocks", "/org/gnome/clocks",
                            "org.gnome.Shell.ClocksIntegration",
                            self->cancellable, on_clocks_proxy_ready, self);

  self->settings = g_settings_new ("io.github.bagel55.Nitronic.Shell.world-clocks");
  g_signal_connect_object (self->settings, "changed",
                           G_CALLBACK (world_clocks_changed), self, G_CONNECT_SWAPPED);
  world_clocks_changed (self);
  /* The offsets change with the local zone, the text with the format (the
   * clock refreshes right after either) */
  g_signal_connect_object (shell_wall_clock_get_default (), "timezone-changed",
                           G_CALLBACK (world_clocks_forget_minute), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_wall_clock_get_default (), "format-changed",
                           G_CALLBACK (world_clocks_forget_minute), self, G_CONNECT_SWAPPED);
  shell_wall_clock_follow (shell_wall_clock_get_default (), CLUTTER_ACTOR (self),
                           world_clocks_update, self);

  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (world_clocks_sync), self, G_CONNECT_SWAPPED);
  world_clocks_sync (self);
  return self;
}

/* WeatherClient: the weather of the location Weather shows, or of the
 * current location */

#define WEATHER_BUS_NAME "org.gnome.Weather"
#define WEATHER_OBJECT_PATH "/org/gnome/Weather"
#define WEATHER_INTEGRATION_IFACE "org.gnome.Shell.WeatherIntegration"
#define WEATHER_APP_ID "org.gnome.Weather.desktop"
#define PERMISSION_STORE_NAME "org.freedesktop.impl.portal.PermissionStore"
#define PERMISSION_STORE_PATH "/org/freedesktop/impl/portal/PermissionStore"

/* The least time between updates that show the loading indication */
#define UPDATE_THRESHOLD (10 * G_TIME_SPAN_MINUTE)

#define DATE_TYPE_WEATHER_CLIENT (date_weather_client_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateWeatherClient, date_weather_client, DATE, WEATHER_CLIENT, GObject)

struct _ShellDateWeatherClient
{
  GObject parent_instance;

  GCancellable *cancellable;
  gboolean loading;
  gboolean location_valid;
  GDateTime *last_update;

  gboolean auto_location_requested;
  GWeatherLocation *most_recent_location;

  GClueSimple *gclue;
  gboolean gclue_started;
  gboolean gclue_starting;
  gulong gclue_location_id;

  gboolean needs_auth;
  gboolean weather_authorized;
  GDBusProxy *perm_store;

  GSettings *location_settings;
  GSettings *settings;
  GWeatherLocation *world;
  GWeatherInfo *info;
  ShellApp *weather_app;
  GDBusProxy *weather_proxy;
};

G_DEFINE_FINAL_TYPE (ShellDateWeatherClient, date_weather_client, G_TYPE_OBJECT)

enum
{
  WEATHER_CHANGED,
  WEATHER_N_SIGNALS
};

static guint weather_signals[WEATHER_N_SIGNALS];

static void weather_update_auto_location (ShellDateWeatherClient *self);

static void
weather_emit_changed (ShellDateWeatherClient *self)
{
  g_signal_emit (self, weather_signals[WEATHER_CHANGED], 0);
}

static gboolean
weather_use_auto_location (ShellDateWeatherClient *self)
{
  return self->auto_location_requested &&
         g_settings_get_boolean (self->location_settings, "enabled") &&
         (!self->needs_auth || self->weather_authorized);
}

static void
on_info_loaded (GWeatherInfo *info, ShellDateWeatherClient *self)
{
  g_signal_handlers_disconnect_by_func (info, on_info_loaded, self);
  self->loading = FALSE;
}

static void
weather_load_info (ShellDateWeatherClient *self)
{
  g_signal_connect (self->info, "updated", G_CALLBACK (on_info_loaded), self);
  self->loading = TRUE;
  weather_emit_changed (self);
  gweather_info_update (self->info);
}

static gboolean
locations_equal (GWeatherLocation *a, GWeatherLocation *b)
{
  if (a == b)
    return TRUE;
  if (!a || !b)
    return FALSE;
  return gweather_location_equal (a, b);
}

static void
weather_set_location (ShellDateWeatherClient *self, GWeatherLocation *location)
{
  if (locations_equal ((GWeatherLocation *) gweather_info_get_location (self->info), location))
    return;

  gweather_info_abort (self->info);
  gweather_info_set_location (self->info, location);
  self->location_valid = location != NULL;

  if (location)
    weather_load_info (self);
  else
    weather_emit_changed (self);
}

static void
on_gclue_location_changed (ShellDateWeatherClient *self)
{
  GClueLocation *geo = gclue_simple_get_location (self->gclue);
  g_autoptr (GWeatherLocation) location = NULL;

  if (!geo)
    return;

  /* An empty name lets GWeather name the location */
  location = gweather_location_new_detached ("", NULL,
                                             gclue_location_get_latitude (geo),
                                             gclue_location_get_longitude (geo));
  weather_set_location (self, location);
}

static void
weather_update_location_monitoring (ShellDateWeatherClient *self)
{
  if (weather_use_auto_location (self))
    {
      if (self->gclue_location_id != 0 || !self->gclue)
        return;

      self->gclue_location_id =
        g_signal_connect_swapped (self->gclue, "notify::location",
                                  G_CALLBACK (on_gclue_location_changed), self);
      on_gclue_location_changed (self);
    }
  else if (self->gclue)
    {
      g_clear_signal_handler (&self->gclue_location_id, self->gclue);
    }
}

static void
on_gclue_ready (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  GClueSimple *simple = gclue_simple_new_finish (res, &error);
  ShellDateWeatherClient *self;
  GClueClient *client;

  if (!simple && g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = data;
  if (!simple)
    {
      g_debug ("Date menu: no GeoClue service: %s", error->message);
      weather_set_location (self, self->most_recent_location);
      return;
    }

  self->gclue = simple;
  self->gclue_started = TRUE;
  client = gclue_simple_get_client (simple);
  if (client)
    gclue_client_set_distance_threshold (client, 100);
  weather_update_location_monitoring (self);
}

static void
weather_start_gclue (ShellDateWeatherClient *self)
{
  if (self->gclue_starting)
    return;

  self->gclue_starting = TRUE;
  gclue_simple_new ("org.gnome.Shell", GCLUE_ACCURACY_LEVEL_CITY, self->cancellable,
                    on_gclue_ready, self);
}

static void
weather_update_auto_location (ShellDateWeatherClient *self)
{
  weather_update_location_monitoring (self);

  if (weather_use_auto_location (self))
    weather_start_gclue (self);
  else
    weather_set_location (self, self->most_recent_location);
}

static void
on_automatic_location_changed (ShellDateWeatherClient *self)
{
  gboolean use_auto = g_settings_get_boolean (self->settings, "automatic-location");

  if (self->auto_location_requested == use_auto)
    return;

  self->auto_location_requested = use_auto;
  weather_update_auto_location (self);
}

static void
on_locations_changed (ShellDateWeatherClient *self)
{
  g_autoptr (GVariant) locations = g_settings_get_value (self->settings, "locations");
  g_autoptr (GWeatherLocation) most_recent = NULL;

  if (g_variant_n_children (locations) > 0 && self->world)
    {
      g_autoptr (GVariant) first = g_variant_get_child_value (locations, 0);
      g_autoptr (GVariant) serialized = g_variant_get_variant (first);

      most_recent = gweather_location_deserialize (self->world, serialized);
    }

  if (locations_equal (self->most_recent_location, most_recent))
    return;

  g_clear_object (&self->most_recent_location);
  self->most_recent_location = g_steal_pointer (&most_recent);

  if (!weather_use_auto_location (self) || !self->gclue_started)
    weather_set_location (self, self->most_recent_location);
}

static void
on_installed_changed (ShellDateWeatherClient *self)
{
  gboolean had_app = self->weather_app != NULL;
  gboolean needed_auth = self->needs_auth;

  self->weather_app = shell_app_system_lookup_app (shell_app_system_get_default (), WEATHER_APP_ID);
  if (had_app != (self->weather_app != NULL))
    weather_emit_changed (self);

  self->needs_auth = TRUE;
  if (self->weather_app)
    {
      GDesktopAppInfo *info = shell_app_get_app_info (self->weather_app);

      self->needs_auth = info && g_desktop_app_info_has_key (info, "X-Flatpak");
    }

  if (needed_auth != self->needs_auth)
    weather_update_auto_location (self);
}

static void
on_weather_properties_changed (ShellDateWeatherClient *self)
{
  g_autofree char *owner = g_dbus_proxy_get_name_owner (self->weather_proxy);
  g_autoptr (GVariant) automatic = NULL;
  g_autoptr (GVariant) locations = NULL;

  if (!owner)
    return;

  automatic = g_dbus_proxy_get_cached_property (self->weather_proxy, "AutomaticLocation");
  if (automatic && g_variant_is_of_type (automatic, G_VARIANT_TYPE_BOOLEAN))
    g_settings_set_boolean (self->settings, "automatic-location", g_variant_get_boolean (automatic));

  locations = g_dbus_proxy_get_cached_property (self->weather_proxy, "Locations");
  if (locations && g_variant_is_of_type (locations, G_VARIANT_TYPE ("av")))
    g_settings_set_value (self->settings, "locations", locations);
}

static void
on_weather_proxy_ready (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  ShellDateWeatherClient *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_debug ("Date menu: no Weather integration: %s", error->message);
      return;
    }

  self = data;
  self->weather_proxy = proxy;
  g_signal_connect_swapped (proxy, "g-properties-changed",
                            G_CALLBACK (on_weather_properties_changed), self);
  on_weather_properties_changed (self);
}

static void
weather_permissions_changed (ShellDateWeatherClient *self, GVariant *permissions)
{
  g_autofree const char **perm = NULL;

  /* Without an entry Weather may not use the location */
  self->weather_authorized = FALSE;
  if (permissions && g_variant_lookup (permissions, "org.gnome.Weather", "^a&s", &perm) &&
      perm && perm[0])
    self->weather_authorized = g_strcmp0 (perm[0], "NONE") != 0;

  weather_update_auto_location (self);
}

static void
on_perm_store_signal (GDBusProxy *proxy,
                      const char *sender,
                      const char *signal_name,
                      GVariant   *parameters,
                      gpointer    data)
{
  const char *table, *id;
  g_autoptr (GVariant) permissions = NULL;

  if (g_strcmp0 (signal_name, "Changed") != 0 ||
      !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(ssbva{sas})")))
    return;

  g_variant_get (parameters, "(&s&sbv@a{sas})", &table, &id, NULL, NULL, &permissions);
  if (g_strcmp0 (table, "gnome") != 0 || g_strcmp0 (id, "geolocation") != 0)
    return;

  weather_permissions_changed (data, permissions);
}

static void
on_perm_lookup_done (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  g_autoptr (GVariant) permissions = NULL;

  if (!ret)
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
      g_debug ("Date menu: no stored location permission: %s", error->message);
    }
  else
    {
      g_variant_get (ret, "(@a{sas}v)", &permissions, NULL);
    }

  weather_permissions_changed (data, permissions);
}

static void
on_perm_store_ready (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  g_autofree char *owner = NULL;
  ShellDateWeatherClient *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_debug ("Date menu: no permission store: %s", error->message);
      return;
    }

  self = data;
  self->perm_store = proxy;
  g_signal_connect (proxy, "g-signal", G_CALLBACK (on_perm_store_signal), self);

  owner = g_dbus_proxy_get_name_owner (proxy);
  if (!owner)
    {
      /* It didn't start, most likely as xdg-desktop-portal isn't
       * installed: location access isn't restricted then */
      self->weather_authorized = TRUE;
      weather_update_auto_location (self);
      return;
    }

  g_dbus_proxy_call (proxy, "Lookup", g_variant_new ("(ss)", "gnome", "geolocation"),
                     G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable, on_perm_lookup_done, self);
}

static void
on_info_updated (ShellDateWeatherClient *self)
{
  g_clear_pointer (&self->last_update, g_date_time_unref);
  self->last_update = g_date_time_new_now_local ();
  weather_emit_changed (self);
}

static void
date_weather_client_dispose (GObject *object)
{
  ShellDateWeatherClient *self = DATE_WEATHER_CLIENT (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->gclue)
    g_clear_signal_handler (&self->gclue_location_id, self->gclue);
  g_clear_object (&self->gclue);
  if (self->perm_store)
    g_signal_handlers_disconnect_by_data (self->perm_store, self);
  g_clear_object (&self->perm_store);
  if (self->weather_proxy)
    g_signal_handlers_disconnect_by_data (self->weather_proxy, self);
  g_clear_object (&self->weather_proxy);
  if (self->info)
    {
      g_signal_handlers_disconnect_by_data (self->info, self);
      gweather_info_abort (self->info);
    }
  g_clear_object (&self->info);
  g_clear_object (&self->most_recent_location);
  g_clear_object (&self->world);
  g_clear_object (&self->settings);
  g_clear_object (&self->location_settings);
  g_clear_pointer (&self->last_update, g_date_time_unref);

  G_OBJECT_CLASS (date_weather_client_parent_class)->dispose (object);
}

static void
date_weather_client_class_init (ShellDateWeatherClientClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = date_weather_client_dispose;

  weather_signals[WEATHER_CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
date_weather_client_init (ShellDateWeatherClient *self)
{
  self->cancellable = g_cancellable_new ();
  self->last_update = g_date_time_new_from_unix_local (0);
  self->needs_auth = TRUE;
}

static ShellDateWeatherClient *
date_weather_client_new (void)
{
  ShellDateWeatherClient *self = g_object_new (DATE_TYPE_WEATHER_CLIENT, NULL);

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            PERMISSION_STORE_NAME, PERMISSION_STORE_PATH, PERMISSION_STORE_NAME,
                            self->cancellable, on_perm_store_ready, self);

  self->location_settings = g_settings_new ("org.gnome.system.location");
  g_signal_connect_object (self->location_settings, "changed::enabled",
                           G_CALLBACK (weather_update_auto_location), self, G_CONNECT_SWAPPED);

  self->world = gweather_location_get_world ();

  self->info = g_object_new (GWEATHER_TYPE_INFO,
                             "application-id", "org.gnome.Shell",
                             "contact-info",
                             "https://gitlab.gnome.org/GNOME/gnome-shell/-/raw/HEAD/gnome-shell.doap",
                             "enabled-providers",
                             GWEATHER_PROVIDER_METAR | GWEATHER_PROVIDER_MET_NO | GWEATHER_PROVIDER_OWM,
                             NULL);
  g_signal_connect_object (self->info, "updated", G_CALLBACK (on_info_updated), self,
                           G_CONNECT_SWAPPED | G_CONNECT_AFTER);

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION,
                            G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START |
                            G_DBUS_PROXY_FLAGS_GET_INVALIDATED_PROPERTIES,
                            NULL, WEATHER_BUS_NAME, WEATHER_OBJECT_PATH, WEATHER_INTEGRATION_IFACE,
                            self->cancellable, on_weather_proxy_ready, self);

  self->settings = g_settings_new ("io.github.bagel55.Nitronic.Shell.weather");
  g_signal_connect_object (self->settings, "changed::automatic-location",
                           G_CALLBACK (on_automatic_location_changed), self, G_CONNECT_SWAPPED);
  on_automatic_location_changed (self);
  g_signal_connect_object (self->settings, "changed::locations",
                           G_CALLBACK (on_locations_changed), self, G_CONNECT_SWAPPED);
  on_locations_changed (self);

  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (on_installed_changed), self, G_CONNECT_SWAPPED);
  on_installed_changed (self);
  return self;
}

static void
date_weather_client_update (ShellDateWeatherClient *self)
{
  g_autoptr (GDateTime) now = NULL;

  if (!self->location_valid)
    return;

  /* Recent enough info updates without the loading indication */
  now = g_date_time_new_now_local ();
  if (gweather_info_is_valid (self->info) &&
      g_date_time_difference (now, self->last_update) < UPDATE_THRESHOLD)
    gweather_info_update (self->info);
  else
    weather_load_info (self);
}

/* WeatherSection */

#define DATE_TYPE_WEATHER_SECTION (date_weather_section_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateWeatherSection, date_weather_section, DATE, WEATHER_SECTION, StButton)

struct _ShellDateWeatherSection
{
  StButton parent_instance;

  ShellDateWeatherClient *client;
  ClutterActor *title_label;
  ClutterActor *title_location;
  ClutterActor *forecast_grid;
};

G_DEFINE_FINAL_TYPE (ShellDateWeatherSection, date_weather_section, ST_TYPE_BUTTON)

static GPtrArray *
weather_section_get_infos (ShellDateWeatherSection *self)
{
  GPtrArray *infos = g_ptr_array_new ();
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  g_autoptr (GDateTime) current = g_date_time_new_from_unix_local (0);

  for (GSList *l = gweather_info_get_forecast_list (self->client->info); l; l = l->next)
    {
      g_autoptr (GDateTime) datetime = NULL;
      time_t timestamp = 0;

      /* 0 means never updated */
      if (!gweather_info_get_value_update (l->data, &timestamp) || timestamp == 0)
        continue;

      datetime = g_date_time_new_from_unix_local (timestamp);
      /* Not earlier forecasts, and at least an hour apart */
      if (g_date_time_difference (now, datetime) > 0)
        continue;
      if (g_date_time_difference (datetime, current) < G_TIME_SPAN_HOUR)
        continue;

      g_ptr_array_add (infos, l->data);
      if (infos->len == MAX_FORECASTS)
        break;

      g_date_time_unref (current);
      current = g_date_time_ref (datetime);
    }
  return infos;
}

static void
weather_section_add_forecasts (ShellDateWeatherSection *self)
{
  g_autoptr (GPtrArray) infos = weather_section_get_infos (self);
  gboolean rtl = shell_util_is_rtl (self->forecast_grid);

  for (guint i = 0; i < infos->len; i++)
    {
      GWeatherInfo *fc = g_ptr_array_index (infos, rtl ? infos->len - 1 - i : i);
      g_autoptr (GDateTime) datetime = NULL;
      g_autofree char *time_text = NULL;
      g_autofree char *temp_text = NULL;
      ClutterActor *time, *icon, *temp;
      time_t timestamp = 0;
      double temp_value = 0;
      int rounded;

      gweather_info_get_value_update (fc, &timestamp);
      datetime = g_date_time_new_from_unix_local (timestamp);
      time_text = shell_util_format_time (datetime, TRUE, FALSE);
      gweather_info_get_value_temp (fc, GWEATHER_TEMP_UNIT_DEFAULT, &temp_value);
      rounded = (int) round (temp_value);
      temp_text = g_strdup_printf ("%s%d°", rounded >= 0 ? " " : "", rounded);

      time = g_object_new (ST_TYPE_LABEL,
                           "style-class", "weather-forecast-time",
                           "text", time_text,
                           "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                           NULL);
      icon = g_object_new (ST_TYPE_ICON,
                           "style-class", "weather-forecast-icon",
                           "icon-name", gweather_info_get_symbolic_icon_name (fc),
                           "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                           "x-expand", TRUE,
                           NULL);
      temp = g_object_new (ST_TYPE_LABEL,
                           "style-class", "weather-forecast-temp",
                           "text", temp_text,
                           "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                           NULL);
      no_ellipsize (temp);
      no_ellipsize (time);

      grid_attach (self->forecast_grid, time, i, 0, 1);
      grid_attach (self->forecast_grid, icon, i, 1, 1);
      grid_attach (self->forecast_grid, temp, i, 2, 1);
    }
}

static void
weather_section_set_status (ShellDateWeatherSection *self, const char *text)
{
  grid_attach (self->forecast_grid, g_object_new (ST_TYPE_LABEL, "text", text, NULL), 0, 0, 1);
}

static char *
find_best_location_name (GWeatherLocation *location)
{
  const char *name = gweather_location_get_name (location);
  g_autoptr (GWeatherLocation) world = NULL;
  g_autoptr (GWeatherLocation) city = NULL;
  double lat, lon;
  const char *city_name;

  if (gweather_location_get_level (location) == GWEATHER_LOCATION_CITY ||
      !gweather_location_has_coords (location))
    return g_strdup (name);

  world = gweather_location_get_world ();
  gweather_location_get_coords (location, &lat, &lon);
  city = world ? gweather_location_find_nearest_city (world, lat, lon) : NULL;
  city_name = city ? gweather_location_get_name (city) : NULL;

  if (name && city_name && strstr (name, city_name))
    return g_strdup (city_name);
  return g_strdup (name);
}

static void
weather_section_update_forecasts (ShellDateWeatherSection *self)
{
  GWeatherInfo *info = self->client->info;
  GWeatherLocation *location;
  g_autofree char *name = NULL;

  clutter_actor_destroy_all_children (self->forecast_grid);

  if (!self->client->location_valid)
    return;

  location = (GWeatherLocation *) gweather_info_get_location (info);
  if (location)
    name = find_best_location_name (location);
  st_label_set_text (ST_LABEL (self->title_location), name ? name : "");

  if (self->client->loading)
    weather_section_set_status (self, _("Loading…"));
  else if (gweather_info_is_valid (info))
    weather_section_add_forecasts (self);
  else if (gweather_info_network_error (info))
    weather_section_set_status (self, _("Go Online for Weather Information"));
  else
    weather_section_set_status (self, _("Weather Information Unavailable"));
}

static void
weather_section_sync (ShellDateWeatherSection *self)
{
  gboolean has_location = self->client->location_valid;

  shell_actor_set_visible (CLUTTER_ACTOR (self), self->client->weather_app != NULL);
  if (!self->client->weather_app)
    return;

  st_label_set_text (ST_LABEL (self->title_label),
                     has_location ? _("Weather") : _("Select Weather Location…"));
  if (has_location)
    st_widget_remove_style_class_name (ST_WIDGET (self->title_label), "no-location");
  else
    st_widget_add_style_class_name (ST_WIDGET (self->title_label), "no-location");

  shell_actor_set_visible (self->forecast_grid, has_location);
  shell_actor_set_visible (self->title_location, has_location);

  weather_section_update_forecasts (self);
}

static void
date_weather_section_map (ClutterActor *actor)
{
  date_weather_client_update (DATE_WEATHER_SECTION (actor)->client);
  CLUTTER_ACTOR_CLASS (date_weather_section_parent_class)->map (actor);
}

static void
date_weather_section_clicked (StButton *button, int clicked_button)
{
  ShellDateWeatherSection *self = DATE_WEATHER_SECTION (button);

  if (self->client->weather_app)
    shell_app_activate (self->client->weather_app);

  launching_from_menu ();
}

static void
date_weather_section_dispose (GObject *object)
{
  ShellDateWeatherSection *self = DATE_WEATHER_SECTION (object);

  if (self->client)
    g_signal_handlers_disconnect_by_data (self->client, self);
  g_clear_object (&self->client);

  G_OBJECT_CLASS (date_weather_section_parent_class)->dispose (object);
}

static void
date_weather_section_class_init (ShellDateWeatherSectionClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = date_weather_section_dispose;
  CLUTTER_ACTOR_CLASS (klass)->map = date_weather_section_map;
  ST_BUTTON_CLASS (klass)->clicked = date_weather_section_clicked;
}

static void
date_weather_section_init (ShellDateWeatherSection *self)
{
}

static ShellDateWeatherSection *
date_weather_section_new (void)
{
  ShellDateWeatherSection *self = g_object_new (DATE_TYPE_WEATHER_SECTION,
                                           "style-class", "weather-button",
                                           "can-focus", TRUE,
                                           "x-expand", TRUE,
                                           NULL);
  ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "weather-box",
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    "x-expand", TRUE,
                                    NULL);
  ClutterActor *title_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                          "style-class", "weather-header-box", NULL);

  st_bin_set_child (ST_BIN (self), box);

  self->title_label = g_object_new (ST_TYPE_LABEL,
                                    "style-class", "weather-header",
                                    "x-align", CLUTTER_ACTOR_ALIGN_START,
                                    "x-expand", TRUE,
                                    "y-align", CLUTTER_ACTOR_ALIGN_END,
                                    NULL);
  clutter_actor_add_child (title_box, self->title_label);
  clutter_actor_add_child (box, title_box);
  st_widget_set_label_actor (ST_WIDGET (self), self->title_label);

  self->title_location = g_object_new (ST_TYPE_LABEL,
                                       "style-class", "weather-header location",
                                       "x-align", CLUTTER_ACTOR_ALIGN_END,
                                       "y-align", CLUTTER_ACTOR_ALIGN_END,
                                       NULL);
  clutter_actor_add_child (title_box, self->title_location);

  self->forecast_grid = make_grid ("weather-grid");
  clutter_actor_add_child (box, self->forecast_grid);

  self->client = date_weather_client_new ();
  g_signal_connect_object (self->client, "changed",
                           G_CALLBACK (weather_section_sync), self, G_CONNECT_SWAPPED);
  weather_section_sync (self);
  return self;
}

/* MessagesIndicator: unseen notifications that had no banner */

#define DATE_TYPE_MESSAGES_INDICATOR (date_messages_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateMessagesIndicator, date_messages_indicator,
                      DATE, MESSAGES_INDICATOR, StIcon)

struct _ShellDateMessagesIndicator
{
  StIcon parent_instance;

  ShellMessageTray *tray;
  GSettings *settings;
  GPtrArray *sources;
  int count;
};

G_DEFINE_FINAL_TYPE (ShellDateMessagesIndicator, date_messages_indicator, ST_TYPE_ICON)

static void
messages_indicator_sync (ShellDateMessagesIndicator *self)
{
  gboolean do_not_disturb = !g_settings_get_boolean (self->settings, "show-banners");

  shell_actor_set_visible (CLUTTER_ACTOR (self), !do_not_disturb && self->count > 0);
}

static void
messages_indicator_update_count (ShellDateMessagesIndicator *self)
{
  int count = 0;

  for (guint i = 0; i < self->sources->len; i++)
    count += shell_notification_source_get_unseen_count (g_ptr_array_index (self->sources, i));
  self->count = count - shell_message_tray_get_queue_count (self->tray);

  messages_indicator_sync (self);
}

static void
messages_indicator_source_added (ShellDateMessagesIndicator *self,
                                 ShellNotificationSource    *source)
{
  g_signal_connect_object (source, "notify::count",
                           G_CALLBACK (messages_indicator_update_count), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (source, "notify::unseen-count",
                           G_CALLBACK (messages_indicator_update_count), self, G_CONNECT_SWAPPED);
  g_ptr_array_add (self->sources, g_object_ref (source));
  messages_indicator_update_count (self);
}

static void
messages_indicator_source_removed (ShellDateMessagesIndicator *self,
                                   ShellNotificationSource    *source)
{
  g_signal_handlers_disconnect_by_data (source, self);
  g_ptr_array_remove (self->sources, source);
  messages_indicator_update_count (self);
}

static void
date_messages_indicator_dispose (GObject *object)
{
  ShellDateMessagesIndicator *self = DATE_MESSAGES_INDICATOR (object);

  if (self->sources)
    {
      for (guint i = 0; i < self->sources->len; i++)
        g_signal_handlers_disconnect_by_data (g_ptr_array_index (self->sources, i), self);
      g_clear_pointer (&self->sources, g_ptr_array_unref);
    }
  g_clear_object (&self->settings);
  g_clear_object (&self->tray);

  G_OBJECT_CLASS (date_messages_indicator_parent_class)->dispose (object);
}

static void
date_messages_indicator_class_init (ShellDateMessagesIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = date_messages_indicator_dispose;
}

static void
date_messages_indicator_init (ShellDateMessagesIndicator *self)
{
  self->sources = g_ptr_array_new_with_free_func (g_object_unref);
}

static ShellDateMessagesIndicator *
date_messages_indicator_new (ShellMessageTray *tray)
{
  ShellDateMessagesIndicator *self = g_object_new (DATE_TYPE_MESSAGES_INDICATOR,
                                              "style-class", "messages-indicator",
                                              "icon-name", "message-indicator-symbolic",
                                              "visible", FALSE,
                                              "y-expand", TRUE,
                                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                              NULL);
  GList *sources;

  self->tray = g_object_ref (tray);
  self->settings = g_settings_new (NOTIFICATIONS_SCHEMA);
  g_signal_connect_object (self->settings, "changed::show-banners",
                           G_CALLBACK (messages_indicator_sync), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (tray, "source-added",
                           G_CALLBACK (messages_indicator_source_added), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (tray, "source-removed",
                           G_CALLBACK (messages_indicator_source_removed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (tray, "queue-changed",
                           G_CALLBACK (messages_indicator_update_count), self, G_CONNECT_SWAPPED);

  sources = shell_message_tray_get_sources (tray);
  for (GList *l = sources; l; l = l->next)
    messages_indicator_source_added (self, l->data);
  g_list_free (sources);

  messages_indicator_sync (self);
  return self;
}

/* FreezableBinLayout: keeps its size while frozen */

#define DATE_TYPE_FREEZABLE_BIN_LAYOUT (date_freezable_bin_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateFreezableBinLayout, date_freezable_bin_layout,
                      DATE, FREEZABLE_BIN_LAYOUT, ClutterBinLayout)

struct _ShellDateFreezableBinLayout
{
  ClutterBinLayout parent_instance;

  gboolean frozen;
  gboolean saved;
  float saved_width;
  float saved_height;
};

G_DEFINE_FINAL_TYPE (ShellDateFreezableBinLayout, date_freezable_bin_layout, CLUTTER_TYPE_BIN_LAYOUT)

static void
freezable_bin_layout_set_frozen (ShellDateFreezableBinLayout *self, gboolean frozen)
{
  if (self->frozen == frozen)
    return;

  self->frozen = frozen;
  if (!frozen)
    clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
freezable_bin_layout_get_preferred_width (ClutterLayoutManager *manager,
                                          ClutterActor         *container,
                                          float                 for_height,
                                          float                *min_p,
                                          float                *nat_p)
{
  ShellDateFreezableBinLayout *self = DATE_FREEZABLE_BIN_LAYOUT (manager);

  if (!self->frozen || !self->saved)
    {
      CLUTTER_LAYOUT_MANAGER_CLASS (date_freezable_bin_layout_parent_class)->get_preferred_width (
        manager, container, for_height, min_p, nat_p);
      return;
    }

  if (min_p)
    *min_p = self->saved_width;
  if (nat_p)
    *nat_p = self->saved_width;
}

static void
freezable_bin_layout_get_preferred_height (ClutterLayoutManager *manager,
                                           ClutterActor         *container,
                                           float                 for_width,
                                           float                *min_p,
                                           float                *nat_p)
{
  ShellDateFreezableBinLayout *self = DATE_FREEZABLE_BIN_LAYOUT (manager);

  if (!self->frozen || !self->saved)
    {
      CLUTTER_LAYOUT_MANAGER_CLASS (date_freezable_bin_layout_parent_class)->get_preferred_height (
        manager, container, for_width, min_p, nat_p);
      return;
    }

  if (min_p)
    *min_p = self->saved_height;
  if (nat_p)
    *nat_p = self->saved_height;
}

static void
freezable_bin_layout_allocate (ClutterLayoutManager  *manager,
                               ClutterActor          *container,
                               const ClutterActorBox *allocation)
{
  ShellDateFreezableBinLayout *self = DATE_FREEZABLE_BIN_LAYOUT (manager);

  CLUTTER_LAYOUT_MANAGER_CLASS (date_freezable_bin_layout_parent_class)->allocate (manager,
                                                                                   container,
                                                                                   allocation);

  clutter_actor_box_get_size (allocation, &self->saved_width, &self->saved_height);
  self->saved = TRUE;
}

static void
date_freezable_bin_layout_class_init (ShellDateFreezableBinLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  layout_class->get_preferred_width = freezable_bin_layout_get_preferred_width;
  layout_class->get_preferred_height = freezable_bin_layout_get_preferred_height;
  layout_class->allocate = freezable_bin_layout_allocate;
}

static void
date_freezable_bin_layout_init (ShellDateFreezableBinLayout *self)
{
}

/* CalendarColumnLayout: as wide as the calendar and the today button */

#define DATE_TYPE_COLUMN_LAYOUT (date_column_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellDateColumnLayout, date_column_layout, DATE, COLUMN_LAYOUT, ClutterBoxLayout)

struct _ShellDateColumnLayout
{
  ClutterBoxLayout parent_instance;

  ClutterActor *col_actors[2]; /* weak */
};

G_DEFINE_FINAL_TYPE (ShellDateColumnLayout, date_column_layout, CLUTTER_TYPE_BOX_LAYOUT)

static void
column_layout_get_preferred_width (ClutterLayoutManager *manager,
                                   ClutterActor         *container,
                                   float                 for_height,
                                   float                *min_p,
                                   float                *nat_p)
{
  ShellDateColumnLayout *self = DATE_COLUMN_LAYOUT (manager);
  float min = 0, nat = 0;
  gboolean found = FALSE;

  for (guint i = 0; i < G_N_ELEMENTS (self->col_actors); i++)
    {
      ClutterActor *child = self->col_actors[i];
      float child_min, child_nat;

      if (!child || clutter_actor_get_parent (child) != container)
        continue;

      clutter_actor_get_preferred_width (child, for_height, &child_min, &child_nat);
      min = MAX (min, child_min);
      nat = MAX (nat, child_nat);
      found = TRUE;
    }

  if (!found)
    {
      CLUTTER_LAYOUT_MANAGER_CLASS (date_column_layout_parent_class)->get_preferred_width (
        manager, container, for_height, min_p, nat_p);
      return;
    }

  if (min_p)
    *min_p = min;
  if (nat_p)
    *nat_p = nat;
}

static void
date_column_layout_class_init (ShellDateColumnLayoutClass *klass)
{
  CLUTTER_LAYOUT_MANAGER_CLASS (klass)->get_preferred_width = column_layout_get_preferred_width;
}

static void
date_column_layout_init (ShellDateColumnLayout *self)
{
}

static void
on_box_style_changed (StWidget *container, ClutterBoxLayout *layout)
{
  double length;

  if (st_theme_node_lookup_length (st_widget_get_theme_node (container), "spacing", FALSE, &length))
    clutter_box_layout_set_spacing (layout, (guint) length);
}

/* ShellDateMenuButton */

struct _ShellDateMenuButton
{
  ShellPanelButton parent_instance;

  ShellMessageTray *tray;
  ClutterActor *clock_display;
  ShellCalendar *calendar;
  ShellDateTodayButton *date;
  ShellDateEventsSection *events_item;
  ClutterActor *displays_section;
  ShellCalendarMessageList *message_list;
  ShellDateFreezableBinLayout *layout;
  ShellEventSource *event_source;
  /* The font and font features the clock's glyphs were last readied in */
  PangoFontDescription *warmed_font;
  char *warmed_features;
};

G_DEFINE_FINAL_TYPE (ShellDateMenuButton, shell_date_menu_button, SHELL_TYPE_PANEL_BUTTON)

static void
on_selected_date_changed (ShellDateMenuButton *self, GDateTime *date)
{
  freezable_bin_layout_set_frozen (self->layout, !is_today (date));
  events_section_set_date (self->events_item, date);
}

static void
on_open_state_changed (ShellDateMenuButton *self, gboolean open)
{
  g_autoptr (GDateTime) now = NULL;

  /* Opening the menu selects today */
  if (!open)
    return;

  now = g_date_time_new_now_local ();
  shell_calendar_set_date (self->calendar, now);
  date_today_button_set_date (self->date, now);
  events_section_set_date (self->events_item, now);
}

/* While the top bar shows the clock */
static void
clock_update (gpointer data, GDateTime *now)
{
  ShellDateMenuButton *self = data;
  g_autofree char *text = shell_wall_clock_format (shell_wall_clock_get_default (), now, FALSE);

  st_label_set_text (ST_LABEL (self->clock_display), text);
}

/* Readies every glyph the clock's time can show (the digits and both
 * halves of the day in the current format) in the label's font, so a tick
 * that brings a digit not shown yet draws without rasterizing and uploading
 * it mid-frame. Once per font and format: the glyph cache keeps them. */
static void
clock_warm_glyphs (ShellDateMenuButton *self)
{
  ShellWallClock *clock = shell_wall_clock_get_default ();
  GTimeZone *tz = shell_wall_clock_get_timezone (clock);
  ClutterText *text = st_label_get_clutter_text (ST_LABEL (self->clock_display));
  g_autoptr (GDateTime) am = g_date_time_new (tz, 2000, 1, 1, 1, 0, 0);
  g_autoptr (GDateTime) pm = g_date_time_new (tz, 2000, 1, 1, 13, 0, 0);
  g_autofree char *am_text = shell_wall_clock_format (clock, am, TRUE);
  g_autofree char *pm_text = shell_wall_clock_format (clock, pm, TRUE);
  g_autofree char *chars = g_strconcat ("0123456789", am_text, pm_text, NULL);

  clutter_text_ensure_glyphs (text, chars);
}

/* Glyphs depend on the font and its features (the panel's tabular digits),
 * not on the colour, which changes with the overview */
static void
on_clock_style_changed (ShellDateMenuButton *self)
{
  ClutterText *text = st_label_get_clutter_text (ST_LABEL (self->clock_display));
  PangoFontDescription *font = clutter_text_get_font_description (text);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (self->clock_display));
  g_autofree char *features = st_theme_node_get_font_features (node);

  if (!font ||
      (self->warmed_font && pango_font_description_equal (font, self->warmed_font) &&
       g_strcmp0 (features, self->warmed_features) == 0))
    return;

  g_clear_pointer (&self->warmed_font, pango_font_description_free);
  self->warmed_font = pango_font_description_copy (font);
  g_free (self->warmed_features);
  self->warmed_features = g_steal_pointer (&features);
  clock_warm_glyphs (self);
}

static void
on_clock_format_changed (ShellDateMenuButton *self)
{
  if (self->warmed_font)
    clock_warm_glyphs (self);
}

static void
on_timezone_changed (ShellDateMenuButton *self)
{
  shell_calendar_update_time_zone (self->calendar);
}

static void
session_updated (ShellDateMenuButton *self)
{
  ShellSessionMode *mode = shell_session_mode_get_default ();
  g_autoptr (ShellEventSource) source = NULL;
  gboolean show_events = FALSE, has_notifications = FALSE;

  g_object_get (mode,
                "show-calendar-events", &show_events,
                "has-notifications", &has_notifications,
                NULL);

  source = show_events ? shell_event_source_new_dbus () : shell_event_source_new_empty ();
  shell_calendar_set_event_source (self->calendar, source);
  events_section_set_event_source (self->events_item, source);
  g_set_object (&self->event_source, source);

  /* Displays launch their apps (Clocks, Weather), not Settings, but that is
   * close enough to the same restriction */
  shell_actor_set_visible (self->displays_section, shell_session_mode_get_allow_settings (mode));

  shell_actor_set_visible (CLUTTER_ACTOR (self->message_list),
                           has_notifications && !shell_session_mode_get_is_greeter (mode));
}

static void
shell_date_menu_button_constructed (GObject *object)
{
  ShellDateMenuButton *self = SHELL_DATE_MENU_BUTTON (object);
  ShellPopupMenuBase *menu;
  ClutterActor *indicator, *indicator_pad, *box, *bin, *hbox, *vbox, *displays_box;
  ClutterActor *clocks_item, *weather_item;
  ShellDateColumnLayout *column_layout;

  G_OBJECT_CLASS (shell_date_menu_button_parent_class)->constructed (object);

  self->clock_display = g_object_new (ST_TYPE_LABEL, "style-class", "clock", NULL);
  clutter_actor_set_y_align (CLUTTER_ACTOR (st_label_get_clutter_text (ST_LABEL (self->clock_display))),
                             CLUTTER_ACTOR_ALIGN_CENTER);
  no_ellipsize (self->clock_display);
  /* After the label's own handler has set its font */
  g_signal_connect_object (self->clock_display, "style-changed",
                           G_CALLBACK (on_clock_style_changed), self,
                           G_CONNECT_SWAPPED | G_CONNECT_AFTER);
  g_signal_connect_object (shell_wall_clock_get_default (), "format-changed",
                           G_CALLBACK (on_clock_format_changed), self, G_CONNECT_SWAPPED);

  indicator = CLUTTER_ACTOR (date_messages_indicator_new (self->tray));

  /* Balances the indicator, so the clock stays centered */
  indicator_pad = g_object_new (ST_TYPE_WIDGET, NULL);
  g_object_bind_property (indicator, "visible", indicator_pad, "visible", G_BINDING_SYNC_CREATE);
  clutter_actor_add_constraint (indicator_pad,
                                clutter_bind_constraint_new (indicator, CLUTTER_BIND_SIZE, 0));

  box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "clock-display-box", NULL);
  clutter_actor_add_child (box, indicator_pad);
  clutter_actor_add_child (box, self->clock_display);
  clutter_actor_add_child (box, indicator);

  st_widget_set_label_actor (ST_WIDGET (self), self->clock_display);
  clutter_actor_add_child (CLUTTER_ACTOR (self), box);
  st_widget_add_style_class_name (ST_WIDGET (self), "clock-display");

  menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (self));

  self->layout = g_object_new (DATE_TYPE_FREEZABLE_BIN_LAYOUT, NULL);
  bin = g_object_new (ST_TYPE_WIDGET, "layout-manager", self->layout, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_popup_menu_base_get_box (menu)), bin);
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_box (menu)), "datemenu-popover");
  /* Not the default vertical wrap-around keyboard navigation */
  st_widget_set_keynav_flags (ST_WIDGET (shell_popup_menu_base_get_actor (menu)), ST_KEYNAV_FLAG_NONE);

  hbox = g_object_new (ST_TYPE_BOX_LAYOUT, "name", "calendarArea", NULL);
  clutter_actor_add_child (bin, hbox);

  self->calendar = shell_calendar_new ();
  g_signal_connect_object (self->calendar, "selected-date-changed",
                           G_CALLBACK (on_selected_date_changed), self, G_CONNECT_SWAPPED);
  self->date = date_today_button_new (self->calendar);

  g_signal_connect_object (menu, "open-state-changed",
                           G_CALLBACK (on_open_state_changed), self, G_CONNECT_SWAPPED);

  /* First column: notifications */
  self->message_list = shell_calendar_message_list_new ();
  shell_calendar_message_list_set_capture_container (self->message_list,
                                                     shell_popup_menu_base_get_actor (menu));
  clutter_actor_add_child (hbox, CLUTTER_ACTOR (self->message_list));

  /* Second column: the date, the calendar and the displays */
  column_layout = g_object_new (DATE_TYPE_COLUMN_LAYOUT,
                                "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  column_layout->col_actors[0] = CLUTTER_ACTOR (self->calendar);
  column_layout->col_actors[1] = CLUTTER_ACTOR (self->date);
  vbox = g_object_new (ST_TYPE_WIDGET,
                       "style-class", "datemenu-calendar-column",
                       "layout-manager", column_layout,
                       NULL);
  g_signal_connect (vbox, "style-changed", G_CALLBACK (on_box_style_changed), column_layout);
  clutter_actor_add_child (hbox, vbox);

  clutter_actor_add_child (vbox, CLUTTER_ACTOR (self->date));
  clutter_actor_add_child (vbox, CLUTTER_ACTOR (self->calendar));

  displays_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                               "orientation", CLUTTER_ORIENTATION_VERTICAL,
                               "x-expand", TRUE,
                               "style-class", "datemenu-displays-box",
                               NULL);
  self->displays_section = g_object_new (ST_TYPE_SCROLL_VIEW,
                                         "style-class", "datemenu-displays-section vfade",
                                         "x-expand", TRUE,
                                         "overlay-scrollbars", TRUE,
                                         "vscrollbar-policy", ST_POLICY_EXTERNAL,
                                         "child", displays_box,
                                         NULL);
  clutter_actor_add_child (vbox, self->displays_section);

  self->events_item = date_events_section_new ();
  clutter_actor_add_child (displays_box, CLUTTER_ACTOR (self->events_item));
  clocks_item = CLUTTER_ACTOR (date_world_clocks_new ());
  clutter_actor_add_child (displays_box, clocks_item);
  weather_item = CLUTTER_ACTOR (date_weather_section_new ());
  clutter_actor_add_child (displays_box, weather_item);

  shell_wall_clock_follow (shell_wall_clock_get_default (), self->clock_display,
                           clock_update, self);
  g_signal_connect_object (shell_wall_clock_get_default (), "timezone-changed",
                           G_CALLBACK (on_timezone_changed), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (session_updated), self, G_CONNECT_SWAPPED);
  session_updated (self);
}

static GList *date_menu_buttons;

static void
shell_date_menu_button_dispose (GObject *object)
{
  ShellDateMenuButton *self = SHELL_DATE_MENU_BUTTON (object);

  date_menu_buttons = g_list_remove (date_menu_buttons, self);
  g_clear_object (&self->event_source);
  g_clear_object (&self->tray);
  g_clear_pointer (&self->warmed_font, pango_font_description_free);
  g_clear_pointer (&self->warmed_features, g_free);

  G_OBJECT_CLASS (shell_date_menu_button_parent_class)->dispose (object);
}

enum
{
  BUTTON_PROP_0,
  BUTTON_PROP_MESSAGE_TRAY,
};

static void
shell_date_menu_button_set_property (GObject      *object,
                                     guint         prop_id,
                                     const GValue *value,
                                     GParamSpec   *pspec)
{
  ShellDateMenuButton *self = SHELL_DATE_MENU_BUTTON (object);

  switch (prop_id)
    {
    case BUTTON_PROP_MESSAGE_TRAY:
      self->tray = g_value_dup_object (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_date_menu_button_class_init (ShellDateMenuButtonClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_date_menu_button_constructed;
  object_class->dispose = shell_date_menu_button_dispose;
  object_class->set_property = shell_date_menu_button_set_property;

  g_object_class_install_property (object_class, BUTTON_PROP_MESSAGE_TRAY,
    g_param_spec_object ("message-tray", NULL, NULL, SHELL_TYPE_MESSAGE_TRAY,
                         G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS));
}

static void
shell_date_menu_button_init (ShellDateMenuButton *self)
{
  date_menu_buttons = g_list_prepend (date_menu_buttons, self);
}

/**
 * shell_date_menu_button_close_all:
 *
 * Closes the calendar of every date menu the session mode shows.
 */
void
shell_date_menu_button_close_all (void)
{
  for (GList *l = date_menu_buttons; l; l = l->next)
    {
      ClutterActor *button = l->data;
      ShellPopupMenuBase *menu;

      /* Not in the current session mode */
      if (!clutter_actor_is_mapped (button) || !clutter_actor_get_reactive (button))
        continue;

      menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (button));
      if (menu)
        shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
    }
}

/**
 * shell_date_menu_button_new:
 * @message_tray: the banner tray, for the count of unseen notifications
 *
 * Returns: (transfer floating): the clock of the top bar and its menu
 */
ShellDateMenuButton *
shell_date_menu_button_new (ShellMessageTray *message_tray)
{
  return g_object_new (SHELL_TYPE_DATE_MENU_BUTTON,
                       "menu-alignment", 0.5f,
                       "message-tray", message_tray,
                       NULL);
}
