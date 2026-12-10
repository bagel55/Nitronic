/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The overview's workspace views and thumbnails are built at the first open
 * and kept: while it is hidden they hold no window previews or clones and
 * follow nothing, and each open builds the previews of the windows there
 * are then. This checks that a second open draws the workspaces and the
 * thumbnails exactly as the first, that nothing previews a window while
 * the overview is hidden, that a window opened meanwhile shows at the next
 * open, and that a workspace added meanwhile gets its view and thumbnail. */
#include <string.h>

#include <clutter/clutter.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>

#include "shell-global.h"
#include "shell-overview.h"
#include "shell-perf-log.h"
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
count_type (ClutterActor *actor, GType type, guint *n)
{
  ClutterActor *child;

  if (G_TYPE_CHECK_INSTANCE_TYPE (actor, type))
    (*n)++;
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    count_type (child, type, n);
}

static guint
count (ClutterActor *stage, const char *type_name)
{
  GType type = g_type_from_name (type_name);
  guint n = 0;

  if (type)
    count_type (stage, type, &n);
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
  if (!set_overview (FALSE, error))
    return FALSE;
  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  shell_automation_sleep (1000);

  id = g_signal_connect_after (stage, "paint-view", G_CALLBACK (on_paint_view), NULL);

  /* The first open after a window appeared lays its preview out at 0x0 in
   * the headless run, before this change too (Briefs/zero-waste.md): the
   * comparison starts at the open after it */
  ok = set_overview (TRUE, error) && set_overview (FALSE, error);
  ok = ok && set_overview (TRUE, error) && compared_rows (stage, &top, &bottom, error);
  if (ok && count (stage, "ShellWindowPreview") != 1)
    ok = test_fail (error, "%u window previews for 1 window", count (stage, "ShellWindowPreview"));
  if (ok)
    ok = (first = whole_frame (stage, error)) != NULL;
  ok = ok && set_overview (FALSE, error);
  if (ok && count (stage, "ShellWindowPreview") + count (stage, "ShellThumbnailWindowClone") != 0)
    ok = test_fail (error, "window previews stayed while the overview was hidden");
  ok = ok && set_overview (TRUE, error);
  if (ok)
    ok = (second = whole_frame (stage, error)) != NULL;
  if (ok)
    {
      int x1 = width, y1 = height, x2 = -1, y2 = -1;
      guint n = 0;
      const char *dump = g_getenv ("OVERVIEW_KEPT_DUMP");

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
      if (dump)
        {
          g_autofree char *a = g_build_filename (dump, "first.rgba", NULL);
          g_autofree char *b = g_build_filename (dump, "second.rgba", NULL);

          g_file_set_contents (a, (char *) first, (gssize) width * height * 4, NULL);
          g_file_set_contents (b, (char *) second, (gssize) width * height * 4, NULL);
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

  set_overview (FALSE, NULL);
  g_signal_handler_disconnect (stage, id);
  g_clear_pointer (&pixels, g_free);
  shell_automation_destroy_test_windows ();
  return ok;
}
