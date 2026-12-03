/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The calendar of the date menu: a month grid, with the days that have
 * events marked, fed by the calendar server.
 */
#include "config.h"

#include <glib/gi18n-lib.h>
#include <gsettings-desktop-schemas/gdesktop-enums.h>

#include "shell-calendar-private.h"

#include "shell-util.h"
#include <clutter/clutter-pango.h>

/* Context and string in one, for shell_util_translate_time_string() */
#undef NC_
#define NC_(context, string) context "\004" string

#define CALENDAR_SERVER_NAME "io.github.bagel55.Nitronic.Shell.CalendarServer"
#define CALENDAR_SERVER_PATH "/io/github/bagel55/Nitronic/Shell/CalendarServer"

#define SHOW_WEEKDATE_KEY "show-weekdate"
#define WEEK_START_DAY_KEY "week-start-day"

/* Day of the week, 0 (Sunday) to 6 (Saturday) */
static int
day_of_week (GDateTime *date)
{
  return g_date_time_get_day_of_week (date) % 7;
}

gboolean
shell_calendar_same_day (GDateTime *a, GDateTime *b)
{
  return g_date_time_get_year (a) == g_date_time_get_year (b) &&
         g_date_time_get_day_of_year (a) == g_date_time_get_day_of_year (b);
}

static gboolean
same_month (GDateTime *a, GDateTime *b)
{
  return g_date_time_get_year (a) == g_date_time_get_year (b) &&
         g_date_time_get_month (a) == g_date_time_get_month (b);
}

/**
 * shell_calendar_day_start: (skip)
 *
 * Returns: local midnight at the start of @date's day
 */
GDateTime *
shell_calendar_day_start (GDateTime *date)
{
  g_autoptr (GDateTime) local = g_date_time_to_local (date);

  return g_date_time_new_local (g_date_time_get_year (local),
                                g_date_time_get_month (local),
                                g_date_time_get_day_of_month (local),
                                0, 0, 0);
}

static gboolean
is_work_day (GDateTime *date)
{
  /* Translators: Enter 0-6 (Sunday-Saturday) for non-work days. Examples: "0" (Sunday) "6" (Saturday) "06" (Sunday and Saturday). */
  const char *days = C_("calendar-no-work", "06");
  char day = '0' + day_of_week (date);

  return strchr (days, day) == NULL;
}

static const char *
get_day_abbreviation (int day)
{
  static const char *abbreviations[] = {
    /* Translators: Calendar grid abbreviation for Sunday.
     *
     * NOTE: These grid abbreviations are always shown together
     * and in order, e.g. "S M T W T F S".
     */
    NC_ ("grid sunday", "S"),
    /* Translators: Calendar grid abbreviation for Monday */
    NC_ ("grid monday", "M"),
    /* Translators: Calendar grid abbreviation for Tuesday */
    NC_ ("grid tuesday", "T"),
    /* Translators: Calendar grid abbreviation for Wednesday */
    NC_ ("grid wednesday", "W"),
    /* Translators: Calendar grid abbreviation for Thursday */
    NC_ ("grid thursday", "T"),
    /* Translators: Calendar grid abbreviation for Friday */
    NC_ ("grid friday", "F"),
    /* Translators: Calendar grid abbreviation for Saturday */
    NC_ ("grid saturday", "S"),
  };

  return shell_util_translate_time_string (abbreviations[day]);
}

/* ShellEventSource */

struct _ShellEventSource
{
  GObject parent_instance;

  gboolean empty;
  GDBusProxy *proxy;
  GCancellable *cancellable;
  gboolean initialized;
  GHashTable *events; /* id → ShellCalendarEvent */

  gint64 last_begin, last_end;
  gint64 cur_begin, cur_end;
};

G_DEFINE_FINAL_TYPE (ShellEventSource, shell_event_source, G_TYPE_OBJECT)

enum
{
  SOURCE_PROP_0,
  SOURCE_PROP_HAS_CALENDARS,
  SOURCE_N_PROPS
};

static GParamSpec *source_props[SOURCE_N_PROPS];

enum
{
  SOURCE_CHANGED,
  SOURCE_N_SIGNALS
};

static guint source_signals[SOURCE_N_SIGNALS];

static void
calendar_event_free (ShellCalendarEvent *event)
{
  g_free (event->id);
  g_free (event->summary);
  g_free (event);
}

static void
emit_changed (ShellEventSource *self)
{
  g_signal_emit (self, source_signals[SOURCE_CHANGED], 0);
}

static void
reset_cache (ShellEventSource *self)
{
  g_hash_table_remove_all (self->events);
  self->last_begin = self->last_end = G_MININT64;
}

static gboolean
remove_matching (ShellEventSource *self, const char *uid_prefix)
{
  GHashTableIter iter;
  const char *id;
  gboolean changed = FALSE;

  g_hash_table_iter_init (&iter, self->events);
  while (g_hash_table_iter_next (&iter, (gpointer *) &id, NULL))
    {
      if (g_str_has_prefix (id, uid_prefix))
        {
          g_hash_table_iter_remove (&iter);
          changed = TRUE;
        }
    }
  return changed;
}

static void
on_set_time_range_done (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);

  if (!ret && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("Failed to set the calendar time range: %s", error->message);
}

static void
load_events (ShellEventSource *self, gboolean force_reload)
{
  /* Wait until the server is there */
  if (!self->initialized)
    return;

  if (self->cur_begin == G_MININT64 || self->cur_end == G_MININT64)
    return;

  if (force_reload)
    {
      g_hash_table_remove_all (self->events);
      emit_changed (self);
    }

  g_dbus_proxy_call (self->proxy, "SetTimeRange",
                     g_variant_new ("(xxb)", self->cur_begin, self->cur_end, force_reload),
                     G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable,
                     on_set_time_range_done, NULL);
}

static void
on_name_appeared (ShellEventSource *self)
{
  self->initialized = TRUE;
  reset_cache (self);
  load_events (self, TRUE);
}

static void
on_events_added (ShellEventSource *self, GVariant *parameters)
{
  g_autoptr (GHashTable) handled = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr (GVariantIter) iter = NULL;
  const char *id, *summary;
  gint64 start, end;
  gboolean changed = FALSE;

  g_variant_get (parameters, "(a(ssxxa{sv}))", &iter);
  while (g_variant_iter_loop (iter, "(&s&sxx@a{sv})", &id, &summary, &start, &end, NULL))
    {
      ShellCalendarEvent *event;

      /* An occurrence of a recurring event replaces the parent's others */
      if (!g_str_has_suffix (id, "\n"))
        {
          const char *nl = strrchr (id, '\n');
          g_autofree char *parent = g_strndup (id, nl ? nl - id + 1 : 0);

          if (!g_hash_table_contains (handled, parent))
            {
              remove_matching (self, parent);
              g_hash_table_add (handled, g_steal_pointer (&parent));
            }
        }

      event = g_new0 (ShellCalendarEvent, 1);
      event->id = g_strdup (id);
      event->summary = g_strdup (summary);
      event->start = start;
      event->end = end;
      g_hash_table_replace (self->events, event->id, event);
      changed = TRUE;
    }

  if (changed)
    emit_changed (self);
}

static void
on_proxy_signal (GDBusProxy *proxy,
                 const char *sender,
                 const char *signal_name,
                 GVariant   *parameters,
                 gpointer    data)
{
  ShellEventSource *self = data;

  if (g_str_equal (signal_name, "EventsAddedOrUpdated") &&
      g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(a(ssxxa{sv}))")))
    {
      on_events_added (self, parameters);
    }
  else if (g_str_equal (signal_name, "EventsRemoved") &&
           g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(as)")))
    {
      g_autoptr (GVariantIter) iter = NULL;
      const char *id;
      gboolean changed = FALSE;

      g_variant_get (parameters, "(as)", &iter);
      while (g_variant_iter_loop (iter, "&s", &id))
        changed = remove_matching (self, id) || changed;
      if (changed)
        emit_changed (self);
    }
  else if (g_str_equal (signal_name, "ClientDisappeared") &&
           g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(s)")))
    {
      const char *uid;
      g_autofree char *prefix = NULL;

      g_variant_get (parameters, "(&s)", &uid);
      prefix = g_strconcat (uid, "\n", NULL);
      if (remove_matching (self, prefix))
        emit_changed (self);
    }
}

static void
on_name_owner_changed (ShellEventSource *self)
{
  g_autofree char *owner = g_dbus_proxy_get_name_owner (self->proxy);

  if (owner)
    {
      on_name_appeared (self);
    }
  else
    {
      reset_cache (self);
      emit_changed (self);
    }
}

static void
on_properties_changed (ShellEventSource *self)
{
  g_object_notify_by_pspec (G_OBJECT (self), source_props[SOURCE_PROP_HAS_CALENDARS]);
}

static void
on_proxy_ready (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  ShellEventSource *self;
  gboolean loaded;

  loaded = g_async_initable_init_finish (G_ASYNC_INITABLE (source), res, &error);
  if (!loaded)
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
      /* A timeout most likely means the server comes up later; its name
       * appearing then finishes loading. */
      if (!g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_TIMED_OUT) &&
          !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
        {
          g_message ("Error loading calendars: %s", error->message);
          return;
        }
    }

  self = data;
  g_signal_connect (self->proxy, "g-signal", G_CALLBACK (on_proxy_signal), self);
  g_signal_connect_swapped (self->proxy, "notify::g-name-owner",
                            G_CALLBACK (on_name_owner_changed), self);
  g_signal_connect_swapped (self->proxy, "g-properties-changed",
                            G_CALLBACK (on_properties_changed), self);

  self->initialized = loaded;
  if (loaded)
    {
      on_properties_changed (self);
      on_name_appeared (self);
    }
}

static GDBusInterfaceInfo *
calendar_server_info (void)
{
  static GDBusNodeInfo *node;

  if (!node)
    {
      g_autoptr (GBytes) bytes =
        g_resources_lookup_data ("/org/gnome/shell/dbus-interfaces/" CALENDAR_SERVER_NAME ".xml",
                                 G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);

      if (bytes)
        node = g_dbus_node_info_new_for_xml (g_bytes_get_data (bytes, NULL), NULL);
    }
  return node ? g_dbus_node_info_lookup_interface (node, CALENDAR_SERVER_NAME) : NULL;
}

static void
shell_event_source_dispose (GObject *object)
{
  ShellEventSource *self = SHELL_EVENT_SOURCE (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->proxy)
    g_signal_handlers_disconnect_by_data (self->proxy, self);
  g_clear_object (&self->proxy);

  G_OBJECT_CLASS (shell_event_source_parent_class)->dispose (object);
}

static void
shell_event_source_finalize (GObject *object)
{
  ShellEventSource *self = SHELL_EVENT_SOURCE (object);

  g_hash_table_unref (self->events);

  G_OBJECT_CLASS (shell_event_source_parent_class)->finalize (object);
}

static void
shell_event_source_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  switch (prop_id)
    {
    case SOURCE_PROP_HAS_CALENDARS:
      g_value_set_boolean (value, shell_event_source_get_has_calendars (SHELL_EVENT_SOURCE (object)));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_event_source_class_init (ShellEventSourceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_event_source_dispose;
  object_class->finalize = shell_event_source_finalize;
  object_class->get_property = shell_event_source_get_property;

  source_props[SOURCE_PROP_HAS_CALENDARS] =
    g_param_spec_boolean ("has-calendars", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, SOURCE_N_PROPS, source_props);

  source_signals[SOURCE_CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_event_source_init (ShellEventSource *self)
{
  self->events = g_hash_table_new_full (g_str_hash, g_str_equal, NULL,
                                        (GDestroyNotify) calendar_event_free);
  self->cancellable = g_cancellable_new ();
  self->last_begin = self->last_end = G_MININT64;
  self->cur_begin = self->cur_end = G_MININT64;
}

/**
 * shell_event_source_new_empty: (skip)
 *
 * Returns: an event source without events, for sessions that don't show them
 */
ShellEventSource *
shell_event_source_new_empty (void)
{
  ShellEventSource *self = g_object_new (SHELL_TYPE_EVENT_SOURCE, NULL);

  self->empty = TRUE;
  return self;
}

/**
 * shell_event_source_new_dbus: (skip)
 *
 * Returns: an event source reading the calendar server
 */
ShellEventSource *
shell_event_source_new_dbus (void)
{
  ShellEventSource *self = g_object_new (SHELL_TYPE_EVENT_SOURCE, NULL);
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);

  if (!bus)
    {
      g_warning ("Error loading calendars: %s", error->message);
      return self;
    }

  self->proxy = g_object_new (G_TYPE_DBUS_PROXY,
                              "g-connection", bus,
                              "g-interface-name", CALENDAR_SERVER_NAME,
                              "g-interface-info", calendar_server_info (),
                              "g-name", CALENDAR_SERVER_NAME,
                              "g-object-path", CALENDAR_SERVER_PATH,
                              NULL);
  g_async_initable_init_async (G_ASYNC_INITABLE (self->proxy), G_PRIORITY_DEFAULT,
                               self->cancellable, on_proxy_ready, self);
  return self;
}

gboolean
shell_event_source_get_is_empty (ShellEventSource *self)
{
  return self->empty;
}

gboolean
shell_event_source_get_has_calendars (ShellEventSource *self)
{
  g_autoptr (GVariant) value = NULL;

  if (self->empty || !self->initialized || !self->proxy)
    return FALSE;

  value = g_dbus_proxy_get_cached_property (self->proxy, "HasCalendars");
  return value && g_variant_is_of_type (value, G_VARIANT_TYPE_BOOLEAN) &&
         g_variant_get_boolean (value);
}

void
shell_event_source_request_range (ShellEventSource *self,
                                  gint64            begin,
                                  gint64            end)
{
  if (self->empty)
    return;
  if (begin == self->last_begin && end == self->last_end)
    return;

  self->last_begin = self->cur_begin = begin;
  self->last_end = self->cur_end = end;
  load_events (self, TRUE);
}

/* Also counts zero-length events at the start of the interval */
static gboolean
event_overlaps (ShellCalendarEvent *event, gint64 begin, gint64 end)
{
  if (event->start >= begin && event->end < end)
    return TRUE;
  if (event->end <= begin)
    return FALSE;
  if (end <= event->start)
    return FALSE;
  return TRUE;
}

typedef struct
{
  gint64 begin;
  gint64 end;
} SortRange;

static gint64
sort_key (ShellCalendarEvent *event, SortRange *range)
{
  /* Events ending on the day sort by their end */
  return event->start < range->begin && event->end <= range->end ? event->end : event->start;
}

static gint
compare_events (gconstpointer a, gconstpointer b, gpointer data)
{
  ShellCalendarEvent *ea = *(ShellCalendarEvent **) a;
  ShellCalendarEvent *eb = *(ShellCalendarEvent **) b;
  gint64 ka = sort_key (ea, data);
  gint64 kb = sort_key (eb, data);
  int cmp;

  if (ka != kb)
    return ka < kb ? -1 : 1;

  /* Events kept in a hash table come out in no fixed order: break ties so
   * two events at the same time keep their places between openings */
  cmp = g_strcmp0 (ea->summary, eb->summary);
  return cmp ? cmp : g_strcmp0 (ea->id, eb->id);
}

/**
 * shell_event_source_get_events: (skip)
 *
 * Returns: (transfer container): the events overlapping [@begin, @end), sorted
 */
GPtrArray *
shell_event_source_get_events (ShellEventSource *self,
                               gint64            begin,
                               gint64            end)
{
  GPtrArray *result = g_ptr_array_new ();
  GHashTableIter iter;
  gpointer event;
  SortRange range = { begin, end };

  g_hash_table_iter_init (&iter, self->events);
  while (g_hash_table_iter_next (&iter, NULL, &event))
    if (event_overlaps (event, begin, end))
      g_ptr_array_add (result, event);

  g_ptr_array_sort_with_data (result, compare_events, &range);
  return result;
}

gboolean
shell_event_source_has_events (ShellEventSource *self,
                               GDateTime        *day)
{
  g_autoptr (GDateTime) start = shell_calendar_day_start (day);
  g_autoptr (GDateTime) next = g_date_time_add_days (start, 1);
  g_autoptr (GDateTime) end = shell_calendar_day_start (next);
  gint64 begin = g_date_time_to_unix (start), until = g_date_time_to_unix (end);
  GHashTableIter iter;
  gpointer event;

  g_hash_table_iter_init (&iter, self->events);
  while (g_hash_table_iter_next (&iter, NULL, &event))
    if (event_overlaps (event, begin, until))
      return TRUE;
  return FALSE;
}

/* ShellCalendar */

struct _ShellCalendar
{
  StWidget parent_instance;

  GSettings *settings;
  int week_start;
  gboolean use_weekdate;

  GDateTime *selected_date;
  gboolean should_date_grab_focus;
  ShellEventSource *event_source;

  ClutterActor *back_button;
  ClutterActor *month_label;
  ClutterActor *forward_button;
  int first_day_index;

  GDateTime *calendar_begin;
  GDateTime *marked_as_today;
  GPtrArray *buttons;
};

G_DEFINE_FINAL_TYPE (ShellCalendar, shell_calendar, ST_TYPE_WIDGET)

enum
{
  SELECTED_DATE_CHANGED,
  CALENDAR_N_SIGNALS
};

static guint calendar_signals[CALENDAR_N_SIGNALS];

static void rebuild_calendar (ShellCalendar *self);
static void update (ShellCalendar *self);

static char *
format_date (GDateTime *date, const char *format)
{
  g_autoptr (GDateTime) local = g_date_time_to_local (date);
  char *text = g_date_time_format (local, format);

  return text ? text : g_strdup ("");
}

static int
get_week_start_day (ShellCalendar *self)
{
  int day = g_settings_get_enum (self->settings, WEEK_START_DAY_KEY);

  if (day == G_DESKTOP_WEEKDAY_DEFAULT)
    return shell_util_get_week_start ();
  return day % 7;
}

static gboolean
is_rtl (ClutterActor *actor)
{
  return clutter_actor_get_text_direction (actor) == CLUTTER_TEXT_DIRECTION_RTL;
}

static void
attach (ShellCalendar *self, ClutterActor *child, int col, int row, int width)
{
  ClutterGridLayout *layout =
    CLUTTER_GRID_LAYOUT (clutter_actor_get_layout_manager (CLUTTER_ACTOR (self)));

  clutter_grid_layout_attach (layout, child, col, row, width, 1);
}

static GDateTime *
shift_month (GDateTime *date, int delta)
{
  int year = g_date_time_get_year (date);
  int month = g_date_time_get_month (date) + delta;
  int day;

  if (month < 1)
    {
      month += 12;
      year--;
    }
  else if (month > 12)
    {
      month -= 12;
      year++;
    }

  /* The same day, or the month's last day when it's shorter */
  day = MIN (g_date_time_get_day_of_month (date), g_date_get_days_in_month (month, year));
  return g_date_time_new_local (year, month, day,
                                g_date_time_get_hour (date),
                                g_date_time_get_minute (date),
                                g_date_time_get_seconds (date));
}

static void
on_prev_month (ShellCalendar *self)
{
  g_autoptr (GDateTime) date = shift_month (self->selected_date, -1);

  clutter_actor_grab_key_focus (self->back_button);
  shell_calendar_set_date (self, date);
}

static void
on_next_month (ShellCalendar *self)
{
  g_autoptr (GDateTime) date = shift_month (self->selected_date, 1);

  clutter_actor_grab_key_focus (self->forward_button);
  shell_calendar_set_date (self, date);
}

static void
on_scroll (ClutterScrollController *controller,
           ClutterSprite           *sprite,
           ClutterScrollSource      source,
           double                   dx,
           double                   dy,
           ShellCalendar           *self)
{
  if (dx < 0 || dy < 0)
    on_prev_month (self);
  else
    on_next_month (self);
}

static void
build_header (ShellCalendar *self)
{
  ClutterActor *top_box;
  int offset_cols = self->use_weekdate ? 1 : 0;
  g_autoptr (GDateTime) iter = NULL;

  clutter_actor_destroy_all_children (CLUTTER_ACTOR (self));
  g_ptr_array_set_size (self->buttons, 0);

  /* Top line of the calendar: '<| September 2009 |>' */
  top_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "calendar-month-header", NULL);
  attach (self, top_box, 0, 0, offset_cols + 7);

  self->back_button = g_object_new (ST_TYPE_BUTTON,
                                    "style-class", "calendar-change-month-back pager-button",
                                    "icon-name", "pan-start-symbolic",
                                    "accessible-name", _("Previous month"),
                                    "can-focus", TRUE,
                                    NULL);
  clutter_actor_add_child (top_box, self->back_button);
  g_signal_connect_swapped (self->back_button, "clicked", G_CALLBACK (on_prev_month), self);

  self->month_label = g_object_new (ST_TYPE_LABEL,
                                    "style-class", "calendar-month-label",
                                    "can-focus", TRUE,
                                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    "x-expand", TRUE,
                                    "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    NULL);
  clutter_actor_add_child (top_box, self->month_label);

  self->forward_button = g_object_new (ST_TYPE_BUTTON,
                                       "style-class", "calendar-change-month-forward pager-button",
                                       "icon-name", "pan-end-symbolic",
                                       "accessible-name", _("Next month"),
                                       "can-focus", TRUE,
                                       NULL);
  clutter_actor_add_child (top_box, self->forward_button);
  g_signal_connect_swapped (self->forward_button, "clicked", G_CALLBACK (on_next_month), self);

  /* The weekday labels: the next seven days from now, in their columns. A
   * single letter each (e.g. "S M T W T F S"), not "%a". */
  iter = g_date_time_new_local (g_date_time_get_year (self->selected_date),
                                g_date_time_get_month (self->selected_date),
                                g_date_time_get_day_of_month (self->selected_date),
                                12, 0, 0);
  for (int i = 0; i < 7; i++)
    {
      int dow = day_of_week (iter);
      g_autofree char *name = format_date (iter, "%A");
      ClutterActor *label = g_object_new (ST_TYPE_LABEL,
                                          "style-class", "calendar-day-heading",
                                          "text", get_day_abbreviation (dow),
                                          "can-focus", TRUE,
                                          "accessible-name", name,
                                          NULL);
      int col;
      GDateTime *next;

      if (is_rtl (CLUTTER_ACTOR (self)))
        col = 6 - (7 + dow - self->week_start) % 7;
      else
        col = offset_cols + (7 + dow - self->week_start) % 7;
      attach (self, label, col, 1, 1);

      next = g_date_time_add_days (iter, 1);
      g_date_time_unref (iter);
      iter = next;
    }

  /* The days come after this */
  self->first_day_index = clutter_actor_get_n_children (CLUTTER_ACTOR (self));
}

static void
on_day_clicked (ClutterActor *button, int clicked_button, ShellCalendar *self)
{
  GDateTime *date = g_object_get_data (G_OBJECT (button), "date");

  self->should_date_grab_focus = TRUE;
  shell_calendar_set_date (self, date);
  self->should_date_grab_focus = FALSE;
}

static void
rebuild_calendar (ShellCalendar *self)
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  g_autoptr (GDateTime) first = NULL;
  g_autoptr (GDateTime) begin = NULL;
  g_autoptr (GDateTime) iter = NULL;
  ClutterActor *child;
  int days_to_week_start, week_padding, row = 2;
  int offset_cols = self->use_weekdate ? 1 : 0;

  /* Everything but the header and the weekday labels goes */
  child = clutter_actor_get_child_at_index (CLUTTER_ACTOR (self), self->first_day_index);
  while (child)
    {
      ClutterActor *next = clutter_actor_get_next_sibling (child);

      clutter_actor_destroy (child);
      child = next;
    }
  g_ptr_array_set_size (self->buttons, 0);

  /* Always six weeks, so the menu keeps its height:
   * - a month of six weeks gets no padding (e.g. Dec 2012)
   * - a month of five weeks starting on the week start gets a week before
   *   (e.g. Apr 2012), one starting on any other day a week after (Nov 2012)
   * - a month of four weeks gets a week before and after (Feb 2010)
   * The months needing padding before always start on the week start, and
   * the rest is filled up to six weeks at the end. */
  first = g_date_time_new_local (g_date_time_get_year (self->selected_date),
                                 g_date_time_get_month (self->selected_date), 1, 0, 0, 0);

  g_clear_pointer (&self->calendar_begin, g_date_time_unref);
  self->calendar_begin = g_date_time_ref (first);
  g_clear_pointer (&self->marked_as_today, g_date_time_unref);
  self->marked_as_today = g_date_time_ref (now);

  days_to_week_start = (7 + day_of_week (first) - self->week_start) % 7;
  week_padding = days_to_week_start == 0 ? 7 : 0;
  begin = g_date_time_add_days (first, -(week_padding + days_to_week_start));

  iter = g_date_time_ref (begin);
  /* Six weeks, plus the header and the weekday row */
  while (row < 8)
    {
      g_autofree char *label = format_date (iter, C_("date day number format", "%d"));
      ClutterActor *button = g_object_new (ST_TYPE_BUTTON,
                                           "label", label,
                                           "can-focus", TRUE,
                                           NULL);
      gboolean rtl = is_rtl (button);
      int dow = day_of_week (iter);
      g_autoptr (GString) style = g_string_new ("calendar-day");
      gboolean left_most;
      GDateTime *next;
      int col;

      if (shell_event_source_get_is_empty (self->event_source))
        clutter_actor_set_reactive (button, FALSE);

      g_object_set_data_full (G_OBJECT (button), "date", g_date_time_ref (iter),
                              (GDestroyNotify) g_date_time_unref);
      g_signal_connect (button, "clicked", G_CALLBACK (on_day_clicked), self);

      g_string_append (style, is_work_day (iter) ? " calendar-weekday" : " calendar-weekend");

      /* Instead of border-collapse, see the stylesheet */
      if (row == 2)
        g_string_prepend (style, "calendar-day-top ");

      left_most = rtl ? dow == (self->week_start + 6) % 7 : dow == self->week_start;
      if (left_most)
        g_string_prepend (style, "calendar-day-left ");

      if (shell_calendar_same_day (now, iter))
        g_string_append (style, " calendar-today");
      else if (g_date_time_get_month (iter) != g_date_time_get_month (self->selected_date))
        g_string_append (style, " calendar-other-month");

      if (shell_event_source_has_events (self->event_source, iter))
        g_string_append (style, " calendar-day-with-events");

      st_widget_set_style_class_name (ST_WIDGET (button), style->str);

      if (rtl)
        col = 6 - (7 + dow - self->week_start) % 7;
      else
        col = offset_cols + (7 + dow - self->week_start) % 7;
      attach (self, button, col, row, 1);
      g_ptr_array_add (self->buttons, button);

      if (self->use_weekdate && dow == 4)
        {
          g_autofree char *week = format_date (iter, "%V");
          g_autofree char *week_name =
            format_date (iter, shell_util_translate_time_string (N_("Week %V")));
          ClutterActor *week_label = g_object_new (ST_TYPE_LABEL,
                                                   "text", week,
                                                   "style-class", "calendar-week-number",
                                                   "can-focus", TRUE,
                                                   "accessible-name", week_name,
                                                   NULL);

          clutter_actor_set_y_align (CLUTTER_ACTOR (st_label_get_clutter_text (ST_LABEL (week_label))),
                                     CLUTTER_ACTOR_ALIGN_CENTER);
          attach (self, week_label, rtl ? 7 : 0, row, 1);
        }

      next = g_date_time_add_days (iter, 1);
      g_date_time_unref (iter);
      iter = next;

      if (day_of_week (iter) == self->week_start)
        row++;
    }

  /* Only events in this range are of interest */
  shell_event_source_request_range (self->event_source,
                                    g_date_time_to_unix (begin), g_date_time_to_unix (iter));
}

static void
update (ShellCalendar *self)
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  g_autofree char *month = NULL;

  /* Translators: The header displaying just the month name standalone, when
   * this is a month of the current year. "%OB" is the new format specifier
   * introduced in glibc 2.27, in most cases you should not change it. */
  const char *without_year = _("%OB");
  /* Translators: The header displaying the month name and the year number,
   * when this is a month of a different year. You can reorder the format
   * specifiers or add other modifications according to the requirements of
   * your language. "%OB" is the new format specifier introduced in glibc
   * 2.27, in most cases you should not use the old "%B" here unless you
   * absolutely know what you are doing. */
  const char *with_year = _("%OB %Y");

  if (g_date_time_get_year (self->selected_date) == g_date_time_get_year (now))
    month = format_date (self->selected_date, without_year);
  else
    month = format_date (self->selected_date, with_year);
  st_label_set_text (ST_LABEL (self->month_label), month);

  if (!self->calendar_begin || !same_month (self->selected_date, self->calendar_begin) ||
      !shell_calendar_same_day (now, self->marked_as_today))
    rebuild_calendar (self);

  for (guint i = 0; i < self->buttons->len; i++)
    {
      StWidget *button = g_ptr_array_index (self->buttons, i);
      GDateTime *date = g_object_get_data (G_OBJECT (button), "date");

      if (shell_calendar_same_day (date, self->selected_date))
        {
          st_widget_add_style_pseudo_class (button, "selected");
          if (self->should_date_grab_focus)
            clutter_actor_grab_key_focus (CLUTTER_ACTOR (button));
        }
      else
        {
          st_widget_remove_style_pseudo_class (button, "selected");
        }
    }
}

static void
on_settings_changed (ShellCalendar *self)
{
  self->week_start = get_week_start_day (self);
  self->use_weekdate = g_settings_get_boolean (self->settings, SHOW_WEEKDATE_KEY);
  build_header (self);
  if (self->event_source)
    {
      rebuild_calendar (self);
      update (self);
    }
}

static void
on_events_changed (ShellCalendar *self)
{
  rebuild_calendar (self);
  update (self);
}

static void
shell_calendar_dispose (GObject *object)
{
  ShellCalendar *self = SHELL_CALENDAR (object);

  if (self->event_source)
    g_signal_handlers_disconnect_by_data (self->event_source, self);
  g_clear_object (&self->event_source);
  g_clear_object (&self->settings);
  g_clear_pointer (&self->buttons, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_calendar_parent_class)->dispose (object);
}

static void
shell_calendar_finalize (GObject *object)
{
  ShellCalendar *self = SHELL_CALENDAR (object);

  g_clear_pointer (&self->selected_date, g_date_time_unref);
  g_clear_pointer (&self->calendar_begin, g_date_time_unref);
  g_clear_pointer (&self->marked_as_today, g_date_time_unref);

  G_OBJECT_CLASS (shell_calendar_parent_class)->finalize (object);
}

static void
shell_calendar_class_init (ShellCalendarClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_calendar_dispose;
  object_class->finalize = shell_calendar_finalize;

  calendar_signals[SELECTED_DATE_CHANGED] =
    g_signal_new ("selected-date-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_DATE_TIME);
}

static void
shell_calendar_init (ShellCalendar *self)
{
  ClutterAction *scroll;

  self->buttons = g_ptr_array_new ();
  self->selected_date = g_date_time_new_now_local ();

  self->settings = g_settings_new ("org.gnome.desktop.calendar");
  g_signal_connect_object (self->settings, "changed::" WEEK_START_DAY_KEY,
                           G_CALLBACK (on_settings_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->settings, "changed::" SHOW_WEEKDATE_KEY,
                           G_CALLBACK (on_settings_changed), self, G_CONNECT_SWAPPED);
  self->week_start = get_week_start_day (self);
  self->use_weekdate = g_settings_get_boolean (self->settings, SHOW_WEEKDATE_KEY);

  scroll = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_DISCRETE |
                                          CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_HORIZONTAL |
                                          CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_VERTICAL);
  g_signal_connect (scroll, "scroll", G_CALLBACK (on_scroll), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), scroll);
}

/**
 * shell_calendar_new: (skip)
 */
ShellCalendar *
shell_calendar_new (void)
{
  ShellCalendar *self = g_object_new (SHELL_TYPE_CALENDAR,
                                      "style-class", "calendar",
                                      "layout-manager", clutter_grid_layout_new (),
                                      "reactive", TRUE,
                                      NULL);

  build_header (self);
  return self;
}

void
shell_calendar_set_event_source (ShellCalendar    *self,
                                 ShellEventSource *source)
{
  if (self->event_source)
    g_signal_handlers_disconnect_by_data (self->event_source, self);
  g_set_object (&self->event_source, source);
  g_signal_connect_object (source, "changed", G_CALLBACK (on_events_changed), self,
                           G_CONNECT_SWAPPED);
  rebuild_calendar (self);
  update (self);
}

/* Shows the month of @date, with @date selected */
void
shell_calendar_set_date (ShellCalendar *self,
                         GDateTime     *date)
{
  if (shell_calendar_same_day (date, self->selected_date))
    return;

  g_clear_pointer (&self->selected_date, g_date_time_unref);
  self->selected_date = g_date_time_to_local (date);
  g_signal_emit (self, calendar_signals[SELECTED_DATE_CHANGED], 0, self->selected_date);

  if (self->event_source)
    update (self);
}

GDateTime *
shell_calendar_get_date (ShellCalendar *self)
{
  return self->selected_date;
}

void
shell_calendar_update_time_zone (ShellCalendar *self)
{
  /* The date may have changed */
  if (!self->event_source)
    return;
  rebuild_calendar (self);
  update (self);
}
