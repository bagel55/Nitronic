/*
 * Copyright (C) 2026 Red Hat Inc.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "config.h"

#include <X11/Xatom.h>

#include "backends/meta-virtual-monitor.h"
#include "compositor/meta-surface-actor.h"
#include "compositor/meta-window-actor-private.h"
#include "compositor/compositor-private.h"
#include "compositor/meta-window-drag.h"
#include "core/window-private.h"
#include "meta-test/meta-context-test.h"
#include "meta/compositor.h"
#include "meta/display.h"
#include "tests/meta-ref-test.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-x11-test-utils.h"
#include "x11/meta-x11-display-private.h"
#include "x11/window-x11.h"

static MetaContext *test_context;
static MetaVirtualMonitor *virtual_monitor;

static MetaWindow *
wait_for_property (const char *title,
                   Atom        atom)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaX11Display *x11_display = meta_display_get_x11_display (display);
  Display *xdisplay = meta_x11_display_get_xdisplay (x11_display);

  while (TRUE)
    {
      MetaWindow *window;
      Window xwindow;
      int status;
      Atom actual_type;
      int actual_format;
      unsigned long nitems, bytes_after;
      unsigned char *prop;

      window = meta_find_window_from_title (test_context, title);
      if (!window)
        goto retry;

      xwindow = meta_window_x11_get_xwindow (window);

      status = XGetWindowProperty (xdisplay, xwindow, atom, 0, 1, False,
                                   XA_CARDINAL, &actual_type, &actual_format,
                                   &nitems, &bytes_after, &prop);

      g_clear_pointer (&prop, XFree);
      if (status == Success && actual_type == XA_CARDINAL)
        return window;

retry:
      g_main_context_iteration (NULL, TRUE);
    }
}

static void
wait_for_surface_actor (MetaWindow *window)
{
  MetaWindowActor *window_actor;

  window_actor = meta_window_actor_from_window (window);
  g_assert_nonnull (window_actor);
  while (TRUE)
    {
      MetaSurfaceActor *surface_actor;

      surface_actor = meta_window_actor_get_surface (window_actor);
      if (surface_actor)
        break;

      g_main_context_iteration (NULL, TRUE);
    }
}

static void
meta_test_x11_allow_commits_race (void)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaRenderer *renderer = meta_backend_get_renderer (backend);
  GList *views;
  MetaX11TestClient *test_client;
  MetaX11Display *x11_display = NULL;
  Display *xdisplay;
  Atom test_done_atom;
  MetaWindow *window;
  MtkRectangle rect;

  test_client = meta_x11_test_client_new_with_args (test_context,
                                                    "xwayland-allow-commits-test",
                                                    NULL);

  while (TRUE)
    {
      x11_display = meta_display_get_x11_display (display);
      if (x11_display)
        break;

      g_main_context_iteration (NULL, TRUE);
    }

  xdisplay = meta_x11_display_get_xdisplay (x11_display);
  test_done_atom = XInternAtom (xdisplay, "_TEST_DONE", False);

  window = wait_for_property ("xwayland-allow-commits-test", test_done_atom);
  meta_wait_for_window_shown (window);
  meta_wait_for_effects (window);
  wait_for_surface_actor (window);
  meta_wait_for_window_shown (window);
  meta_wait_for_effects (window);

  meta_window_get_frame_rect (window, &rect);

  views = meta_renderer_get_views (renderer);
  g_assert_cmpint (g_list_length (views), ==, 1);

  meta_ref_test_verify_view (CLUTTER_STAGE_VIEW (views->data),
                             g_test_get_path (), 0,
                             meta_ref_test_determine_ref_test_flag ());

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

static long
get_cardinal (MetaWindow *window,
              Atom        atom)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  Display *xdisplay =
    meta_x11_display_get_xdisplay (meta_display_get_x11_display (display));
  Atom actual_type;
  int actual_format;
  unsigned long nitems, bytes_after;
  unsigned char *prop = NULL;
  long value = -1;

  if (XGetWindowProperty (xdisplay, meta_window_x11_get_xwindow (window),
                          atom, 0, 1, False, XA_CARDINAL, &actual_type,
                          &actual_format, &nitems, &bytes_after,
                          &prop) == Success &&
      actual_type == XA_CARDINAL && nitems == 1)
    value = *(long *) prop;

  g_clear_pointer (&prop, XFree);
  return value;
}

static void
set_true (gpointer data)
{
  *(gboolean *) data = TRUE;
}

static void
run_for_ms (unsigned int ms)
{
  gboolean done = FALSE;

  g_timeout_add_once (ms, set_true, &done);
  while (!done)
    g_main_context_iteration (NULL, TRUE);
}

static MetaX11TestClient *
start_sync_frames_client (const char  *mode,
                          const char  *title,
                          MetaWindow **out_window)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaX11TestClient *test_client;
  MetaWindow *window;

  test_client = meta_x11_test_client_new_with_args (test_context,
                                                    "xwayland-sync-frames",
                                                    mode, NULL);
  while (!meta_display_get_x11_display (display))
    g_main_context_iteration (NULL, TRUE);

  window = meta_wait_for_client_window (test_context, title);
  meta_wait_for_window_shown (window);
  meta_wait_for_effects (window);
  wait_for_surface_actor (window);

  *out_window = window;
  return test_client;
}

typedef struct
{
  MetaWindowActor *window_actor;
  int painted;
  int mismatched;
} PaintWatch;

static void
on_after_paint (ClutterStage     *stage,
                ClutterStageView *view,
                ClutterFrame     *frame,
                PaintWatch       *watch)
{
  MetaSurfaceActor *surface = meta_window_actor_get_surface (watch->window_actor);
  float window_width, window_height, surface_width, surface_height;

  if (!surface || !clutter_actor_is_mapped (CLUTTER_ACTOR (watch->window_actor)))
    return;

  clutter_actor_get_size (CLUTTER_ACTOR (watch->window_actor),
                          &window_width, &window_height);
  clutter_actor_get_size (CLUTTER_ACTOR (surface),
                          &surface_width, &surface_height);

  watch->painted++;
  if (window_width != surface_width || window_height != surface_height)
    {
      g_test_message ("Painted the window at %gx%g with a %gx%g buffer",
                      window_width, window_height,
                      surface_width, surface_height);
      watch->mismatched++;
    }
}

/*
 * A client grows itself inside a sync-counter frame: the frame ends
 * while Xwayland still holds the grown buffer back. No painted frame
 * may pair the new size with the old buffer.
 */
static void
meta_test_x11_sync_frame_resize (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  MetaDisplay *display = meta_context_get_display (test_context);
  Display *xdisplay =
    meta_x11_display_get_xdisplay (meta_display_get_x11_display (display));
  MetaX11TestClient *test_client;
  MetaWindow *window;
  MetaSurfaceActor *surface;
  PaintWatch watch = { 0 };
  gulong handler_id;
  long go = 1;
  float width = 0, height = 0;

  test_client = start_sync_frames_client ("resize",
                                          "xwayland-sync-frames-resize",
                                          &window);
  watch.window_actor = meta_window_actor_from_window (window);

  surface = meta_window_actor_get_surface (watch.window_actor);
  while (width != 100)
    {
      clutter_actor_get_size (CLUTTER_ACTOR (surface), &width, &height);
      g_main_context_iteration (NULL, TRUE);
    }
  meta_wait_for_paint (stage);

  handler_id = g_signal_connect (stage, "after-paint",
                                 G_CALLBACK (on_after_paint), &watch);

  XChangeProperty (xdisplay, meta_window_x11_get_xwindow (window),
                   XInternAtom (xdisplay, "_TEST_GO", False),
                   XA_CARDINAL, 32, PropModeReplace,
                   (unsigned char *) &go, 1);
  XFlush (xdisplay);

  while (width != 300 || height != 300)
    {
      surface = meta_window_actor_get_surface (watch.window_actor);
      clutter_actor_get_size (CLUTTER_ACTOR (surface), &width, &height);
      g_main_context_iteration (NULL, TRUE);
    }
  meta_wait_for_paint (stage);
  meta_wait_for_paint (stage);

  g_clear_signal_handler (&handler_id, stage);

  g_test_message ("%d paints, %d with the wrong buffer",
                  watch.painted, watch.mismatched);
  g_assert_cmpint (watch.painted, >, 0);
  g_assert_cmpint (watch.mismatched, ==, 0);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

static void
get_actor_rect (ClutterActor *actor,
                MtkRectangle *rect)
{
  float x, y, width, height;

  clutter_actor_get_position (actor, &x, &y);
  clutter_actor_get_size (actor, &width, &height);
  *rect = MTK_RECTANGLE_INIT ((int) x, (int) y, (int) width, (int) height);
}

/* Until the actor shows the window's geometry with a buffer to match */
static void
wait_for_settled (MetaWindow *window)
{
  MetaWindowActor *window_actor = meta_window_actor_from_window (window);
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));

  int64_t deadline = g_get_monotonic_time () + 5 * G_USEC_PER_SEC;

  while (TRUE)
    {
      MetaSurfaceActor *surface = meta_window_actor_get_surface (window_actor);
      MtkRectangle buffer_rect, actor_rect;
      float width, height;

      meta_window_get_buffer_rect (window, &buffer_rect);
      get_actor_rect (CLUTTER_ACTOR (window_actor), &actor_rect);
      clutter_actor_get_size (CLUTTER_ACTOR (surface), &width, &height);

      if (mtk_rectangle_equal (&buffer_rect, &actor_rect) &&
          width == buffer_rect.width && height == buffer_rect.height)
        break;

      if (g_get_monotonic_time () > deadline)
        g_error ("Never settled: window %dx%d+%d+%d, actor %dx%d+%d+%d, "
                 "buffer %gx%g",
                 buffer_rect.width, buffer_rect.height,
                 buffer_rect.x, buffer_rect.y,
                 actor_rect.width, actor_rect.height,
                 actor_rect.x, actor_rect.y, width, height);

      run_for_ms (10);
    }

  meta_wait_for_paint (stage);
  meta_wait_for_paint (stage);
}

/*
 * The compositor maximizes a GTK-style client: no sync request, so the
 * client lays the new size out with its counter even and paints it a
 * frame later. No painted frame may pair the new size with the old
 * buffer.
 */
static void
meta_test_x11_sync_frame_maximize (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  MetaX11TestClient *test_client;
  MetaWindow *window;
  PaintWatch watch = { 0 };
  MtkRectangle rect;
  gulong handler_id;

  test_client = start_sync_frames_client ("resize",
                                          "xwayland-sync-frames-resize",
                                          &window);
  watch.window_actor = meta_window_actor_from_window (window);
  wait_for_settled (window);

  handler_id = g_signal_connect (stage, "after-paint",
                                 G_CALLBACK (on_after_paint), &watch);
  meta_window_maximize (window);
  wait_for_settled (window);
  g_clear_signal_handler (&handler_id, stage);

  meta_window_get_buffer_rect (window, &rect);
  g_test_message ("Maximized to %dx%d: %d paints, %d with the wrong buffer",
                  rect.width, rect.height, watch.painted, watch.mismatched);
  g_assert_cmpint (rect.width, >, 100);
  g_assert_cmpint (watch.painted, >, 0);
  g_assert_cmpint (watch.mismatched, ==, 0);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

/*
 * The size changes again while the window waits for its buffer of the
 * first change (maximize, then unmaximize before the client paints):
 * the wait follows the latest size, and no paint pairs either size with
 * another size's buffer.
 */
static void
meta_test_x11_sync_frame_resize_during_hold (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  MetaX11TestClient *test_client;
  MetaWindow *window;
  PaintWatch watch = { 0 };
  MtkRectangle rect;
  gulong handler_id;

  test_client = start_sync_frames_client ("resize",
                                          "xwayland-sync-frames-resize",
                                          &window);
  watch.window_actor = meta_window_actor_from_window (window);
  wait_for_settled (window);

  handler_id = g_signal_connect (stage, "after-paint",
                                 G_CALLBACK (on_after_paint), &watch);
  meta_window_maximize (window);
  meta_window_unmaximize (window);
  wait_for_settled (window);
  g_clear_signal_handler (&handler_id, stage);

  meta_window_get_buffer_rect (window, &rect);
  g_test_message ("Back to %dx%d: %d paints, %d with the wrong buffer",
                  rect.width, rect.height, watch.painted, watch.mismatched);
  g_assert_cmpint (rect.width, ==, 100);
  g_assert_cmpint (watch.mismatched, ==, 0);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

/*
 * An interactive resize from the left edge, each step answered by the
 * client through its sync counter and painted a frame later. No painted
 * frame pairs a size with another size's buffer, the window follows the
 * pointer to the end (a step waiting on the client must not stall the
 * drag), and its left edge moves with its size.
 */
static void
meta_test_x11_sync_frame_drag (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterBackend *clutter_backend = meta_backend_get_clutter_backend (backend);
  ClutterSeat *seat = clutter_backend_get_default_seat (clutter_backend);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  g_autoptr (ClutterVirtualInputDevice) virtual_pointer = NULL;
  MetaCompositor *compositor;
  MetaX11TestClient *test_client;
  MetaWindow *window;
  PaintWatch watch = { 0 };
  MtkRectangle start, rect, actor_rect;
  graphene_point_t origin;
  gulong handler_id;
  int i;

  virtual_pointer = clutter_seat_create_virtual_device (seat,
                                                        CLUTTER_POINTER_DEVICE);
  test_client = start_sync_frames_client ("resize",
                                          "xwayland-sync-frames-resize",
                                          &window);
  compositor = window->display->compositor;
  watch.window_actor = meta_window_actor_from_window (window);
  wait_for_settled (window);
  meta_window_get_frame_rect (window, &start);

  origin = GRAPHENE_POINT_INIT (start.x + 1, start.y + start.height / 2.0f);
  clutter_virtual_input_device_notify_absolute_motion (virtual_pointer,
                                                       g_get_monotonic_time (),
                                                       origin.x, origin.y);
  meta_flush_input (test_context);

  handler_id = g_signal_connect (stage, "after-paint",
                                 G_CALLBACK (on_after_paint), &watch);

  g_assert_true (meta_window_begin_grab_op (window,
                                            META_GRAB_OP_RESIZING_W,
                                            clutter_backend_get_pointer_sprite (clutter_backend,
                                                                                stage),
                                            meta_display_get_current_time_roundtrip (window->display),
                                            &origin));

  for (i = 1; i <= 8; i++)
    {
      clutter_virtual_input_device_notify_absolute_motion (virtual_pointer,
                                                           g_get_monotonic_time (),
                                                           origin.x - 10 * i,
                                                           origin.y);
      meta_flush_input (test_context);
      run_for_ms (20);
    }

  /* The last step lands once the client has answered the ones before */
  while (TRUE)
    {
      meta_window_get_frame_rect (window, &rect);
      if (rect.width == start.width + 80)
        break;
      g_main_context_iteration (NULL, TRUE);
    }
  wait_for_settled (window);
  meta_window_drag_end (meta_compositor_get_current_window_drag (compositor));
  g_clear_signal_handler (&handler_id, stage);

  get_actor_rect (CLUTTER_ACTOR (watch.window_actor), &actor_rect);
  g_test_message ("Dragged to %dx%d at %d: %d paints, %d with the wrong buffer",
                  rect.width, rect.height, rect.x,
                  watch.painted, watch.mismatched);
  g_assert_cmpint (rect.x, ==, start.x - 80);
  g_assert_cmpint (actor_rect.x, ==, rect.x);
  g_assert_cmpint (actor_rect.width, ==, rect.width);
  g_assert_cmpint (watch.painted, >, 0);
  g_assert_cmpint (watch.mismatched, ==, 0);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

/*
 * An override-redirect popup (a menu, a tooltip) resized after it was
 * mapped, as Unity's editor does: the X server resizes it at once and
 * the client paints the new size a frame later. No painted frame may
 * pair the new size with the old buffer.
 */
static void
meta_test_x11_popup_resize (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaX11TestClient *test_client;
  MetaWindow *window = NULL;
  PaintWatch watch = { 0 };
  Display *xdisplay;
  gulong handler_id;
  long go = 1;

  test_client = meta_x11_test_client_new_with_args (test_context,
                                                    "xwayland-sync-frames",
                                                    "popup", NULL);
  while (!window)
    {
      g_autoptr (GList) windows = NULL;
      GList *l;

      g_main_context_iteration (NULL, TRUE);
      if (!meta_display_get_x11_display (display))
        continue;

      windows = meta_display_list_all_windows (display);
      for (l = windows; l; l = l->next)
        {
          MetaWindow *candidate = l->data;

          if (candidate->override_redirect &&
              g_strcmp0 (meta_window_get_title (candidate),
                         "xwayland-sync-frames-popup") == 0)
            window = candidate;
        }
    }
  xdisplay = meta_x11_display_get_xdisplay (meta_display_get_x11_display (display));

  wait_for_surface_actor (window);
  watch.window_actor = meta_window_actor_from_window (window);
  wait_for_settled (window);

  handler_id = g_signal_connect (stage, "after-paint",
                                 G_CALLBACK (on_after_paint), &watch);
  XChangeProperty (xdisplay, meta_window_x11_get_xwindow (window),
                   XInternAtom (xdisplay, "_TEST_GO", False),
                   XA_CARDINAL, 32, PropModeReplace,
                   (unsigned char *) &go, 1);
  XFlush (xdisplay);

  while (TRUE)
    {
      MtkRectangle rect;

      meta_window_get_buffer_rect (window, &rect);
      if (rect.width == 300)
        break;
      g_main_context_iteration (NULL, TRUE);
    }
  wait_for_settled (window);
  g_clear_signal_handler (&handler_id, stage);

  g_test_message ("%d paints, %d with the wrong buffer",
                  watch.painted, watch.mismatched);
  g_assert_cmpint (watch.painted, >, 0);
  g_assert_cmpint (watch.mismatched, ==, 0);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

static long
frames_in_ms (MetaWindow   *window,
              Atom          frames_atom,
              unsigned int  ms)
{
  long start = get_cardinal (window, frames_atom);

  run_for_ms (ms);
  return get_cardinal (window, frames_atom) - start;
}

/*
 * A client that draws a frame each time the compositor says the last one
 * was drawn (GTK's frame clock) keeps its pace while the window is shown
 * only through a clone, as in the overview's window previews.
 */
static void
meta_test_x11_sync_frame_clone_pacing (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterActor *stage = meta_backend_get_stage (backend);
  MetaDisplay *display = meta_context_get_display (test_context);
  Display *xdisplay =
    meta_x11_display_get_xdisplay (meta_display_get_x11_display (display));
  MetaCompositor *compositor = meta_display_get_compositor (display);
  ClutterActor *window_group = meta_compositor_get_window_group (compositor);
  MetaX11TestClient *test_client;
  MetaWindow *window;
  ClutterActor *clone;
  Atom frames_atom = XInternAtom (xdisplay, "_TEST_FRAMES", False);
  long shown, cloned, hidden;

  test_client = start_sync_frames_client ("paced",
                                          "xwayland-sync-frames-paced",
                                          &window);
  run_for_ms (200);

  shown = frames_in_ms (window, frames_atom, 1000);

  clutter_actor_hide (window_group);
  clone = clutter_clone_new (CLUTTER_ACTOR (meta_window_actor_from_window (window)));
  clutter_actor_set_position (clone, 400, 300);
  clutter_actor_add_child (stage, clone);
  run_for_ms (200);
  cloned = frames_in_ms (window, frames_atom, 1000);

  clutter_actor_destroy (clone);
  run_for_ms (200);
  hidden = frames_in_ms (window, frames_atom, 1000);
  clutter_actor_show (window_group);

  g_test_message ("Frames per second: shown %ld, through a clone %ld, hidden %ld",
                  shown, cloned, hidden);
  g_assert_cmpint (shown, >, 30);
  /* The headless frame clock isn't paced, so only compare roughly: well
   * above the fallback timer's pace (one frame per six refreshes) that a
   * window gets when nothing shows it. The hidden count is only logged:
   * a window seen nowhere may stall, as upstream allows. */
  g_assert_cmpint (cloned * 2, >=, shown);
  g_assert_cmpint (hidden, <, cloned);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

static void
meta_test_x11_user_position (void)
{
  MetaDisplay *display = meta_context_get_display (test_context);
  MetaX11TestClient *test_client;
  MetaX11Display *x11_display = NULL;
  MetaWindow *window;
  MtkRectangle frame_rect;
  MtkRectangle client_rect;

  test_client = meta_x11_test_client_new_with_args (test_context,
                                                    "user-position",
                                                    NULL);

  while (TRUE)
    {
      x11_display = meta_display_get_x11_display (display);
      if (x11_display)
        break;

      g_main_context_iteration (NULL, TRUE);
    }

  window = meta_wait_for_client_window (test_context, "user-position");
  meta_wait_for_window_shown (window);
  meta_wait_for_effects (window);

  meta_window_get_frame_rect (window, &frame_rect);
  meta_window_get_client_content_rect (window, &client_rect);

  /* The client window should have the expected size, but its the frame that
   * currently gets the user position, not the client window. */
  g_assert_cmpint (client_rect.width, ==, 200);
  g_assert_cmpint (client_rect.height, ==, 300);
  g_assert_cmpint (frame_rect.x, ==, 50);
  g_assert_cmpint (frame_rect.y, ==, 125);

  meta_x11_test_client_send_sigterm (test_client);
  meta_x11_test_client_finish (test_client);
}

/* Until the window's frame is @rect (a Wayland client acks it later) */
static void
wait_for_frame_rect (MetaWindow   *window,
                               MtkRectangle *rect)
{
  int64_t deadline = g_get_monotonic_time () + 5 * G_USEC_PER_SEC;
  MtkRectangle frame_rect;

  while (TRUE)
    {
      meta_window_get_frame_rect (window, &frame_rect);
      if (mtk_rectangle_equal (&frame_rect, rect))
        return;

      if (g_get_monotonic_time () > deadline)
        g_error ("Window never reached %dx%d+%d+%d: at %dx%d+%d+%d",
                 rect->width, rect->height, rect->x, rect->y,
                 frame_rect.width, frame_rect.height,
                 frame_rect.x, frame_rect.y);

      run_for_ms (10);
    }
}

/*
 * A maximized window covering the whole monitor (no top bar, as under
 * Nitronic's hidden panel) is never scanned out directly; with Xwayland
 * clients that flickers on every popup and starves monitor screencasts.
 * Fullscreen is. Same rule for X11 and Wayland clients.
 */
static char *scanout_refusal;

static void
on_render_log (const char     *log_domain,
               GLogLevelFlags  log_level,
               const char     *message,
               gpointer        user_data)
{
  const char *reason = strstr (message, "No direct scanout candidate: ");

  if (!reason)
    {
      g_log_default_handler (log_domain, log_level, message, user_data);
      return;
    }

  g_free (scanout_refusal);
  scanout_refusal = g_strdup (reason + strlen ("No direct scanout candidate: "));
}

/* What the direct scanout path itself said about the next frame */
static char *
paint_and_get_scanout_refusal (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  ClutterStage *stage = CLUTTER_STAGE (meta_backend_get_stage (backend));
  guint handler_id;

  g_clear_pointer (&scanout_refusal, g_free);
  handler_id = g_log_set_handler ("libmutter", G_LOG_LEVEL_MASK,
                                  on_render_log, NULL);
  meta_add_verbose_topic (META_DEBUG_RENDER);
  clutter_actor_queue_redraw (CLUTTER_ACTOR (stage));
  meta_wait_for_paint (stage);
  meta_remove_verbose_topic (META_DEBUG_RENDER);
  g_log_remove_handler ("libmutter", handler_id);

  return g_steal_pointer (&scanout_refusal);
}

static void
check_scanout_only_fullscreen (MetaWindowClientType client_type)
{
  g_autoptr (GError) error = NULL;
  MtkRectangle monitor_rect = MTK_RECTANGLE_INIT (0, 0, 1024, 768);
  g_autofree char *refusal = NULL;
  MetaTestClient *test_client;
  MetaWindow *window;

  test_client = meta_test_client_new (test_context, "scanout", client_type,
                                      &error);
  g_assert_no_error (error);
  meta_test_client_do (test_client, &error, "create", "1", "csd", NULL);
  g_assert_no_error (error);
  meta_test_client_do (test_client, &error, "show", "1", NULL);
  g_assert_no_error (error);
  window = meta_test_client_find_window (test_client, "1", &error);
  g_assert_no_error (error);
  meta_wait_for_window_shown (window);
  g_assert_false (meta_window_may_scan_out (window));

  /* The old geometry-only rule took this as a scanout candidate */
  meta_test_client_do (test_client, &error, "maximize", "1", NULL);
  g_assert_no_error (error);
  meta_test_client_wait (test_client, &error);
  g_assert_no_error (error);
  wait_for_frame_rect (window, &monitor_rect);
  g_assert_true (meta_window_is_maximized (window));
  g_assert_false (meta_window_may_scan_out (window));
  refusal = paint_and_get_scanout_refusal ();
  g_assert_cmpstr (refusal, ==, "top window isn't fullscreen");

  meta_test_client_do (test_client, &error, "fullscreen", "1", NULL);
  g_assert_no_error (error);
  meta_test_client_wait (test_client, &error);
  g_assert_no_error (error);
  g_assert_true (meta_window_is_fullscreen (window));
  g_assert_true (meta_window_may_scan_out (window));

  meta_test_client_destroy (test_client);
}

static void
meta_test_x11_scanout_only_fullscreen (void)
{
  check_scanout_only_fullscreen (META_WINDOW_CLIENT_TYPE_X11);
}

static void
meta_test_wayland_scanout_only_fullscreen (void)
{
  check_scanout_only_fullscreen (META_WINDOW_CLIENT_TYPE_WAYLAND);
}

static void
on_before_tests (void)
{
  virtual_monitor = meta_create_test_monitor (test_context,
                                              1024, 768, 60.0);
}

static void
on_after_tests (void)
{
  g_clear_object (&virtual_monitor);
}

static void
init_tests (void)
{
  g_test_add_func ("/x11/client/allow-commits-race",
                   meta_test_x11_allow_commits_race);
  g_test_add_func ("/x11/client/user-position",
                   meta_test_x11_user_position);
  g_test_add_func ("/x11/client/sync-frame-resize",
                   meta_test_x11_sync_frame_resize);
  g_test_add_func ("/x11/client/sync-frame-maximize",
                   meta_test_x11_sync_frame_maximize);
  g_test_add_func ("/x11/client/sync-frame-resize-during-hold",
                   meta_test_x11_sync_frame_resize_during_hold);
  g_test_add_func ("/x11/client/sync-frame-drag",
                   meta_test_x11_sync_frame_drag);
  g_test_add_func ("/x11/client/popup-resize",
                   meta_test_x11_popup_resize);
  g_test_add_func ("/x11/client/sync-frame-clone-pacing",
                   meta_test_x11_sync_frame_clone_pacing);
  g_test_add_func ("/x11/client/scanout-only-fullscreen",
                   meta_test_x11_scanout_only_fullscreen);
  g_test_add_func ("/x11/client/scanout-only-fullscreen-wayland",
                   meta_test_wayland_scanout_only_fullscreen);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (MetaContext) context = NULL;

  context = meta_create_test_context (META_CONTEXT_TEST_TYPE_HEADLESS,
                                      META_CONTEXT_TEST_FLAG_TEST_CLIENT);
  g_assert_true (meta_context_configure (context, &argc, &argv, NULL));
  meta_context_test_set_background_color (META_CONTEXT_TEST (context),
                                          COGL_COLOR_INIT (255, 255, 255, 255));

  test_context = context;

  init_tests ();

  g_signal_connect (context, "before-tests",
                    G_CALLBACK (on_before_tests), NULL);
  g_signal_connect (context, "after-tests",
                    G_CALLBACK (on_after_tests), NULL);

  return meta_context_test_run_tests (META_CONTEXT_TEST (context),
                                      META_TEST_RUN_FLAG_CAN_SKIP);
}
