/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

G_BEGIN_DECLS

typedef struct
{
  char *id;
  char *summary;
  gint64 start; /* unix time */
  gint64 end;
} ShellCalendarEvent;

#define SHELL_TYPE_EVENT_SOURCE (shell_event_source_get_type ())
G_DECLARE_FINAL_TYPE (ShellEventSource, shell_event_source, SHELL, EVENT_SOURCE, GObject)

ShellEventSource *shell_event_source_new_dbus        (void);
ShellEventSource *shell_event_source_new_empty       (void);
gboolean          shell_event_source_get_is_empty      (ShellEventSource *self);
gboolean          shell_event_source_get_has_calendars (ShellEventSource *self);
void              shell_event_source_request_range     (ShellEventSource *self,
                                                        gint64            begin,
                                                        gint64            end);
GPtrArray        *shell_event_source_get_events        (ShellEventSource *self,
                                                        gint64            begin,
                                                        gint64            end);
gboolean          shell_event_source_has_events        (ShellEventSource *self,
                                                        GDateTime        *day);

#define SHELL_TYPE_CALENDAR (shell_calendar_get_type ())
G_DECLARE_FINAL_TYPE (ShellCalendar, shell_calendar, SHELL, CALENDAR, StWidget)

ShellCalendar *shell_calendar_new              (void);
void           shell_calendar_set_event_source (ShellCalendar    *self,
                                                ShellEventSource *source);
void           shell_calendar_set_date         (ShellCalendar    *self,
                                                GDateTime        *date);
GDateTime     *shell_calendar_get_date         (ShellCalendar    *self);
void           shell_calendar_update_time_zone (ShellCalendar    *self);

/* Date helpers shared with the date menu */
GDateTime *shell_calendar_day_start (GDateTime *date);
gboolean   shell_calendar_same_day  (GDateTime *a,
                                     GDateTime *b);

G_END_DECLS
