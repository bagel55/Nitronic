/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellWallClock: the shell's one clock. It holds the local time zone,
 * watched once for the whole shell (a monitor on /etc/localtime), and ticks
 * the clocks on screen: one timerfd on the wall clock, armed for the next
 * displayed minute (or second, with clock-show-seconds) only while a
 * following actor is mapped and the screen isn't blanked, and cancelled on a
 * jump of the wall clock (a time set, a resume from suspend) so the shown
 * time is never stale. GNOME gave each consumer a GnomeWallClock instead,
 * each re-arming a minute timer forever whether its label was seen or not,
 * with its own settings and file monitor.
 */

#include "config.h"

#include <errno.h>
#include <locale.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <gdesktop-enums.h>
#include <sys/timerfd.h>
#define GNOME_DESKTOP_USE_UNSTABLE_API
#include <libgnome-desktop/gnome-wall-clock.h>

#include "shell-schemas.h"
#include "shell-wall-clock.h"

#define GNOME_DESKTOP_DOMAIN "gnome-desktop-3.0"

typedef struct
{
  ShellWallClock *clock;
  ClutterActor *actor;
  ShellWallClockFunc func;
  gpointer data;
  gboolean mapped;
} Follower;

struct _ShellWallClock
{
  GObject parent_instance;

  GTimeZone *timezone;
  GFileMonitor *tz_monitor;
  GSettings *settings;
  gboolean show_seconds;
  char *format;           /* the top bar's, after the settings */
  char *time_format;      /* time only */

  GPtrArray *followers;   /* Follower */
  guint n_mapped;
  gboolean blanked;

  int timer_fd;
  guint timer_id;
};

G_DEFINE_FINAL_TYPE (ShellWallClock, shell_wall_clock, G_TYPE_OBJECT)

enum { TIMEZONE_CHANGED, FORMAT_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

static gboolean
should_tick (ShellWallClock *self)
{
  return self->n_mapped > 0 && !self->blanked;
}

/* Tells every clock on screen the time */
static void
refresh (ShellWallClock *self)
{
  g_autoptr (GDateTime) now = NULL;
  guint i;

  if (!should_tick (self))
    return;

  now = g_date_time_new_now (self->timezone);
  /* By index: a callback may follow or unfollow */
  for (i = 0; i < self->followers->len; i++)
    {
      Follower *f = g_ptr_array_index (self->followers, i);

      if (f->mapped)
        f->func (f->data, now);
    }
}

/* Arms the timerfd for the next displayed minute or second boundary */
static void
set_deadline (ShellWallClock *self)
{
  gint64 step = (self->show_seconds ? 1 : 60) * G_USEC_PER_SEC;
  gint64 next = (g_get_real_time () / step + 1) * step;
  struct itimerspec its = {
    .it_value.tv_sec = next / G_USEC_PER_SEC,
    .it_value.tv_nsec = (next % G_USEC_PER_SEC) * 1000,
  };

  /* CANCEL_ON_SET: a jump of CLOCK_REALTIME (a time set, a resume) makes
   * the fd readable with ECANCELED, so the clock follows at once */
  if (timerfd_settime (self->timer_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, NULL) < 0 &&
      errno != ECANCELED) /* armed anyway: the wall clock jumped since the last read */
    g_warning ("Wall clock: can't arm the timer: %s", g_strerror (errno));
}

/* Disarms the timerfd too, which takes it off the kernel's list of timers
 * cancelled on a clock jump: a stopped clock hears nothing */
static void
stop_timer (ShellWallClock *self)
{
  static const struct itimerspec disarm = { 0 };

  g_clear_handle_id (&self->timer_id, g_source_remove);
  if (self->timer_fd >= 0)
    timerfd_settime (self->timer_fd, 0, &disarm, NULL);
}

static gboolean
on_timer (int fd, GIOCondition condition, gpointer data)
{
  ShellWallClock *self = data;
  guint64 expirations;

  /* Drains the expiration, or the ECANCELED of a clock jump */
  if (read (fd, &expirations, sizeof expirations) < 0 && errno != ECANCELED && errno != EAGAIN)
    g_warning ("Wall clock: can't read the timer: %s", g_strerror (errno));

  refresh (self);

  if (!should_tick (self))
    {
      /* Removing a source from its own dispatch is fine: GLib ignores
       * the return value of a destroyed source */
      stop_timer (self);
      return G_SOURCE_REMOVE;
    }

  set_deadline (self);
  return G_SOURCE_CONTINUE;
}

/* Arms the timer while a clock is on screen and disarms it otherwise */
static void
update_timer (ShellWallClock *self)
{
  if (!should_tick (self))
    {
      stop_timer (self);
      return;
    }

  /* Already armed for the next boundary */
  if (self->timer_id != 0)
    return;

  if (self->timer_fd < 0)
    {
      self->timer_fd = timerfd_create (CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
      if (self->timer_fd < 0)
        {
          g_warning ("Wall clock: can't create a timer: %s", g_strerror (errno));
          return;
        }
    }

  set_deadline (self);
  self->timer_id = g_unix_fd_add_full (G_PRIORITY_HIGH, self->timer_fd, G_IO_IN,
                                       on_timer, self, NULL);
  g_source_set_name_by_id (self->timer_id, "[nitronic-shell] wall clock");
}

/* The file the local time zone comes from: the one TZ names, if it names
 * a file, else /etc/localtime */
static GFile *
timezone_file (void)
{
  const char *tz = g_getenv ("TZ");

  if (tz && tz[0] == ':')
    tz++;
  return g_file_new_for_path (tz && g_path_is_absolute (tz) ? tz : "/etc/localtime");
}

static GTimeZone *
read_timezone (void)
{
  /* Read afresh: g_time_zone_new_local () keeps the zone it read while TZ
   * is unchanged */
  GTimeZone *tz = g_time_zone_new_identifier (g_getenv ("TZ"));

  return tz ? tz : g_time_zone_new_utc ();
}

static void
on_tz_changed (ShellWallClock *self)
{
  GTimeZone *tz = read_timezone ();

  /* One change of the link sends several events; GLib hands back the same
   * zone while its resolved name is unchanged */
  if (tz == self->timezone)
    {
      g_time_zone_unref (tz);
      return;
    }

  g_time_zone_unref (self->timezone);
  self->timezone = tz;
  g_signal_emit (self, signals[TIMEZONE_CHANGED], 0);
  refresh (self);
}

/* gnome-desktop's translation of a time format, in LC_TIME's language
 * (as its GnomeWallClock does) */
static const char *
translate_format (const char *format)
{
  const char *locale = g_getenv ("LC_TIME");
  locale_t loc = locale ? newlocale (LC_MESSAGES_MASK, locale, (locale_t) 0) : (locale_t) 0;
  locale_t old_loc = uselocale (loc);
  const char *res = g_dgettext (GNOME_DESKTOP_DOMAIN, format);

  uselocale (old_loc);
  if (loc != (locale_t) 0)
    freelocale (loc);
  return res;
}

/* GnomeWallClock's formats (gnome_wall_clock_string_for_datetime), msgids of
 * gnome-desktop's catalogue rather than the shell's (so no N_ ()), with
 * its underscore, which separates the date from the time, as an en space */
static char *
resolve_format (GDesktopClockFormat format,
                gboolean            weekday,
                gboolean            date,
                gboolean            seconds)
{
  const char *f;
  g_auto (GStrv) parts = NULL;

  if (format == G_DESKTOP_CLOCK_FORMAT_24H)
    {
      if (date && weekday)
        f = seconds ? "%a %b %-e_%R:%S" : "%a %b %-e_%R";
      else if (date)
        f = seconds ? "%b %-e_%R:%S" : "%b %-e_%R";
      else if (weekday)
        f = seconds ? "%a %R:%S" : "%a %R";
      else
        f = seconds ? "%R:%S" : "%R";
    }
  else
    {
      if (date && weekday)
        f = seconds ? "%a %b %-e_%l:%M:%S %p" : "%a %b %-e_%l:%M %p";
      else if (date)
        f = seconds ? "%b %-e_%l:%M:%S %p" : "%b %-e_%l:%M %p";
      else if (weekday)
        f = seconds ? "%a %l:%M:%S %p" : "%a %l:%M %p";
      else
        f = seconds ? "%l:%M:%S %p" : "%l:%M %p";
    }

  parts = g_strsplit (translate_format (f), "_", -1);
  return g_strjoinv (g_get_charset (NULL) ? "\u2002" : "  ", parts);
}

/* Resolved once per settings change, so a tick only formats the time */
static void
update_formats (ShellWallClock *self)
{
  GDesktopClockFormat format = g_settings_get_enum (self->settings, "clock-format");

  self->show_seconds = g_settings_get_boolean (self->settings, "clock-show-seconds");
  g_free (self->format);
  self->format = resolve_format (format,
                                 g_settings_get_boolean (self->settings, "clock-show-weekday"),
                                 g_settings_get_boolean (self->settings, "clock-show-date"),
                                 self->show_seconds);
  g_free (self->time_format);
  self->time_format = resolve_format (format, FALSE, FALSE, self->show_seconds);
}

static void
on_format_changed (ShellWallClock *self)
{
  update_formats (self);
  g_signal_emit (self, signals[FORMAT_CHANGED], 0);
  refresh (self);
  /* Seconds may have come or gone */
  if (self->timer_id != 0)
    set_deadline (self);
}

static void
follower_sync_mapped (Follower *f)
{
  ShellWallClock *self = f->clock;
  gboolean mapped = clutter_actor_is_mapped (f->actor);

  if (mapped == f->mapped)
    return;

  f->mapped = mapped;
  self->n_mapped += mapped ? 1 : -1;

  if (mapped && !self->blanked)
    {
      g_autoptr (GDateTime) now = g_date_time_new_now (self->timezone);
      f->func (f->data, now);
    }

  update_timer (self);
}

static void
follower_destroyed (Follower *f)
{
  ShellWallClock *self = f->clock;

  if (f->mapped)
    self->n_mapped--;
  g_signal_handlers_disconnect_by_data (f->actor, f);
  g_ptr_array_remove_fast (self->followers, f);
  update_timer (self);
}

static void
shell_wall_clock_class_init (ShellWallClockClass *klass)
{
  /**
   * ShellWallClock::timezone-changed:
   *
   * The local time zone changed.
   */
  signals[TIMEZONE_CHANGED] =
    g_signal_new ("timezone-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);

  /**
   * ShellWallClock::format-changed:
   *
   * The clock format settings (12 or 24 hours, seconds, weekday, date)
   * changed; the followers are called right after.
   */
  signals[FORMAT_CHANGED] =
    g_signal_new ("format-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);

  /* gnome-desktop binds its translations of the time formats (its
   * domain's folder) in its class init */
  g_type_class_unref (g_type_class_ref (GNOME_TYPE_WALL_CLOCK));
}

static void
shell_wall_clock_init (ShellWallClock *self)
{
  g_autoptr (GFile) localtime = timezone_file ();
  const char *keys[] = { "changed::clock-format", "changed::clock-show-seconds",
                         "changed::clock-show-weekday", "changed::clock-show-date" };

  self->timer_fd = -1;
  self->followers = g_ptr_array_new_with_free_func (g_free);
  self->timezone = read_timezone ();

  /* Watches the file's folder (/etc), which exists, for its name: no
   * missing-path poll */
  self->tz_monitor = g_file_monitor_file (localtime, G_FILE_MONITOR_NONE, NULL, NULL);
  if (self->tz_monitor)
    g_signal_connect_swapped (self->tz_monitor, "changed", G_CALLBACK (on_tz_changed), self);

  self->settings = g_settings_new (INTERFACE_SCHEMA);
  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    g_signal_connect_swapped (self->settings, keys[i], G_CALLBACK (on_format_changed), self);
  update_formats (self);
}

/**
 * shell_wall_clock_get_default:
 *
 * Returns: (transfer none): the shell's wall clock
 */
ShellWallClock *
shell_wall_clock_get_default (void)
{
  static ShellWallClock *clock;

  if (!clock)
    clock = g_object_new (SHELL_TYPE_WALL_CLOCK, NULL);
  return clock;
}

/**
 * shell_wall_clock_get_timezone:
 *
 * Returns: (transfer none): the local time zone
 */
GTimeZone *
shell_wall_clock_get_timezone (ShellWallClock *self)
{
  return self->timezone;
}

/**
 * shell_wall_clock_format:
 * @now: the time to show
 * @time_only: leave out the weekday and date whatever the settings say
 *
 * Formats @now as the top bar's clock, after the interface settings
 * (12 or 24 hours, seconds, weekday, date), in gnome-desktop's translations.
 *
 * Returns: (transfer full): the clock's text
 */
char *
shell_wall_clock_format (ShellWallClock *self,
                         GDateTime      *now,
                         gboolean        time_only)
{
  return g_date_time_format (now, time_only ? self->time_format : self->format);
}

/**
 * shell_wall_clock_follow:
 * @actor: the actor that shows the time
 * @func: (scope notified): called with the time whenever the shown text can change
 * @data: passed to @func
 *
 * Has @func called while @actor is mapped and the screen isn't blanked: on
 * each displayed minute or second, on clock jumps, time zone and format
 * changes, and at once when @actor is mapped. Ends with @actor's destroy.
 */
void
shell_wall_clock_follow (ShellWallClock     *self,
                         ClutterActor       *actor,
                         ShellWallClockFunc  func,
                         gpointer            data)
{
  Follower *f = g_new0 (Follower, 1);

  f->clock = self;
  f->actor = actor;
  f->func = func;
  f->data = data;
  g_ptr_array_add (self->followers, f);

  g_signal_connect_swapped (actor, "notify::mapped", G_CALLBACK (follower_sync_mapped), f);
  g_signal_connect_swapped (actor, "destroy", G_CALLBACK (follower_destroyed), f);
  follower_sync_mapped (f);
}

/**
 * shell_wall_clock_set_blanked:
 * @blanked: whether the screen is blanked (the screen shield's curtain is up)
 *
 * Stops every clock while nothing can be seen, and brings them up to date
 * when the screen shows again.
 */
void
shell_wall_clock_set_blanked (ShellWallClock *self,
                              gboolean        blanked)
{
  if (self->blanked == blanked)
    return;

  self->blanked = blanked;
  refresh (self);
  update_timer (self);
}
