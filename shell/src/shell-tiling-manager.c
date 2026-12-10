/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * ShellTilingManager:
 *
 * Built-in window tiling with layouts (`io.github.bagel55.Nitronic.Shell.tiling`).
 *
 * - Drag a window holding the activation key (Ctrl) to see the monitor's
 *   layout; release over a tile to fill it. Holding the span key (Alt) as
 *   well grows the selection over several tiles.
 * - Drag a window to a screen edge: left or right half, a corner quarter,
 *   or the whole work area along the top. This replaces the compositor's
 *   own edge tiling while on.
 * - Drag a window near the top to open the snap assistant: every layout in
 *   miniature; release over one of its tiles.
 * - Super+Left/Right/Up/Down: a window that isn't tiled goes to the left
 *   or right half (Left/Right) or is maximized (Up), as in GNOME. A tiled
 *   window moves to the next tile that way that lines up with it, the
 *   layout's tiles and the two halves alike; with none, Up maximizes and
 *   Down restores the window to its own size. Down on a maximized window
 *   unmaximizes it.
 *   A key with nothing to do nudges the window that way.
 * - Tiles keep gaps between windows and from the screen edges, and keep
 *   their share of the work area through a new scale or monitor, a panel
 *   or a gap setting changing.
 * - A tiled window dragged away gets its own size back, and resizing a
 *   tiled window resizes the tiled windows next to it, the shared edge as
 *   one edge. Moved from the keyboard, put in the compositor's own half,
 *   or with tiling turned off, a window is out of its tile.
 */

#include "config.h"

#include <math.h>
#include <meta/display.h>
#include <meta/keybindings.h>
#include <meta/meta-backend.h>
#include <meta/meta-logical-monitor.h>
#include <meta/meta-monitor.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>
#include <meta/window.h>
#include <meta/workspace.h>
#include <st/st.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-tiling-manager.h"
#include "shell-window-manager.h"

#define TILING_SCHEMA "io.github.bagel55.Nitronic.Shell.tiling"
#define TICK_MS 15
#define ANIMATION_MS 100
#define EDGE_TOP_OFFSET 8
#define SNAP_LAYOUT_WIDTH 96
#define SNAP_LAYOUT_HEIGHT 56
#define SNAP_TILE_GAP 3
#define NEIGHBOUR_TOLERANCE 4
#define MIN_NEIGHBOUR_SIZE 50

typedef struct
{
  double x, y, width, height;
} Tile;

typedef struct
{
  char *name;
  GArray *tiles; /* Tile */
} Layout;

typedef enum
{
  DIR_LEFT,
  DIR_RIGHT,
  DIR_UP,
  DIR_DOWN,
} Direction;

typedef struct
{
  gboolean tiled;
  MtkRectangle area;         /* the tile, before gaps */
  int monitor;               /* the monitor and work area @area is on */
  MtkRectangle work_area;
  double share[4];           /* @area's edges (x1, y1, x2, y2) as shares of @work_area: what a
                              * new work area refits; neighbours share an edge's one value */
  char *connector;           /* @monitor's, to find it again after a monitor change */
  gboolean stand_in;         /* @monitor stands in for @connector's, gone */
  gboolean fill;             /* a client smaller than its tile (sized by cells): every edge tiled */
  guint fill_check;          /* it came back short once and was asked for the tile again */
  gulong fill_unmanaging_id;
  gulong fill_id;
  gboolean has_original;
  MtkRectangle original;     /* size before it was first tiled */
  gboolean has_unmaximized;
  MtkRectangle unmaximized;  /* its size when Super+Up maximized it */
  gboolean has_rows;
  int rows_y, rows_height;   /* the rows Left/Right keep after a move into a taller tile */
  gulong unmaximize_id;      /* tiling a maximized window: waiting for its own size */
  guint unmaximize_timeout;
  guint unmaximize_later;
  gboolean unmaximize_late;  /* gone into the tile without an answer; listening on */
  gulong unmanaging_id;
  MtkRectangle maximized;    /* its frame when it was tiled from maximized */
  gboolean has_back;         /* moved to the next monitor: the way back */
  MtkRectangle back_from;    /* the tile it went to there */
  int back_from_monitor;
  MtkRectangle back_area;    /* the tile it came from */
  int back_monitor;
  Direction back_dir;
} WindowTile;

typedef enum
{
  SELECTION_NONE,
  SELECTION_LAYOUT,
  SELECTION_EDGE,
  SELECTION_SNAP,
} SelectionKind;


typedef struct
{
  ClutterActor *actor;
  int layout;
  int tile;
} SnapHit;

typedef struct
{
  MetaWindow *window;
  MetaGrabOp edge;       /* our edge it follows */
  MtkRectangle start;
  MtkRectangle target;   /* the frame it was last asked for */
  MtkRectangle earlier[4]; /* and before */
  guint next_earlier;
  gboolean answered;     /* it has drawn the last of them, or one of its own */
  ClutterActor *held;    /* its actor, frozen until the edge's windows agree */
  gboolean late;         /* missed a hold: not waited for until it catches up */
  gulong size_id;
  gulong unmanaging_id;
} Neighbour;

struct _ShellTilingManager
{
  GObject parent_instance;

  GSettings *settings;
  GPtrArray *layouts; /* Layout */
  MetaDisplay *display;
  ClutterActor *ui_group;
  gboolean enabled;

  /* Dragging, and the settings it reads on each pointer move */
  ClutterModifierType activation_mask, span_mask;
  gboolean screen_edges, snap_assistant;
  int edge_offset, quarter_threshold, snap_threshold;
  int inner_gap, outer_gap;
  MetaWindow *drag_window;
  MtkRectangle drag_start_rect;
  gboolean drag_from_maximized;
  guint drag_timer;
  int last_x, last_y;
  ClutterModifierType last_mods;
  gboolean have_last;
  int monitor;
  MtkRectangle work_area;
  Layout *drag_layout;       /* the monitor's layout */

  ClutterActor *overlay;     /* the layout's tiles */
  GPtrArray *overlay_tiles;  /* ClutterActor, same order as the layout */
  ClutterActor *selection;   /* where the window will go */
  SelectionKind selection_kind;
  MtkRectangle selection_area;

  ClutterActor *snap;        /* snap assistant */
  GArray *snap_hits;         /* SnapHit */
  gboolean snap_shown;
  ClutterActor *snap_hover;

  /* Resizing */
  MetaWindow *resize_window;
  MtkRectangle resize_start;
  GArray *neighbours;        /* Neighbour */
  gulong resize_size_id;
  gulong resize_request_id;
  gulong resize_unmanaging_id;
  guint resize_settle;       /* the grab has ended; the window's last size may still come */
  MtkRectangle requests[8];  /* the frames the grab asked for lately */
  guint n_requests, next_request;
  MtkRectangle last_request;
  gboolean resize_answered;  /* the dragged window has drawn the last of them */
  ClutterActor *resize_held; /* its actor, frozen until the edge's windows agree */
  guint resize_hold;
  guint resize_release;      /* the agreed frames are shown before the next redraw */

  /* Moving or resizing from the keyboard */
  MetaWindow *key_grab_window;
  MtkRectangle key_grab_start;
  gboolean key_grab_resize;
  gulong key_grab_op_id;

  gboolean monitors_changed; /* the work areas that follow are a new set of monitors' */
  guint monitors_settled;    /* and their panels' struts, which follow a moment later */
  gboolean refit_pending;    /* the work areas changed during a resize: refit after it */
  gboolean refit_pending_animate, refit_pending_force;
};

G_DEFINE_FINAL_TYPE (ShellTilingManager, shell_tiling_manager, G_TYPE_OBJECT)

static GQuark window_tile_quark;

/* Layouts */

static void
layout_free (gpointer data)
{
  Layout *layout = data;

  g_free (layout->name);
  g_array_unref (layout->tiles);
  g_free (layout);
}

static void
load_layouts (ShellTilingManager *self)
{
  g_autoptr (GVariant) value = g_settings_get_value (self->settings, "layouts");
  g_autoptr (GVariantIter) tiles = NULL;
  GVariantIter iter;
  const char *name;

  g_ptr_array_set_size (self->layouts, 0);

  g_variant_iter_init (&iter, value);
  while (g_variant_iter_next (&iter, "(&sa(dddd))", &name, &tiles))
    {
      Layout *layout = g_new0 (Layout, 1);
      Tile tile;

      layout->name = g_strdup (name);
      layout->tiles = g_array_new (FALSE, FALSE, sizeof (Tile));

      while (g_variant_iter_next (tiles, "(dddd)",
                                  &tile.x, &tile.y, &tile.width, &tile.height))
        {
          if (tile.width > 0 && tile.height > 0)
            g_array_append_val (layout->tiles, tile);
        }
      g_clear_pointer (&tiles, g_variant_iter_free);

      if (layout->tiles->len > 0)
        g_ptr_array_add (self->layouts, layout);
      else
        layout_free (layout);
    }

  if (self->layouts->len == 0)
    {
      Layout *layout = g_new0 (Layout, 1);
      Tile halves[] = { { 0, 0, 0.5, 1 }, { 0.5, 0, 0.5, 1 } };

      layout->name = g_strdup ("Halves");
      layout->tiles = g_array_new (FALSE, FALSE, sizeof (Tile));
      g_array_append_vals (layout->tiles, halves, G_N_ELEMENTS (halves));
      g_ptr_array_add (self->layouts, layout);
    }
}

static Layout *
selected_layout (ShellTilingManager *self,
                 int                 monitor)
{
  g_auto (GStrv) selected = g_settings_get_strv (self->settings, "selected-layouts");

  if (monitor >= 0 && (guint) monitor < g_strv_length (selected))
    {
      for (guint i = 0; i < self->layouts->len; i++)
        {
          Layout *layout = g_ptr_array_index (self->layouts, i);

          if (g_strcmp0 (layout->name, selected[monitor]) == 0)
            return layout;
        }
    }

  return g_ptr_array_index (self->layouts, 0);
}

/* Geometry */

static MtkRectangle
tile_area (const Tile         *tile,
           const MtkRectangle *work_area)
{
  int x1 = work_area->x + (int) round (tile->x * work_area->width);
  int y1 = work_area->y + (int) round (tile->y * work_area->height);
  int x2 = work_area->x + (int) round ((tile->x + tile->width) * work_area->width);
  int y2 = work_area->y + (int) round ((tile->y + tile->height) * work_area->height);

  return (MtkRectangle) { x1, y1, MAX (x2 - x1, 1), MAX (y2 - y1, 1) };
}

static void
gaps_for (ShellTilingManager *self,
          const MtkRectangle *area,
          const MtkRectangle *work_area,
          int                *left,
          int                *right,
          int                *top,
          int                *bottom)
{
  int inner = self->inner_gap;
  int outer = self->outer_gap;

  *left = area->x <= work_area->x + 1 ? outer : inner / 2;
  *top = area->y <= work_area->y + 1 ? outer : inner / 2;
  *right = area->x + area->width >= work_area->x + work_area->width - 1 ? outer : inner - inner / 2;
  *bottom = area->y + area->height >= work_area->y + work_area->height - 1 ? outer : inner - inner / 2;
}

/* The window's frame in a tile */
static MtkRectangle
apply_gaps (ShellTilingManager *self,
            const MtkRectangle *area,
            const MtkRectangle *work_area)
{
  int left, right, top, bottom;

  gaps_for (self, area, work_area, &left, &right, &top, &bottom);

  return (MtkRectangle) {
    area->x + left,
    area->y + top,
    MAX (area->width - left - right, 1),
    MAX (area->height - top - bottom, 1),
  };
}

/* The tile around a window's frame */
static MtkRectangle
remove_gaps (ShellTilingManager *self,
             const MtkRectangle *frame,
             const MtkRectangle *work_area)
{
  int inner = self->inner_gap;
  int outer = self->outer_gap;
  int left = frame->x - work_area->x <= outer + 1 ? frame->x - work_area->x : inner / 2;
  int top = frame->y - work_area->y <= outer + 1 ? frame->y - work_area->y : inner / 2;
  int right_space = work_area->x + work_area->width - (frame->x + frame->width);
  int bottom_space = work_area->y + work_area->height - (frame->y + frame->height);
  int right = right_space <= outer + 1 ? right_space : inner - inner / 2;
  int bottom = bottom_space <= outer + 1 ? bottom_space : inner - inner / 2;

  return (MtkRectangle) {
    frame->x - left,
    frame->y - top,
    frame->width + left + right,
    frame->height + top + bottom,
  };
}

static gboolean
point_in (const MtkRectangle *rect,
          int                 x,
          int                 y)
{
  return x >= rect->x && x < rect->x + rect->width &&
         y >= rect->y && y < rect->y + rect->height;
}

static ClutterModifierType
modifier_mask (const char *name)
{
  if (g_strcmp0 (name, "alt") == 0)
    return CLUTTER_MOD1_MASK;
  if (g_strcmp0 (name, "super") == 0)
    return CLUTTER_MOD4_MASK;
  if (g_strcmp0 (name, "ctrl") == 0)
    return CLUTTER_CONTROL_MASK;

  return 0;
}

/* Window state */

static void
on_maximized_changed (MetaWindow *window);
static void refit_window (ShellTilingManager *self, MetaWindow *window, WindowTile *wt,
                          gboolean animate, gboolean force);
static void refit_window_adopting (ShellTilingManager *self, MetaWindow *window, WindowTile *wt,
                                   gboolean animate, gboolean force, gboolean adopt);
static void
untile_window (MetaWindow *window);

static void
window_tile_free (gpointer data)
{
  WindowTile *wt = data;

  g_free (wt->connector);
  g_free (wt);
}

static WindowTile *
window_tile (MetaWindow *window,
             gboolean    create)
{
  WindowTile *wt = g_object_get_qdata (G_OBJECT (window), window_tile_quark);

  if (!wt && create)
    {
      wt = g_new0 (WindowTile, 1);
      g_object_set_qdata_full (G_OBJECT (window), window_tile_quark, wt, window_tile_free);
      g_signal_connect (window, "notify::maximized-vertically",
                        G_CALLBACK (on_maximized_changed), NULL);
      g_signal_connect (window, "notify::fullscreen",
                        G_CALLBACK (on_maximized_changed), NULL);
    }

  return wt;
}

/* The size Super+Up saved holds only while the window stays maximized.
 * Maximized one way only (the compositor's own half, with the shell's
 * screen edges off): the shell's tile is gone. Back from maximized or
 * fullscreen into its tile: the tile as it is now, whatever changed
 * meanwhile (the compositor gives back the frame from before) */
static void
on_maximized_changed (MetaWindow *window)
{
  WindowTile *wt = window_tile (window, FALSE);
  MetaMaximizeFlags flags = meta_window_get_maximize_flags (window);

  if (!wt)
    return;
  if (flags != META_MAXIMIZE_BOTH)
    wt->has_unmaximized = FALSE;
  if (flags != 0 && flags != META_MAXIMIZE_BOTH && wt->tiled)
    untile_window (window);
  else if (flags == 0 && wt->tiled && !meta_window_is_fullscreen (window))
    refit_window (shell_tiling_manager_get_default (), window, wt, FALSE, TRUE);
}

/* Normal windows, child windows included (GNOME tiles and maximizes
 * those too); not dialogs */
static gboolean
is_tileable (MetaWindow *window)
{
  return window &&
         meta_window_get_window_type (window) == META_WINDOW_NORMAL &&
         meta_window_allows_move (window) &&
         (meta_window_allows_resize (window) || meta_window_is_maximized (window));
}

static void
stop_waiting_unmaximized (MetaWindow *window,
                          WindowTile *wt)
{
  g_clear_signal_handler (&wt->unmaximize_id, window);
  g_clear_signal_handler (&wt->unmanaging_id, window);
  g_clear_handle_id (&wt->unmaximize_timeout, g_source_remove);
  wt->unmaximize_late = FALSE;
  if (wt->unmaximize_later)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), wt->unmaximize_later);
      wt->unmaximize_later = 0;
    }
}

/* The window is gone or out of its tile: no judging whether it fills it */
static void
stop_fill_check (MetaWindow *window,
                 WindowTile *wt)
{
  g_clear_handle_id (&wt->fill_check, g_source_remove);
  g_clear_signal_handler (&wt->fill_unmanaging_id, window);
}

/* Closed while waiting: nothing more to place */
static void
on_unmanaging (MetaWindow *window)
{
  WindowTile *wt = window_tile (window, FALSE);

  if (wt)
    {
      stop_waiting_unmaximized (window, wt);
      stop_fill_check (window, wt);
      g_clear_signal_handler (&wt->fill_id, window);
      wt->tiled = FALSE;
    }
}

/* Moves @window's frame to @frame, animated as the compositor's own
 * tiling is. Into another monitor too: the frame's new place gives the
 * window its monitor (the compositor's own move to a monitor would animate
 * a move of its own first). */
static void
move_frame (MetaWindow         *window,
            const MtkRectangle *frame,
            gboolean            animate)
{
  ShellWindowManager *wm = shell_window_manager_get_default ();
  MtkRectangle old;

  meta_window_get_frame_rect (window, &old);
  if (animate)
    shell_window_manager_animate_frame_change (wm, window, &old, frame, SHELL_FRAME_CHANGE_NONE);

  /* Onto another monitor: there first, so the client's size bounds are the
   * new monitor's (a Wayland client keeps within the bounds its monitor's
   * work area gives, and would not take a taller tile otherwise) */
  if (meta_display_get_monitor_index_for_rect (meta_window_get_display (window), frame) !=
      meta_window_get_monitor (window))
    meta_window_move_frame (window, FALSE, frame->x, frame->y);
  meta_window_move_resize_frame (window, FALSE, frame->x, frame->y, frame->width, frame->height);
  shell_window_manager_frame_change_requested (wm, window);
}

/* Tells the compositor @window is in @area: it then sizes the window to
 * the tile exactly (no size increments or aspect ratio), and tells the
 * client which edges are flush with the monitor or a neighbour; an edge
 * with a gap keeps the floating look (rounded corners, shadow). A client
 * that sizes itself while floating (a terminal by whole cells) has every
 * edge tiled, so that it fills the tile */
static void
mark_tiled (ShellTilingManager *self,
            MetaWindow         *window,
            const MtkRectangle *area,
            const MtkRectangle *work_area)
{
  WindowTile *wt = window_tile (window, FALSE);
  gboolean fill = wt && wt->fill;
  int gaps[4];
  gboolean at_edge[4] = {
    area->x <= work_area->x + 1,
    area->x + area->width >= work_area->x + work_area->width - 1,
    area->y <= work_area->y + 1,
    area->y + area->height >= work_area->y + work_area->height - 1,
  };
  MetaSide sides[4] = { META_SIDE_LEFT, META_SIDE_RIGHT, META_SIDE_TOP, META_SIDE_BOTTOM };
  MetaSide monitor_edges = 0, window_edges = 0;

  gaps_for (self, area, work_area, &gaps[0], &gaps[1], &gaps[2], &gaps[3]);
  for (int i = 0; i < 4; i++)
    {
      if (gaps[i] != 0 && !fill)
        continue;
      if (at_edge[i])
        monitor_edges |= sides[i];
      else
        window_edges |= sides[i];
    }
  meta_window_set_shell_tile (window, TRUE, monitor_edges, window_edges);
}

static void
move_into (ShellTilingManager *self,
           MetaWindow         *window,
           const MtkRectangle *area,
           const MtkRectangle *work_area,
           gboolean            animate)
{
  MtkRectangle frame = apply_gaps (self, area, work_area);

  move_frame (window, &frame, animate);
}

static gboolean on_unmaximized_timeout (gpointer data);
static void finish_resize (ShellTilingManager *self);
static gboolean fits (ShellTilingManager *self, MetaWindow *window, const MtkRectangle *area,
                      const MtkRectangle *work_area);
static void restore_window (MetaWindow *window, WindowTile *wt, const MtkRectangle *work_area);
static gboolean tile_now (MetaWindow *window, WindowTile *wt, gboolean adopt, int *out_monitor,
                          gboolean *out_gone, MtkRectangle *out_work_area, MtkRectangle *out_area);
static void run_pending_refit (ShellTilingManager *self);
static void on_tiled_size_changed (MetaWindow         *window,
                                   ShellTilingManager *self);

/* The (first) monitor numbered @monitor, or NULL */
static MetaMonitor *
monitor_numbered (int monitor)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  GList *logical_monitors =
    meta_monitor_manager_get_logical_monitors (meta_backend_get_monitor_manager (backend));

  for (GList *l = logical_monitors; l; l = l->next)
    {
      GList *monitors = meta_logical_monitor_get_monitors (l->data);

      if (meta_logical_monitor_get_number (l->data) == monitor && monitors)
        return monitors->data;
    }
  return NULL;
}

/* The connector of the monitor numbered @monitor, or NULL */
static const char *
monitor_connector (int monitor)
{
  MetaMonitor *m = monitor_numbered (monitor);

  return m ? meta_monitor_get_connector (m) : NULL;
}

/* Two monitors the compositor can't tell apart (a pair of one model whose
 * EDID has no serial): after a change of monitors it puts windows on the
 * first of them, so that move from one to the other is no user's move */
static gboolean
same_identity (int a,
               int b)
{
  MetaMonitor *ma = monitor_numbered (a), *mb = monitor_numbered (b);

  /* Without an EDID the compositor tells them apart by connector */
  if (!ma || !mb ||
      !meta_monitor_get_vendor (ma) || !meta_monitor_get_product (ma) || !meta_monitor_get_serial (ma))
    return FALSE;
  return g_strcmp0 (meta_monitor_get_vendor (ma), meta_monitor_get_vendor (mb)) == 0 &&
         g_strcmp0 (meta_monitor_get_product (ma), meta_monitor_get_product (mb)) == 0 &&
         g_strcmp0 (meta_monitor_get_serial (ma), meta_monitor_get_serial (mb)) == 0;
}

/* Whether a tile on @monitor still stands in for one on a monitor that is
 * gone: re-tiled there (a resize, a key, a drop), it goes back with the
 * rest when its own monitor returns, as the compositor's own windows do
 * (a user's move to another monitor is a new home) */
static gboolean
still_standing_in (MetaWindow *window,
                   WindowTile *wt,
                   int         monitor)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());

  return wt->tiled && wt->stand_in && monitor == meta_window_get_monitor (window) && wt->connector &&
         meta_monitor_manager_get_monitor_for_connector (meta_backend_get_monitor_manager (backend),
                                                         wt->connector) < 0;
}

/* Records @window's tile: @area in @work_area, on @monitor, and the share
 * of the work area it is, which refit_window() keeps through a new work
 * area. @monitor_gone: @monitor stands in for the one the tile was on,
 * whose connector is kept so that the tile goes back when it returns */
static void
set_tile (ShellTilingManager *self,
          MetaWindow         *window,
          WindowTile         *wt,
          const MtkRectangle *area,
          const MtkRectangle *work_area,
          int                 monitor,
          gboolean            monitor_gone)
{
  double width = MAX (work_area->width, 1), height = MAX (work_area->height, 1);

  wt->tiled = TRUE;
  wt->area = *area;
  wt->work_area = *work_area;
  wt->monitor = monitor;
  wt->stand_in = monitor_gone;
  wt->share[0] = (area->x - work_area->x) / width;
  wt->share[1] = (area->y - work_area->y) / height;
  wt->share[2] = (area->x + area->width - work_area->x) / width;
  wt->share[3] = (area->y + area->height - work_area->y) / height;
  if (!monitor_gone)
    {
      g_free (wt->connector);
      wt->connector = g_strdup (monitor_connector (monitor));
      /* Onto another monitor: so that the compositor puts it back there
       * after a change of monitors, as it does a window the user moved
       * there. A tile on the monitor it is on is no move: a window the
       * compositor brought here from a monitor that went still goes back */
      if (monitor != meta_window_get_monitor (window))
        meta_window_set_shell_preferred_monitor (window, monitor);
    }
  if (!wt->fill_id)
    wt->fill_id = g_signal_connect (window, "size-changed",
                                    G_CALLBACK (on_tiled_size_changed), self);
}

/* A maximized window with no known size of its own, unmaximized: the size
 * it comes back at (the compositor's saved one, or the client's own for a
 * window that started maximized) is its own size; then into its tile.
 * @timed_out: the client hasn't answered within the wait; it goes into the
 * tile now, and an answer in the next few seconds still tells its size. */
static void
finish_unmaximized (MetaWindow *window,
                    gboolean    timed_out)
{
  ShellTilingManager *self = shell_tiling_manager_get_default ();
  WindowTile *wt = window_tile (window, FALSE);
  MtkRectangle frame, tile, work_area, area;
  gboolean gone;
  int monitor;

  if (!wt)
    return;
  if (!wt->tiled || meta_window_is_maximized (window) || meta_window_get_monitor (window) < 0)
    {
      stop_waiting_unmaximized (window, wt);
      return;
    }

  /* A gap, panel or monitor changed while it waited (a refit passes over
   * it then): its tile as it is now. Still on its way to the tile's
   * monitor, it isn't taken to be moved off it */
  if (tile_now (window, wt, FALSE, &monitor, &gone, &work_area, &area) &&
      (monitor != wt->monitor || !mtk_rectangle_equal (&area, &wt->area) ||
       !mtk_rectangle_equal (&work_area, &wt->work_area)))
    {
      set_tile (self, window, wt, &area, &work_area, monitor, gone);
      mark_tiled (self, window, &area, &work_area);
    }

  meta_window_get_frame_rect (window, &frame);
  tile = apply_gaps (self, &wt->area, &wt->work_area);

  /* No longer room for it there (a smaller monitor, wider gaps): its own
   * size, the one it has just come back at if it has */
  if (!fits (self, window, &wt->area, &wt->work_area))
    {
      MtkRectangle work_area_now = wt->work_area;

      stop_waiting_unmaximized (window, wt);
      wt->original = frame;
      wt->has_original = !mtk_rectangle_equal (&frame, &wt->maximized);
      restore_window (window, wt, &work_area_now);
      return;
    }

  if (timed_out && wt->unmaximize_id && mtk_rectangle_equal (&frame, &wt->maximized))
    {
      wt->has_original = FALSE;
      wt->unmaximize_late = TRUE;
      wt->unmaximize_timeout = g_timeout_add_full (G_PRIORITY_DEFAULT, 5000, on_unmaximized_timeout,
                                                   g_object_ref (window), g_object_unref);
      g_source_set_name_by_id (wt->unmaximize_timeout, "[nitronic-shell] tiling late unmaximize");
      move_into (self, window, &wt->area, &wt->work_area, FALSE);
      return;
    }

  stop_waiting_unmaximized (window, wt);
  /* Still the maximized frame, or already the tile's size (a late client
   * that took only the last of its sizes): no size of its own; Down then
   * gives it a floating one (restore_window) */
  wt->original = frame;
  wt->has_original = !mtk_rectangle_equal (&frame, &wt->maximized) &&
                     !(frame.width == tile.width && frame.height == tile.height);
  /* The animation from the maximized frame is under way (place_window) */
  move_into (self, window, &wt->area, &wt->work_area, FALSE);
}

static gboolean
finish_unmaximized_later (gpointer data)
{
  WindowTile *wt = window_tile (data, FALSE);

  if (wt)
    wt->unmaximize_later = 0;
  finish_unmaximized (data, FALSE);
  return G_SOURCE_REMOVE;
}

static void
on_unmaximized_size (MetaWindow *window)
{
  WindowTile *wt = window_tile (window, FALSE);

  if (!wt)
    return;
  g_clear_signal_handler (&wt->unmaximize_id, window);
  if (!wt->unmaximize_later)
    wt->unmaximize_later = meta_laters_add (shell_global_get_laters (shell_global_get ()),
                                            META_LATER_BEFORE_REDRAW, finish_unmaximized_later,
                                            g_object_ref (window), g_object_unref);
}

static gboolean
on_unmaximized_timeout (gpointer data)
{
  WindowTile *wt = window_tile (data, FALSE);

  if (!wt)
    return G_SOURCE_REMOVE;
  wt->unmaximize_timeout = 0;
  if (wt->unmaximize_late)
    {
      /* It never answered: what changed meanwhile (the gaps too), a
       * refit passed over.
       * Its frame may still be the maximized one on the monitor it came
       * from: no adopting that */
      stop_waiting_unmaximized (data, wt);
      refit_window_adopting (shell_tiling_manager_get_default (), data, wt, FALSE, TRUE, FALSE);
    }
  else
    finish_unmaximized (data, TRUE);
  return G_SOURCE_REMOVE;
}

static void
place_window (ShellTilingManager *self,
              MetaWindow         *window,
              const MtkRectangle *area,
              const MtkRectangle *work_area,
              int                 monitor,
              const MtkRectangle *original)
{
  WindowTile *wt = window_tile (window, TRUE);
  gboolean keep_original = wt->tiled && wt->has_original;

  /* A resize's neighbours stop following before the window moves on */
  finish_resize (self);
  stop_waiting_unmaximized (window, wt);
  set_tile (self, window, wt, area, work_area, monitor, still_standing_in (window, wt, monitor));
  wt->has_back = FALSE;
  mark_tiled (self, window, area, work_area);

  /* Maximized, or in the compositor's own half (which holds it there) */
  if (meta_window_get_maximize_flags (window))
    {
      MtkRectangle maximized, frame = apply_gaps (self, area, work_area);

      if (!keep_original && wt->has_unmaximized)
        {
          wt->original = wt->unmaximized;
          wt->has_original = TRUE;
          keep_original = TRUE;
        }
      wt->has_unmaximized = FALSE;

      /* One motion from the maximized frame to the tile, however many
       * sizes the window passes through on the way (an X11 window takes
       * its old size inside the unmaximize call) */
      meta_window_get_frame_rect (window, &maximized);
      wt->maximized = maximized;
      shell_window_manager_animate_frame_change (shell_window_manager_get_default (),
                                                 window, &maximized, &frame,
                                                 SHELL_FRAME_CHANGE_SKIP_EFFECT);
      if (!keep_original)
        {
          wt->has_original = FALSE;
          wt->unmaximize_id = g_signal_connect (window, "size-changed",
                                                G_CALLBACK (on_unmaximized_size), NULL);
          wt->unmanaging_id = g_signal_connect (window, "unmanaging",
                                                G_CALLBACK (on_unmanaging), NULL);
          wt->unmaximize_timeout = g_timeout_add_full (G_PRIORITY_DEFAULT, 1000, on_unmaximized_timeout,
                                                       g_object_ref (window), g_object_unref);
          g_source_set_name_by_id (wt->unmaximize_timeout, "[nitronic-shell] tiling unmaximize");
        }
      meta_window_unmaximize (window);
      if (keep_original)
        move_into (self, window, area, work_area, FALSE);
      return;
    }

  if (!keep_original)
    {
      wt->original = *original;
      wt->has_original = TRUE;
    }
  move_into (self, window, area, work_area, TRUE);
}

static void
untile_window (MetaWindow *window)
{
  WindowTile *wt = window_tile (window, FALSE);

  if (wt)
    {
      wt->tiled = FALSE;
      wt->has_original = FALSE;
      wt->has_rows = FALSE;
      wt->has_back = FALSE;
      g_clear_signal_handler (&wt->fill_id, window);
      wt->fill = FALSE;
      stop_fill_check (window, wt);
      stop_waiting_unmaximized (window, wt);
    }
  meta_window_set_shell_tile (window, FALSE, 0, 0);
}

/* Overlays */

static void
destroy_actor (ClutterActor **actor)
{
  if (*actor)
    {
      clutter_actor_destroy (*actor);
      *actor = NULL;
    }
}

static void
place_below_window (ShellTilingManager *self,
                    ClutterActor       *actor)
{
  ClutterActor *group = shell_global_get_window_group (shell_global_get ());
  ClutterActor *window_actor = self->drag_window
    ? CLUTTER_ACTOR (meta_window_get_compositor_private (self->drag_window))
    : NULL;

  if (clutter_actor_get_parent (actor) != group)
    clutter_actor_add_child (group, actor);

  if (window_actor && clutter_actor_get_parent (window_actor) == group)
    clutter_actor_set_child_below_sibling (group, actor, window_actor);
  else
    clutter_actor_set_child_above_sibling (group, actor, NULL);
}

static void
hide_selection (ShellTilingManager *self)
{
  self->selection_kind = SELECTION_NONE;

  if (self->selection)
    clutter_actor_hide (self->selection);
}

static void
show_selection (ShellTilingManager *self,
                SelectionKind       kind,
                const MtkRectangle *area)
{
  MtkRectangle frame = apply_gaps (self, area, &self->work_area);
  gboolean was_shown = self->selection_kind != SELECTION_NONE;

  if (was_shown && kind == self->selection_kind &&
      mtk_rectangle_equal (area, &self->selection_area))
    return;

  self->selection_kind = kind;
  self->selection_area = *area;

  if (!self->selection)
    {
      self->selection = g_object_new (ST_TYPE_WIDGET,
                                      "style-class", "tile-preview tiling-selection",
                                      NULL);
    }

  place_below_window (self, self->selection);

  if (!was_shown || !clutter_actor_is_visible (self->selection))
    {
      /* Grow from the pointer */
      clutter_actor_set_position (self->selection, self->last_x - 4, self->last_y - 4);
      clutter_actor_set_size (self->selection, 8, 8);
      clutter_actor_show (self->selection);
    }

  shell_ease_float (self->selection, "x", frame.x, ANIMATION_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (self->selection, "y", frame.y, ANIMATION_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (self->selection, "width", frame.width, ANIMATION_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (self->selection, "height", frame.height, ANIMATION_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
hide_overlay (ShellTilingManager *self)
{
  destroy_actor (&self->overlay);
  g_ptr_array_set_size (self->overlay_tiles, 0);
}

static void
show_overlay (ShellTilingManager *self)
{
  Layout *layout;

  if (self->overlay)
    return;

  layout = self->drag_layout;
  self->overlay = clutter_actor_new ();

  for (guint i = 0; i < layout->tiles->len; i++)
    {
      MtkRectangle area = tile_area (&g_array_index (layout->tiles, Tile, i), &self->work_area);
      MtkRectangle frame = apply_gaps (self, &area, &self->work_area);
      ClutterActor *tile = g_object_new (ST_TYPE_WIDGET,
                                         "style-class", "tiling-layout-tile",
                                         "x", (float) frame.x,
                                         "y", (float) frame.y,
                                         "width", (float) frame.width,
                                         "height", (float) frame.height,
                                         NULL);

      clutter_actor_add_child (self->overlay, tile);
      g_ptr_array_add (self->overlay_tiles, tile);
    }

  place_below_window (self, self->overlay);
  if (self->selection)
    place_below_window (self, self->selection);

  clutter_actor_set_opacity (self->overlay, 0);
  shell_ease_opacity (self->overlay, 255, ANIMATION_MS, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
hover_overlay_tiles (ShellTilingManager *self,
                     const MtkRectangle *selection)
{
  Layout *layout = self->drag_layout;

  for (guint i = 0; i < self->overlay_tiles->len && i < layout->tiles->len; i++)
    {
      MtkRectangle area = tile_area (&g_array_index (layout->tiles, Tile, i), &self->work_area);
      StWidget *tile = g_ptr_array_index (self->overlay_tiles, i);
      MtkRectangle overlap;

      if (mtk_rectangle_intersect (&area, selection, &overlap) &&
          overlap.width > 1 && overlap.height > 1)
        st_widget_add_style_pseudo_class (tile, "hover");
      else
        st_widget_remove_style_pseudo_class (tile, "hover");
    }
}

/* Snap assistant */

static void
hide_snap (ShellTilingManager *self)
{
  if (!self->snap_shown)
    return;

  self->snap_shown = FALSE;
  self->snap_hover = NULL;
  g_array_set_size (self->snap_hits, 0);
  destroy_actor (&self->snap);
}

static void
show_snap (ShellTilingManager *self)
{
  ClutterActor *row;

  if (self->snap_shown)
    return;

  self->snap_shown = TRUE;
  self->snap = g_object_new (ST_TYPE_BOX_LAYOUT,
                             "style-class", "tiling-snap-assistant",
                             NULL);
  row = self->snap;

  for (guint l = 0; l < self->layouts->len; l++)
    {
      Layout *layout = g_ptr_array_index (self->layouts, l);
      ClutterActor *preview = g_object_new (ST_TYPE_WIDGET,
                                            "style-class", "tiling-snap-layout",
                                            "width", (float) SNAP_LAYOUT_WIDTH,
                                            "height", (float) SNAP_LAYOUT_HEIGHT,
                                            NULL);
      MtkRectangle box = { 0, 0, SNAP_LAYOUT_WIDTH, SNAP_LAYOUT_HEIGHT };

      for (guint t = 0; t < layout->tiles->len; t++)
        {
          MtkRectangle area = tile_area (&g_array_index (layout->tiles, Tile, t), &box);
          ClutterActor *tile = g_object_new (ST_TYPE_WIDGET,
                                             "style-class", "tiling-snap-tile",
                                             "x", (float) area.x + SNAP_TILE_GAP / 2.0f,
                                             "y", (float) area.y + SNAP_TILE_GAP / 2.0f,
                                             "width", (float) MAX (area.width - SNAP_TILE_GAP, 1),
                                             "height", (float) MAX (area.height - SNAP_TILE_GAP, 1),
                                             NULL);
          SnapHit hit = { tile, l, t };

          clutter_actor_add_child (preview, tile);
          g_array_append_val (self->snap_hits, hit);
        }

      clutter_actor_add_child (row, preview);
    }

  if (self->ui_group)
    clutter_actor_add_child (self->ui_group, self->snap);
  else
    clutter_actor_add_child (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())), self->snap);

  {
    float width, height;
    float x;

    clutter_actor_get_preferred_size (self->snap, NULL, NULL, &width, &height);
    x = self->work_area.x + (self->work_area.width - width) / 2.0f;
    clutter_actor_set_position (self->snap, roundf (x), self->work_area.y - height);
    clutter_actor_set_opacity (self->snap, 0);
    shell_ease_float (self->snap, "y",
                      self->work_area.y + self->outer_gap + 8,
                      ANIMATION_MS * 2, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
    shell_ease_opacity (self->snap, 255, ANIMATION_MS * 2, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  }
}

static SnapHit *
snap_hit_at (ShellTilingManager *self,
             int                 x,
             int                 y)
{
  for (guint i = 0; i < self->snap_hits->len; i++)
    {
      SnapHit *hit = &g_array_index (self->snap_hits, SnapHit, i);
      graphene_rect_t extents;

      clutter_actor_get_transformed_extents (hit->actor, &extents);
      if (graphene_rect_contains_point (&extents, &GRAPHENE_POINT_INIT (x, y)))
        return hit;
    }

  return NULL;
}

static gboolean
pointer_near_snap (ShellTilingManager *self,
                   int                 x,
                   int                 y)
{
  int threshold = self->snap_threshold;
  graphene_rect_t extents;

  if (y > self->work_area.y + EDGE_TOP_OFFSET &&
      y <= self->work_area.y + threshold &&
      point_in (&self->work_area, x, y))
    return TRUE;

  if (!self->snap_shown)
    return FALSE;

  clutter_actor_get_transformed_extents (self->snap, &extents);
  graphene_rect_inset (&extents, -threshold / 2.0f, -threshold / 2.0f);

  return graphene_rect_contains_point (&extents, &GRAPHENE_POINT_INIT (x, y));
}

/* Screen edges */

static gboolean
edge_area_at (ShellTilingManager *self,
              int                 x,
              int                 y,
              MtkRectangle       *area)
{
  const MtkRectangle *wa = &self->work_area;
  int offset = self->edge_offset;
  double quarter = self->quarter_threshold / 100.0;
  int qw = (int) ceil (wa->width * quarter);
  int qh = (int) ceil (wa->height * quarter);
  int half_w = wa->width / 2;
  int half_h = wa->height / 2;
  gboolean left, right, top, bottom;

  if (!point_in (wa, CLAMP (x, wa->x, wa->x + wa->width - 1), CLAMP (y, wa->y, wa->y + wa->height - 1)))
    return FALSE;

  x = CLAMP (x, wa->x, wa->x + wa->width - 1);
  y = CLAMP (y, wa->y, wa->y + wa->height - 1);

  if (!(x <= wa->x + offset || x >= wa->x + wa->width - offset ||
        y <= wa->y + EDGE_TOP_OFFSET || y >= wa->y + wa->height - offset))
    return FALSE;

  left = x < wa->x + qw;
  right = x >= wa->x + wa->width - qw;
  top = y < wa->y + qh;
  bottom = y >= wa->y + wa->height - qh;

  if (top && !left && !right)
    *area = *wa;
  else if (left && !top && !bottom)
    *area = (MtkRectangle) { wa->x, wa->y, half_w, wa->height };
  else if (right && !top && !bottom)
    *area = (MtkRectangle) { wa->x + half_w, wa->y, wa->width - half_w, wa->height };
  else if (left && top)
    *area = (MtkRectangle) { wa->x, wa->y, half_w, half_h };
  else if (left && bottom)
    *area = (MtkRectangle) { wa->x, wa->y + half_h, half_w, wa->height - half_h };
  else if (right && top)
    *area = (MtkRectangle) { wa->x + half_w, wa->y, wa->width - half_w, half_h };
  else if (right && bottom)
    *area = (MtkRectangle) { wa->x + half_w, wa->y + half_h, wa->width - half_w, wa->height - half_h };
  else
    return FALSE;

  return TRUE;
}

/* Dragging */

static int
monitor_at (ShellTilingManager *self,
            int                 x,
            int                 y)
{
  MtkRectangle rect = { x, y, 1, 1 };

  return meta_display_get_monitor_index_for_rect (self->display, &rect);
}

static void
update_work_area (ShellTilingManager *self,
                  int                 monitor)
{
  MetaWorkspaceManager *wm = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *ws = meta_workspace_manager_get_active_workspace (wm);

  self->monitor = monitor;
  self->drag_layout = selected_layout (self, monitor);
  meta_workspace_get_work_area_for_monitor (ws, monitor, &self->work_area);
}

static void
end_drag_ui (ShellTilingManager *self)
{
  hide_overlay (self);
  hide_snap (self);
  hide_selection (self);
  destroy_actor (&self->selection);
}

static gboolean
on_drag_tick (gpointer data)
{
  ShellTilingManager *self = data;
  ClutterModifierType mods;
  int x, y, monitor;
  gboolean activated, spanning;

  if (!self->drag_window)
    {
      self->drag_timer = 0;
      return G_SOURCE_REMOVE;
    }

  shell_global_get_pointer (shell_global_get (), &x, &y, &mods);
  mods &= CLUTTER_MODIFIER_MASK;

  if (self->have_last && x == self->last_x && y == self->last_y &&
      mods == self->last_mods)
    return G_SOURCE_CONTINUE;

  self->have_last = TRUE;
  self->last_x = x;
  self->last_y = y;
  self->last_mods = mods;

  monitor = monitor_at (self, x, y);
  if (monitor < 0)
    return G_SOURCE_CONTINUE;

  if (monitor != self->monitor)
    {
      end_drag_ui (self);
      update_work_area (self, monitor);
    }

  activated = self->activation_mask && (mods & self->activation_mask);
  spanning = activated && self->span_mask && (mods & self->span_mask);

  if (activated)
    {
      Layout *layout;
      MtkRectangle area = { 0, };
      gboolean found = FALSE;

      hide_snap (self);
      show_overlay (self);

      layout = self->drag_layout;
      for (guint i = 0; i < layout->tiles->len; i++)
        {
          MtkRectangle tile = tile_area (&g_array_index (layout->tiles, Tile, i), &self->work_area);

          if (point_in (&tile, x, y))
            {
              area = tile;
              found = TRUE;
              break;
            }
        }

      if (!found)
        return G_SOURCE_CONTINUE;

      if (spanning && self->selection_kind == SELECTION_LAYOUT)
        mtk_rectangle_union (&area, &self->selection_area, &area);

      hover_overlay_tiles (self, &area);
      show_selection (self, SELECTION_LAYOUT, &area);
      return G_SOURCE_CONTINUE;
    }

  hide_overlay (self);
  if (self->selection_kind == SELECTION_LAYOUT)
    hide_selection (self);

  {
    MtkRectangle area;

    /* Edges win, unless a tile of the snap assistant is under the pointer */
    if (self->screen_edges &&
        !(self->snap_shown && snap_hit_at (self, x, y)) &&
        edge_area_at (self, x, y, &area))
      {
        hide_snap (self);
        show_selection (self, SELECTION_EDGE, &area);
        return G_SOURCE_CONTINUE;
      }
  }

  if (self->selection_kind == SELECTION_EDGE)
    hide_selection (self);

  if (self->snap_assistant && pointer_near_snap (self, x, y))
    {
      SnapHit *hit;

      show_snap (self);
      hit = snap_hit_at (self, x, y);

      if (self->snap_hover && (!hit || hit->actor != self->snap_hover))
        st_widget_remove_style_pseudo_class (ST_WIDGET (self->snap_hover), "hover");
      self->snap_hover = hit ? hit->actor : NULL;

      if (hit)
        {
          Layout *layout = g_ptr_array_index (self->layouts, hit->layout);
          MtkRectangle area = tile_area (&g_array_index (layout->tiles, Tile, hit->tile),
                                         &self->work_area);

          st_widget_add_style_pseudo_class (ST_WIDGET (hit->actor), "hover");
          show_selection (self, SELECTION_SNAP, &area);
        }
      else if (self->selection_kind == SELECTION_SNAP)
        {
          hide_selection (self);
        }

      return G_SOURCE_CONTINUE;
    }

  hide_snap (self);
  if (self->selection_kind == SELECTION_SNAP)
    hide_selection (self);

  return G_SOURCE_CONTINUE;
}

static void
begin_drag (ShellTilingManager *self,
            MetaWindow         *window)
{
  WindowTile *wt = window_tile (window, FALSE);

  if (!is_tileable (window))
    return;

  /* Taken by the grab first: a refit the resize's end runs passes over it */
  self->drag_window = window;
  g_object_add_weak_pointer (G_OBJECT (window), (gpointer *) &self->drag_window);
  finish_resize (self);
  meta_window_get_frame_rect (window, &self->drag_start_rect);
  self->drag_from_maximized = meta_window_is_maximized (window);
  self->have_last = FALSE;
  self->selection_kind = SELECTION_NONE;
  self->monitor = -1;

  if (wt && wt->tiled && wt->has_original &&
      g_settings_get_boolean (self->settings, "restore-size"))
    meta_window_set_drag_restore_size (window, wt->original.width, wt->original.height);
  /* Coming loose floats it (set again if it lands back in a tile) */
  if (wt && wt->tiled)
    meta_window_set_shell_tile (window, FALSE, 0, 0);

  self->drag_timer = g_timeout_add (TICK_MS, on_drag_tick, self);
  g_source_set_name_by_id (self->drag_timer, "[nitronic-shell] tiling drag tick");
  on_drag_tick (self);
}

static void
end_drag (ShellTilingManager *self)
{
  MetaWindow *window = self->drag_window;
  SelectionKind kind = self->selection_kind;
  MtkRectangle area = self->selection_area;
  WindowTile *wt;

  g_clear_handle_id (&self->drag_timer, g_source_remove);
  end_drag_ui (self);

  if (!window)
    return;

  g_object_remove_weak_pointer (G_OBJECT (window), (gpointer *) &self->drag_window);
  self->drag_window = NULL;

  meta_window_set_drag_restore_size (window, 0, 0);
  wt = window_tile (window, FALSE);

  if (kind != SELECTION_NONE && self->monitor >= 0)
    {
      MtkRectangle original = self->drag_start_rect;

      /* Dragged out of a tile: it is back at its own size. Dragged off
       * maximized: the compositor gave it its own size back as it came
       * loose, so the frame now is that size */
      if (wt && wt->tiled && wt->has_original)
        original = wt->original;
      else if (self->drag_from_maximized)
        meta_window_get_frame_rect (window, &original);

      place_window (self, window, &area, &self->work_area, self->monitor, &original);
      window_tile (window, FALSE)->has_rows = FALSE;
      return;
    }

  if (wt && wt->tiled)
    {
      MtkRectangle frame;

      meta_window_get_frame_rect (window, &frame);
      if (!mtk_rectangle_equal (&frame, &self->drag_start_rect))
        untile_window (window);
      else
        {
          /* Back in its tile, which the work areas or the gaps may have
           * changed meanwhile (a refit passes over a dragged window) */
          mark_tiled (self, window, &wt->area, &wt->work_area);
          refit_window (self, window, wt, TRUE, TRUE);
        }
    }
}

/* Resizing tiled neighbours
 *
 * The shared edge is one edge: it travels only as far as every window on
 * it can follow (their own minimum and maximum sizes bound the dragged
 * window, through the compositor), the neighbours are asked for their
 * sizes as soon as the dragged window is (not after it has drawn), all
 * their actors are held until each has drawn its new size, so the gap
 * between them is the same on every frame, and the grab asks for no new
 * size meanwhile (the pace of the slowest of them, as an X11 client's
 * sync requests pace its own resize). A neighbour that hasn't answered
 * within RESIZE_HOLD_MS is shown as it is and late: the others no longer
 * wait for it, until it catches up. */

#define RESIZE_HOLD_MS 200

static gboolean
spans_overlap (int a, int a_len, int b, int b_len)
{
  return MIN (a + a_len, b + b_len) - MAX (a, b) > 0;
}

/* Where @n goes with the dragged window's frame at @now */
static MtkRectangle
neighbour_target (const Neighbour    *n,
                  const MtkRectangle *start,
                  const MtkRectangle *now)
{
  MtkRectangle r = n->start;

  switch ((int) n->edge)
    {
    case META_GRAB_OP_WINDOW_DIR_EAST:
      r.x += (now->x + now->width) - (start->x + start->width);
      r.width = n->start.x + n->start.width - r.x;
      break;
    case META_GRAB_OP_WINDOW_DIR_WEST:
      r.width += now->x - start->x;
      break;
    case META_GRAB_OP_WINDOW_DIR_SOUTH:
      r.y += (now->y + now->height) - (start->y + start->height);
      r.height = n->start.y + n->start.height - r.y;
      break;
    case META_GRAB_OP_WINDOW_DIR_NORTH:
      r.height += now->y - start->y;
      break;
    }
  return r;
}

/* @window's own size limits, as frame sizes; no maximum is G_MAXINT */
static void
frame_size_limits (MetaWindow *window,
                   int        *min_width,
                   int        *min_height,
                   int        *max_width,
                   int        *max_height)
{
  MtkRectangle min = { 0, }, max = { 0, };

  meta_window_get_min_size (window, &min.width, &min.height);
  meta_window_client_rect_to_frame_rect (window, &min, &min);
  *min_width = MAX (min.width, MIN_NEIGHBOUR_SIZE);
  *min_height = MAX (min.height, MIN_NEIGHBOUR_SIZE);

  *max_width = *max_height = G_MAXINT;
  if (meta_window_get_max_size (window, &max.width, &max.height) &&
      max.width > 0 && max.width < G_MAXINT / 2 &&
      max.height > 0 && max.height < G_MAXINT / 2)
    {
      meta_window_client_rect_to_frame_rect (window, &max, &max);
      *max_width = max.width;
      *max_height = max.height;
    }
}

static void
hold_actor (ClutterActor **held,
            MetaWindow    *window)
{
  GObject *actor;

  if (*held || !window || !(actor = meta_window_get_compositor_private (window)))
    return;
  *held = CLUTTER_ACTOR (g_object_ref (actor));
  meta_window_actor_freeze (META_WINDOW_ACTOR (actor));
}

static void
release_actor (ClutterActor **held)
{
  if (!*held)
    return;
  meta_window_actor_thaw (META_WINDOW_ACTOR (*held));
  g_clear_object (held);
}

/* Shows the windows on the edge as they are, and lets the grab ask the
 * dragged window for its next size (which may hold them again) */
static void
release_pair (ShellTilingManager *self)
{
  g_clear_handle_id (&self->resize_hold, g_source_remove);
  if (self->resize_release)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->resize_release);
      self->resize_release = 0;
    }
  release_actor (&self->resize_held);
  for (guint i = 0; i < self->neighbours->len; i++)
    release_actor (&g_array_index (self->neighbours, Neighbour, i).held);
  if (self->resize_window)
    meta_window_set_shell_resize_waiting (self->resize_window, FALSE);
}

static gboolean
on_resize_hold_timeout (gpointer data)
{
  ShellTilingManager *self = data;

  self->resize_hold = 0;
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);

      if (n->window && !n->answered)
        n->late = TRUE;
    }
  release_pair (self);
  return G_SOURCE_REMOVE;
}

static gboolean
pair_answered (ShellTilingManager *self)
{
  if (!self->resize_answered)
    return FALSE;
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);

      if (n->window && !n->answered && !n->late)
        return FALSE;
    }
  return TRUE;
}

/* The frames the windows on the edge have drawn agree: each neighbour
 * meets the dragged window's frame as it is now */
static gboolean
pair_agrees (ShellTilingManager *self)
{
  MtkRectangle now;

  if (!self->resize_window)
    return TRUE;
  meta_window_get_frame_rect (self->resize_window, &now);
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);
      MtkRectangle want = neighbour_target (n, &self->resize_start, &now), frame;

      if (!n->window || n->late)
        continue;
      meta_window_get_frame_rect (n->window, &frame);
      if (!mtk_rectangle_equal (&frame, &want))
        return FALSE;
    }
  return TRUE;
}

static gboolean
on_pair_release (gpointer data)
{
  ShellTilingManager *self = data;

  self->resize_release = 0;
  release_pair (self);
  return G_SOURCE_REMOVE;
}

/* A window on the edge has drawn: once each has drawn the size it was
 * asked for (or they agree on one), they are shown together. Not from
 * inside the window's own size change: the release asks the dragged
 * window for its next size, which moves the neighbours again. */
static void
pair_drew (ShellTilingManager *self)
{
  if (self->resize_hold && !self->resize_release &&
      (pair_answered (self) || pair_agrees (self)))
    self->resize_release = meta_laters_add (shell_global_get_laters (shell_global_get ()),
                                            META_LATER_BEFORE_REDRAW, on_pair_release, self, NULL);
}

/* Shows the windows on the edge only together, once each has drawn */
static void
hold_pair (ShellTilingManager *self)
{
  if (pair_answered (self))
    {
      release_pair (self);
      return;
    }
  if (self->resize_hold)
    return;

  hold_actor (&self->resize_held, self->resize_window);
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);

      if (!n->late)
        hold_actor (&n->held, n->window);
    }
  self->resize_hold = g_timeout_add (RESIZE_HOLD_MS, on_resize_hold_timeout, self);
  g_source_set_name_by_id (self->resize_hold, "[nitronic-shell] tiling resize hold");
  /* No new size until these are drawn, as an X11 sync request paces */
  meta_window_set_shell_resize_waiting (self->resize_window, TRUE);
}

static void
move_neighbours (ShellTilingManager *self,
                 const MtkRectangle *now)
{
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);
      MtkRectangle r = neighbour_target (n, &self->resize_start, now);

      if (!n->window || mtk_rectangle_equal (&r, &n->target))
        continue;
      n->earlier[n->next_earlier] = n->target;
      n->next_earlier = (n->next_earlier + 1) % G_N_ELEMENTS (n->earlier);
      n->target = r;
      n->answered = FALSE;
      /* An X11 window takes it at once and says so (on_neighbour_size_changed) */
      meta_window_move_resize_frame (n->window, FALSE, r.x, r.y, r.width, r.height);
    }
}

static gboolean
was_requested (ShellTilingManager *self,
               const MtkRectangle *frame)
{
  for (guint i = 0; i < self->n_requests; i++)
    {
      if (mtk_rectangle_equal (&self->requests[i], frame))
        return TRUE;
    }
  return FALSE;
}

/* The grab asked the dragged window for @frame: the neighbours are asked
 * for theirs at the same time */
static void
on_resize_requested (MetaWindow         *window,
                     const MtkRectangle *frame,
                     ShellTilingManager *self)
{
  MtkRectangle now;

  self->requests[self->next_request] = *frame;
  self->next_request = (self->next_request + 1) % G_N_ELEMENTS (self->requests);
  self->n_requests = MIN (self->n_requests + 1, G_N_ELEMENTS (self->requests));
  self->last_request = *frame;

  move_neighbours (self, frame);
  meta_window_get_frame_rect (window, &now);
  self->resize_answered = mtk_rectangle_equal (&now, frame);
  hold_pair (self);
}

static void
on_resize_size_changed (MetaWindow         *window,
                        ShellTilingManager *self)
{
  MtkRectangle now;

  meta_window_get_frame_rect (window, &now);
  if (!was_requested (self, &now))
    {
      /* A size of the client's own (a terminal's whole cells), or the
       * compositor's last one after the grab: the neighbours follow it */
      move_neighbours (self, &now);
      self->resize_answered = TRUE;
    }
  else
    {
      self->resize_answered = mtk_rectangle_equal (&now, &self->last_request);
    }

  if (!self->resize_hold && !pair_answered (self))
    hold_pair (self);
  else
    pair_drew (self);
}

static Neighbour *
find_neighbour (ShellTilingManager *self,
                MetaWindow         *window)
{
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);

      if (n->window == window)
        return n;
    }
  return NULL;
}

static void
on_neighbour_size_changed (MetaWindow         *window,
                           ShellTilingManager *self)
{
  Neighbour *n = find_neighbour (self, window);
  MtkRectangle now;

  if (!n)
    return;
  /* An answer to a size it was asked for before the last isn't the one
   * the edge waits for */
  meta_window_get_frame_rect (window, &now);
  n->answered = TRUE;
  if (mtk_rectangle_equal (&now, &n->target))
    n->late = FALSE;
  else
    {
      for (guint i = 0; i < G_N_ELEMENTS (n->earlier); i++)
        {
          if (mtk_rectangle_equal (&now, &n->earlier[i]))
            n->answered = FALSE;
        }
    }
  pair_drew (self);
}

/* Lets go of @n's window: no longer held, followed or watched */
static void
drop_neighbour (Neighbour *n)
{
  release_actor (&n->held);
  if (!n->window)
    return;
  g_clear_signal_handler (&n->size_id, n->window);
  g_clear_signal_handler (&n->unmanaging_id, n->window);
  g_object_remove_weak_pointer (G_OBJECT (n->window), (gpointer *) &n->window);
  n->window = NULL;
}

/* A neighbour closed mid-resize: the others carry on */
static void
on_neighbour_unmanaging (MetaWindow         *window,
                         ShellTilingManager *self)
{
  Neighbour *n = find_neighbour (self, window);

  if (n)
    drop_neighbour (n);
  if (pair_answered (self))
    release_pair (self);
}

/* The dragged window closed mid-resize (or in the settle after it): the
 * neighbours keep the tiles they fill */
static void
on_resize_window_unmanaging (MetaWindow         *window,
                             ShellTilingManager *self)
{
  meta_window_set_shell_size_limits (window, FALSE, 0, 0, 0, 0);
  release_pair (self);
  g_clear_signal_handler (&self->resize_size_id, window);
  g_clear_signal_handler (&self->resize_request_id, window);
  g_clear_signal_handler (&self->resize_unmanaging_id, window);
  g_object_remove_weak_pointer (G_OBJECT (window), (gpointer *) &self->resize_window);
  self->resize_window = NULL;
  finish_resize (self);
}

static void
begin_resize (ShellTilingManager *self,
              MetaWindow         *window,
              MetaGrabOp          op)
{
  WindowTile *wt = window_tile (window, FALSE);
  MetaWorkspace *ws = meta_window_get_workspace (window);
  const MtkRectangle *a, *b;
  int min_width = 0, min_height = 0, max_width = G_MAXINT, max_height = G_MAXINT;
  const MtkRectangle *s = &self->resize_start;
  GList *windows;

  /* A resize right after another: the last one is done */
  finish_resize (self);

  if (!wt || !wt->tiled || !ws ||
      !g_settings_get_boolean (self->settings, "resize-neighbours"))
    return;

  self->resize_window = window;
  g_object_add_weak_pointer (G_OBJECT (window), (gpointer *) &self->resize_window);
  self->resize_unmanaging_id = g_signal_connect (window, "unmanaging",
                                                 G_CALLBACK (on_resize_window_unmanaging), self);
  meta_window_get_frame_rect (window, &self->resize_start);
  a = &wt->area;
  self->n_requests = 0;
  self->next_request = 0;
  self->resize_answered = TRUE;

  windows = meta_workspace_list_windows (ws);
  for (GList *l = windows; l; l = l->next)
    {
      MetaWindow *other = l->data;
      WindowTile *owt = window_tile (other, FALSE);
      MtkRectangle o;
      Neighbour n = { 0, };

      /* Not one maximized or fullscreen over its tile */
      if (other == window || !owt || !owt->tiled ||
          meta_window_get_maximize_flags (other) || meta_window_is_fullscreen (other) ||
          !meta_window_showing_on_its_workspace (other) ||
          meta_window_get_monitor (other) != meta_window_get_monitor (window))
        continue;

      /* Tiles that share an edge, whatever the frames in them (a gap
       * setting, a client a little short of its tile) */
      b = &owt->area;
      if (!mtk_rectangle_equal (&owt->work_area, &wt->work_area))
        continue;
      if ((op & META_GRAB_OP_WINDOW_DIR_EAST) &&
          ABS (b->x - (a->x + a->width)) <= NEIGHBOUR_TOLERANCE &&
          spans_overlap (b->y, b->height, a->y, a->height))
        n.edge = META_GRAB_OP_WINDOW_DIR_EAST;
      else if ((op & META_GRAB_OP_WINDOW_DIR_WEST) &&
               ABS (a->x - (b->x + b->width)) <= NEIGHBOUR_TOLERANCE &&
               spans_overlap (b->y, b->height, a->y, a->height))
        n.edge = META_GRAB_OP_WINDOW_DIR_WEST;
      else if ((op & META_GRAB_OP_WINDOW_DIR_SOUTH) &&
               ABS (b->y - (a->y + a->height)) <= NEIGHBOUR_TOLERANCE &&
               spans_overlap (b->x, b->width, a->x, a->width))
        n.edge = META_GRAB_OP_WINDOW_DIR_SOUTH;
      else if ((op & META_GRAB_OP_WINDOW_DIR_NORTH) &&
               ABS (a->y - (b->y + b->height)) <= NEIGHBOUR_TOLERANCE &&
               spans_overlap (b->x, b->width, a->x, a->width))
        n.edge = META_GRAB_OP_WINDOW_DIR_NORTH;
      else
        continue;

      meta_window_get_frame_rect (other, &o);

      n.window = other;
      n.start = o;
      n.target = o;
      n.answered = TRUE;
      g_array_append_val (self->neighbours, n);
    }
  g_list_free (windows);

  /* The array is complete: the pointers into it stay put */
  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);
      int n_min_width, n_min_height, n_max_width, n_max_height;
      gboolean across = n->edge == META_GRAB_OP_WINDOW_DIR_EAST ||
                        n->edge == META_GRAB_OP_WINDOW_DIR_WEST;

      g_object_add_weak_pointer (G_OBJECT (n->window), (gpointer *) &n->window);
      n->size_id = g_signal_connect (n->window, "size-changed",
                                     G_CALLBACK (on_neighbour_size_changed), self);
      n->unmanaging_id = g_signal_connect (n->window, "unmanaging",
                                           G_CALLBACK (on_neighbour_unmanaging), self);

      /* The edge stops where this neighbour can't follow */
      frame_size_limits (n->window, &n_min_width, &n_min_height, &n_max_width, &n_max_height);
      if (across)
        {
          max_width = MIN (max_width, s->width + MAX (n->start.width - n_min_width, 0));
          if (n_max_width < G_MAXINT)
            min_width = MAX (min_width, s->width - MAX (n_max_width - n->start.width, 0));
        }
      else
        {
          max_height = MIN (max_height, s->height + MAX (n->start.height - n_min_height, 0));
          if (n_max_height < G_MAXINT)
            min_height = MAX (min_height, s->height - MAX (n_max_height - n->start.height, 0));
        }
    }

  if (self->neighbours->len > 0)
    {
      self->resize_size_id = g_signal_connect (window, "size-changed",
                                               G_CALLBACK (on_resize_size_changed), self);
      self->resize_request_id = g_signal_connect (window, "shell-resize-requested",
                                                  G_CALLBACK (on_resize_requested), self);
      meta_window_set_shell_size_limits (window, TRUE, min_width, min_height, max_width, max_height);
    }
}

static void
update_tile_from_frame (ShellTilingManager *self,
                        MetaWindow         *window)
{
  WindowTile *wt = window_tile (window, FALSE);
  MetaWorkspace *ws = meta_window_get_workspace (window);
  MtkRectangle frame, work_area, area;
  int monitor;

  /* Maximized or fullscreen, its frame isn't its tile's */
  if (!wt || !wt->tiled || !ws ||
      meta_window_get_maximize_flags (window) || meta_window_is_fullscreen (window))
    return;

  meta_window_get_frame_rect (window, &frame);
  monitor = meta_window_get_monitor (window);
  meta_workspace_get_work_area_for_monitor (ws, monitor, &work_area);
  area = remove_gaps (self, &frame, &work_area);
  set_tile (self, window, wt, &area, &work_area, monitor, still_standing_in (window, wt, monitor));
  wt->has_rows = FALSE;
  wt->has_back = FALSE;
  mark_tiled (self, window, &wt->area, &work_area);
}

/* The resize is over: everything it held or watched is let go, whatever
 * of it is gone; the windows still there keep the tiles they now fill */
static void
finish_resize (ShellTilingManager *self)
{
  MetaWindow *window = self->resize_window;

  g_clear_handle_id (&self->resize_settle, g_source_remove);
  /* No size asked for after this, with the wait over */
  if (window)
    meta_window_set_shell_size_limits (window, FALSE, 0, 0, 0, 0);
  release_pair (self);

  if (window)
    {
      g_clear_signal_handler (&self->resize_size_id, window);
      g_clear_signal_handler (&self->resize_request_id, window);
      g_clear_signal_handler (&self->resize_unmanaging_id, window);
      g_object_remove_weak_pointer (G_OBJECT (window), (gpointer *) &self->resize_window);
      self->resize_window = NULL;
      update_tile_from_frame (self, window);
    }
  /* Gone with its window */
  self->resize_size_id = 0;
  self->resize_request_id = 0;
  self->resize_unmanaging_id = 0;

  for (guint i = 0; i < self->neighbours->len; i++)
    {
      Neighbour *n = &g_array_index (self->neighbours, Neighbour, i);
      MetaWindow *other = n->window;

      drop_neighbour (n);
      if (other)
        update_tile_from_frame (self, other);
    }
  g_array_set_size (self->neighbours, 0);
  run_pending_refit (self);
}

static gboolean
on_resize_settled (gpointer data)
{
  ShellTilingManager *self = data;

  self->resize_settle = 0;
  finish_resize (self);
  return G_SOURCE_REMOVE;
}

/* The grab is over, but a client answers the last size it was asked for
 * after it: the neighbours follow that too before they are let go */
static void
end_resize (ShellTilingManager *self)
{
  if (!self->resize_window || !self->resize_size_id)
    {
      finish_resize (self);
      return;
    }
  g_clear_handle_id (&self->resize_settle, g_source_remove);
  self->resize_settle = g_timeout_add (300, on_resize_settled, self);
  g_source_set_name_by_id (self->resize_settle, "[nitronic-shell] tiling resize settle");
}

/* Moves and resizes from the keyboard (Alt+F7, Alt+F8): a tiled window
 * moved leaves its tile; one resized keeps the tile it now fills */
static void
end_keyboard_grab (ShellTilingManager *self)
{
  MetaWindow *window = self->key_grab_window;
  WindowTile *wt;
  MtkRectangle frame;

  if (!window)
    return;
  g_clear_signal_handler (&self->key_grab_op_id, window);
  g_object_remove_weak_pointer (G_OBJECT (window), (gpointer *) &self->key_grab_window);
  self->key_grab_window = NULL;

  wt = window_tile (window, FALSE);
  meta_window_get_frame_rect (window, &frame);
  if (wt && wt->tiled && !mtk_rectangle_equal (&frame, &self->key_grab_start))
    {
      if (self->key_grab_resize)
        update_tile_from_frame (self, window);
      else
        untile_window (window);
    }
  run_pending_refit (self);
}

/* A keyboard resize picked the edge it moves (its first arrow), or
 * another: from here it is a resize of that edge as with the pointer */
static void
on_key_resize_edge (MetaWindow         *window,
                    MetaGrabOp          op,
                    ShellTilingManager *self)
{
  if (op & META_GRAB_OP_WINDOW_DIR_MASK)
    begin_resize (self, window, op);
}

static void
on_grab_op_begin (MetaDisplay        *display,
                  MetaWindow         *window,
                  MetaGrabOp          op,
                  ClutterSprite      *sprite,
                  ShellTilingManager *self)
{
  MetaGrabOp base = op & ~(META_GRAB_OP_WINDOW_FLAG_UNCONSTRAINED);

  if (!self->enabled || !window)
    return;

  if (base == META_GRAB_OP_MOVING)
    {
      begin_drag (self, window);
    }
  else if (op & META_GRAB_OP_WINDOW_FLAG_KEYBOARD)
    {
      end_keyboard_grab (self);
      self->key_grab_window = window;
      g_object_add_weak_pointer (G_OBJECT (window), (gpointer *) &self->key_grab_window);
      meta_window_get_frame_rect (window, &self->key_grab_start);
      self->key_grab_resize = base != META_GRAB_OP_KEYBOARD_MOVING;
      if (self->key_grab_resize)
        {
          self->key_grab_op_id = g_signal_connect (window, "grab-op-changed",
                                                   G_CALLBACK (on_key_resize_edge), self);
          on_key_resize_edge (window, op, self);
        }
    }
  else if (op & META_GRAB_OP_WINDOW_DIR_MASK)
    {
      begin_resize (self, window, op);
    }
}

static void
on_grab_op_end (MetaDisplay        *display,
                MetaWindow         *window,
                MetaGrabOp          op,
                ShellTilingManager *self)
{
  if (self->drag_window || self->drag_timer)
    end_drag (self);
  if (self->resize_window || self->neighbours->len > 0)
    end_resize (self);
  end_keyboard_grab (self);
}

/* Keyboard
 *
 * Super+Left/Right pick a column and keep the window's rows; Super+Up/Down
 * pick the row within its column. The targets are the layout's tiles and
 * the work area's two halves (GNOME's Super+Left/Right). Nothing here
 * breaks a tie by the layout's order: equal candidates are merged. */

static gboolean
same_span (int a, int a_len, int b, int b_len)
{
  return ABS (a - b) <= NEIGHBOUR_TOLERANCE && ABS ((a + a_len) - (b + b_len)) <= NEIGHBOUR_TOLERANCE;
}

static gboolean
same_area (const MtkRectangle *a,
           const MtkRectangle *b)
{
  return same_span (a->x, a->width, b->x, b->width) && same_span (a->y, a->height, b->y, b->height);
}

static int
overlap (int a, int a_len, int b, int b_len)
{
  return MIN (a + a_len, b + b_len) - MAX (a, b);
}

static GArray *
layout_areas (Layout             *layout,
              const MtkRectangle *work_area)
{
  GArray *areas = g_array_new (FALSE, FALSE, sizeof (MtkRectangle));

  for (guint i = 0; i < layout->tiles->len; i++)
    {
      MtkRectangle t = tile_area (&g_array_index (layout->tiles, Tile, i), work_area);

      g_array_append_val (areas, t);
    }
  return areas;
}

static MtkRectangle
half_of (const MtkRectangle *work_area,
         gboolean            right)
{
  int w = work_area->width / 2;

  if (right)
    return (MtkRectangle) { work_area->x + w, work_area->y, work_area->width - w, work_area->height };
  return (MtkRectangle) { work_area->x, work_area->y, w, work_area->height };
}

/* The four quarters, as the screen edges give them (edge_area_at) */
static GArray *
quarter_areas (const MtkRectangle *wa)
{
  int half_w = wa->width / 2, half_h = wa->height / 2;
  MtkRectangle quarters[] = {
    { wa->x, wa->y, half_w, half_h },
    { wa->x, wa->y + half_h, half_w, wa->height - half_h },
    { wa->x + half_w, wa->y, wa->width - half_w, half_h },
    { wa->x + half_w, wa->y + half_h, wa->width - half_w, wa->height - half_h },
  };
  GArray *areas = g_array_sized_new (FALSE, FALSE, sizeof (MtkRectangle), G_N_ELEMENTS (quarters));

  g_array_append_vals (areas, quarters, G_N_ELEMENTS (quarters));
  return areas;
}

static gboolean
is_half (const MtkRectangle *area,
         const MtkRectangle *work_area)
{
  MtkRectangle left = half_of (work_area, FALSE), right = half_of (work_area, TRUE);

  return same_area (area, &left) || same_area (area, &right);
}

/* The union of the tiles in @tiles spanning columns @x, @width that overlap
 * rows @y, @height; FALSE when none does */
static gboolean
column_cells (GArray       *tiles,
              int           x,
              int           width,
              int           y,
              int           height,
              MtkRectangle *out)
{
  gboolean found = FALSE;

  for (guint i = 0; i < tiles->len; i++)
    {
      const MtkRectangle *t = &g_array_index (tiles, MtkRectangle, i);

      if (!same_span (t->x, t->width, x, width) ||
          overlap (t->y, t->height, y, height) <= NEIGHBOUR_TOLERANCE)
        continue;
      if (found)
        mtk_rectangle_union (out, t, out);
      else
        *out = *t;
      found = TRUE;
    }
  return found;
}

/* Whether @window fits in @area at its minimum size, gaps included; GNOME
 * likewise refuses tiles a window can't fit (meta_window_can_tile_side_by_side) */
static gboolean
fits (ShellTilingManager *self,
      MetaWindow         *window,
      const MtkRectangle *area,
      const MtkRectangle *work_area)
{
  MtkRectangle room = apply_gaps (self, area, work_area);
  MtkRectangle client = { 0, 0, 0, 0 }, frame;

  meta_window_get_min_size (window, &client.width, &client.height);
  meta_window_client_rect_to_frame_rect (window, &client, &frame);
  return frame.width <= room.width && frame.height <= room.height;
}

typedef struct
{
  MtkRectangle area;
  int distance;
  gboolean half;
} Candidate;

static int
compare_candidates (gconstpointer pa,
                    gconstpointer pb)
{
  const Candidate *a = pa, *b = pb;

  if (a->distance != b->distance)
    return a->distance < b->distance ? -1 : 1;
  if (a->half != b->half)
    return a->half ? 1 : -1;
  return a->area.width - b->area.width;
}

/* Super+Left/Right from @current, keeping rows @rows_y, @rows_height: the
 * nearest column that way whose near edge lies past the window's centre but
 * no further than its edge (next to it, or taking its far half), with the
 * cells of it that share the rows merged. A layout column wins over a half
 * at the same edge, the narrower of two columns there; one the window
 * can't fit in at its minimum size gives way to the next. */
static gboolean
horizontal_target (ShellTilingManager *self,
                   MetaWindow         *window,
                   GArray             *tiles,
                   const MtkRectangle *work_area,
                   const MtkRectangle *current,
                   int                 rows_y,
                   int                 rows_height,
                   Direction           dir,
                   MtkRectangle       *out)
{
  const int tol = NEIGHBOUR_TOLERANCE;
  MtkRectangle halves[2] = { half_of (work_area, FALSE), half_of (work_area, TRUE) };
  int left = current->x, right = current->x + current->width;
  double cx = current->x + current->width / 2.0;
  g_autoptr (GArray) candidates = g_array_new (FALSE, FALSE, sizeof (Candidate));
  g_autoptr (GArray) quarters = quarter_areas (work_area);

  for (guint i = 0; i < tiles->len + G_N_ELEMENTS (halves); i++)
    {
      gboolean half = i >= tiles->len;
      const MtkRectangle *t = half ? &halves[i - tiles->len] : &g_array_index (tiles, MtkRectangle, i);
      Candidate c = { *t, 0, half };
      int edge;

      if (dir == DIR_RIGHT)
        {
          edge = t->x;
          if (edge <= cx + tol || edge > right + tol)
            continue;
          c.distance = ABS (edge - right);
        }
      else
        {
          edge = t->x + t->width;
          if (edge >= cx - tol || edge < left - tol)
            continue;
          c.distance = ABS (left - edge);
        }

      if (overlap (t->y, t->height, rows_y, rows_height) <= tol)
        continue;

      /* Distances within the tolerance count as equal */
      c.distance = (c.distance + tol) / (2 * tol + 1);
      g_array_append_val (candidates, c);
    }

  g_array_sort (candidates, compare_candidates);

  for (guint i = 0; i < candidates->len; i++)
    {
      const Candidate *c = &g_array_index (candidates, Candidate, i);

      /* A half keeps the rows too: a quarter goes to the quarter beside it */
      column_cells (c->half ? quarters : tiles, c->area.x, c->area.width, rows_y, rows_height, out);

      if (!same_area (out, current) && fits (self, window, out, work_area))
        return TRUE;
    }
  return FALSE;
}

/* The facing column on the next monitor that way, keeping the rows (in
 * proportion); a half faces a half, and so does a window too wide for the
 * column */
static gboolean
facing_target (ShellTilingManager *self,
               MetaWindow         *window,
               const MtkRectangle *current,
               const MtkRectangle *work_area,
               int                 rows_y,
               int                 rows_height,
               int                 monitor,
               Direction           dir,
               MtkRectangle       *out,
               int                *out_monitor,
               MtkRectangle       *out_work_area)
{
  MetaWorkspace *ws = meta_window_get_workspace (window);
  int neighbour = meta_display_get_monitor_neighbor_index (meta_window_get_display (window), monitor,
                                                           dir == DIR_LEFT ? META_DISPLAY_LEFT
                                                                           : META_DISPLAY_RIGHT);
  g_autoptr (GArray) tiles = NULL;
  MtkRectangle wa;
  gboolean found = FALSE;
  int y, height;

  if (neighbour < 0 || !ws)
    return FALSE;

  meta_workspace_get_work_area_for_monitor (ws, neighbour, &wa);
  *out_monitor = neighbour;
  *out_work_area = wa;

  if (!is_half (current, work_area))
    {
      MtkRectangle best = { 0, };

      y = wa.y + (int) round ((double) (rows_y - work_area->y) * wa.height / work_area->height);
      height = (int) round ((double) rows_height * wa.height / work_area->height);
      tiles = layout_areas (selected_layout (self, neighbour), &wa);

      for (guint i = 0; i < tiles->len; i++)
        {
          const MtkRectangle *t = &g_array_index (tiles, MtkRectangle, i);
          gboolean facing = dir == DIR_RIGHT ? t->x <= wa.x + NEIGHBOUR_TOLERANCE
                                             : t->x + t->width >= wa.x + wa.width - NEIGHBOUR_TOLERANCE;

          if (facing && overlap (t->y, t->height, y, height) > NEIGHBOUR_TOLERANCE &&
              (!found || t->width < best.width - NEIGHBOUR_TOLERANCE))
            {
              best = *t;
              found = TRUE;
            }
        }
      if (found)
        {
          column_cells (tiles, best.x, best.width, y, height, out);
          found = fits (self, window, out, &wa);
        }
    }

  if (!found)
    *out = half_of (&wa, dir == DIR_RIGHT ? FALSE : TRUE);
  return fits (self, window, out, &wa);
}

/* Super+Up/Down within the window's column: its cells and the whole
 * column, as a ladder top <-> whole <-> bottom (two cells) or cell by cell;
 * rungs the window can't fit in are passed over. FALSE: nothing that way. */
static gboolean
vertical_target (ShellTilingManager *self,
                 MetaWindow         *window,
                 GArray             *tiles,
                 const MtkRectangle *work_area,
                 const MtkRectangle *current,
                 Direction           dir,
                 MtkRectangle       *out)
{
  g_autoptr (GArray) ladder = g_array_new (FALSE, FALSE, sizeof (MtkRectangle));
  g_autoptr (GArray) cells = g_array_new (FALSE, FALSE, sizeof (MtkRectangle));
  g_autoptr (GArray) quarters = quarter_areas (work_area);
  MtkRectangle whole = { 0, };
  double cy = current->y + current->height / 2.0;
  int at = -1, step = dir == DIR_UP ? -1 : 1;
  gboolean in_half = FALSE;

  /* The layout's cells in the window's column; a half's are its quarters */
  for (int pass = 0; pass < 2 && cells->len < 2; pass++)
    {
      GArray *source = pass == 0 ? tiles : quarters;

      g_array_set_size (cells, 0);
      for (guint i = 0; i < source->len; i++)
        {
          const MtkRectangle *t = &g_array_index (source, MtkRectangle, i);
          guint j;

          if (!same_span (t->x, t->width, current->x, current->width))
            continue;
          for (j = 0; j < cells->len && g_array_index (cells, MtkRectangle, j).y < t->y; j++)
            ;
          g_array_insert_val (cells, j, *t);
          if (cells->len == 1)
            whole = *t;
          else
            mtk_rectangle_union (&whole, t, &whole);
        }
      in_half = pass == 1;
    }

  if (cells->len < 2)
    return FALSE;

  if (cells->len == 2)
    {
      g_array_append_val (ladder, g_array_index (cells, MtkRectangle, 0));
      g_array_append_val (ladder, whole);
      g_array_append_val (ladder, g_array_index (cells, MtkRectangle, 1));
    }
  else
    {
      g_array_append_vals (ladder, cells->data, cells->len);
    }

  for (guint i = 0; i < ladder->len && at < 0; i++)
    if (same_area (&g_array_index (ladder, MtkRectangle, i), current))
      at = i;

  if (at < 0)
    {
      /* Not on a rung: the whole column counts as its middle, else the
       * cell holding its centre */
      if (same_span (whole.y, whole.height, current->y, current->height) && cells->len == 2)
        at = 1;
      for (guint i = 0; i < cells->len && at < 0; i++)
        {
          const MtkRectangle *c = &g_array_index (cells, MtkRectangle, i);

          if (cy >= c->y && cy < c->y + c->height)
            at = cells->len == 2 ? (i == 0 ? 0 : 2) : (int) i;
        }
      if (at < 0)
        return FALSE;
    }

  /* A half itself maximizes with Up and restores with Down, as GNOME's;
   * only a quarter walks the rungs */
  if (in_half && at == 1)
    return FALSE;

  for (at += step; at >= 0 && at < (int) ladder->len; at += step)
    {
      *out = g_array_index (ladder, MtkRectangle, at);
      if (fits (self, window, out, work_area))
        return TRUE;
    }
  return FALSE;
}

/* Super+Down on a tiled window with nothing below: back to its own size,
 * as GNOME's restore. */
static void
restore_window (MetaWindow         *window,
                WindowTile         *wt,
                const MtkRectangle *work_area)
{
  gboolean has_original = wt->has_original;
  MtkRectangle original = wt->original;

  untile_window (window);
  /* No size of its own known (a client that never answered the
   * unmaximize): two thirds of the work area, centred */
  if (!has_original)
    {
      original.width = work_area->width * 2 / 3;
      original.height = work_area->height * 2 / 3;
      original.x = work_area->x + (work_area->width - original.width) / 2;
      original.y = work_area->y + (work_area->height - original.height) / 2;
    }

  /* Keep it on the monitor it is on now */
  if (!mtk_rectangle_overlap (&original, work_area))
    {
      original.x = work_area->x + (work_area->width - original.width) / 2;
      original.y = work_area->y + (work_area->height - original.height) / 2;
    }
  move_frame (window, &original, TRUE);
}

/* The tile @window is in: the one it was given, unless it has since moved
 * to another monitor or the work area changed (Super+Shift+arrows, a new
 * resolution); then the tile its frame now fills, snapped to the edges of
 * the targets near it */
static MtkRectangle
current_tile (ShellTilingManager *self,
              MetaWindow         *window,
              WindowTile         *wt,
              GArray             *tiles,
              const MtkRectangle *work_area,
              int                 monitor)
{
  MtkRectangle frame, area;
  int x1, y1, x2, y2;

  if (wt->monitor == monitor && mtk_rectangle_equal (&wt->work_area, work_area))
    return wt->area;

  meta_window_get_frame_rect (window, &frame);
  area = remove_gaps (self, &frame, work_area);
  x1 = area.x, y1 = area.y, x2 = area.x + area.width, y2 = area.y + area.height;

  for (guint i = 0; i < tiles->len + 2; i++)
    {
      MtkRectangle t = i < tiles->len ? g_array_index (tiles, MtkRectangle, i)
                                      : half_of (work_area, i == tiles->len + 1);
      int edges_x[2] = { t.x, t.x + t.width }, edges_y[2] = { t.y, t.y + t.height };
      const int snap = 24;

      for (int e = 0; e < 2; e++)
        {
          if (ABS (x1 - edges_x[e]) <= snap) x1 = edges_x[e];
          if (ABS (x2 - edges_x[e]) <= snap) x2 = edges_x[e];
          if (ABS (y1 - edges_y[e]) <= snap) y1 = edges_y[e];
          if (ABS (y2 - edges_y[e]) <= snap) y2 = edges_y[e];
        }
    }

  area = (MtkRectangle) { x1, y1, MAX (x2 - x1, 1), MAX (y2 - y1, 1) };
  set_tile (self, window, wt, &area, work_area, monitor, still_standing_in (window, wt, monitor));
  wt->has_rows = FALSE;
  return wt->area;
}

/* The way back from a move to the next monitor: the opposite key, from
 * the tile it was moved to, returns it to the tile it came from */
static gboolean
back_target (ShellTilingManager *self,
             MetaWindow         *window,
             WindowTile         *wt,
             const MtkRectangle *current,
             int                 monitor,
             Direction           dir,
             MtkRectangle       *out,
             int                *out_monitor,
             MtkRectangle       *out_work_area)
{
  MetaWorkspace *ws = meta_window_get_workspace (window);
  MetaDisplay *display = meta_window_get_display (window);
  MtkRectangle wa;

  if (!wt->has_back || wt->back_dir != dir || !same_area (current, &wt->back_from) ||
      !ws || wt->back_monitor >= meta_display_get_n_monitors (display) ||
      meta_display_get_monitor_neighbor_index (display, monitor,
                                               dir == DIR_LEFT ? META_DISPLAY_LEFT
                                                               : META_DISPLAY_RIGHT) != wt->back_monitor)
    return FALSE;

  meta_workspace_get_work_area_for_monitor (ws, wt->back_monitor, &wa);
  if (!mtk_rectangle_contains_rect (&wa, &wt->back_area) || !fits (self, window, &wt->back_area, &wa))
    return FALSE;

  *out = wt->back_area;
  *out_monitor = wt->back_monitor;
  *out_work_area = wa;
  return TRUE;
}

static void
maximize_remembering (MetaWindow *window)
{
  WindowTile *wt = window_tile (window, TRUE);

  meta_window_get_frame_rect (window, &wt->unmaximized);
  wt->has_unmaximized = TRUE;
  meta_window_maximize (window);
}

/* A key with nothing to do still shows it landed */
static void
nudge (MetaWindow *window,
       Direction   dir)
{
  shell_window_manager_nudge (shell_window_manager_get_default (), window,
                              dir == DIR_LEFT ? -1 : dir == DIR_RIGHT ? 1 : 0,
                              dir == DIR_UP ? -1 : dir == DIR_DOWN ? 1 : 0);
}

static void
move_in_direction (ShellTilingManager *self,
                   MetaWindow         *window,
                   Direction           dir)
{
  WindowTile *wt;
  MetaWorkspace *ws;
  int monitor;
  gboolean maximized, tiled;
  MtkRectangle work_area, current, target, target_work_area, original;
  int target_monitor, rows_y, rows_height, back_from_monitor = -1;
  MtkRectangle back_from = { 0, };
  gboolean back = FALSE;
  g_autoptr (GArray) tiles = NULL;

  /* First: the end of a resize may run a refit that moves the window */
  finish_resize (self);
  wt = window_tile (window, FALSE);
  ws = meta_window_get_workspace (window);
  monitor = meta_window_get_monitor (window);
  maximized = meta_window_is_maximized (window);
  tiled = wt && wt->tiled;
  if (!ws || monitor < 0)
    return;

  /* Down on a window maximized any way (the compositor's own half, one
   * maximized vertically) restores it, as GNOME */
  if (dir == DIR_DOWN && meta_window_get_maximize_flags (window))
    {
      meta_window_unmaximize (window);
      return;
    }

  /* Windows the tiler doesn't take still maximize and restore, as GNOME */
  if (!is_tileable (window))
    {
      if (dir == DIR_UP && !maximized && meta_window_can_maximize (window))
        meta_window_maximize (window);
      else if (!maximized)
        nudge (window, dir);
      return;
    }

  meta_workspace_get_work_area_for_monitor (ws, monitor, &work_area);
  tiles = layout_areas (selected_layout (self, monitor), &work_area);
  target_monitor = monitor;
  target_work_area = work_area;

  if (maximized)
    {
      /* Up does nothing; Left/Right take a half, as GNOME (Down
       * unmaximized it above, back to its tile if it had one) */
      if (dir == DIR_UP)
        return;
      tiled = FALSE;
    }

  if (!tiled)
    {
      if (dir == DIR_UP)
        {
          if (meta_window_can_maximize (window))
            maximize_remembering (window);
          else
            nudge (window, dir);
          return;
        }
      /* GNOME's Super+Down on a window that is neither maximized nor
       * tiled does nothing */
      if (dir == DIR_DOWN)
        {
          nudge (window, dir);
          return;
        }

      target = half_of (&work_area, dir == DIR_RIGHT);
      /* GNOME doesn't tile a window that can't fit in the half */
      if (!fits (self, window, &target, &work_area))
        {
          nudge (window, dir);
          return;
        }
      if (wt)
        wt->has_rows = FALSE;
    }
  else if (dir == DIR_UP || dir == DIR_DOWN)
    {
      current = current_tile (self, window, wt, tiles, &work_area, monitor);
      wt->has_rows = FALSE;
      if (!vertical_target (self, window, tiles, &work_area, &current, dir, &target))
        {
          if (dir == DIR_UP && meta_window_can_maximize (window))
            meta_window_maximize (window);
          else if (dir == DIR_DOWN)
            restore_window (window, wt, &work_area);
          else
            nudge (window, dir);
          return;
        }
    }
  else
    {
      current = current_tile (self, window, wt, tiles, &work_area, monitor);
      rows_y = wt->has_rows ? wt->rows_y : current.y;
      rows_height = wt->has_rows ? wt->rows_height : current.height;

      if (horizontal_target (self, window, tiles, &work_area, &current, rows_y, rows_height, dir, &target))
        ;
      else if (!back_target (self, window, wt, &current, monitor, dir,
                             &target, &target_monitor, &target_work_area) &&
               !facing_target (self, window, &current, &work_area, rows_y, rows_height, monitor, dir,
                               &target, &target_monitor, &target_work_area))
        {
          nudge (window, dir);
          return;
        }
      else if (target_monitor != monitor)
        {
          /* The opposite key brings it back to the tile it left, even
           * when the monitor there gave it a half for a column */
          back = TRUE;
          back_from = current;
          back_from_monitor = monitor;
        }

      /* Into a taller tile: remember the rows, so the way back keeps them */
      if (target_monitor == monitor && target.height > rows_height + NEIGHBOUR_TOLERANCE)
        {
          wt->has_rows = TRUE;
          wt->rows_y = rows_y;
          wt->rows_height = rows_height;
        }
      else
        {
          wt->has_rows = FALSE;
        }
    }

  meta_window_get_frame_rect (window, &original);
  place_window (self, window, &target, &target_work_area, target_monitor, &original);
  wt = window_tile (window, FALSE);
  wt->has_back = back;
  if (back)
    {
      wt->back_from = target;
      wt->back_area = back_from;
      wt->back_monitor = back_from_monitor;
      wt->back_dir = dir == DIR_LEFT ? DIR_RIGHT : DIR_LEFT;
    }
}

static void
handle_key (MetaDisplay        *display,
            MetaWindow         *window,
            const ClutterEvent *event,
            MetaKeyBinding     *binding,
            gpointer            user_data)
{
  ShellTilingManager *self = shell_tiling_manager_get_default ();
  Direction dir = GPOINTER_TO_INT (user_data);

  if (!window)
    window = meta_display_get_focus_window (display);
  if (window)
    move_in_direction (self, window, dir);
}

static void
sync_keybindings (ShellTilingManager *self)
{
  static const struct
  {
    const char *name;
    Direction dir;
  } keys[] = {
    { "toggle-tiled-left", DIR_LEFT },
    { "toggle-tiled-right", DIR_RIGHT },
    { "maximize", DIR_UP },
    { "unmaximize", DIR_DOWN },
  };
  gboolean on = self->enabled && g_settings_get_boolean (self->settings, "keyboard");

  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    meta_keybindings_set_custom_handler (keys[i].name,
                                         on ? handle_key : NULL,
                                         on ? GINT_TO_POINTER (keys[i].dir) : NULL,
                                         NULL);
}

/* Keeping tiles fitted
 *
 * A tile is a share of its monitor's work area, as the compositor's own
 * halves are a mode rather than a frame: a new scale or resolution, a
 * monitor coming or going, a panel or a gap setting changing, and each
 * tiled window is fitted again to the share it had. */

#define FILL_SHORTFALL_MAX 64
#define FILL_CHECK_MS 500

/* Whether @window came back a little short of its tile, from the tile's
 * corner, as a client that sizes itself while floating does (foot snaps
 * to whole cells): not on its way from another tile, nor held by its own
 * maximum size */
static gboolean
short_of_tile (ShellTilingManager *self,
               MetaWindow         *window,
               WindowTile         *wt)
{
  MtkRectangle frame, want;
  int min_width, min_height, max_width, max_height;
  gboolean short_x, short_y;

  if (!wt->tiled || wt->fill || wt->unmaximize_id || wt->unmaximize_later ||
      window == self->resize_window || find_neighbour (self, window) ||
      meta_window_get_maximize_flags (window) || meta_window_is_fullscreen (window))
    return FALSE;

  meta_window_get_frame_rect (window, &frame);
  want = apply_gaps (self, &wt->area, &wt->work_area);
  if (frame.x != want.x || frame.y != want.y ||
      frame.width > want.width || frame.height > want.height ||
      want.width - frame.width > FILL_SHORTFALL_MAX ||
      want.height - frame.height > FILL_SHORTFALL_MAX)
    return FALSE;

  frame_size_limits (window, &min_width, &min_height, &max_width, &max_height);
  short_x = frame.width < want.width && max_width > frame.width;
  short_y = frame.height < want.height && max_height > frame.height;
  return short_x || short_y;
}

/* Still short after a second ask: every edge is tiled, which such a
 * client fills exactly */
static gboolean
on_fill_check (gpointer data)
{
  ShellTilingManager *self = shell_tiling_manager_get_default ();
  MetaWindow *window = data;
  WindowTile *wt = window_tile (window, FALSE);

  wt->fill_check = 0;
  g_clear_signal_handler (&wt->fill_unmanaging_id, window);
  if (short_of_tile (self, window, wt))
    {
      wt->fill = TRUE;
      mark_tiled (self, window, &wt->area, &wt->work_area);
      move_into (self, window, &wt->area, &wt->work_area, FALSE);
    }
  return G_SOURCE_REMOVE;
}

static void
on_fill_unmanaging (MetaWindow *window)
{
  stop_fill_check (window, window_tile (window, FALSE));
}

/* Short once may be a client answering an older size late: it is asked
 * for the tile again, and judged when it has had time to answer */
static void
on_tiled_size_changed (MetaWindow         *window,
                       ShellTilingManager *self)
{
  WindowTile *wt = window_tile (window, FALSE);

  if (!wt || wt->fill_check || !short_of_tile (self, window, wt))
    return;

  move_into (self, window, &wt->area, &wt->work_area, FALSE);
  wt->fill_unmanaging_id = g_signal_connect (window, "unmanaging",
                                             G_CALLBACK (on_fill_unmanaging), NULL);
  wt->fill_check = g_timeout_add (FILL_CHECK_MS, on_fill_check, window);
  g_source_set_name_by_id (wt->fill_check, "[nitronic-shell] tiling fill check");
}

/* The tile @share (edges as shares) is in @work_area; an edge two tiles
 * share comes out the same for both */
static MtkRectangle
share_area (const double        share[4],
            const MtkRectangle *work_area)
{
  int x1 = work_area->x + (int) round (share[0] * work_area->width);
  int y1 = work_area->y + (int) round (share[1] * work_area->height);
  int x2 = work_area->x + (int) round (share[2] * work_area->width);
  int y2 = work_area->y + (int) round (share[3] * work_area->height);

  return (MtkRectangle) { x1, y1, MAX (x2 - x1, 1), MAX (y2 - y1, 1) };
}

/* Where @window's tile is now: its share of the work area of the monitor
 * it was tiled on, found by connector. @adopt: a window the compositor
 * moved to another monitor takes its tile there. FALSE with no monitor */
static gboolean
tile_now (MetaWindow   *window,
          WindowTile   *wt,
          gboolean      adopt,
          int          *out_monitor,
          gboolean     *out_gone,
          MtkRectangle *out_work_area,
          MtkRectangle *out_area)
{
  MetaWorkspace *ws = meta_window_get_workspace (window);
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  gboolean gone = FALSE;
  int monitor = -1;

  if (!ws)
    return FALSE;
  if (wt->connector)
    monitor = meta_monitor_manager_get_monitor_for_connector (meta_backend_get_monitor_manager (backend),
                                                              wt->connector);
  /* Its monitor is gone: a tile on the one the window was moved to,
   * until its own comes back */
  if (monitor < 0)
    {
      gone = TRUE;
      monitor = meta_window_get_monitor (window);
    }
  if (monitor < 0)
    return FALSE;
  /* Its monitor is there, but the compositor moved the window to another
   * (Super+Shift+arrow, the window menu, the overview; the shell's own
   * moves make the tile's monitor the window's preferred one, so a change
   * of monitors doesn't count): the tile goes with it, the same share of
   * its new monitor */
  if (adopt && !gone && !wt->stand_in && monitor != meta_window_get_monitor (window) &&
      meta_window_get_monitor (window) >= 0 &&
      !(shell_tiling_manager_get_default ()->monitors_changed &&
        same_identity (monitor, meta_window_get_monitor (window))))
    monitor = meta_window_get_monitor (window);

  meta_workspace_get_work_area_for_monitor (ws, monitor, out_work_area);
  *out_area = share_area (wt->share, out_work_area);
  *out_monitor = monitor;
  *out_gone = gone;
  return TRUE;
}

/* Fits @window to its share of the work area now. @force: the gaps
 * changed, so the frame moves even with the tile where it was. A tile its
 * window no longer fits in (a smaller monitor) gives it its own size */
static void
refit_window_adopting (ShellTilingManager *self,
                       MetaWindow         *window,
                       WindowTile         *wt,
                       gboolean            animate,
                       gboolean            force,
                       gboolean            adopt)
{
  MtkRectangle work_area, area;
  gboolean gone;
  int monitor;

  if (window == self->drag_window || window == self->key_grab_window ||
      wt->unmaximize_id || wt->unmaximize_later ||
      meta_window_get_maximize_flags (window) || meta_window_is_fullscreen (window) ||
      !tile_now (window, wt, adopt, &monitor, &gone, &work_area, &area))
    return;
  if (!force && monitor == wt->monitor && gone == wt->stand_in &&
      mtk_rectangle_equal (&area, &wt->area) &&
      mtk_rectangle_equal (&work_area, &wt->work_area))
    return;

  if (!fits (self, window, &area, &work_area))
    {
      restore_window (window, wt, &work_area);
      return;
    }

  /* The way back and the rows hold while the tile is the same one */
  if (monitor != wt->monitor || !mtk_rectangle_equal (&area, &wt->area))
    {
      wt->has_rows = FALSE;
      wt->has_back = FALSE;
    }
  set_tile (self, window, wt, &area, &work_area, monitor, gone);
  mark_tiled (self, window, &area, &work_area);
  move_into (self, window, &area, &work_area, animate);
}

static void
refit_window (ShellTilingManager *self,
              MetaWindow         *window,
              WindowTile         *wt,
              gboolean            animate,
              gboolean            force)
{
  refit_window_adopting (self, window, wt, animate, force, TRUE);
}

static void
refit_all (ShellTilingManager *self,
           gboolean            animate,
           gboolean            force)
{
  GList *windows;

  if (!self->enabled)
    return;

  /* A resize under way (a workspace added mid-drag changes the work
   * areas too): once it is over */
  if (self->resize_window || self->key_grab_window || self->resize_settle)
    {
      /* In place if any of them is (a change of monitors) */
      self->refit_pending_animate = (self->refit_pending ? self->refit_pending_animate : TRUE) && animate;
      self->refit_pending = TRUE;
      self->refit_pending_force |= force;
      return;
    }
  self->refit_pending = self->refit_pending_animate = self->refit_pending_force = FALSE;
  windows = meta_display_list_all_windows (self->display);
  for (GList *l = windows; l; l = l->next)
    {
      WindowTile *wt = window_tile (l->data, FALSE);

      if (wt && wt->tiled)
        refit_window (self, l->data, wt, animate, force);
    }
  g_list_free (windows);
}

/* The work areas changed during a resize, which is over now */
static void
run_pending_refit (ShellTilingManager *self)
{
  if (self->refit_pending && !self->resize_window && !self->key_grab_window &&
      !self->resize_settle)
    refit_all (self, self->refit_pending_animate, self->refit_pending_force);
}

static gboolean
on_monitors_settled (gpointer data)
{
  ShellTilingManager *self = data;

  self->monitors_settled = 0;
  self->monitors_changed = FALSE;
  return G_SOURCE_REMOVE;
}

/* A panel, a strut or a monitor's work area changed: the tiles move with
 * it, as a Super+arrow would move them. After a new scale, resolution or
 * set of monitors they are in place at once, as the compositor fits its
 * own halves; so too when the panels' struts follow the new monitors (a
 * second change, queued after the first) */
#define MONITORS_SETTLE_MS 250

static void
on_workareas_changed (ShellTilingManager *self)
{
  refit_all (self, !self->monitors_changed, FALSE);
  if (self->monitors_changed && !self->monitors_settled)
    {
      self->monitors_settled = g_timeout_add (MONITORS_SETTLE_MS, on_monitors_settled, self);
      g_source_set_name_by_id (self->monitors_settled, "[nitronic-shell] tiling monitors settled");
    }
}

static void
on_monitors_changed (ShellTilingManager *self)
{
  self->monitors_changed = TRUE;
  g_clear_handle_id (&self->monitors_settled, g_source_remove);
}

/* Settings */

static void
sync_settings (ShellTilingManager *self)
{
  gboolean enabled = self->ui_group != NULL &&
                     g_settings_get_boolean (self->settings, "enabled");
  g_autofree char *activation = NULL;
  g_autofree char *span = NULL;
  int inner_gap = self->inner_gap, outer_gap = self->outer_gap;

  if (!enabled && self->drag_window)
    end_drag (self);
  /* Off: no window keeps a tile nothing manages any more */
  if (!enabled && self->enabled)
    {
      GList *windows = meta_display_list_all_windows (self->display);

      finish_resize (self);
      for (GList *l = windows; l; l = l->next)
        {
          WindowTile *wt = window_tile (l->data, FALSE);

          if (wt && wt->tiled)
            untile_window (l->data);
        }
      g_list_free (windows);
    }

  self->enabled = enabled;
  load_layouts (self);
  if (self->monitor >= 0)
    self->drag_layout = selected_layout (self, self->monitor);

  activation = g_settings_get_string (self->settings, "activation-key");
  span = g_settings_get_string (self->settings, "span-key");
  self->activation_mask = modifier_mask (activation);
  self->span_mask = g_settings_get_boolean (self->settings, "span-multiple-tiles")
    ? modifier_mask (span) : 0;
  self->screen_edges = g_settings_get_boolean (self->settings, "screen-edges");
  self->snap_assistant = g_settings_get_boolean (self->settings, "snap-assistant");
  self->edge_offset = g_settings_get_int (self->settings, "edge-offset");
  self->quarter_threshold = g_settings_get_int (self->settings, "quarter-threshold");
  self->snap_threshold = g_settings_get_int (self->settings, "snap-assistant-threshold");
  self->inner_gap = g_settings_get_int (self->settings, "inner-gap");
  self->outer_gap = g_settings_get_int (self->settings, "outer-gap");
  if (self->inner_gap != inner_gap || self->outer_gap != outer_gap)
    refit_all (self, TRUE, TRUE);
  meta_prefs_set_shell_handles_edge_tiling (enabled &&
                                            g_settings_get_boolean (self->settings, "screen-edges"));
  sync_keybindings (self);
}

static void
on_settings_changed (ShellTilingManager *self)
{
  sync_settings (self);
}

/**
 * shell_tiling_manager_enable:
 * @self: the #ShellTilingManager
 * @ui_group: the actor the snap assistant is shown in
 *
 * Starts tiling, following its settings.
 */
void
shell_tiling_manager_enable (ShellTilingManager *self,
                             ClutterActor       *ui_group)
{
  g_return_if_fail (SHELL_IS_TILING_MANAGER (self));

  if (self->ui_group)
    return;

  self->ui_group = ui_group;
  self->display = shell_global_get_display (shell_global_get ());

  g_signal_connect_object (self->display, "grab-op-begin",
                           G_CALLBACK (on_grab_op_begin), self, 0);
  g_signal_connect_object (self->display, "grab-op-end",
                           G_CALLBACK (on_grab_op_end), self, 0);
  g_signal_connect_object (self->display, "workareas-changed",
                           G_CALLBACK (on_workareas_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ())),
                           "monitors-changed",
                           G_CALLBACK (on_monitors_changed), self, G_CONNECT_SWAPPED);

  sync_settings (self);
}

static void
shell_tiling_manager_class_init (ShellTilingManagerClass *klass)
{
  window_tile_quark = g_quark_from_static_string ("nitronic-window-tile");
}

static void
shell_tiling_manager_init (ShellTilingManager *self)
{
  self->settings = g_settings_new (TILING_SCHEMA);
  self->layouts = g_ptr_array_new_with_free_func (layout_free);
  self->overlay_tiles = g_ptr_array_new ();
  self->snap_hits = g_array_new (FALSE, FALSE, sizeof (SnapHit));
  self->neighbours = g_array_new (FALSE, FALSE, sizeof (Neighbour));
  self->monitor = -1;

  g_signal_connect_swapped (self->settings, "changed",
                            G_CALLBACK (on_settings_changed), self);
  load_layouts (self);
}

/**
 * shell_tiling_manager_get_default:
 *
 * Returns: (transfer none): the shell's #ShellTilingManager
 */
ShellTilingManager *
shell_tiling_manager_get_default (void)
{
  static ShellTilingManager *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_TILING_MANAGER, NULL);

  return instance;
}
