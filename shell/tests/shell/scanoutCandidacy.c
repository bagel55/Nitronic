/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Only a fullscreen window may be scanned out directly. With the top bar
 * shown only in the overview, a maximized window covers its whole
 * monitor; scanning it out flickered Xwayland clients and starved
 * monitor screencasts. Headless there is no KMS CRTC, but the candidacy
 * decision runs before that check, so the render debug topic shows it:
 * a window that passed candidacy logs "no KMS CRTC" (or "overlapping
 * software cursors"), one refused logs its own reason. This maximizes a
 * Wayland and an X11 window under the hidden bar and expects them
 * refused, then fullscreens each and expects it through. */
#include <dlfcn.h>
#include <string.h>

#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-debug.h>
#include <meta/meta-window-actor.h>
#include <meta/window.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "shell-schemas.h"
#include "test-util.h"

typedef struct
{
  gboolean passed;      /* a frame got past the candidacy decision */
  gboolean refused;     /* a frame was refused at the candidacy decision */
  char *last_refusal;
} Candidacy;

static Candidacy candidacy;

static void
log_handler (const char     *domain,
             GLogLevelFlags  level,
             const char     *message,
             gpointer        data)
{
  const char *reason = message ? strstr (message, "No direct scanout candidate: ") : NULL;

  if (!reason)
    {
      g_log_default_handler (domain, level, message, data);
      return;
    }
  reason += strlen ("No direct scanout candidate: ");
  if (g_str_equal (reason, "no KMS CRTC") ||
      g_str_equal (reason, "overlapping software cursors"))
    {
      candidacy.passed = TRUE;
    }
  else
    {
      candidacy.refused = TRUE;
      g_free (candidacy.last_refusal);
      candidacy.last_refusal = g_strdup (reason);
    }
}

/* Paints frames and records what the scanout decision said about them.
 * A banner or an ease inhibits unredirection while it shows (a startup
 * notification does here), so frames until that lifts don't count. */
static void
watch_frames (void)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  int counted = 0;

  candidacy.passed = candidacy.refused = FALSE;
  g_clear_pointer (&candidacy.last_refusal, g_free);
  for (int i = 0; i < 300 && counted < 10; i++)
    {
      clutter_actor_queue_redraw (stage);
      shell_automation_sleep (50);
      if (candidacy.refused && g_str_equal (candidacy.last_refusal, "unredirect inhibited"))
        {
          candidacy.passed = candidacy.refused = FALSE;
          counted = 0;
        }
      else if (candidacy.passed || candidacy.refused)
        {
          counted++;
        }
    }
}

static gboolean
expect_refused (const char *what, GError **error)
{
  watch_frames ();
  if (candidacy.passed)
    return test_fail (error, "%s passed the direct scanout candidacy", what);
  if (!candidacy.refused)
    return test_fail (error, "no frame reached the direct scanout decision for %s", what);
  /* Refused for being maximized, not for something else in the way */
  if (!g_str_equal (candidacy.last_refusal, "top window isn't fullscreen"))
    return test_fail (error, "%s was refused for another reason: %s", what, candidacy.last_refusal);
  return TRUE;
}

static gboolean
expect_passed (const char *what, GError **error)
{
  watch_frames ();
  if (!candidacy.passed)
    return test_fail (error, "%s didn't pass the direct scanout candidacy (refused: %s)",
                      what, candidacy.last_refusal ? candidacy.last_refusal : "no frame");
  return TRUE;
}

static gboolean
overview_hidden (gpointer data)
{
  ShellOverview *overview = shell_overview_get_default ();

  return !shell_overview_get_visible (overview) &&
         !shell_overview_get_animation_in_progress (overview);
}

static gboolean
is_maximized (gpointer data)
{
  return meta_window_is_maximized (data);
}

static gboolean
is_fullscreen (gpointer data)
{
  return meta_window_is_fullscreen (data);
}

static gboolean
window_shown (gpointer data)
{
  MetaWindowClientType type = GPOINTER_TO_INT (((gpointer *) data)[0]);
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (window && meta_window_get_client_type (window) == type &&
          meta_window_get_window_type (window) == META_WINDOW_NORMAL &&
          meta_window_actor_get_texture (l->data))
        {
          ((gpointer *) data)[1] = window;
          return TRUE;
        }
    }
  return FALSE;
}

static MetaWindow *
wait_window (MetaWindowClientType type)
{
  gpointer data[2] = { GINT_TO_POINTER (type), NULL };

  if (!shell_automation_wait_for (window_shown, data, 5000))
    return NULL;
  return data[1];
}

/* Maximized under the hidden bar is refused; fullscreen passes */
static gboolean
check_window (MetaWindow *window, const char *name, GError **error)
{
  g_autofree char *maximized = g_strdup_printf ("a maximized %s window", name);
  g_autofree char *fullscreen = g_strdup_printf ("a fullscreen %s window", name);

  meta_window_focus (window, shell_global_get_current_time (shell_global_get ()));
  meta_window_maximize (window);
  if (!shell_automation_wait_for (is_maximized, window, 3000))
    return test_fail (error, "the %s window didn't maximize", name);
  /* The overview inhibits scanout while it shows */
  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 10000))
    return test_fail (error, "the overview didn't close");
  shell_automation_sleep (300);
  if (!expect_refused (maximized, error))
    return FALSE;

  meta_window_make_fullscreen (window);
  if (!shell_automation_wait_for (is_fullscreen, window, 3000))
    return test_fail (error, "the %s window didn't go fullscreen", name);
  shell_automation_sleep (300);
  if (!expect_passed (fullscreen, error))
    return FALSE;

  meta_window_unmake_fullscreen (window);
  shell_automation_sleep (300);
  return TRUE;
}

static gboolean
check_x11 (GError **error)
{
  void *lib = dlopen ("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
  void *(*open_display) (const char *);
  unsigned long (*default_root) (void *);
  unsigned long (*create) (void *, unsigned long, int, int, unsigned, unsigned, unsigned,
                           unsigned long, unsigned long);
  int (*map) (void *, unsigned long);
  int (*flush) (void *);
  int (*close_display) (void *);
  MetaWindow *window;
  void *dpy;
  gboolean ok;

  if (!lib)
    return test_fail (error, "libX11 isn't loaded: %s", dlerror ());
  open_display = dlsym (lib, "XOpenDisplay");
  default_root = dlsym (lib, "XDefaultRootWindow");
  create = dlsym (lib, "XCreateSimpleWindow");
  map = dlsym (lib, "XMapWindow");
  flush = dlsym (lib, "XFlush");
  close_display = dlsym (lib, "XCloseDisplay");
  if (!g_getenv ("DISPLAY") || !(dpy = open_display (NULL)))
    return test_fail (error, "no X11 display to open (DISPLAY=%s)", g_getenv ("DISPLAY"));

  map (dpy, create (dpy, default_root (dpy), 100, 100, 400, 300, 0, 0, 0xffffff));
  flush (dpy);
  window = wait_window (META_WINDOW_CLIENT_TYPE_X11);
  ok = window ? check_window (window, "X11", error)
              : test_fail (error, "the X11 test window never showed");
  close_display (dpy);
  return ok;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  g_autoptr (GSettings) shell = g_settings_new (SHELL_SCHEMA);
  MetaWindow *window;
  guint handler;
  gboolean ok;

  shell_automation_wait_leisure ();
  /* The owner's setting: with the bar shown, no window covers the monitor */
  g_settings_set_boolean (shell, "panel-only-in-overview", TRUE);
  shell_automation_sleep (500);
  handler = g_log_set_handler ("libmutter", G_LOG_LEVEL_MASK | G_LOG_FLAG_FATAL,
                               log_handler, NULL);
  meta_add_verbose_topic (META_DEBUG_RENDER);

  shell_automation_create_test_window (640, 480, FALSE, FALSE, TRUE, FALSE);
  shell_automation_wait_test_windows ();
  window = wait_window (META_WINDOW_CLIENT_TYPE_WAYLAND);
  ok = window ? check_window (window, "Wayland", error)
              : test_fail (error, "the Wayland test window never showed");
  shell_automation_destroy_test_windows ();
  shell_automation_sleep (500);

  ok = ok && check_x11 (error);
  shell_automation_sleep (500);

  meta_remove_verbose_topic (META_DEBUG_RENDER);
  g_log_remove_handler ("libmutter", handler);
  g_clear_pointer (&candidacy.last_refusal, g_free);
  g_settings_set_boolean (shell, "panel-only-in-overview", FALSE);
  return ok;
}
