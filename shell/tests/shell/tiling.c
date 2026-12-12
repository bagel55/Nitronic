/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Super+arrows with tiling on (its defaults: the 22% | 56% | 22% layout
 * with split outer columns) and a second monitor to the right, checked by
 * the windows' frames: a window that isn't tiled takes GNOME's halves
 * (Left/Right) or maximizes (Up), and Super+Down on it does nothing.
 * Tiled, Left/Right pick a column and keep the window's rows (the whole
 * column for a full-height window, remembered across a taller tile so the
 * opposite key undoes the move), Up/Down walk the column top <-> whole <->
 * bottom, Up past the top maximizes and Down past the bottom restores its
 * own size; past the monitor's edge it goes to the facing column on the
 * next one, also after the compositor moved it there. Down on a maximized
 * window unmaximizes it (back to its tile when it had one). Moves animate.
 * A key with nothing to do nudges the window. Two windows on the two
 * halves are then resized at their shared edge, slowly and fast: the
 * other follows, with the gap between them the same on every drawn frame;
 * against a neighbour at its minimum size the edge stops; Alt+F8 moves
 * the shared edge too; the dragged
 * window closed mid-resize and just after, and an old neighbour closed
 * during the next resize, leave the others whole. Then: a window too wide for a column at its minimum
 * size skips the columns (halves instead, on this monitor and the next),
 * and one too wide for a half isn't tiled; a child window tiles like any
 * other; a maximized window dragged by its titlebar to the left edge takes
 * the left half and Super+Down gives it its own size; quarters dropped in
 * a corner keep their row; a window too wide for the next monitor's column
 * comes back to its own; a client too slow to answer an unmaximize; an X11
 * window with size steps fills its tiles, animates from maximized, and is
 * told its tiled edges when there are no gaps, floats when tiling is
 * turned off and when moved from the keyboard; the compositor's own half
 * (screen edges off) is left with Down or for the shell's; last, a maximized window
 * whose client is stopped is closed while the shell waits for its
 * unmaximized size. Animations are sampled: position and size move
 * together, and keys faster than an animation never make the window
 * jump. With OSD_TEST_OUT set it saves a screenshot after
 * each key (tiling-NN-<step>.png). */
#include <dlfcn.h>
#include <math.h>
#include <signal.h>

#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "shell-screenshot.h"
#include <st/st.h>
#include "test-util.h"

static ClutterVirtualInputDevice *keyboard;
static ClutterVirtualInputDevice *pointer;
static MtkRectangle work_area;
static int inner_gap, outer_gap;
static int shot_index;

/* Virtual keys reach the shell through the backend's input thread, which
 * no main loop condition can see: give each one time to land */
#define KEY_LANDING_MS 100
/* Long enough for a client to answer a configure it was going to get */
#define SETTLE_MS 600

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (KEY_LANDING_MS);
}

static void
super (guint keyval)
{
  key (CLUTTER_KEY_Super_L, TRUE);
  key (keyval, TRUE);
  key (keyval, FALSE);
  key (CLUTTER_KEY_Super_L, FALSE);
}

/* Super+Shift+@keyval: the compositor's move to the next monitor */
static void
super_shift (guint keyval)
{
  shell_automation_wait_test_windows ();
  key (CLUTTER_KEY_Super_L, TRUE);
  key (CLUTTER_KEY_Shift_L, TRUE);
  key (keyval, TRUE);
  key (keyval, FALSE);
  key (CLUTTER_KEY_Shift_L, FALSE);
  key (CLUTTER_KEY_Super_L, FALSE);
}

static void
on_shot_done (GObject *source, GAsyncResult *res, gpointer data)
{
  gboolean *done = data;

  shell_screenshot_screenshot_finish (SHELL_SCREENSHOT (source), res, NULL, NULL);
  *done = TRUE;
}

static gboolean
flag_set (gpointer data)
{
  return *(gboolean *) data;
}

static void
shoot (const char *step)
{
  const char *dir = g_getenv ("OSD_TEST_OUT");
  g_autofree char *name = NULL;
  g_autoptr (GFile) file = NULL;
  g_autoptr (GFileOutputStream) stream = NULL;
  g_autoptr (ShellScreenshot) screenshot = NULL;
  gboolean done = FALSE;

  if (!dir || !*dir)
    return;

  name = g_strdup_printf ("%s/tiling-%02d-%s.png", dir, ++shot_index, step);
  file = g_file_new_for_path (name);
  stream = g_file_replace (file, NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL);
  if (!stream)
    return;
  screenshot = shell_screenshot_new ();
  shell_screenshot_screenshot (screenshot, FALSE, G_OUTPUT_STREAM (stream), on_shot_done, &done);
  shell_automation_wait_for (flag_set, &done, 5000);
}

/* Geometry, as the tiling manager computes it */

static MtkRectangle
fraction_area (double x, double y, double width, double height)
{
  int x1 = work_area.x + (int) round (x * work_area.width);
  int y1 = work_area.y + (int) round (y * work_area.height);
  int x2 = work_area.x + (int) round ((x + width) * work_area.width);
  int y2 = work_area.y + (int) round ((y + height) * work_area.height);

  return (MtkRectangle) { x1, y1, x2 - x1, y2 - y1 };
}

static MtkRectangle
half (gboolean right)
{
  int w = work_area.width / 2;

  if (right)
    return (MtkRectangle) { work_area.x + w, work_area.y, work_area.width - w, work_area.height };
  return (MtkRectangle) { work_area.x, work_area.y, w, work_area.height };
}

/* The frame a window gets in @area */
static MtkRectangle
in_tile (MtkRectangle area)
{
  int left = area.x <= work_area.x + 1 ? outer_gap : inner_gap / 2;
  int top = area.y <= work_area.y + 1 ? outer_gap : inner_gap / 2;
  int right = area.x + area.width >= work_area.x + work_area.width - 1 ? outer_gap : inner_gap - inner_gap / 2;
  int bottom = area.y + area.height >= work_area.y + work_area.height - 1 ? outer_gap : inner_gap - inner_gap / 2;

  return (MtkRectangle) { area.x + left, area.y + top, area.width - left - right, area.height - top - bottom };
}

typedef struct
{
  MetaWindow *window;
  MtkRectangle want;
  gboolean maximized;
  gboolean size_only;
} FrameWait;

static gboolean
frame_is (gpointer data)
{
  FrameWait *w = data;
  MtkRectangle frame;

  meta_window_get_frame_rect (w->window, &frame);
  if (w->maximized)
    return meta_window_is_maximized (w->window);
  if (w->size_only)
    return !meta_window_is_maximized (w->window) &&
           frame.width == w->want.width && frame.height == w->want.height;
  return !meta_window_is_maximized (w->window) && mtk_rectangle_equal (&frame, &w->want);
}

static gboolean press_check (MetaWindow *window, guint keyval, const char *step,
                             const MtkRectangle *want, gboolean size_only, GError **error);

/* Presses Super+@keyval on @window and checks where it ends up: at @want,
 * or maximized when @want is NULL */
static gboolean
press_expect (MetaWindow         *window,
              guint               keyval,
              const char         *step,
              const MtkRectangle *want,
              GError            **error)
{
  return press_check (window, keyval, step, want, FALSE, error);
}

/* The same, checking only that it is unmaximized at @width x @height */
static gboolean
press_expect_size (MetaWindow *window,
                   guint       keyval,
                   const char *step,
                   int         width,
                   int         height,
                   GError    **error)
{
  MtkRectangle want = { 0, 0, width, height };

  return press_check (window, keyval, step, &want, TRUE, error);
}

static gboolean
press_check (MetaWindow         *window,
             guint               keyval,
             const char         *step,
             const MtkRectangle *want,
             gboolean            size_only,
             GError            **error)
{
  FrameWait w = { window, want ? *want : (MtkRectangle) { 0, }, want == NULL, size_only };
  MtkRectangle frame;

  /* A call to the helper, which quits after 30 s without one */
  shell_automation_wait_test_windows ();
  super (keyval);
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    {
      meta_window_get_frame_rect (window, &frame);
      if (!want)
        return test_fail (error, "%s: the window isn't maximized (at %d,%d %dx%d)",
                          step, frame.x, frame.y, frame.width, frame.height);
      return test_fail (error, "%s: the window is at %d,%d %dx%d%s, expected %d,%d %dx%d",
                        step, frame.x, frame.y, frame.width, frame.height,
                        meta_window_is_maximized (window) ? " (maximized)" : "",
                        want->x, want->y, want->width, want->height);
    }
  /* It stays there: no second move follows */
  shell_automation_sleep (SETTLE_MS);
  if (!frame_is (&w))
    {
      meta_window_get_frame_rect (window, &frame);
      return test_fail (error, "%s: the window moved on to %d,%d %dx%d", step,
                        frame.x, frame.y, frame.width, frame.height);
    }
  shoot (step);
  return TRUE;
}

static gboolean
actor_easing (gpointer data)
{
  return clutter_actor_get_transition (data, "scale-x") ||
         clutter_actor_get_transition (data, "translation-x");
}

static gboolean
actor_still (gpointer data)
{
  double sx, sy;
  float tx, ty;

  clutter_actor_get_scale (data, &sx, &sy);
  clutter_actor_get_translation (data, &tx, &ty, NULL);
  return !actor_easing (data) && sx == 1.0 && sy == 1.0 && tx == 0.0f && ty == 0.0f;
}

/* Where the window's actor shows its frame now, scaled and offset by an
 * animation (as the window manager reckons it) */
static MtkRectangle
visible_frame (MetaWindow *window)
{
  ClutterActor *a = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  MtkRectangle frame;
  float x, y, width, height, tx, ty, px, py;
  double sx, sy;

  meta_window_get_frame_rect (window, &frame);
  clutter_actor_get_position (a, &x, &y);
  clutter_actor_get_size (a, &width, &height);
  clutter_actor_get_translation (a, &tx, &ty, NULL);
  clutter_actor_get_scale (a, &sx, &sy);
  clutter_actor_get_pivot_point (a, &px, &py);
  px *= width;
  py *= height;
  return (MtkRectangle) {
    (int) round (x + tx + px + (frame.x - x - px) * sx),
    (int) round (y + ty + py + (frame.y - y - py) * sy),
    (int) round (frame.width * sx),
    (int) round (frame.height * sy),
  };
}

/* The window's motion over an animation, sampled as it runs */
typedef struct
{
  MetaWindow *window;
  ClutterActor *actor;
  MtkRectangle from, to;  /* for the skew; from.width 0: not checked */
  MtkRectangle last, last_frame;
  gboolean has_last, eased;
  int samples;
  int max_jump;           /* the largest step of an edge as a new size lands */
  double max_skew;        /* the largest gap between position and size progress */
  int64_t eased_at;       /* when it first eased, from the press */
  int64_t pressed_at;
  GString *trace;         /* the samples, for a failure */
} Motion;

static double
skew (int from_pos, int to_pos, int from_size, int to_size, int pos, int size)
{
  if (ABS (to_pos - from_pos) < 24 || ABS (to_size - from_size) < 24)
    return 0;
  return fabs ((double) (pos - from_pos) / (to_pos - from_pos) -
               (double) (size - from_size) / (to_size - from_size));
}

static void
sample (Motion *m)
{
  MtkRectangle v, f;

  if (!actor_easing (m->actor))
    return;
  if (!m->eased)
    m->eased_at = g_get_monotonic_time () - m->pressed_at;
  m->eased = TRUE;
  v = visible_frame (m->window);
  meta_window_get_frame_rect (m->window, &f);
  m->samples++;
  /* Where the window appears is continuous across a new size landing
   * (frames apart, an ease moves it on by itself) */
  if (m->has_last && !mtk_rectangle_equal (&f, &m->last_frame))
    {
      int jump = MAX (MAX (ABS (v.x - m->last.x), ABS (v.y - m->last.y)),
                      MAX (ABS (v.x + v.width - m->last.x - m->last.width),
                           ABS (v.y + v.height - m->last.y - m->last.height)));

      m->max_jump = MAX (m->max_jump, jump);
    }
  m->last = v;
  m->last_frame = f;
  m->has_last = TRUE;
  if (m->trace)
    {
      double sx, sy;

      clutter_actor_get_scale (m->actor, &sx, &sy);
      g_string_append_printf (m->trace, " [%dms v %d,%d %dx%d f %d,%d %dx%d s %.2f]",
                              (int) ((g_get_monotonic_time () - m->pressed_at) / 1000),
                              v.x, v.y, v.width, v.height, f.x, f.y, f.width, f.height, sx);
    }
  if (m->from.width > 0)
    {
      m->max_skew = MAX (m->max_skew, skew (m->from.x, m->to.x, m->from.width, m->to.width,
                                            v.x, v.width));
      m->max_skew = MAX (m->max_skew, skew (m->from.y, m->to.y, m->from.height, m->to.height,
                                            v.y, v.height));
    }
}

static gboolean
sample_until_still (gpointer data)
{
  Motion *m = data;

  sample (m);
  return m->eased && actor_still (m->actor);
}

static gboolean
sample_for (gpointer data)
{
  sample (data);
  return FALSE;
}

/* Super+@keyval at once, without waiting for it to land */
static void
super_now (guint keyval)
{
  int64_t t = g_get_monotonic_time ();

  clutter_virtual_input_device_notify_keyval (keyboard, t, CLUTTER_KEY_Super_L, CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, t, keyval, CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, t, keyval, CLUTTER_KEY_STATE_RELEASED);
  clutter_virtual_input_device_notify_keyval (keyboard, t, CLUTTER_KEY_Super_L, CLUTTER_KEY_STATE_RELEASED);
}

static gboolean
nudging (gpointer data)
{
  return clutter_actor_get_transition (data, "nitronic-nudge") != NULL;
}

/* Super+@keyval has nothing to do: the window gives a small push that way
 * and comes back, its frame untouched */
static gboolean
nudge_press (MetaWindow *window, guint keyval, const char *step, GError **error)
{
  ClutterActor *actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  MtkRectangle before, after;
  float tx, ty;

  meta_window_get_frame_rect (window, &before);
  shell_automation_wait_test_windows ();
  super_now (keyval);
  if (!shell_automation_wait_for (nudging, actor, 1000))
    return test_fail (error, "%s: the window wasn't nudged", step);
  shell_automation_sleep (SETTLE_MS);
  meta_window_get_frame_rect (window, &after);
  clutter_actor_get_translation (actor, &tx, &ty, NULL);
  if (nudging (actor) || tx != 0.0f || ty != 0.0f || !mtk_rectangle_equal (&before, &after))
    return test_fail (error, "%s: after the nudge the window is at %d,%d %dx%d, offset %.0f,%.0f",
                      step, after.x, after.y, after.width, after.height, tx, ty);
  return TRUE;
}

/* Super+@keyval with animations on: the window eases (a resize scales, a
 * move slides) in one motion, its position and size moving together from
 * its frame to @want, and ends unscaled there */
static gboolean
animated_press (MetaWindow         *window,
                guint               keyval,
                const char         *step,
                const MtkRectangle *want,
                GError            **error)
{
  StSettings *settings = st_settings_get ();
  FrameWait w = { window, *want, FALSE, FALSE };
  Motion m = { window, CLUTTER_ACTOR (meta_window_get_compositor_private (window)), };

  meta_window_get_frame_rect (window, &m.from);
  m.to = *want;
  shell_automation_wait_test_windows ();
  st_settings_uninhibit_animations (settings);
  m.pressed_at = g_get_monotonic_time ();
  super_now (keyval);
  shell_automation_wait_for (sample_until_still, &m, 3000);
  st_settings_inhibit_animations (settings);

  if (!m.eased)
    return test_fail (error, "%s: the window moved without animating", step);
  if (m.eased_at > 600 * 1000)
    return test_fail (error, "%s: the animation started only after %d ms", step,
                      (int) (m.eased_at / 1000));
  if (!actor_still (m.actor))
    return test_fail (error, "%s: the window stayed scaled or offset", step);
  if (m.max_skew > 0.2)
    return test_fail (error, "%s: the window's position and size moved apart in the animation "
                      "(by %.0f%% of the way; %d samples)", step, m.max_skew * 100, m.samples);
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    return test_fail (error, "%s: the animation left the window off its tile", step);
  shoot (step);
  return TRUE;
}

/* Keys pressed faster than the animation: each new motion starts where
 * the window appears, so it never jumps */
static gboolean
test_keys_during_animation (MetaWindow         *window,
                            const MtkRectangle *lb,
                            GError            **error)
{
  StSettings *settings = st_settings_get ();
  FrameWait w = { window, *lb, FALSE, FALSE };
  Motion m = { window, CLUTTER_ACTOR (meta_window_get_compositor_private (window)), };
  guint keys[] = { CLUTTER_KEY_Left, CLUTTER_KEY_Left, CLUTTER_KEY_Down };
  g_autoptr (GString) trace = g_string_new (NULL);

  m.trace = trace;

  shell_automation_wait_test_windows ();
  st_settings_uninhibit_animations (settings);
  m.pressed_at = g_get_monotonic_time ();
  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    {
      super_now (keys[i]);
      if (i + 1 < G_N_ELEMENTS (keys))
        shell_automation_wait_for (sample_for, &m, 100);
    }
  shell_automation_wait_for (sample_until_still, &m, 3000);
  st_settings_inhibit_animations (settings);

  if (!m.eased || !actor_still (m.actor))
    return test_fail (error, "fast keys: the window didn't animate, or stayed scaled");
  /* A size landing under an earlier ease's scale jumps by hundreds of
   * pixels; carried on from where the window appears, it moves by at most
   * a frame of easing */
  if (m.max_jump > 60)
    {
      g_message ("Tiling test: fast keys samples:%s", trace->str);
      return test_fail (error, "fast keys: the window jumped by %d px as a size landed (%d samples)",
                        m.max_jump, m.samples);
    }
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    return test_fail (error, "fast keys: the window isn't in the left column's bottom cell");
  shoot ("fast-keys");
  return TRUE;
}

static gboolean
focus_is (gpointer data)
{
  return meta_display_get_focus_window (shell_global_get_display (shell_global_get ())) == data;
}

static gboolean
window_shown (gpointer data)
{
  MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (data));

  return actor && meta_window_actor_get_texture (actor) && !meta_window_is_hidden (data);
}

static gboolean
focus (MetaWindow *window, GError **error)
{
  /* Shown first: a window not yet stacked can't be raised */
  shell_automation_wait_for (window_shown, window, 3000);
  meta_window_activate (window, shell_global_get_current_time (shell_global_get ()));
  if (!shell_automation_wait_for (focus_is, window, 3000))
    return test_fail (error, "the test window never got focus");
  return TRUE;
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

static int
by_sequence (gconstpointer a, gconstpointer b)
{
  guint64 sa = meta_window_get_id ((MetaWindow *) a);
  guint64 sb = meta_window_get_id ((MetaWindow *) b);

  return sa < sb ? -1 : sa > sb;
}

/* The @nth (from 0) test window that isn't maximized, in creation order */
static MetaWindow *
find_window (guint nth)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  g_autoptr (GPtrArray) windows = g_ptr_array_new ();

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (meta_window_get_window_type (window) == META_WINDOW_NORMAL &&
          !meta_window_is_maximized (window))
        g_ptr_array_add (windows, window);
    }
  g_ptr_array_sort_values (windows, by_sequence);
  return nth < windows->len ? g_ptr_array_index (windows, nth) : NULL;
}

static MetaWindow *
find_maximized (void)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (meta_window_is_maximized (window))
        return window;
    }
  return NULL;
}

static void
on_grab_end (MetaDisplay *display, MetaWindow *window, MetaGrabOp op, gpointer data)
{
  *(gboolean *) data = TRUE;
}

/* A click ends a grab begun without a button held (as from the window
 * menu); the pointer moves on only once it has ended */
static void
end_grab (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  gboolean ended = FALSE;
  gulong id = g_signal_connect (display, "grab-op-end", G_CALLBACK (on_grab_end), &ended);

  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY, CLUTTER_BUTTON_STATE_PRESSED);
  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY, CLUTTER_BUTTON_STATE_RELEASED);
  shell_automation_wait_for (flag_set, &ended, 3000);
  g_signal_handler_disconnect (display, id);
}

/* Where @window's actor draws its frame now: a held (frozen) actor keeps
 * the place and size it last drew at, whatever the window's frame is */
static MtkRectangle
drawn_frame (MetaWindow *window)
{
  ClutterActor *actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  MtkRectangle frame, buffer;
  float x, y, width, height;

  meta_window_get_frame_rect (window, &frame);
  meta_window_get_buffer_rect (window, &buffer);
  clutter_actor_get_position (actor, &x, &y);
  clutter_actor_get_size (actor, &width, &height);
  return (MtkRectangle) {
    (int) roundf (x) + frame.x - buffer.x,
    (int) roundf (y) + frame.y - buffer.y,
    (int) roundf (width) - (buffer.width - frame.width),
    (int) roundf (height) - (buffer.height - frame.height),
  };
}

/* The gap between two windows side by side, as drawn on every frame */
typedef struct
{
  MetaWindow *a, *b;
  gulong id;
  int frames, wrong, worst;
  GString *trace;
} GapWatch;

static void
on_after_paint (ClutterStage     *stage,
                ClutterStageView *view,
                ClutterFrame     *frame,
                GapWatch         *w)
{
  MtkRectangle a = drawn_frame (w->a), b = drawn_frame (w->b);
  int gap = b.x - (a.x + a.width);

  w->frames++;
  if (gap == inner_gap)
    return;
  if (w->wrong == 0 || ABS (gap - inner_gap) > ABS (w->worst - inner_gap))
    w->worst = gap;
  w->wrong++;
  if (w->trace->len < 2000)
    g_string_append_printf (w->trace, " [frame %d: %d+%d | %d+%d]", w->frames,
                            a.x, a.width, b.x, b.width);
}

static void
watch_gap (GapWatch *w, MetaWindow *a, MetaWindow *b)
{
  *w = (GapWatch) { a, b, 0, };
  w->trace = g_string_new (NULL);
  w->id = g_signal_connect (shell_global_get_stage (shell_global_get ()), "after-paint",
                            G_CALLBACK (on_after_paint), w);
}

static gboolean
gap_held (GapWatch *w, const char *step, GError **error)
{
  g_autoptr (GString) trace = w->trace;

  g_signal_handler_disconnect (shell_global_get_stage (shell_global_get ()), w->id);
  if (w->frames == 0)
    return test_fail (error, "%s: no frame was drawn during the resize", step);
  if (w->wrong > 0)
    return test_fail (error, "%s: %d of %d frames drew the gap wrong (worst %d px, not %d):%s",
                      step, w->wrong, w->frames, w->worst, inner_gap, trace->str);
  return TRUE;
}

/* Begins a pointer resize of @window's right edge, as from its border */
static graphene_point_t
grab_east (MetaWindow *window)
{
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  MtkRectangle frame;
  graphene_point_t pos;

  meta_window_get_frame_rect (window, &frame);
  pos = GRAPHENE_POINT_INIT (frame.x + frame.width - 1, frame.y + frame.height / 2);
  clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), pos.x, pos.y);
  shell_automation_sleep (KEY_LANDING_MS);
  meta_window_begin_grab_op (window, META_GRAB_OP_RESIZING_E,
                             clutter_backend_get_pointer_sprite (backend, stage),
                             shell_global_get_current_time (global), &pos);
  return pos;
}

/* Drags @window's right edge @dx pixels in @steps moves @step_ms apart,
 * as a user resizing it from its border does; @shot names a screenshot
 * halfway */
static void
resize_east (MetaWindow *window, int dx, int steps, int step_ms, const char *shot)
{
  graphene_point_t pos = grab_east (window);

  for (int i = 1; i <= steps; i++)
    {
      clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (),
                                                           pos.x + dx * i / steps, pos.y);
      shell_automation_sleep (step_ms);
      if (shot && i == steps / 2)
        shoot (shot);
    }
  shell_automation_sleep (KEY_LANDING_MS);
  end_grab ();
  shell_automation_sleep (SETTLE_MS);
}

typedef struct
{
  MetaWindow *a, *b;
  int a_right, b_left;
} EdgeWait;

static gboolean
edges_are (gpointer data)
{
  EdgeWait *w = data;
  MtkRectangle a, b;

  meta_window_get_frame_rect (w->a, &a);
  meta_window_get_frame_rect (w->b, &b);
  return a.x + a.width == w->a_right && b.x == w->b_left;
}

/* The newest window the helper opened */
static MetaWindow *
newest_window (void)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  MetaWindow *newest = NULL;

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (meta_window_get_window_type (window) == META_WINDOW_NORMAL &&
          (!newest || meta_window_get_id (window) > meta_window_get_id (newest)))
        newest = window;
    }
  return newest;
}

static MetaWindow *
open_window (int width, int height, gboolean maximized, GError **error)
{
  MetaWindow *window;

  shell_automation_create_test_window (width, height, FALSE, maximized, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (SETTLE_MS);
  window = newest_window ();
  if (!window || !focus (window, error))
    {
      if (error && !*error)
        test_fail (error, "the new test window wasn't found");
      return NULL;
    }
  return window;
}

/* The shared edge stops where a neighbour reaches its minimum size: it is
 * never pushed back over the dragged window, and the gap holds */
static gboolean
test_pair_bounded (const MtkRectangle *left,
                   const MtkRectangle *right,
                   GError            **error)
{
  MetaWindow *small, *big;
  MtkRectangle min = { 0, }, a, b;
  GapWatch gap;

  if (!(small = open_window (200, 150, FALSE, error)) ||
      !press_expect (small, CLUTTER_KEY_Left, "bounded-small-left", left, error) ||
      !(big = open_window (420, 150, FALSE, error)) ||
      !press_expect (big, CLUTTER_KEY_Right, "bounded-big-right", right, error))
    return FALSE;
  meta_window_get_min_size (big, &min.width, &min.height);
  meta_window_client_rect_to_frame_rect (big, &min, &min);
  if (min.width < 300 || min.width >= right->width)
    return test_fail (error, "the wide window's minimum width is %d, not between 300 and %d",
                      min.width, right->width);

  watch_gap (&gap, small, big);
  resize_east (small, 400, 10, 40, "bounded-resizing");
  if (!gap_held (&gap, "bounded-resize", error))
    return FALSE;

  meta_window_get_frame_rect (small, &a);
  meta_window_get_frame_rect (big, &b);
  shoot ("bounded-resized");
  if (b.width != min.width || b.x + b.width != right->x + right->width ||
      a.x + a.width + inner_gap != b.x)
    return test_fail (error, "past the wide window's minimum (%d), the pair is %d+%d | %d+%d "
                      "(the right edge should stay at %d)", min.width, a.x, a.width, b.x, b.width,
                      right->x + right->width);
  meta_window_minimize (small);
  meta_window_minimize (big);
  return TRUE;
}

/* Alt+F8 on a tiled pair: the arrows move the shared edge, the neighbour
 * follows and the gap holds, as GNOME's tile match */
static gboolean
test_key_resize_pair (const MtkRectangle *left,
                      const MtkRectangle *right,
                      GError            **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  MetaWindow *a, *b;
  MtkRectangle fa, fb;
  GapWatch gap;

  if (!(a = open_window (200, 150, FALSE, error)) ||
      !press_expect (a, CLUTTER_KEY_Left, "key-resize-left", left, error) ||
      !(b = open_window (200, 150, FALSE, error)) ||
      !press_expect (b, CLUTTER_KEY_Right, "key-resize-right", right, error) ||
      !focus (a, error))
    return FALSE;

  watch_gap (&gap, a, b);
  meta_window_begin_grab_op (a, META_GRAB_OP_KEYBOARD_RESIZING_UNKNOWN,
                             clutter_backend_get_pointer_sprite (backend, stage),
                             shell_global_get_current_time (global), NULL);
  shell_automation_sleep (KEY_LANDING_MS);
  /* The first Right picks the right edge; the others move it, 10 px a
   * step (the client has no size increments), the neighbour's old edge
   * no stop on the way */
  for (int i = 0; i < 4; i++)
    {
      key (CLUTTER_KEY_Right, TRUE);
      key (CLUTTER_KEY_Right, FALSE);
    }
  shoot ("key-resizing");
  key (CLUTTER_KEY_Return, TRUE);
  key (CLUTTER_KEY_Return, FALSE);
  shell_automation_sleep (SETTLE_MS);
  if (!gap_held (&gap, "key-resize", error))
    return FALSE;

  meta_window_get_frame_rect (a, &fa);
  meta_window_get_frame_rect (b, &fb);
  shoot ("key-resized");
  if (fa.x + fa.width != left->x + left->width + 3 * 10 ||
      fb.x != fa.x + fa.width + inner_gap ||
      fb.x + fb.width != right->x + right->width)
    return test_fail (error, "Alt+F8 and Right on the left of a pair left it %d+%d | %d+%d "
                      "(the left's right edge was %d, 3 steps of 10 px on; the right's right "
                      "edge should stay at %d)",
                      fa.x, fa.width, fb.x, fb.width, left->x + left->width, right->x + right->width);
  meta_window_minimize (a);
  meta_window_minimize (b);
  return TRUE;
}

static gboolean
window_gone (gpointer data)
{
  MetaWindow **window = data;
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      if (meta_window_actor_get_meta_window (l->data) == *window)
        return FALSE;
    }
  return TRUE;
}

static gboolean
close_window (MetaWindow *window, const char *step, GError **error)
{
  meta_window_delete (window, shell_global_get_current_time (shell_global_get ()));
  if (!shell_automation_wait_for (window_gone, &window, 3000))
    return test_fail (error, "%s: the window didn't close", step);
  return TRUE;
}

/* The dragged window closed mid-resize, or just after it while its last
 * size may still come: its neighbours are let go whole. A neighbour of
 * that resize closing later touches nothing of the next resize's. */
static gboolean
test_close_mid_resize (const MtkRectangle *left,
                       const MtkRectangle *right,
                       GError            **error)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  MetaWindow *a, *b, *c, *e;
  graphene_point_t pos;
  gboolean ended = FALSE;
  gulong id;
  MtkRectangle frame;

  if (!(a = open_window (200, 150, FALSE, error)) ||
      !press_expect (a, CLUTTER_KEY_Left, "close-mid-a-left", left, error) ||
      !(b = open_window (200, 150, FALSE, error)) ||
      !press_expect (b, CLUTTER_KEY_Right, "close-mid-b-right", right, error))
    return FALSE;

  /* Mid-grab */
  id = g_signal_connect (display, "grab-op-end", G_CALLBACK (on_grab_end), &ended);
  pos = grab_east (a);
  for (int i = 1; i <= 3; i++)
    {
      clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (),
                                                           pos.x + 20 * i, pos.y);
      shell_automation_sleep (KEY_LANDING_MS);
    }
  if (!close_window (a, "closed mid-resize", error))
    return FALSE;
  g_signal_handler_disconnect (display, id);
  if (!ended)
    end_grab ();
  shell_automation_sleep (SETTLE_MS);
  meta_window_get_frame_rect (b, &frame);
  test_expect_equal (error, frame.x + frame.width, right->x + right->width,
                     "the neighbour's right edge after the dragged window closed");

  /* A new pair resizes while the old neighbour closes */
  if (!(c = open_window (200, 150, FALSE, error)) ||
      !press_expect (c, CLUTTER_KEY_Left, "close-next-c-left", left, error) ||
      !(e = open_window (200, 150, FALSE, error)) ||
      !press_expect (e, CLUTTER_KEY_Right, "close-next-e-right", right, error))
    return FALSE;
  pos = grab_east (c);
  if (!close_window (b, "old neighbour closed", error))
    return FALSE;
  for (int i = 1; i <= 3; i++)
    {
      clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (),
                                                           pos.x + 10 * i, pos.y);
      shell_automation_sleep (KEY_LANDING_MS);
    }
  end_grab ();
  shell_automation_sleep (SETTLE_MS);
  meta_window_get_frame_rect (e, &frame);
  test_expect_equal (error, frame.x, right->x + 30,
                     "the neighbour's left edge after an old neighbour closed mid-resize");

  /* In the settle after the grab */
  shell_automation_wait_test_windows ();
  pos = grab_east (c);
  clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), pos.x + 20, pos.y);
  shell_automation_sleep (KEY_LANDING_MS);
  end_grab ();
  if (!close_window (c, "closed in the settle", error))
    return FALSE;
  shell_automation_sleep (SETTLE_MS);
  meta_window_get_frame_rect (e, &frame);
  test_expect_equal (error, frame.x + frame.width, right->x + right->width,
                     "the neighbour's right edge after the dragged window closed in the settle");
  meta_window_minimize (e);
  return TRUE;
}

/* A window wider than the 22% columns at its minimum size never goes into
 * one: the key goes on to the next target that fits; one wider than a half
 * isn't tiled at all, as GNOME */
static gboolean
test_min_size (const MtkRectangle *left,
               const MtkRectangle *right,
               const MtkRectangle *m2_left,
               GError            **error)
{
  MetaWindow *wide, *huge;
  MtkRectangle own;

  if (!(wide = open_window (300, 150, FALSE, error)))
    return FALSE;
  meta_window_get_frame_rect (wide, &own);
  if (!press_expect (wide, CLUTTER_KEY_Left, "wide-left", left, error) ||
      !press_expect (wide, CLUTTER_KEY_Left, "wide-left-no-column", left, error) ||
      !press_expect (wide, CLUTTER_KEY_Right, "wide-right", right, error) ||
      !press_expect (wide, CLUTTER_KEY_Right, "wide-next-monitor-half", m2_left, error) ||
      !press_expect (wide, CLUTTER_KEY_Left, "wide-back", right, error) ||
      !press_expect (wide, CLUTTER_KEY_Down, "wide-restore", &own, error))
    return FALSE;
  meta_window_minimize (wide);

  if (!(huge = open_window (700, 150, FALSE, error)))
    return FALSE;
  meta_window_get_frame_rect (huge, &own);
  if (!press_expect (huge, CLUTTER_KEY_Left, "too-wide-for-a-half", &own, error))
    return FALSE;
  meta_window_minimize (huge);
  return TRUE;
}

/* A non-modal child window tiles and maximizes like any other (GNOME) */
static gboolean
test_child_window (const MtkRectangle *left,
                   GError            **error)
{
  MetaWindow *child;
  MtkRectangle own;

  shell_automation_create_test_child_window (200, 150, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (SETTLE_MS);
  child = newest_window ();
  if (!child || !meta_window_get_transient_for (child))
    return test_fail (error, "the child test window wasn't found");
  if (!focus (child, error))
    return FALSE;
  meta_window_get_frame_rect (child, &own);
  if (!press_expect (child, CLUTTER_KEY_Left, "child-left", left, error) ||
      !press_expect (child, CLUTTER_KEY_Up, "child-up", NULL, error) ||
      !press_expect (child, CLUTTER_KEY_Down, "child-down", left, error) ||
      !press_expect (child, CLUTTER_KEY_Down, "child-restore", &own, error))
    return FALSE;
  meta_window_minimize (child);
  return TRUE;
}

static void
pointer_to (double x, double y)
{
  clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), x, y);
  shell_automation_sleep (KEY_LANDING_MS);
}

static gboolean
pointer_at (gpointer data)
{
  const graphene_point_t *p = data;
  int x, y;

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  return x == (int) p->x && y == (int) p->y;
}

/* Drags @window by its titlebar, shaking it loose, to @x, @y and drops it */
static void
drag_to (MetaWindow *window, double x, double y)
{
  graphene_point_t target = GRAPHENE_POINT_INIT (x, y);
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  MtkRectangle frame;
  graphene_point_t pos;

  meta_window_get_frame_rect (window, &frame);
  pos = GRAPHENE_POINT_INIT (frame.x + frame.width / 2, frame.y + 15);
  pointer_to (pos.x, pos.y);
  meta_window_begin_grab_op (window, META_GRAB_OP_MOVING,
                             clutter_backend_get_pointer_sprite (backend, stage),
                             shell_global_get_current_time (global), &pos);
  for (int i = 1; i <= 6; i++)
    pointer_to (pos.x, pos.y + 40 * i);
  for (int i = 1; i <= 6; i++)
    pointer_to (pos.x + (x - pos.x) * i / 6, pos.y + 240 + (y - pos.y - 240) * i / 6);
  pointer_to (x, y);
  shell_automation_wait_for (pointer_at, &target, 2000);
  shell_automation_sleep (300);
  end_grab ();
  pointer_to (640, 400);
}

static MtkRectangle
quarter (gboolean right, gboolean bottom)
{
  int w = work_area.width / 2, h = work_area.height / 2;

  return (MtkRectangle) { work_area.x + (right ? w : 0), work_area.y + (bottom ? h : 0),
                          right ? work_area.width - w : w, bottom ? work_area.height - h : h };
}

/* A window dropped in a screen corner: Left/Right keep it in its row of
 * quarters, Down/Up walk quarter <-> half, and the half keeps GNOME's
 * Down (its own size) */
static gboolean
test_quarters (GError **error)
{
  MtkRectangle tl = in_tile (quarter (FALSE, FALSE)), tr = in_tile (quarter (TRUE, FALSE));
  MtkRectangle bl = in_tile (quarter (FALSE, TRUE)), left = in_tile (half (FALSE)), own;
  FrameWait w;
  MetaWindow *window;

  if (!(window = open_window (200, 150, FALSE, error)))
    return FALSE;
  meta_window_get_frame_rect (window, &own);
  drag_to (window, work_area.x + 1, work_area.y + 1);
  w = (FrameWait) { window, tl, FALSE, FALSE };
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    {
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      shoot ("quarter-drop-failed");
      return test_fail (error, "dropped in the top-left corner, the window is at %d,%d %dx%d",
                        frame.x, frame.y, frame.width, frame.height);
    }
  shoot ("quarter-dropped");
  if (!press_expect (window, CLUTTER_KEY_Right, "quarter-right", &tr, error) ||
      !press_expect (window, CLUTTER_KEY_Left, "quarter-left", &tl, error) ||
      !press_expect (window, CLUTTER_KEY_Down, "quarter-down", &left, error) ||
      !press_expect_size (window, CLUTTER_KEY_Down, "quarter-half-restore", own.width, own.height, error))
    return FALSE;

  drag_to (window, work_area.x + 1, work_area.y + work_area.height - 2);
  w = (FrameWait) { window, bl, FALSE, FALSE };
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    {
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      shoot ("quarter-drop-failed");
      return test_fail (error, "dropped in the bottom-left corner, the window is at %d,%d %dx%d",
                        frame.x, frame.y, frame.width, frame.height);
    }
  if (!press_expect (window, CLUTTER_KEY_Up, "bottom-quarter-up", &left, error) ||
      !press_expect (window, CLUTTER_KEY_Up, "quarter-half-up", NULL, error) ||
      !press_expect (window, CLUTTER_KEY_Down, "quarter-half-unmaximize", &left, error))
    return FALSE;
  meta_window_minimize (window);
  return TRUE;
}

/* A window that fits the right column here but not the facing column on
 * the next monitor takes the half there; Left brings it back to its
 * column, not to the right half */
static gboolean
test_round_trip_to_narrow (const MtkRectangle *right,
                           const MtkRectangle *right_column,
                           const MtkRectangle *m2_left,
                           GError            **error)
{
  MetaWindow *window;

  if (!(window = open_window (230, 150, FALSE, error)))
    return FALSE;
  if (!press_expect (window, CLUTTER_KEY_Right, "narrow-trip-right", right, error) ||
      !press_expect (window, CLUTTER_KEY_Right, "narrow-trip-column", right_column, error) ||
      !press_expect (window, CLUTTER_KEY_Right, "narrow-trip-next-half", m2_left, error) ||
      !press_expect (window, CLUTTER_KEY_Left, "narrow-trip-back", right_column, error))
    return FALSE;
  meta_window_minimize (window);
  return TRUE;
}

typedef struct
{
  MetaWindow *window;
  MtkRectangle tile;
} FloatingWait;

/* Floating at a size of its own: neither maximized nor the tile's size */
static gboolean
floating_on_own (gpointer data)
{
  FloatingWait *w = data;
  MtkRectangle frame;

  meta_window_get_frame_rect (w->window, &frame);
  return !meta_window_is_maximized (w->window) &&
         frame.width <= work_area.width * 0.9 && frame.height <= work_area.height * 0.9 &&
         !(frame.width == w->tile.width && frame.height == w->tile.height);
}

/* A maximized window whose client doesn't answer the unmaximize in time
 * still goes into its tile, but with no size of its own: Down then gives
 * it two thirds of the work area, not the maximized size */
static gboolean
test_slow_client (const MtkRectangle *left,
                  GError            **error)
{
  MtkRectangle floating = {
    work_area.x + (work_area.width - work_area.width * 2 / 3) / 2,
    work_area.y + (work_area.height - work_area.height * 2 / 3) / 2,
    work_area.width * 2 / 3,
    work_area.height * 2 / 3,
  };
  FrameWait w;
  MetaWindow *window;
  pid_t pid;

  if (!(window = open_window (200, 150, TRUE, error)))
    return FALSE;
  pid = meta_window_get_pid (window);
  if (pid <= 0)
    return test_fail (error, "the test window has no process to stop");
  kill (pid, SIGSTOP);
  super (CLUTTER_KEY_Left);
  shell_automation_sleep (1500);
  kill (pid, SIGCONT);
  w = (FrameWait) { window, *left, FALSE, FALSE };
  if (!shell_automation_wait_for (frame_is, &w, 6000))
    {
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      shoot ("slow-client-failed");
      return test_fail (error, "slow client: the window is at %d,%d %dx%d%s, not the left half",
                        frame.x, frame.y, frame.width, frame.height,
                        meta_window_is_maximized (window) ? " (maximized)" : "");
    }
  shoot ("slow-client-left");
  /* Its own size if the late answer told it, else two thirds of the
   * work area; never the maximized size */
  super (CLUTTER_KEY_Down);
  {
    FloatingWait fw = { window, *left };
    MtkRectangle frame;

    shell_automation_wait_for (floating_on_own, &fw, 5000);
    meta_window_get_frame_rect (window, &frame);
    if (!floating_on_own (&fw))
      return test_fail (error, "slow client: Down left the window at %d,%d %dx%d", frame.x, frame.y,
                        frame.width, frame.height);
    shoot (frame.width == floating.width && frame.height == floating.height
           ? "slow-client-restore-floating" : "slow-client-restore-own");
  }
  meta_window_minimize (window);
  return TRUE;
}

static gboolean
in_compositor_half (gpointer data)
{
  return meta_window_get_maximize_flags (data) == META_MAXIMIZE_VERTICAL;
}

/* With the shell's screen edges off, the compositor's own edge tiling is
 * back: a window it put in its half is no longer in a shell tile, and the
 * keys take it out of the compositor's half into the shell's */
static gboolean
test_compositor_half (const MtkRectangle *right,
                      GError            **error)
{
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  /* On in the session (the shell's settings override) */
  g_autoptr (GSettings) compositor = g_settings_new ("io.github.bagel55.Nitronic.Compositor");
  MetaWindow *window;
  gboolean ok;

  if (!(window = open_window (200, 150, FALSE, error)))
    return FALSE;
  g_settings_set_boolean (compositor, "edge-tiling", TRUE);
  g_settings_set_boolean (tiling, "screen-edges", FALSE);

  /* Down restores it, as GNOME */
  drag_to (window, 0, work_area.y + work_area.height / 2);
  ok = shell_automation_wait_for (in_compositor_half, window, 3000);
  if (ok)
    {
      FloatingWait fw = { window, *right };

      super (CLUTTER_KEY_Down);
      if (!shell_automation_wait_for (floating_on_own, &fw, 3000) ||
          meta_window_get_maximize_flags (window) != 0)
        ok = test_fail (error, "Down didn't restore the window from the compositor's half");
      shoot ("compositor-half-down");
    }
  else
    test_fail (error, "dropped at the left edge with the shell's edges off, the window isn't in "
               "the compositor's half");
  if (!ok)
    {
      g_settings_reset (tiling, "screen-edges");
      g_settings_reset (compositor, "edge-tiling");
      return FALSE;
    }

  drag_to (window, 0, work_area.y + work_area.height / 2);
  ok = shell_automation_wait_for (in_compositor_half, window, 3000);
  if (!ok)
    {
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      test_fail (error, "dropped at the left edge with the shell's edges off, the window is at "
                 "%d,%d %dx%d, not in the compositor's half", frame.x, frame.y, frame.width, frame.height);
    }
  shoot ("compositor-half");
  ok = ok && press_expect (window, CLUTTER_KEY_Right, "compositor-half-right", right, error);
  if (ok)
    {
      FloatingWait fw = { window, *right };

      super (CLUTTER_KEY_Down);
      if (!shell_automation_wait_for (floating_on_own, &fw, 3000))
        ok = test_fail (error, "out of the compositor's half into the shell's, Down didn't float it");
    }
  g_settings_reset (tiling, "screen-edges");
  g_settings_reset (compositor, "edge-tiling");
  meta_window_minimize (window);
  return ok;
}

/* A plain X11 window that resizes in steps (as xterm, Emacs and gvim
 * do), made over libX11 without its headers */
typedef struct
{
  void *dpy;
  unsigned long xwindow;
  void (*close) (void *);
  int (*query_tree) (void *, unsigned long, unsigned long *, unsigned long *, unsigned long **,
                     unsigned *);
  int (*get_property) (void *, unsigned long, unsigned long, long, long, int, unsigned long,
                       unsigned long *, int *, unsigned long *, unsigned long *, unsigned char **);
  int (*free) (void *);
  unsigned long (*intern) (void *, const char *, int);
} X11Window;

/* _GTK_EDGE_CONSTRAINTS on the window's frame, as the compositor tells a
 * GTK client its tiled edges; -1 when unset */
static long
x11_edge_constraints (X11Window *x)
{
  unsigned long root, parent, *children = NULL, type, n, after;
  unsigned char *data = NULL;
  unsigned count;
  int format;
  long value = -1;

  if (!x->query_tree (x->dpy, x->xwindow, &root, &parent, &children, &count))
    return -1;
  if (children)
    x->free (children);
  if (x->get_property (x->dpy, parent, x->intern (x->dpy, "_GTK_EDGE_CONSTRAINTS", 0), 0, 1, 0,
                       0 /* AnyPropertyType */, &type, &format, &n, &after, &data) == 0 &&
      data && n == 1 && format == 32)
    value = *(long *) data;
  if (data)
    x->free (data);
  return value;
}

typedef struct
{
  X11Window *x;
  long want;
} EdgesWait;

static gboolean
x11_edges_are (gpointer data)
{
  EdgesWait *w = data;
  long value = x11_edge_constraints (w->x);

  return value == w->want;
}

static gboolean
open_x11_window (X11Window *x, GError **error)
{
  void *lib = dlopen ("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
  void *(*open_display) (const char *);
  unsigned long (*default_root) (void *);
  unsigned long (*create) (void *, unsigned long, int, int, unsigned, unsigned, unsigned,
                           unsigned long, unsigned long);
  unsigned long (*intern) (void *, const char *, int);
  int (*change) (void *, unsigned long, unsigned long, unsigned long, int, int,
                 const unsigned char *, int);
  int (*map) (void *, unsigned long);
  int (*flush) (void *);
  /* WM_NORMAL_HINTS: min size, 7x13 steps from a 4x4 base */
  long hints[18] = { (1 << 4) | (1 << 6) | (1 << 8), 0, 0, 0, 0,
                     200, 150, 0, 0, 7, 13, 0, 0, 0, 0, 4, 4, 1 };

  if (!lib)
    return test_fail (error, "libX11 isn't loaded: %s", dlerror ());
  open_display = dlsym (lib, "XOpenDisplay");
  default_root = dlsym (lib, "XDefaultRootWindow");
  create = dlsym (lib, "XCreateSimpleWindow");
  intern = dlsym (lib, "XInternAtom");
  change = dlsym (lib, "XChangeProperty");
  map = dlsym (lib, "XMapWindow");
  flush = dlsym (lib, "XFlush");
  x->close = dlsym (lib, "XCloseDisplay");
  x->query_tree = dlsym (lib, "XQueryTree");
  x->get_property = dlsym (lib, "XGetWindowProperty");
  x->free = dlsym (lib, "XFree");
  x->intern = intern;
  if (!g_getenv ("DISPLAY") || !(x->dpy = open_display (NULL)))
    return test_fail (error, "no X11 display to open (DISPLAY=%s)", g_getenv ("DISPLAY"));

  x->xwindow = create (x->dpy, default_root (x->dpy), 100, 100, 4 + 7 * 40, 4 + 13 * 20, 0, 0, 0xffffff);
  change (x->dpy, x->xwindow, intern (x->dpy, "WM_NORMAL_HINTS", 0), 41 /* XA_WM_SIZE_HINTS */,
          32, 0 /* PropModeReplace */, (const unsigned char *) hints, 18);
  change (x->dpy, x->xwindow, intern (x->dpy, "WM_NAME", 0), 31 /* XA_STRING */, 8, 0,
          (const unsigned char *) "stepped", 7);
  map (x->dpy, x->xwindow);
  flush (x->dpy);
  return TRUE;
}

/* Alt+F7, then @presses of Right and Return */
static void
keyboard_move (MetaWindow *window, int presses)
{
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));

  meta_window_begin_grab_op (window, META_GRAB_OP_KEYBOARD_MOVING | META_GRAB_OP_WINDOW_FLAG_UNCONSTRAINED,
                             clutter_backend_get_pointer_sprite (backend, stage),
                             shell_global_get_current_time (global), NULL);
  shell_automation_sleep (KEY_LANDING_MS);
  for (int i = 0; i < presses; i++)
    {
      key (CLUTTER_KEY_Right, TRUE);
      key (CLUTTER_KEY_Right, FALSE);
    }
  key (CLUTTER_KEY_Return, TRUE);
  key (CLUTTER_KEY_Return, FALSE);
  shell_automation_sleep (SETTLE_MS);
}

static gboolean
x11_window_shown (gpointer data)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);

      if (meta_window_get_client_type (window) == META_WINDOW_CLIENT_TYPE_X11 &&
          g_strcmp0 (meta_window_get_title (window), "stepped") == 0 &&
          meta_window_actor_get_texture (l->data))
        {
          *(MetaWindow **) data = window;
          return TRUE;
        }
    }
  return FALSE;
}

static gboolean
is_maximized (gpointer data)
{
  return meta_window_is_maximized (data);
}

/* An X11 window that resizes in steps fills its tile exactly, as in
 * GNOME's halves; maximized, Super+Left takes it to the half in one
 * motion that starts at once. With gaps its edges stay floating for the
 * client; with none, they are tiled (against the monitor) and tiled and
 * resizable (against the neighbour), as GNOME's halves tell GTK. */
static gboolean
test_x11_size_steps (const MtkRectangle *left,
                     const MtkRectangle *left_column,
                     GError            **error)
{
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  int saved_inner = inner_gap, saved_outer = outer_gap;
  X11Window x = { 0, };
  MetaWindow *window = NULL;
  /* Every edge floating: resizable, not tiled */
  const long floating_edges = (1 << 1) | (1 << 3) | (1 << 5) | (1 << 7);
  EdgesWait edges = { &x, floating_edges };
  MtkRectangle flush, off;
  gboolean ok;

  if (!open_x11_window (&x, error))
    return FALSE;
  if (!shell_automation_wait_for (x11_window_shown, &window, 5000))
    {
      x.close (x.dpy);
      return test_fail (error, "the X11 test window never showed");
    }
  ok = focus (window, error) &&
       press_expect (window, CLUTTER_KEY_Left, "x11-steps-left", left, error);
  if (ok && !shell_automation_wait_for (x11_edges_are, &edges, 2000))
    ok = test_fail (error, "in a gapped tile the X11 window's edges aren't floating (%ld)",
                    x11_edge_constraints (&x));
  ok = ok && press_expect (window, CLUTTER_KEY_Left, "x11-steps-column", left_column, error);
  if (ok)
    {
      meta_window_maximize (window);
      if (!shell_automation_wait_for (is_maximized, window, 3000))
        ok = test_fail (error, "the X11 test window didn't maximize");
    }
  ok = ok && animated_press (window, CLUTTER_KEY_Left, "x11-steps-maximized-left", left, error);

  if (ok)
    {
      g_settings_set_int (tiling, "inner-gap", 0);
      g_settings_set_int (tiling, "outer-gap", 0);
      inner_gap = outer_gap = 0;
      flush = in_tile (half (FALSE));
      super (CLUTTER_KEY_Down);
      shell_automation_sleep (SETTLE_MS);
      ok = press_expect (window, CLUTTER_KEY_Left, "x11-flush-left", &flush, error);
      /* Left, top, bottom against the monitor: tiled; right against the
       * neighbour: tiled and resizable */
      edges.want = (1 << 0) | (1 << 2) | (1 << 3) | (1 << 4) | (1 << 6);
      if (ok && !shell_automation_wait_for (x11_edges_are, &edges, 2000))
        ok = test_fail (error, "in a tile with no gaps the X11 window's edges are %ld, not %ld",
                        x11_edge_constraints (&x), edges.want);
    }

  /* Tiling turned off: the window floats, edges and all, and Down (on
   * again) has no tile to leave */
  if (ok)
    {
      g_settings_set_boolean (tiling, "enabled", FALSE);
      edges.want = floating_edges;
      if (!shell_automation_wait_for (x11_edges_are, &edges, 2000))
        ok = test_fail (error, "with tiling off the X11 window's edges are %ld, not floating",
                        x11_edge_constraints (&x));
      g_settings_reset (tiling, "enabled");
      shell_automation_sleep (SETTLE_MS);
      /* Floating, it keeps to its size steps again */
      meta_window_get_frame_rect (window, &off);
      ok = ok && press_expect (window, CLUTTER_KEY_Down, "x11-tiling-off-down", &off, error);
    }

  /* Moved from the keyboard (Alt+F7): out of its tile too */
  if (ok && press_expect (window, CLUTTER_KEY_Left, "x11-key-move-left", &flush, error))
    {
      MtkRectangle moved;

      keyboard_move (window, 4);
      meta_window_get_frame_rect (window, &moved);
      edges.want = floating_edges;
      if (mtk_rectangle_equal (&moved, &flush))
        ok = test_fail (error, "the keyboard move didn't move the X11 window");
      else if (!shell_automation_wait_for (x11_edges_are, &edges, 2000))
        ok = test_fail (error, "moved from the keyboard, the X11 window's edges are %ld, not floating",
                        x11_edge_constraints (&x));
      ok = ok && press_expect (window, CLUTTER_KEY_Down, "x11-key-moved-down", &moved, error);
    }
  else
    {
      ok = FALSE;
    }
  g_settings_reset (tiling, "inner-gap");
  g_settings_reset (tiling, "outer-gap");
  inner_gap = saved_inner;
  outer_gap = saved_outer;
  x.close (x.dpy);
  return ok;
}

/* A maximized window dragged by its titlebar to the left edge takes the
 * left half; Super+Down then gives it its own size, not the screen's */
static gboolean
test_drag_from_maximized (const MtkRectangle *left,
                          int                 own_width,
                          int                 own_height,
                          GError            **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  FrameWait w;
  MetaWindow *window;
  MtkRectangle frame;
  graphene_point_t pos;

  if (!(window = open_window (200, 150, TRUE, error)))
    return FALSE;
  shell_automation_sleep (SETTLE_MS);
  meta_window_get_frame_rect (window, &frame);
  pos = GRAPHENE_POINT_INIT (frame.x + frame.width / 2, frame.y + 15);
  pointer_to (pos.x, pos.y);
  meta_window_begin_grab_op (window, META_GRAB_OP_MOVING,
                             clutter_backend_get_pointer_sprite (backend, stage),
                             shell_global_get_current_time (global), &pos);
  for (int i = 1; i <= 6; i++)
    pointer_to (pos.x, pos.y + 40 * i);
  for (int i = 1; i <= 6; i++)
    pointer_to (pos.x - pos.x * i / 6, pos.y + 240);
  pointer_to (0, work_area.y + work_area.height / 2);
  shell_automation_sleep (300);
  end_grab ();
  pointer_to (640, 400);

  w = (FrameWait) { window, *left, FALSE, FALSE };
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    {
      meta_window_get_frame_rect (window, &frame);
      return test_fail (error, "dragged off maximized to the left edge, the window is at "
                        "%d,%d %dx%d%s, not the left half", frame.x, frame.y, frame.width,
                        frame.height, meta_window_is_maximized (window) ? " (maximized)" : "");
    }
  shoot ("dragged-from-maximized");
  if (!press_expect_size (window, CLUTTER_KEY_Down, "dragged-from-maximized-restore",
                          own_width, own_height, error))
    return FALSE;
  meta_window_minimize (window);
  return TRUE;
}

/* A maximized window of unknown own size waits for the size it comes back
 * at before it goes into the tile; closed (its client killed) during that
 * wait, nothing is left to touch it. Last: it kills the helper. */
static gboolean
test_close_while_waiting (GError **error)
{
  MetaWindow *window;
  pid_t pid;

  if (!(window = open_window (200, 150, TRUE, error)))
    return FALSE;
  pid = meta_window_get_pid (window);
  if (pid <= 0)
    return test_fail (error, "the test window has no process to stop");

  /* A stopped client never answers the unmaximize, so the shell waits */
  kill (pid, SIGSTOP);
  super (CLUTTER_KEY_Left);
  meta_window_kill (window);
  kill (pid, SIGCONT);
  /* Past the wait's own time limit */
  shell_automation_sleep (1500);
  return TRUE;
}

static gboolean
expect_frame (MetaWindow *window, MtkRectangle want, const char *step, GError **error)
{
  FrameWait w = { window, want, FALSE, FALSE };
  MtkRectangle frame;

  if (shell_automation_wait_for (frame_is, &w, 3000))
    {
      shoot (step);
      return TRUE;
    }
  meta_window_get_frame_rect (window, &frame);
  return test_fail (error, "%s: the window is at %d,%d %dx%d%s, expected %d,%d %dx%d", step,
                    frame.x, frame.y, frame.width, frame.height,
                    meta_window_is_maximized (window) ? " (maximized)" : "",
                    want.x, want.y, want.width, want.height);
}

/* @window, tiled on the left of @wa's monitor: a live inner-gap change
 * fits it into the left half there, and back. @wa is set as the tests' work area meanwhile, @back
 * after */
static gboolean
gap_change_keeps (MetaWindow         *window,
                  const MtkRectangle *wa,
                  const MtkRectangle *back,
                  const char         *step,
                  GError            **error)
{
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  int saved_inner = inner_gap;
  gboolean ok;

  work_area = *wa;
  inner_gap = 8;
  g_settings_set_int (tiling, "inner-gap", inner_gap);
  ok = expect_frame (window, in_tile (half (FALSE)), step, error);
  g_settings_reset (tiling, "inner-gap");
  inner_gap = saved_inner;
  ok = ok && expect_frame (window, in_tile (half (FALSE)), step, error);
  work_area = *back;
  return ok;
}

/* Sets both gaps and the tests' copies of them */
static void
set_gaps (GSettings *tiling, int inner, int outer)
{
  inner_gap = inner;
  outer_gap = outer;
  g_settings_set_int (tiling, "inner-gap", inner);
  g_settings_set_int (tiling, "outer-gap", outer);
}

static void
reset_gaps (GSettings *tiling)
{
  g_settings_reset (tiling, "inner-gap");
  g_settings_reset (tiling, "outer-gap");
  inner_gap = g_settings_get_int (tiling, "inner-gap");
  outer_gap = g_settings_get_int (tiling, "outer-gap");
}

/* A tiled window grabbed to move and let go where it was, the gaps
 * changing meanwhile (a refit passes over a dragged window): back in its
 * tile with the new gaps */
static gboolean
test_drag_unmoved (GError **error)
{
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  MtkRectangle left = in_tile (half (FALSE)), frame;
  graphene_point_t pos;
  MetaWindow *window;
  gboolean ok;

  if (!(window = open_window (200, 150, FALSE, error)) ||
      !press_expect (window, CLUTTER_KEY_Left, "unmoved-left", &left, error))
    return FALSE;

  meta_window_get_frame_rect (window, &frame);
  pos = GRAPHENE_POINT_INIT (frame.x + frame.width / 2, frame.y + 15);
  pointer_to (pos.x, pos.y);
  meta_window_begin_grab_op (window, META_GRAB_OP_MOVING,
                             clutter_backend_get_pointer_sprite (backend, stage),
                             shell_global_get_current_time (global), &pos);
  shell_automation_sleep (KEY_LANDING_MS);
  set_gaps (tiling, 8, outer_gap);
  shell_automation_sleep (KEY_LANDING_MS);
  end_grab ();
  pointer_to (640, 400);
  ok = expect_frame (window, in_tile (half (FALSE)), "unmoved-release", error);
  reset_gaps (tiling);
  ok = ok && expect_frame (window, left, "unmoved-gaps-back", error);
  meta_window_minimize (window);
  return ok;
}

/* A maximized window tiled while its client is stopped: it never answers
 * the unmaximize, the gaps change meanwhile, and when the wait gives up
 * it is asked for its tile as it is now */
static gboolean
test_late_unmaximize (GError **error)
{
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  MetaWindow *window;
  gboolean ok;
  pid_t pid;

  if (!(window = open_window (200, 150, TRUE, error)))
    return FALSE;
  pid = meta_window_get_pid (window);
  if (pid <= 0)
    return test_fail (error, "the test window has no process to stop");

  kill (pid, SIGSTOP);
  super (CLUTTER_KEY_Left);
  /* Past the 1 s wait, into the late one */
  shell_automation_sleep (1500);
  set_gaps (tiling, 8, outer_gap);
  /* Past the late wait's 5 s */
  shell_automation_sleep (5500);
  kill (pid, SIGCONT);
  /* Where it lands too: it acks only the tile's move, never the configure
   * that placed it on unmaximizing, and must not be placed over the move */
  ok = expect_frame (window, in_tile (half (FALSE)), "late-unmaximize", error);
  reset_gaps (tiling);
  meta_window_minimize (window);
  return ok;
}

/* A maximized window tiled while its client is stopped, the gaps widened
 * past its minimum width meanwhile: when it answers, it no longer fits
 * the tile and keeps the size it answered with, its own */
static gboolean
test_fits_during_wait (GError **error)
{
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  MtkRectangle own, min = { 0, }, narrow;
  MetaWindow *floating, *window;
  FrameWait w;
  gboolean ok;
  pid_t pid;

  if (!(floating = open_window (560, 150, FALSE, error)))
    return FALSE;
  meta_window_get_frame_rect (floating, &own);
  meta_window_get_min_size (floating, &min.width, &min.height);
  meta_window_client_rect_to_frame_rect (floating, &min, &min);
  meta_window_minimize (floating);
  /* The left half fits it with the default gaps, not with the widest */
  set_gaps (tiling, 64, 64);
  narrow = in_tile (half (FALSE));
  reset_gaps (tiling);
  if (min.width > in_tile (half (FALSE)).width || min.width <= narrow.width)
    return test_fail (error, "the wide window's minimum width %d isn't between %d and %d",
                      min.width, narrow.width, in_tile (half (FALSE)).width);

  if (!(window = open_window (560, 150, TRUE, error)))
    return FALSE;
  pid = meta_window_get_pid (window);
  kill (pid, SIGSTOP);
  super (CLUTTER_KEY_Left);
  shell_automation_sleep (KEY_LANDING_MS);
  set_gaps (tiling, 64, 64);
  kill (pid, SIGCONT);
  w = (FrameWait) { window, own, FALSE, TRUE };
  /* Its own size, and kept: the client comes back at it first in any case */
  ok = shell_automation_wait_for (frame_is, &w, 3000);
  shell_automation_sleep (SETTLE_MS);
  ok = ok && frame_is (&w);
  if (!ok)
    {
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      test_fail (error, "no longer fitting its tile, the window is %dx%d%s, not its own %dx%d",
                 frame.width, frame.height, meta_window_is_maximized (window) ? " (maximized)" : "",
                 own.width, own.height);
    }
  shoot ("fits-during-wait");
  reset_gaps (tiling);
  meta_window_minimize (window);
  return ok;
}

/* Moved to the other monitor by the compositor, then maximized and
 * unmaximized: it comes back to its tile there */
static gboolean
test_moved_unmaximize (const MtkRectangle *m2_work_area,
                       GError            **error)
{
  MtkRectangle saved = work_area, left = in_tile (half (FALSE)), m2_left;
  FrameWait mw;
  MetaWindow *window;
  gboolean ok;

  work_area = *m2_work_area;
  m2_left = in_tile (half (FALSE));
  work_area = saved;
  if (!(window = open_window (200, 150, FALSE, error)) ||
      !press_expect (window, CLUTTER_KEY_Left, "moved-max-left", &left, error))
    return FALSE;
  super_shift (CLUTTER_KEY_Right);
  shell_automation_sleep (SETTLE_MS);
  meta_window_maximize (window);
  mw = (FrameWait) { window, { 0, }, TRUE, FALSE };
  if (!shell_automation_wait_for (frame_is, &mw, 3000))
    return test_fail (error, "the moved window didn't maximize");
  meta_window_unmaximize (window);
  ok = expect_frame (window, m2_left, "moved-unmaximized", error);
  meta_window_minimize (window);
  return ok;
}

/* Monitors, through the compositor's DisplayConfig (as Settings changes
 * them) */

typedef struct
{
  gboolean done;
  GVariant *reply;
  GError *error;
} CallWait;

static void
on_call_done (GObject *source, GAsyncResult *res, gpointer data)
{
  CallWait *w = data;

  w->reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &w->error);
  w->done = TRUE;
}

static GVariant *
display_config (const char *method, GVariant *params, GError **error)
{
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, error);
  CallWait w = { 0, };

  if (!bus)
    return NULL;
  g_dbus_connection_call (bus, "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
                          "org.gnome.Mutter.DisplayConfig", method, params, NULL,
                          G_DBUS_CALL_FLAGS_NONE, 5000, NULL, on_call_done, &w);
  if (!shell_automation_wait_for (flag_set, &w.done, 6000))
    {
      test_fail (error, "DisplayConfig.%s didn't answer", method);
      return NULL;
    }
  if (!w.reply)
    {
      test_fail (error, "DisplayConfig.%s: %s", method, w.error->message);
      g_error_free (w.error);
    }
  return w.reply;
}

typedef struct
{
  char connector[64];
  int x, y;
  double scale;
  gboolean primary;
} Placement;

/* The logical monitors now, one monitor each */
static int
read_layout (Placement *out, int max, GError **error)
{
  g_autoptr (GVariant) state = display_config ("GetCurrentState", NULL, error);
  g_autoptr (GVariant) logical = NULL;
  int n = 0;

  if (!state)
    return -1;
  logical = g_variant_get_child_value (state, 2);
  for (gsize i = 0; i < g_variant_n_children (logical) && n < max; i++)
    {
      g_autoptr (GVariant) lm = g_variant_get_child_value (logical, i);
      g_autoptr (GVariant) monitors = NULL;
      const char *connector;
      guint transform;

      g_variant_get (lm, "(iidub@a(ssss)@a{sv})", &out[n].x, &out[n].y, &out[n].scale,
                     &transform, &out[n].primary, &monitors, NULL);
      g_variant_get_child (monitors, 0, "(&ssss)", &connector, NULL, NULL, NULL);
      g_strlcpy (out[n].connector, connector, sizeof out[n].connector);
      n++;
    }
  return n;
}

static int
monitor_of (const char *connector)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());

  return meta_monitor_manager_get_monitor_for_connector (meta_backend_get_monitor_manager (backend),
                                                         connector);
}

/* Applies @n logical monitors (temporarily: no confirmation asked), each
 * at its monitor's current mode */
static gboolean
apply_layout (const Placement *placements, int n, GError **error)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autoptr (GVariant) state = display_config ("GetCurrentState", NULL, error);
  g_autoptr (GVariant) monitors = NULL;
  g_autoptr (GVariant) reply = NULL;
  GVariantBuilder logical;
  guint serial;

  if (!state)
    return FALSE;
  g_variant_get_child (state, 0, "u", &serial);
  monitors = g_variant_get_child_value (state, 1);

  g_variant_builder_init (&logical, G_VARIANT_TYPE ("a(iiduba(ssa{sv}))"));
  for (int i = 0; i < n; i++)
    {
      g_autofree char *mode = NULL;
      GVariantBuilder assigned;

      for (gsize m = 0; m < g_variant_n_children (monitors) && !mode; m++)
        {
          g_autoptr (GVariant) monitor = g_variant_get_child_value (monitors, m);
          g_autoptr (GVariant) modes = g_variant_get_child_value (monitor, 1);
          const char *connector;

          g_variant_get_child (monitor, 0, "(&ssss)", &connector, NULL, NULL, NULL);
          if (g_strcmp0 (connector, placements[i].connector) != 0)
            continue;
          for (gsize k = 0; k < g_variant_n_children (modes) && !mode; k++)
            {
              g_autoptr (GVariant) info = g_variant_get_child_value (modes, k);
              g_autoptr (GVariant) props = g_variant_get_child_value (info, 6);
              gboolean current = FALSE;

              g_variant_lookup (props, "is-current", "b", &current);
              if (current || g_variant_n_children (modes) == 1)
                g_variant_get_child (info, 0, "s", &mode);
            }
        }
      if (!mode)
        return test_fail (error, "no current mode for %s", placements[i].connector);

      g_variant_builder_init (&assigned, G_VARIANT_TYPE ("a(ssa{sv})"));
      g_variant_builder_add (&assigned, "(ss@a{sv})", placements[i].connector, mode,
                             g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0));
      g_variant_builder_add (&logical, "(iiduba(ssa{sv}))", placements[i].x, placements[i].y,
                             placements[i].scale, 0, placements[i].primary, &assigned);
    }

  reply = display_config ("ApplyMonitorsConfig",
                          g_variant_new ("(uu@a(iiduba(ssa{sv}))@a{sv})", serial, 1,
                                         g_variant_builder_end (&logical),
                                         g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0)),
                          error);
  if (!reply)
    return FALSE;
  if (meta_display_get_n_monitors (display) != n)
    return test_fail (error, "%d monitors after applying %d", meta_display_get_n_monitors (display), n);
  shell_automation_sleep (SETTLE_MS);
  return TRUE;
}

/* Both windows of a pair in the halves of the work area now */
static gboolean
pair_at (MetaWindow *a, MetaWindow *b, const char *step, GError **error)
{
  FrameWait wa = { a, in_tile (half (FALSE)), FALSE, FALSE };
  FrameWait wb = { b, in_tile (half (TRUE)), FALSE, FALSE };
  MtkRectangle fa, fb;

  if (shell_automation_wait_for (frame_is, &wa, 3000) &&
      shell_automation_wait_for (frame_is, &wb, 3000))
    {
      shoot (step);
      return TRUE;
    }
  meta_window_get_frame_rect (a, &fa);
  meta_window_get_frame_rect (b, &fb);
  return test_fail (error, "%s: the pair is %d,%d %dx%d | %d,%d %dx%d, expected %d,%d %dx%d | "
                    "%d,%d %dx%d", step, fa.x, fa.y, fa.width, fa.height, fb.x, fb.y, fb.width,
                    fb.height, wa.want.x, wa.want.y, wa.want.width, wa.want.height,
                    wb.want.x, wb.want.y, wb.want.width, wb.want.height);
}

/* The pair still resizes as one: the shared edge 40 px right and back */
static gboolean
pair_links (MetaWindow *a, MetaWindow *b, const char *step, GError **error)
{
  MtkRectangle left = in_tile (half (FALSE)), right = in_tile (half (TRUE));
  EdgeWait edges = { a, b, left.x + left.width + 40, right.x + 40 };
  MtkRectangle fa, fb;

  resize_east (a, 40, 4, KEY_LANDING_MS, NULL);
  if (!shell_automation_wait_for (edges_are, &edges, 3000))
    {
      meta_window_get_frame_rect (a, &fa);
      meta_window_get_frame_rect (b, &fb);
      return test_fail (error, "%s: the left window's right edge went to %d (expected %d), "
                        "the right one's left edge to %d (expected %d)", step,
                        fa.x + fa.width, edges.a_right, fb.x, edges.b_left);
    }
  resize_east (a, -40, 4, KEY_LANDING_MS, NULL);
  return pair_at (a, b, step, error);
}

/* A tile is a share of the work area: a gap setting and a monitor going
 * and coming back each fit the pair again, and it still resizes as one */
static gboolean
test_refit (GError **error)
{
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (
    shell_global_get_workspace_manager (shell_global_get ()));
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  MtkRectangle saved = work_area, left = in_tile (half (FALSE)), right = in_tile (half (TRUE));
  int saved_inner = inner_gap, saved_outer = outer_gap;
  Placement before[3], after[2];
  MetaWindow *a, *b, *c;
  gboolean ok;
  int n;

  if (!(a = open_window (200, 150, FALSE, error)) ||
      !press_expect (a, CLUTTER_KEY_Left, "refit-left", &left, error) ||
      !(b = open_window (200, 150, FALSE, error)) ||
      !press_expect (b, CLUTTER_KEY_Right, "refit-right", &right, error))
    return FALSE;

  /* A gap setting, live */
  inner_gap = 8;
  outer_gap = 4;
  g_settings_set_int (tiling, "inner-gap", inner_gap);
  g_settings_set_int (tiling, "outer-gap", outer_gap);
  ok = pair_at (a, b, "refit-gaps", error) && pair_links (a, b, "refit-gaps-resize", error);
  g_settings_reset (tiling, "inner-gap");
  g_settings_reset (tiling, "outer-gap");
  inner_gap = saved_inner;
  outer_gap = saved_outer;
  if (!ok || !pair_at (a, b, "refit-gaps-back", error))
    return FALSE;

  /* Maximized (the title bar's double click) through a gap change, then
   * unmaximized: back in its tile as it is now, not at its old frame */
  meta_window_maximize (a);
  {
    FrameWait mw = { a, { 0, }, TRUE, FALSE };

    if (!shell_automation_wait_for (frame_is, &mw, 3000))
      return test_fail (error, "the tiled window didn't maximize");
  }
  inner_gap = 8;
  g_settings_set_int (tiling, "inner-gap", inner_gap);
  shell_automation_sleep (SETTLE_MS);
  meta_window_unmaximize (a);
  ok = expect_frame (a, in_tile (half (FALSE)), "refit-unmaximized", error);
  g_settings_reset (tiling, "inner-gap");
  inner_gap = saved_inner;
  if (!ok || !pair_at (a, b, "refit-unmaximized-back", error))
    return FALSE;

  n = read_layout (before, 3, error);
  if (n != 3 || before[0].x != 0 || before[1].x <= 0 || before[2].x <= before[1].x)
    return n < 0 ? FALSE : test_fail (error, "expected three monitors side by side, not %d", n);

  /* The pair's monitor gone: halves on the one left; back with it. A
   * window maximized there tiled while it is gone goes back with them */
  if (!(c = open_window (200, 150, TRUE, error)))
    return FALSE;
  if (meta_window_get_monitor (c) != monitor_of (before[0].connector))
    return test_fail (error, "the maximized window opened on monitor %d", meta_window_get_monitor (c));
  after[0] = before[1];
  after[0].x = after[0].y = 0;
  after[0].primary = TRUE;
  after[1] = before[2];
  after[1].x = before[2].x - before[1].x;
  ok = apply_layout (after, 2, error);
  if (ok)
    {
      meta_workspace_get_work_area_for_monitor (ws, monitor_of (before[1].connector), &work_area);
      /* Resized there: still the gone monitor's pair, back with it */
      ok = pair_at (a, b, "refit-monitor-gone", error) &&
           pair_links (a, b, "refit-monitor-gone-resize", error);
      if (ok)
        {
          MtkRectangle gone_left = in_tile (half (FALSE));

          ok = focus (c, error) &&
               press_expect (c, CLUTTER_KEY_Left, "refit-gone-maximized-left", &gone_left, error);
        }
    }
  work_area = saved;
  if (!apply_layout (before, 3, error) || !ok || !pair_at (a, b, "refit-monitor-back", error) ||
      !expect_frame (c, left, "refit-gone-maximized-back", error) ||
      !pair_links (a, b, "refit-monitor-back-resize", error))
    return FALSE;
  meta_window_minimize (c);

  /* Moved to the other monitor by the keys, then the monitors rearranged
   * (the second one put below): it stays in that monitor's column */
  {
    MtkRectangle right_column = in_tile (fraction_area (0.78, 0, 0.22, 1)), m2_column;
    int m2 = monitor_of (before[1].connector);

    meta_workspace_get_work_area_for_monitor (ws, m2, &work_area);
    m2_column = in_tile (fraction_area (0, 0, 0.22, 1));
    work_area = saved;
    if (!focus (b, error) ||
        !press_expect (b, CLUTTER_KEY_Right, "rearrange-right-column", &right_column, error) ||
        !press_expect (b, CLUTTER_KEY_Right, "rearrange-next-monitor", &m2_column, error))
      return FALSE;

    after[0] = before[1];
    after[0].x = 0;
    {
      /* The third one goes where the second was */
      Placement below[3] = { before[0], after[0], before[2] };
      int height = 0;

      /* Below the first monitor's whole height, not its work area's */
      {
        MtkRectangle geometry;

        meta_display_get_monitor_geometry (shell_global_get_display (shell_global_get ()),
                                           monitor_of (before[0].connector), &geometry);
        height = geometry.height;
      }
      below[1].y = height;
      below[2].x = before[1].x;
      ok = apply_layout (below, 3, error);
    }
    if (ok)
      {
        meta_workspace_get_work_area_for_monitor (ws, monitor_of (before[1].connector), &work_area);
        ok = expect_frame (b, in_tile (fraction_area (0, 0, 0.22, 1)), "rearranged", error);
      }
    work_area = saved;
    if (!apply_layout (before, 3, error) || !ok ||
        !expect_frame (b, m2_column, "rearranged-back", error))
      return FALSE;
  }

  meta_window_minimize (a);
  meta_window_minimize (b);
  return TRUE;
}

/* A tile standing in for a monitor that's gone, moved by the user to a
 * third monitor (a drop there, Super+Shift+arrow): that is its home now,
 * and it stays there when the gone monitor comes back */
static gboolean
test_stand_in_moved (GError **error)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (
    shell_global_get_workspace_manager (shell_global_get ()));
  MtkRectangle saved = work_area, left = in_tile (half (FALSE)), right = in_tile (half (TRUE));
  MtkRectangle geometry, third_right;
  g_autoptr (GError) b_error = NULL;
  Placement before[3], gone[2];
  MetaWindow *a, *b;
  gboolean ok, ok_b;

  if (read_layout (before, 3, error) != 3)
    return error && *error ? FALSE : test_fail (error, "expected three monitors");
  if (!(a = open_window (200, 150, FALSE, error)) ||
      !press_expect (a, CLUTTER_KEY_Left, "stand-in-left", &left, error) ||
      !(b = open_window (200, 150, FALSE, error)) ||
      !press_expect (b, CLUTTER_KEY_Right, "stand-in-right", &right, error))
    return FALSE;

  /* The first monitor gone: both stand in on the second */
  meta_display_get_monitor_geometry (display, monitor_of (before[1].connector), &geometry);
  gone[0] = before[1];
  gone[0].x = gone[0].y = 0;
  gone[0].primary = TRUE;
  gone[1] = before[2];
  gone[1].x = geometry.width;
  if (!apply_layout (gone, 2, error))
    return FALSE;
  meta_workspace_get_work_area_for_monitor (ws, monitor_of (before[1].connector), &work_area);
  ok = pair_at (a, b, "stand-in-gone", error);

  /* One dropped on the third monitor's right edge, the other moved there
   * by Super+Shift+Right */
  meta_workspace_get_work_area_for_monitor (ws, monitor_of (before[2].connector), &work_area);
  third_right = in_tile (half (TRUE));
  if (ok)
    {
      drag_to (a, work_area.x + work_area.width - 2, work_area.y + work_area.height / 2);
      ok = expect_frame (a, third_right, "stand-in-dropped-third", error) && focus (b, error);
    }
  if (ok)
    {
      super_shift (CLUTTER_KEY_Right);
      shell_automation_sleep (SETTLE_MS);
      ok = meta_window_get_monitor (b) == monitor_of (before[2].connector) ||
           test_fail (error, "Super+Shift+Right left the stand-in on monitor %d", meta_window_get_monitor (b));
    }

  /* The first monitor back: both stay on the third */
  work_area = saved;
  if (!apply_layout (before, 3, error) || !ok)
    return FALSE;
  meta_workspace_get_work_area_for_monitor (ws, monitor_of (before[2].connector), &work_area);
  third_right = in_tile (half (TRUE));
  ok = expect_frame (a, third_right, "stand-in-dropped-stays", error);
  ok_b = expect_frame (b, third_right, "stand-in-moved-stays", &b_error);
  work_area = saved;
  if (!ok_b)
    {
      if (ok)
        g_propagate_error (error, g_steal_pointer (&b_error));
      else
        g_prefix_error (error, "%s; ", b_error->message);
      return FALSE;
    }
  meta_window_minimize (a);
  meta_window_minimize (b);
  return ok;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterSeat *seat = clutter_backend_get_default_seat (
    clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (global)))));
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (shell_global_get_workspace_manager (global));
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  MtkRectangle own, left, right, lt, lb, rb, centre, a_frame, b_frame, m2_left;
  MtkRectangle left_column, right_column, m2_left_column, m2_centre, m2_work_area, saved_work_area;
  MetaWindow *a, *b, *m;
  EdgeWait edges;
  GapWatch gap;

  if (!g_settings_get_boolean (tiling, "enabled") || !g_settings_get_boolean (tiling, "keyboard"))
    return test_fail (error, "tiling or its keyboard moves are off by default");
  inner_gap = g_settings_get_int (tiling, "inner-gap");
  outer_gap = g_settings_get_int (tiling, "outer-gap");

  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);
  pointer = clutter_seat_create_virtual_device (seat, CLUTTER_POINTER_DEVICE);

  /* Small enough minimum sizes for the layout's narrow tiles; the
   * windows' own size is their content's */
  shell_automation_create_test_window (200, 150, FALSE, FALSE, FALSE, FALSE);
  shell_automation_create_test_window (200, 150, FALSE, FALSE, FALSE, FALSE);
  shell_automation_create_test_window (200, 150, FALSE, TRUE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  /* The pointer starts in the hot corner: take it out before the overview
   * is left, or its first move opens the overview again */
  clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), 640, 400);
  shell_automation_sleep (KEY_LANDING_MS);
  shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview never hid");
  shell_automation_sleep (SETTLE_MS);

  a = find_window (0);
  b = find_window (1);
  m = find_maximized ();
  if (!a || !b || !m)
    {
      g_autoptr (GList) actors = shell_global_get_window_actors (global);
      g_autoptr (GString) seen = g_string_new (NULL);

      for (GList *l = actors; l; l = l->next)
        {
          MetaWindow *window = meta_window_actor_get_meta_window (l->data);
          MtkRectangle frame;

          meta_window_get_frame_rect (window, &frame);
          g_string_append_printf (seen, " %dx%d%s", frame.width, frame.height,
                                  meta_window_is_maximized (window) ? " (maximized)" : "");
        }
      return test_fail (error, "the test windows weren't found; there are:%s", seen->str);
    }

  meta_workspace_get_work_area_for_monitor (ws, 1, &work_area);
  m2_work_area = work_area;
  m2_left_column = in_tile (fraction_area (0, 0, 0.22, 1));
  m2_centre = in_tile (fraction_area (0.22, 0, 0.56, 1));
  m2_left = in_tile (half (FALSE));
  meta_workspace_get_work_area_for_monitor (ws, 0, &work_area);
  saved_work_area = work_area;
  left = in_tile (half (FALSE));
  right = in_tile (half (TRUE));
  lt = in_tile (fraction_area (0, 0, 0.22, 0.5));
  lb = in_tile (fraction_area (0, 0.5, 0.22, 0.5));
  left_column = in_tile (fraction_area (0, 0, 0.22, 1));
  centre = in_tile (fraction_area (0.22, 0, 0.56, 1));
  rb = in_tile (fraction_area (0.78, 0.5, 0.22, 0.5));
  right_column = in_tile (fraction_area (0.78, 0, 0.22, 1));

  if (!focus (a, error))
    return FALSE;
  meta_window_get_frame_rect (a, &own);
  shoot ("floating");

  /* Not tiled: Down does nothing, Left/Right give halves, Up maximizes */
  if (!press_expect (a, CLUTTER_KEY_Down, "floating-down", &own, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "floating-left", &left, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "left-half-down", &own, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "floating-right", &right, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "right-half-down", &own, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "floating-up", NULL, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "maximized-up", NULL, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "maximized-down", &own, error))
    return FALSE;

  /* Halves, then Left/Right pick a column and keep the rows (the whole
   * column for a full-height window), and Up/Down walk the column top <->
   * whole <-> bottom; the opposite key undoes each step */
  if (!press_expect (a, CLUTTER_KEY_Left, "to-left-half", &left, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "left-half-right", &right, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "right-half-left", &left, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "left-half-left", &left_column, error) ||
      !nudge_press (a, CLUTTER_KEY_Left, "left-column-left", error) ||
      !press_expect (a, CLUTTER_KEY_Right, "left-column-right", &centre, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "centre-left", &left_column, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "left-column-up", &lt, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "left-top-down", &left_column, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "left-column-down", &lb, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "left-bottom-up", &left_column, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "left-column-down-again", &lb, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "left-bottom-right", &centre, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "centre-left-keeps-row", &lb, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "left-bottom-right-again", &centre, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "centre-right-keeps-row", &rb, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "right-bottom-left", &centre, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "centre-down", &own, error))
    return FALSE;

  /* Up past the top maximizes, Down comes back to the tile, then restores */
  if (!press_expect (a, CLUTTER_KEY_Left, "to-left-half-again", &left, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "to-left-column", &left_column, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "to-left-top", &lt, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "left-top-up", NULL, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "unmaximize-to-left-top", &lt, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "left-top-right", &centre, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "centre-up", NULL, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "unmaximize-to-centre", &centre, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "centre-restore", &own, error))
    return FALSE;

  /* Past the monitor's edge: the facing column on the next monitor, and
   * back */
  if (!press_expect (a, CLUTTER_KEY_Right, "to-right-half", &right, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "right-half-right", &right_column, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "to-next-monitor", &m2_left_column, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "back-from-next-monitor", &right_column, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "right-column-down", &rb, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "right-bottom-restore", &own, error))
    return FALSE;

  /* Moved to the other monitor by the compositor (Super+Shift+Right): the
   * tile it fills there is where the keys go on from */
  if (!press_expect (a, CLUTTER_KEY_Left, "to-left-half-before-move", &left, error))
    return FALSE;
  super_shift (CLUTTER_KEY_Right);
  shell_automation_sleep (SETTLE_MS);
  /* A gap setting then fits it again where it is now, not on the
   * monitor it came from */
  if (!gap_change_keeps (a, &m2_work_area, &saved_work_area, "moved-gap", error))
    return FALSE;
  if (!press_expect (a, CLUTTER_KEY_Left, "moved-half-left", &m2_left_column, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "moved-column-right", &m2_centre, error) ||
      !press_expect_size (a, CLUTTER_KEY_Down, "moved-restore", own.width, own.height, error))
    return FALSE;
  super_shift (CLUTTER_KEY_Left);
  shell_automation_sleep (SETTLE_MS);
  if (!press_expect (a, CLUTTER_KEY_Left, "back-to-left-half", &left, error) ||
      !press_expect_size (a, CLUTTER_KEY_Down, "back-restore", own.width, own.height, error))
    return FALSE;
  meta_window_get_frame_rect (a, &own);

  /* Maximized with Super+Up, then a half: Down gives its own size back */
  if (!press_expect (a, CLUTTER_KEY_Up, "maximize-again", NULL, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "maximized-right", &right, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "maximized-half-down", &own, error))
    return FALSE;

  /* Tile moves animate as the compositor's maximize does: a resize and a
   * plain move */
  if (!animated_press (a, CLUTTER_KEY_Left, "animated-left", &left, error) ||
      !animated_press (a, CLUTTER_KEY_Right, "animated-right", &right, error) ||
      !press_expect (a, CLUTTER_KEY_Right, "to-right-column", &right_column, error) ||
      !animated_press (a, CLUTTER_KEY_Right, "animated-next-monitor", &m2_left_column, error) ||
      !animated_press (a, CLUTTER_KEY_Left, "animated-monitor-back", &right_column, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "after-animations", &rb, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "after-animations-restore", &own, error) ||
      !test_keys_during_animation (a, &lb, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "fast-keys-restore", &own, error) ||
      !press_expect (a, CLUTTER_KEY_Up, "maximize-for-animation", NULL, error) ||
      !animated_press (a, CLUTTER_KEY_Left, "animated-maximized-left", &left, error) ||
      !press_expect (a, CLUTTER_KEY_Down, "animated-maximized-restore", &own, error))
    return FALSE;

  /* Maximized from the start, its own size unknown: a half, and Down gives
   * it the size it has unmaximized (the same content as the others) */
  if (!focus (m, error) ||
      !press_expect (m, CLUTTER_KEY_Left, "started-maximized-left", &left, error) ||
      !press_expect_size (m, CLUTTER_KEY_Down, "started-maximized-restore", own.width, own.height, error))
    return FALSE;
  meta_window_minimize (m);

  /* Two halves side by side, then one resized: the other follows */
  if (!focus (a, error) ||
      !press_expect (a, CLUTTER_KEY_Left, "pair-left", &left, error) ||
      !focus (b, error) ||
      !press_expect (b, CLUTTER_KEY_Right, "pair-right", &right, error))
    return FALSE;

  /* The gap is the same on every frame, slow and fast */
  watch_gap (&gap, a, b);
  resize_east (a, 100, 5, KEY_LANDING_MS, "pair-resizing");
  if (!gap_held (&gap, "pair-resize", error))
    return FALSE;
  watch_gap (&gap, a, b);
  resize_east (a, -40, 20, 8, "pair-resizing-fast");
  if (!gap_held (&gap, "pair-resize-fast", error))
    return FALSE;
  watch_gap (&gap, a, b);
  resize_east (a, 40, 20, 8, NULL);
  if (!gap_held (&gap, "pair-resize-fast-back", error))
    return FALSE;
  edges = (EdgeWait) { a, b, left.x + left.width + 100, right.x + 100 };
  if (!shell_automation_wait_for (edges_are, &edges, 3000))
    {
      meta_window_get_frame_rect (a, &a_frame);
      meta_window_get_frame_rect (b, &b_frame);
      return test_fail (error, "resizing the left window by 100 px left its right edge at %d "
                        "(expected %d) and the right window's left edge at %d (expected %d)",
                        a_frame.x + a_frame.width, edges.a_right, b_frame.x, edges.b_left);
    }
  meta_window_get_frame_rect (b, &b_frame);
  test_expect_equal (error, b_frame.x + b_frame.width, right.x + right.width,
                     "the right window's right edge");
  if (shell_overview_get_visible (shell_overview_get_default ()))
    return test_fail (error, "the overview opened during the resize");
  shoot ("pair-resized");
  meta_window_minimize (a);
  meta_window_minimize (b);

  if (!test_pair_bounded (&left, &right, error) ||
      !test_key_resize_pair (&left, &right, error) ||
      !test_close_mid_resize (&left, &right, error) ||
      !test_min_size (&left, &right, &m2_left, error) ||
      !test_child_window (&left, error) ||
      !test_drag_from_maximized (&left, own.width, own.height, error) ||
      !test_quarters (error) ||
      !test_round_trip_to_narrow (&right, &right_column, &m2_left, error) ||
      !test_slow_client (&left, error) ||
      !test_compositor_half (&right, error) ||
      !test_refit (error) ||
      !test_stand_in_moved (error) ||
      !test_drag_unmoved (error) ||
      !test_moved_unmaximize (&m2_work_area, error) ||
      !test_fits_during_wait (error) ||
      !test_late_unmaximize (error) ||
      !test_x11_size_steps (&left, &left_column, error) ||
      /* Last: it kills the helper's windows */
      !test_close_while_waiting (error))
    return FALSE;

  return TRUE;
}
