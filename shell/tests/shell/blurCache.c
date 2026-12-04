/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The top bar's backdrop blur keeps the last blur it drew whole
 * (MetaBackdropEffect): a change in the bar's own content alone, the clock's
 * tick, redraws only itself over the kept blur. This checks, on the pixels
 * the view drew (read right after each paint, before the swap), that such a
 * frame's bar is the same as a whole redraw's, on the desktop and with a
 * window moved under the bar; that the clock-only frame drew a small clip,
 * so the kept blur was used; that a window moving under the bar widens
 * the redraw to all the blur samples, so the blur follows it; and that a
 * menu redrawing its top row over the bar's samples leaves the bar's blur
 * alone, since the menu paints above it. */
#include <string.h>

#include <clutter/clutter.h>
#include <meta/meta-window-actor.h>

#include "shell-global.h"
#include "shell-main.h"
#include "shell-overview.h"
#include "shell-panel.h"
#include "shell-panel-button.h"
#include "shell-popup-menu.h"
#include "shell-perf-log.h"
#include "test-util.h"

/* Rows read from the top of the view: the bar and the blur's sampling
 * margin below it */
#define ROWS 96

static ClutterActor *stage;
static int width;
static guint frames;
static guint8 *pixels;
static MtkRectangle last_clip;
static gboolean last_clip_full;

static void
on_paint_view (ClutterStage     *stage,
               ClutterStageView *view,
               const MtkRegion  *redraw_clip,
               ClutterFrame     *frame,
               gpointer          data)
{
  CoglFramebuffer *fb = clutter_stage_view_get_framebuffer (view);

  last_clip_full = !redraw_clip;
  if (redraw_clip)
    last_clip = mtk_region_get_extents (redraw_clip);
  cogl_framebuffer_read_pixels (fb, 0, 0, width, ROWS, COGL_PIXEL_FORMAT_RGBA_8888_PRE, pixels);
  frames++;
}

static gboolean
painted_since (gpointer data)
{
  return frames > GPOINTER_TO_UINT (data);
}

static gboolean
next_frame (GError **error)
{
  if (!shell_automation_wait_for (painted_since, GUINT_TO_POINTER (frames), 5000))
    return test_fail (error, "no frame was drawn");
  return TRUE;
}

static ClutterActor *
clock_label (void)
{
  ClutterActor *button = shell_panel_get_indicator (shell_main_get_panel (), "dateMenu");

  return button ? st_widget_get_label_actor (ST_WIDGET (button)) : NULL;
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

/* Waits until nothing else draws for half a second (at most 10 s), so
 * the clock's frames carry no other damage */
static void
settle (void)
{
  for (int waited = 0; waited < 10000; waited += 500)
    {
      guint before = frames;

      shell_automation_sleep (500);
      if (frames == before)
        return;
    }
}

/* Changes only the clock's text, a few frames running so the damage
 * history of earlier, wider frames is behind; returns that frame's bar */
static guint8 *
clock_only_frame (const char *const *texts,
                  const char         *what,
                  GError            **error)
{
  StLabel *label = ST_LABEL (clock_label ());
  float bar_height = clutter_actor_get_height (CLUTTER_ACTOR (shell_main_get_panel ()));

  settle ();
  for (int i = 0; texts[i]; i++)
    {
      st_label_set_text (label, texts[i]);
      if (!next_frame (error))
        return NULL;
    }
  if (last_clip_full || (last_clip.width >= width && last_clip.height >= bar_height))
    {
      g_set_error (error, TEST_ERROR, 0, "%s: a clock-only change redrew %s (%d,%d %dx%d), not just the clock",
                   what, last_clip_full ? "the whole view" : "the whole bar",
                   last_clip.x, last_clip.y, last_clip.width, last_clip.height);
      return NULL;
    }
  return g_memdup2 (pixels, (gsize) width * ROWS * 4);
}

static guint8 *
whole_frame (GError **error)
{
  clutter_actor_queue_redraw (stage);
  if (!next_frame (error))
    return NULL;
  return g_memdup2 (pixels, (gsize) width * ROWS * 4);
}

static gboolean
expect_same (const guint8 *a,
             const guint8 *b,
             const char   *what,
             GError      **error)
{
  gsize n = (gsize) width * ROWS * 4;

  for (gsize i = 0; i < n; i++)
    {
      if (a[i] != b[i])
        return test_fail (error, "%s: the bar's pixel at %d,%d differs from a whole redraw's",
                          what, (int) ((i / 4) % width), (int) (i / 4 / width));
    }
  return TRUE;
}

/* Returns the whole redraw's bar, which the clock-only frame's matched */
static guint8 *
check_clock_change (const char *const *texts,
                    const char        *what,
                    GError           **error)
{
  g_autofree guint8 *cached = clock_only_frame (texts, what, error);
  g_autofree guint8 *whole = NULL;

  if (!cached)
    return NULL;
  whole = whole_frame (error);
  if (!whole || !expect_same (cached, whole, what, error))
    return NULL;
  return g_steal_pointer (&whole);
}

/* Quick settings open below the bar, its top row in the bar's samples:
 * the row redrawing is damage above the bar, which keeps its blur */
static gboolean
check_menu_above (GError **error)
{
  ClutterActor *indicator = shell_panel_get_indicator (shell_main_get_panel (), "quickSettings");
  ShellPopupMenuBase *menu = indicator && SHELL_IS_PANEL_BUTTON (indicator)
    ? shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator))
    : NULL;
  ClutterActor *row;
  g_autofree guint8 *cached = NULL;
  g_autofree guint8 *whole = NULL;
  gboolean ok = TRUE;

  if (!menu)
    return test_fail (error, "the panel has no quick settings menu");
  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_NONE);
  row = clutter_actor_get_first_child (CLUTTER_ACTOR (shell_popup_menu_base_get_box (menu)));
  if (!row)
    ok = test_fail (error, "the quick settings menu is empty");

  settle ();
  for (int i = 0; ok && i < 4; i++)
    {
      clutter_actor_queue_redraw (row);
      ok = next_frame (error);
    }
  if (ok && (last_clip_full || (last_clip.y <= 0 && last_clip.width >= width)))
    ok = test_fail (error, "a menu row redrawing over the bar's samples re-blurred the bar (%d,%d %dx%d)",
                    last_clip.x, last_clip.y, last_clip.width, last_clip.height);
  if (ok)
    cached = g_memdup2 (pixels, (gsize) width * ROWS * 4);
  if (ok)
    {
      whole = whole_frame (error);
      ok = whole && expect_same (cached, whole, "under quick settings", error);
    }

  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_NONE);
  return ok;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  const char *const first[] = { "10:01", "10:02", "10:03", "10:04", NULL };
  const char *const second[] = { "11:58", "11:59", "12:00", "12:01", NULL };
  g_autoptr (GList) actors = NULL;
  ClutterActor *window;
  g_autofree guint8 *desktop = NULL;
  g_autofree guint8 *over_window = NULL;
  g_autofree guint8 *after = NULL;
  gulong id;
  gboolean ok;

  stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  width = (int) clutter_actor_get_width (stage);
  pixels = g_malloc ((gsize) width * ROWS * 4);

  shell_automation_wait_leisure ();
  shell_perf_log_set_enabled (shell_perf_log_get_default (), FALSE);
  /* A headless session starts in the overview, where the bar isn't blurred */
  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview didn't close");
  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (2000);
  if (!clock_label ())
    return test_fail (error, "no clock in the top bar");
  actors = shell_global_get_window_actors (shell_global_get ());
  if (!actors)
    return test_fail (error, "no test window");
  window = CLUTTER_ACTOR (g_list_last (actors)->data);

  id = g_signal_connect_after (stage, "paint-view", G_CALLBACK (on_paint_view), NULL);

  desktop = check_clock_change (first, "over the desktop", error);
  ok = desktop != NULL;

  /* The window moves under the bar: damage from beneath, so the redraw
   * widens to all the samples and the blur shows the window */
  if (ok)
    {
      float y = clutter_actor_get_y (window);

      clutter_actor_set_translation (window, 0, -y - 40, 0);
      ok = next_frame (error);
      if (ok && !last_clip_full &&
          (last_clip.y > 0 || last_clip.width < width))
        ok = test_fail (error, "a window moving under the bar didn't widen the redraw to the bar's samples");
    }
  if (ok)
    {
      over_window = check_clock_change (second, "over a window under the bar", error);
      ok = over_window != NULL;
    }
  /* The pixels read are the bar's: the window shows through its blur */
  if (ok && memcmp (desktop, over_window, (gsize) width * ROWS * 4) == 0)
    ok = test_fail (error, "the bar looks the same with a window under it");

  clutter_actor_set_translation (window, 0, 0, 0);
  if (ok)
    ok = next_frame (error);
  if (ok)
    {
      after = check_clock_change (first, "after the window left", error);
      ok = after != NULL;
    }
  if (ok)
    ok = check_menu_above (error);

  g_signal_handler_disconnect (stage, id);
  g_clear_pointer (&pixels, g_free);
  shell_automation_destroy_test_windows ();
  return ok;
}
