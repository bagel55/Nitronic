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
 * Two windows on the two halves are then resized at their shared edge:
 * the other follows. Then: a window too wide for a column at its minimum
 * size skips the columns (halves instead, on this monitor and the next),
 * and one too wide for a half isn't tiled; a child window tiles like any
 * other; a maximized window dragged by its titlebar to the left edge takes
 * the left half and Super+Down gives it its own size; last, a maximized
 * window whose client is stopped is closed while the shell waits for its
 * unmaximized size. With OSD_TEST_OUT set it saves a screenshot after
 * each key (tiling-NN-<step>.png). */
#include <math.h>
#include <signal.h>

#include <clutter/clutter.h>
#include <meta/display.h>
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

/* Super+@keyval with animations on: the window eases (a resize scales, a
 * move slides) and ends unscaled at @want */
static gboolean
animated_press (MetaWindow         *window,
                guint               keyval,
                const char         *step,
                const MtkRectangle *want,
                GError            **error)
{
  StSettings *settings = st_settings_get ();
  ClutterActor *actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  FrameWait w = { window, *want, FALSE, FALSE };
  gboolean eased;

  shell_automation_wait_test_windows ();
  st_settings_uninhibit_animations (settings);
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), CLUTTER_KEY_Super_L,
                                              CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              CLUTTER_KEY_STATE_RELEASED);
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), CLUTTER_KEY_Super_L,
                                              CLUTTER_KEY_STATE_RELEASED);
  eased = shell_automation_wait_for (actor_easing, actor, 1000);
  shell_automation_wait_for (actor_still, actor, 3000);
  st_settings_inhibit_animations (settings);

  if (!eased)
    return test_fail (error, "%s: the window moved without animating", step);
  if (!actor_still (actor))
    return test_fail (error, "%s: the window stayed scaled or offset", step);
  if (!shell_automation_wait_for (frame_is, &w, 3000))
    return test_fail (error, "%s: the animation left the window off its tile", step);
  shoot (step);
  return TRUE;
}

static gboolean
focus_is (gpointer data)
{
  return meta_display_get_focus_window (shell_global_get_display (shell_global_get ())) == data;
}

static gboolean
focus (MetaWindow *window, GError **error)
{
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

/* Drags @window's right edge @dx pixels with the pointer, as a user
 * resizing it from its border does */
static void
resize_east (MetaWindow *window, int dx)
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
  for (int i = 1; i <= 5; i++)
    {
      clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (),
                                                           pos.x + dx * i / 5, pos.y);
      shell_automation_sleep (KEY_LANDING_MS);
    }
  shoot ("pair-resizing");
  /* A press ends a grab begun without a button held (as from the window menu) */
  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY, CLUTTER_BUTTON_STATE_PRESSED);
  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY, CLUTTER_BUTTON_STATE_RELEASED);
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

  shell_automation_create_test_child_window (200, 150);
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
  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY, CLUTTER_BUTTON_STATE_PRESSED);
  clutter_virtual_input_device_notify_button (pointer, g_get_monotonic_time (),
                                              CLUTTER_BUTTON_PRIMARY, CLUTTER_BUTTON_STATE_RELEASED);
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

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterSeat *seat = clutter_backend_get_default_seat (
    clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (global)))));
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (shell_global_get_workspace_manager (global));
  g_autoptr (GSettings) tiling = g_settings_new ("io.github.bagel55.Nitronic.Shell.tiling");
  MtkRectangle own, left, right, lt, lb, rb, centre, a_frame, b_frame, m2_left;
  MtkRectangle left_column, right_column, m2_left_column, m2_centre;
  MetaWindow *a, *b, *m;
  EdgeWait edges;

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
  m2_left_column = in_tile (fraction_area (0, 0, 0.22, 1));
  m2_centre = in_tile (fraction_area (0.22, 0, 0.56, 1));
  m2_left = in_tile (half (FALSE));
  meta_workspace_get_work_area_for_monitor (ws, 0, &work_area);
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
      !press_expect (a, CLUTTER_KEY_Left, "left-column-left", &left_column, error) ||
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
      !press_expect (a, CLUTTER_KEY_Down, "after-animations-restore", &own, error))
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

  resize_east (a, 100);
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

  if (!test_min_size (&left, &right, &m2_left, error) ||
      !test_child_window (&left, error) ||
      !test_drag_from_maximized (&left, own.width, own.height, error) ||
      !test_close_while_waiting (error))
    return FALSE;

  return TRUE;
}
