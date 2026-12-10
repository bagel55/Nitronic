/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The overview's workspace views, window previews and thumbnails are built
 * at the first open and kept: while it is hidden they follow nothing, and
 * each open catches up with the windows there are then. This checks that
 * a second open draws the workspaces and the thumbnails exactly as the
 * first, that nothing shows a window while the overview is hidden, that a
 * window resized or opened meanwhile shows in its new size at the next
 * open, that one restored meanwhile shows whole, that a workspace added
 * meanwhile gets its view and thumbnail, and that each thumbnail frames
 * the work area, also after it changed while the overview was hidden. */
#include <math.h>
#include <string.h>

#include <clutter/clutter.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-main.h"
#include "shell-message-tray.h"
#include "shell-overview.h"
#include "shell-perf-log.h"
#include "shell-window-preview.h"
#include "test-util.h"

static guint frames;
static guint8 *pixels;
static int width, height;

static void
on_paint_view (ClutterStage     *stage,
               ClutterStageView *view,
               const MtkRegion  *redraw_clip,
               ClutterFrame     *frame,
               gpointer          data)
{
  cogl_framebuffer_read_pixels (clutter_stage_view_get_framebuffer (view), 0, 0, width, height,
                                COGL_PIXEL_FORMAT_RGBA_8888_PRE, pixels);
  frames++;
}

static gboolean
painted_since (gpointer data)
{
  return frames > GPOINTER_TO_UINT (data);
}

static gboolean
overview_settled (gpointer data)
{
  ShellOverview *overview = shell_overview_get_default ();

  return shell_overview_get_visible (overview) == GPOINTER_TO_INT (data) &&
         !shell_overview_get_animation_in_progress (overview);
}

static gboolean
set_overview (gboolean visible, GError **error)
{
  if (visible)
    shell_overview_show (shell_overview_get_default ());
  else
    shell_overview_hide (shell_overview_get_default ());
  if (!shell_automation_wait_for (overview_settled, GINT_TO_POINTER (visible), 10000))
    return test_fail (error, "the overview didn't %s", visible ? "open" : "close");
  shell_automation_sleep (500);
  return TRUE;
}

static void
count_type (ClutterActor *actor, GType type, gboolean mapped, guint *n)
{
  ClutterActor *child;

  if (G_TYPE_CHECK_INSTANCE_TYPE (actor, type) && (!mapped || clutter_actor_is_mapped (actor)))
    (*n)++;
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    count_type (child, type, mapped, n);
}

static guint
count_mapped (ClutterActor *stage, const char *type_name)
{
  GType type = g_type_from_name (type_name);
  guint n = 0;

  if (type)
    count_type (stage, type, TRUE, &n);
  return n;
}

static guint
count (ClutterActor *stage, const char *type_name)
{
  GType type = g_type_from_name (type_name);
  guint n = 0;

  if (type)
    count_type (stage, type, FALSE, &n);
  return n;
}

static ClutterActor *
find_type (ClutterActor *actor, GType type)
{
  ClutterActor *child;

  if (G_TYPE_CHECK_INSTANCE_TYPE (actor, type))
    return actor;
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *found = find_type (child, type);

      if (found)
        return found;
    }
  return NULL;
}

static void collect_type (ClutterActor *actor, GType type, GPtrArray *found);

static ClutterActor *
find_preview (ClutterActor *stage, MetaWindow *window)
{
  g_autoptr (GPtrArray) previews = g_ptr_array_new ();

  collect_type (stage, g_type_from_name ("ShellWindowPreview"), previews);
  for (guint i = 0; i < previews->len; i++)
    {
      if (shell_window_preview_get_meta_window (previews->pdata[i]) == window)
        return previews->pdata[i];
    }
  return NULL;
}

/* The preview of @window frames its current size */
static gboolean
check_preview_follows (ClutterActor *stage, MetaWindow *window, GError **error)
{
  GType type = g_type_from_name ("ShellWindowPreview");
  g_autoptr (GPtrArray) previews = g_ptr_array_new ();
  MtkRectangle frame;

  meta_window_get_frame_rect (window, &frame);
  collect_type (stage, type, previews);
  for (guint i = 0; i < previews->len; i++)
    {
      ShellWindowPreview *preview = previews->pdata[i];
      graphene_rect_t box, extents;
      double want, got;

      if (shell_window_preview_get_meta_window (preview) != window)
        continue;
      shell_window_preview_get_bounding_box (preview, &box);
      if (box.origin.x != frame.x || box.origin.y != frame.y ||
          box.size.width != frame.width || box.size.height != frame.height)
        return test_fail (error, "the preview frames %g,%g %gx%g, the window is at %d,%d %dx%d",
                          box.origin.x, box.origin.y, box.size.width, box.size.height,
                          frame.x, frame.y, frame.width, frame.height);
      clutter_actor_get_transformed_extents (previews->pdata[i], &extents);
      want = (double) frame.width / frame.height;
      got = extents.size.width / extents.size.height;
      if (fabs (got - want) > 0.1 * want)
        return test_fail (error, "the preview is %gx%g for a %dx%d window",
                          extents.size.width, extents.size.height, frame.width, frame.height);
      return TRUE;
    }
  return test_fail (error, "no preview for the resized window");
}

/* The rows the workspaces and the thumbnails cover: the search entry's
 * blinking cursor and the panel's clock stay out of the comparison */
static gboolean
compared_rows (ClutterActor *stage, int *top, int *bottom, GError **error)
{
  const char *types[] = { "ShellWorkspacesDisplay", "ShellThumbnailsBox" };
  float y1 = G_MAXFLOAT, y2 = 0;

  for (guint i = 0; i < G_N_ELEMENTS (types); i++)
    {
      ClutterActor *actor = find_type (stage, g_type_from_name (types[i]));
      graphene_rect_t rect;

      if (!actor)
        return test_fail (error, "no %s on the stage", types[i]);
      clutter_actor_get_transformed_extents (actor, &rect);
      y1 = MIN (y1, rect.origin.y);
      y2 = MAX (y2, rect.origin.y + rect.size.height);
    }
  *top = CLAMP ((int) y1, 0, height);
  *bottom = CLAMP ((int) y2, 0, height);
  if (*bottom <= *top)
    return test_fail (error, "the workspaces cover no rows");
  return TRUE;
}

static void
collect_type (ClutterActor *actor, GType type, GPtrArray *found)
{
  ClutterActor *child;

  if (G_TYPE_CHECK_INSTANCE_TYPE (actor, type))
    g_ptr_array_add (found, actor);
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    collect_type (child, type, found);
}

/* Each thumbnail shows its monitor's work area: its viewport (first child)
 * is the area's size, its contents (the viewport's child) offset by the
 * area's origin */
static gboolean
check_portholes (ClutterActor *stage, const char *when, GError **error)
{
  g_autoptr (GPtrArray) thumbnails = g_ptr_array_new ();
  MtkRectangle area;

  shell_layout_manager_get_work_area_for_monitor (shell_layout_manager_get_default (), 0, &area);
  collect_type (stage, g_type_from_name ("ShellWorkspaceThumbnail"), thumbnails);
  if (thumbnails->len == 0)
    return test_fail (error, "no thumbnails %s", when);

  for (guint i = 0; i < thumbnails->len; i++)
    {
      ClutterActor *viewport = clutter_actor_get_first_child (thumbnails->pdata[i]);
      ClutterActor *contents = viewport ? clutter_actor_get_first_child (viewport) : NULL;
      float w, h, x, y;

      if (!contents)
        return test_fail (error, "a thumbnail has no viewport %s", when);
      clutter_actor_get_size (viewport, &w, &h);
      clutter_actor_get_position (contents, &x, &y);
      if (w != area.width || h != area.height || x != -area.x || y != -area.y)
        return test_fail (error, "a thumbnail shows %gx%g at %g,%g %s, the work area is %dx%d at %d,%d",
                          w, h, -x, -y, when, area.width, area.height, area.x, area.y);
    }
  return TRUE;
}

static guint8 *
whole_frame (ClutterActor *stage, GError **error)
{
  guint before = frames;

  clutter_actor_queue_redraw (stage);
  if (!shell_automation_wait_for (painted_since, GUINT_TO_POINTER (before), 5000))
    {
      test_fail (error, "no frame was drawn");
      return NULL;
    }
  return g_memdup2 (pixels, (gsize) width * height * 4);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  g_autofree guint8 *first = NULL;
  g_autofree guint8 *second = NULL;
  int top, bottom, n_workspaces;
  gulong id;
  gboolean ok = TRUE;

  width = (int) clutter_actor_get_width (stage);
  height = (int) clutter_actor_get_height (stage);
  pixels = g_malloc ((gsize) width * height * 4);

  shell_automation_wait_leisure ();
  shell_perf_log_set_enabled (shell_perf_log_get_default (), FALSE);
  /* A banner over the overview isn't the overview: the session's first
   * notification (the screen lock warning, shown once a file write
   * finishes) can land in either compared open */
  shell_message_tray_set_banner_blocked (shell_main_get_message_tray (), TRUE);
  if (!set_overview (FALSE, error))
    return FALSE;
  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (1000);

  id = g_signal_connect_after (stage, "paint-view", G_CALLBACK (on_paint_view), NULL);

  ok = set_overview (TRUE, error) && compared_rows (stage, &top, &bottom, error);
  if (ok && count (stage, "ShellWindowPreview") != 1)
    ok = test_fail (error, "%u window previews for 1 window", count (stage, "ShellWindowPreview"));
  if (ok)
    {
      ClutterActor *preview = find_type (stage, g_type_from_name ("ShellWindowPreview"));
      graphene_rect_t rect;

      clutter_actor_get_transformed_extents (preview, &rect);
      if (rect.size.width < 1 || rect.size.height < 1)
        ok = test_fail (error, "the window's preview is %gx%g at the first open",
                        rect.size.width, rect.size.height);
    }
  ok = ok && check_portholes (stage, "at the first open", error);
  if (ok)
    ok = (first = whole_frame (stage, error)) != NULL;
  ok = ok && set_overview (FALSE, error);
  if (ok && count_mapped (stage, "ShellWindowPreview") + count_mapped (stage, "ShellThumbnailWindowClone") != 0)
    ok = test_fail (error, "window previews stayed mapped while the overview was hidden");
  ok = ok && set_overview (TRUE, error);
  if (ok)
    ok = (second = whole_frame (stage, error)) != NULL;
  if (ok)
    {
      int x1 = width, y1 = height, x2 = -1, y2 = -1;
      guint n = 0;

      for (int y = top; y < bottom; y++)
        for (int x = 0; x < width; x++)
          {
            gsize i = ((gsize) y * width + x) * 4;

            if (memcmp (first + i, second + i, 4) == 0)
              continue;
            n++;
            x1 = MIN (x1, x);
            y1 = MIN (y1, y);
            x2 = MAX (x2, x);
            y2 = MAX (y2, y);
          }
      if (n)
        ok = test_fail (error, "the second open differs from the first in %u pixels, %d,%d to %d,%d",
                        n, x1, y1, x2, y2);
    }

  /* A window opened while the overview is hidden shows at the next open */
  ok = ok && set_overview (FALSE, error);
  if (ok)
    {
      shell_automation_create_test_window (320, 240, FALSE, FALSE, FALSE, FALSE);
      shell_automation_wait_test_windows ();
      shell_automation_sleep (1000);
      ok = set_overview (TRUE, error);
    }
  if (ok && count (stage, "ShellWindowPreview") != 2)
    ok = test_fail (error, "%u window previews for 2 windows", count (stage, "ShellWindowPreview"));

  /* A window resized while the overview is hidden shows in its new size */
  ok = ok && set_overview (FALSE, error);
  if (ok)
    {
      g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
      MetaWindow *window = meta_window_actor_get_meta_window (actors->data);
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      meta_window_move_resize_frame (window, FALSE, frame.x + 40, frame.y + 20, 300, 420);
      shell_automation_sleep (1000);
      ok = set_overview (TRUE, error) && check_preview_follows (stage, window, error);
    }

  /* A window minimized while the overview showed, then restored while
   * it is hidden, shows whole at the next open */
  ok = ok && set_overview (FALSE, error);
  if (ok)
    {
      g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
      MetaWindow *window = meta_window_actor_get_meta_window (actors->data);
      ClutterActor *preview;

      meta_window_minimize (window);
      shell_automation_sleep (500);
      ok = set_overview (TRUE, error) && set_overview (FALSE, error);
      if (ok)
        {
          meta_window_unminimize (window);
          shell_automation_sleep (500);
          ok = set_overview (TRUE, error);
        }
      preview = ok ? find_preview (stage, window) : NULL;
      if (ok && !preview)
        ok = test_fail (error, "no preview for the restored window");
      if (ok && clutter_actor_get_paint_opacity (preview) != 255)
        ok = test_fail (error, "the restored window's preview is drawn at opacity %u",
                        clutter_actor_get_paint_opacity (preview));
    }

  /* Workspaces changed while it is hidden (a window moved to the last,
   * empty one, which adds another) get their views and thumbnails */
  ok = ok && set_overview (FALSE, error);
  if (ok)
    {
      g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
      MetaWindow *window = meta_window_actor_get_meta_window (g_list_last (actors)->data);

      meta_window_change_workspace_by_index (window, meta_workspace_manager_get_n_workspaces (wsm) - 1,
                                             TRUE);
      shell_automation_sleep (1000);
      n_workspaces = meta_workspace_manager_get_n_workspaces (wsm);
      ok = set_overview (TRUE, error);
    }
  if (ok && count (stage, "ShellWorkspace") != (guint) n_workspaces)
    ok = test_fail (error, "%u workspace views for %d workspaces", count (stage, "ShellWorkspace"),
                    n_workspaces);
  if (ok && count (stage, "ShellWorkspaceThumbnail") != (guint) n_workspaces)
    ok = test_fail (error, "%u thumbnails for %d workspaces", count (stage, "ShellWorkspaceThumbnail"),
                    n_workspaces);
  if (ok && count (stage, "ShellWindowPreview") != 2)
    ok = test_fail (error, "%u window previews for 2 windows after the move", count (stage, "ShellWindowPreview"));

  /* The thumbnails follow a work area changed while the overview is
   * hidden: larger text makes the top bar taller */
  ok = ok && set_overview (FALSE, error);
  if (ok)
    {
      g_autoptr (GSettings) interface = g_settings_new ("org.gnome.desktop.interface");

      g_settings_set_double (interface, "text-scaling-factor", 2.0);
      shell_automation_sleep (1000);
      ok = set_overview (TRUE, error) && check_portholes (stage, "after the work area changed", error);
      g_settings_reset (interface, "text-scaling-factor");
    }

  set_overview (FALSE, NULL);
  shell_message_tray_set_banner_blocked (shell_main_get_message_tray (), FALSE);
  g_signal_handler_disconnect (stage, id);
  g_clear_pointer (&pixels, g_free);
  shell_automation_destroy_test_windows ();
  return ok;
}
