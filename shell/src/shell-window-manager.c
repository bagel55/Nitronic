/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The window manager side of the shell: window animations (map, destroy,
 * minimize, resize), dimming parents of modal dialogs, dynamic workspaces,
 * the workspace keybindings and their switcher popup, the switch animation
 * with its swipe gesture, the tile preview, the resize popup and the
 * window menu. The compositor plugin (shell-plugin.c) calls in here, and
 * the shell's keybindings are allowed per action mode here. Replaces
 * js/ui/windowManager.js.
 */

#include "config.h"

#include <math.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/keybindings.h>
#include <meta/meta-background-group.h>
#include <meta/meta-backend.h>
#include <meta/meta-startup-notification.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>

#include "shell-window-manager.h"
#include "shell-action-modes.h"
#include "shell-background.h"
#include "shell-ease.h"
#include "shell-edge-drag-gesture.h"
#include "shell-global.h"
#include "shell-input-sources.h"
#include "shell-layout-manager.h"
#include "shell-modal-dialog.h"
#include "shell-monitor-constraint.h"
#include "shell-osd-window-manager.h"
#include "shell-permission-dialogs.h"
#include "shell-popup-menu.h"
#include "shell-screenshot-ui.h"
#include "shell-session-mode.h"
#include "shell-swipe-tracker.h"
#include "shell-switcher-popup.h"
#include "shell-system-dialogs.h"
#include "shell-util.h"
#include "shell-window-tracker.h"
#include "shell-window-manager-private.h"
#include "shell-workspace-switcher-popup.h"
#include "shell-schemas.h"

#define MINIMIZE_WINDOW_ANIMATION_TIME 400
#define MINIMIZE_WINDOW_ANIMATION_MODE CLUTTER_EASE_OUT_EXPO
#define SHOW_WINDOW_ANIMATION_TIME 150
#define DIALOG_SHOW_WINDOW_ANIMATION_TIME 100
#define DESTROY_WINDOW_ANIMATION_TIME 150
#define DIALOG_DESTROY_WINDOW_ANIMATION_TIME 100
#define WINDOW_ANIMATION_TIME 250
#define NUDGE_TRANSITION "nitronic-nudge"
#define NUDGE_DISTANCE 8
#define NUDGE_MS 240
#define NUDGE_DIM_OPACITY 180
#define SCROLL_TIMEOUT_TIME 150
#define DIM_BRIGHTNESS -0.3
#define DIM_TIME 500
#define UNDIM_TIME 250

#define MIN_NUM_WORKSPACES 2
#define WORKSPACE_SPACING 100

/* When the last window closed on a workspace is a dialog or splash screen,
 * it might be shown before the main window of an application, so the app
 * gets this long to map another window before the workspace goes away. */
#define LAST_WINDOW_GRACE_TIME 1000

#define WINDOW_DIMMER_EFFECT_NAME "nitronic-shell-window-dimmer"

struct _ShellWindowManager
{
  GObject parent_instance;

  gboolean started;
  MetaPlugin *plugin;
  GHashTable *allowed_keybindings; /* name -> ShellActionMode */

  GHashTable *minimizing;
  GHashTable *unminimizing;
  GHashTable *mapping;
  GHashTable *resizing;
  GHashTable *resize_pending;
  GHashTable *destroying;
  GHashTable *skipped_actors;
  GHashTable *animation_info; /* actor -> ResizeInfo */

  gboolean is_workspace_prepended;
  gboolean can_scroll;
  int block_count;
  gboolean switch_in_progress;

  gboolean overview_visible;
  gboolean overview_closing;

  ShellWorkspaceSwitcherPopup *workspace_switcher_popup;
  ClutterActor *tile_preview;
  MtkRectangle tile_preview_rect;   /* valid while tile_preview_monitor >= 0 */
  int tile_preview_monitor;
  gboolean tile_preview_showing;
  ClutterActor *resize_popup;

  /* Window menu */
  ShellPopupMenuManager *menu_manager;
  ClutterActor *menu_source;

  /* Dynamic workspaces */
  gboolean has_tracker;
  GPtrArray *workspaces;
  guint check_workspaces_id;
  gboolean pause_workspace_check;
  GSettings *workspace_settings;

  /* Workspace switch animation */
  ShellSwipeTracker *swipe_tracker;
  MetaWindow *moving_window;
  struct _SwitchData *switch_data;
  ClutterGrab *grab;

  /* Workspaces adjustment */
  StAdjustment *workspaces_adjustment;
  GPtrArray *workspace_adjustments; /* weak */
};

enum
{
  PROP_0,
  PROP_OVERVIEW_VISIBLE,
  PROP_OVERVIEW_CLOSING,
  N_PROPS
};

static GParamSpec *props[N_PROPS];

enum { SWITCH_WORKSPACE, N_SIGNALS };
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellWindowManager, shell_window_manager, G_TYPE_OBJECT)

static ShellWindowManager *the_window_manager;

/* Workspaces adjustment */

static void
on_workspaces_upper_changed (ShellWindowManager *self)
{
  /* A workspace might have been inserted or removed before the active one,
   * which puts the adjustments out of sync */
  for (guint i = 0; i < self->workspace_adjustments->len; i++)
    {
      StAdjustment *adj = g_ptr_array_index (self->workspace_adjustments, i);

      if (adj)
        st_adjustment_remove_transition (adj, "value");
    }

  st_adjustment_remove_transition (self->workspaces_adjustment, "value");
  st_adjustment_set_value (self->workspaces_adjustment,
                           meta_workspace_manager_get_active_workspace_index (shell_global_get_workspace_manager (shell_global_get ())));
}

static void
ensure_workspaces_adjustment (ShellWindowManager *self)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());

  if (self->workspaces_adjustment)
    return;

  self->workspaces_adjustment =
    g_object_new (ST_TYPE_ADJUSTMENT,
                  "value", (double) meta_workspace_manager_get_active_workspace_index (manager),
                  "lower", 0.0,
                  "page-increment", 1.0,
                  "page-size", 1.0,
                  "step-increment", 0.0,
                  "upper", (double) meta_workspace_manager_get_n_workspaces (manager),
                  NULL);
  g_object_bind_property (manager, "n-workspaces",
                          self->workspaces_adjustment, "upper",
                          G_BINDING_SYNC_CREATE);
  g_signal_connect_swapped (self->workspaces_adjustment, "notify::upper",
                            G_CALLBACK (on_workspaces_upper_changed), self);
}

static void
on_adjustment_finalized (gpointer  data,
                         GObject  *where)
{
  ShellWindowManager *self = data;

  g_ptr_array_remove (self->workspace_adjustments, where);
}

/**
 * shell_window_manager_create_workspaces_adjustment:
 * @self: a #ShellWindowManager
 * @actor: the actor that animates the adjustment
 *
 * Creates an adjustment whose lower, upper and value follow the workspaces.
 * Users of the adjustment must only change its value.
 *
 * Returns: (transfer full): a new #StAdjustment
 */
StAdjustment *
shell_window_manager_create_workspaces_adjustment (ShellWindowManager *self,
                                                   ClutterActor       *actor)
{
  static const char *synced[] = { "lower", "page-increment", "page-size",
                                  "step-increment", "upper" };
  StAdjustment *adjustment;

  g_return_val_if_fail (SHELL_IS_WINDOW_MANAGER (self), NULL);

  ensure_workspaces_adjustment (self);

  adjustment = g_object_new (ST_TYPE_ADJUSTMENT, "actor", actor, NULL);
  for (guint i = 0; i < G_N_ELEMENTS (synced); i++)
    g_object_bind_property (self->workspaces_adjustment, synced[i],
                            adjustment, synced[i], G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->workspaces_adjustment, "value",
                          adjustment, "value",
                          G_BINDING_SYNC_CREATE | G_BINDING_BIDIRECTIONAL);

  g_ptr_array_add (self->workspace_adjustments, adjustment);
  g_object_weak_ref (G_OBJECT (adjustment), on_adjustment_finalized, self);

  return adjustment;
}

/* Dynamic workspaces */

typedef struct
{
  MetaWindow *last_removed_window; /* weak */
  guint keep_alive_id;
} WorkspaceData;

static void
workspace_data_free (WorkspaceData *data)
{
  g_clear_handle_id (&data->keep_alive_id, g_source_remove);
  if (data->last_removed_window)
    g_object_remove_weak_pointer (G_OBJECT (data->last_removed_window),
                                  (gpointer *) &data->last_removed_window);
  g_free (data);
}

static WorkspaceData *
workspace_data (MetaWorkspace *workspace)
{
  WorkspaceData *data = g_object_get_data (G_OBJECT (workspace), "shell-workspace-data");

  if (!data)
    {
      data = g_new0 (WorkspaceData, 1);
      g_object_set_data_full (G_OBJECT (workspace), "shell-workspace-data", data,
                              (GDestroyNotify) workspace_data_free);
    }

  return data;
}

static gboolean
check_workspaces (gpointer user_data)
{
  ShellWindowManager *self = user_data;
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  g_autoptr (GArray) empty = NULL;
  g_autoptr (GList) actors = NULL;
  GSList *sequences;
  int last_index, last_empty_index, active, i;

  if (!meta_prefs_get_dynamic_workspaces ())
    {
      self->check_workspaces_id = 0;
      return G_SOURCE_REMOVE;
    }

  /* Don't change workspaces while something has paused it */
  if (self->pause_workspace_check)
    return G_SOURCE_CONTINUE;

  empty = g_array_new (FALSE, TRUE, sizeof (gboolean));
  for (i = 0; i < (int) self->workspaces->len; i++)
    {
      WorkspaceData *data = workspace_data (g_ptr_array_index (self->workspaces, i));
      MetaWindow *last = data->last_removed_window;
      gboolean is_empty = TRUE;

      if (data->keep_alive_id)
        is_empty = FALSE;

      if (last)
        {
          MetaWindowType type = meta_window_get_window_type (last);

          if (type == META_WINDOW_SPLASHSCREEN || type == META_WINDOW_DIALOG ||
              type == META_WINDOW_MODAL_DIALOG)
            is_empty = FALSE;
        }

      g_array_append_val (empty, is_empty);
    }

  sequences = shell_window_tracker_get_startup_sequences (shell_window_tracker_get_default ());
  for (GSList *l = sequences; l; l = l->next)
    {
      int index = meta_startup_sequence_get_workspace (l->data);

      if (index >= 0 && index < (int) empty->len)
        g_array_index (empty, gboolean, index) = FALSE;
    }

  actors = shell_global_get_window_actors (shell_global_get ());
  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);
      MetaWorkspace *workspace;
      int index;

      if (meta_window_is_on_all_workspaces (window))
        continue;

      workspace = meta_window_get_workspace (window);
      index = workspace ? meta_workspace_index (workspace) : -1;
      if (index >= 0 && index < (int) empty->len)
        g_array_index (empty, gboolean, index) = FALSE;
    }

  /* Keep an empty workspace at the end */
  if (empty->len == 0 || !g_array_index (empty, gboolean, empty->len - 1))
    {
      gboolean yes = TRUE;

      meta_workspace_manager_append_new_workspace (manager, FALSE, shell_global_get_current_time (shell_global_get ()));
      g_array_append_val (empty, yes);
    }

  while (empty->len < MIN_NUM_WORKSPACES)
    {
      gboolean yes = TRUE;

      meta_workspace_manager_append_new_workspace (manager, FALSE, shell_global_get_current_time (shell_global_get ()));
      g_array_append_val (empty, yes);
    }

  last_index = empty->len - 1;
  last_empty_index = 0;
  for (i = last_index; i >= 0; i--)
    {
      if (!g_array_index (empty, gboolean, i))
        {
          last_empty_index = i + 1;
          break;
        }
    }

  active = meta_workspace_manager_get_active_workspace_index (manager);
  if (active >= 0 && active < (int) empty->len)
    g_array_index (empty, gboolean, active) = FALSE;

  /* Remove the empty workspaces but the last one, from the end so the
   * indices stay valid */
  for (i = last_index; i >= 0; i--)
    {
      if (meta_workspace_manager_get_n_workspaces (manager) == MIN_NUM_WORKSPACES)
        break;

      if (g_array_index (empty, gboolean, i) && i != last_empty_index &&
          i < (int) self->workspaces->len)
        meta_workspace_manager_remove_workspace (manager,
                                                 g_ptr_array_index (self->workspaces, i),
                                                 shell_global_get_current_time (shell_global_get ()));
    }

  self->check_workspaces_id = 0;
  return G_SOURCE_REMOVE;
}

static void
queue_check_workspaces (ShellWindowManager *self)
{
  MetaLaters *laters;

  if (!self->has_tracker || self->check_workspaces_id)
    return;

  laters = shell_global_get_laters (shell_global_get ());
  self->check_workspaces_id = meta_laters_add (laters, META_LATER_BEFORE_REDRAW,
                                               check_workspaces, self, NULL);
}

static void
on_keep_alive_done (gpointer user_data)
{
  MetaWorkspace *workspace = user_data;

  workspace_data (workspace)->keep_alive_id = 0;
  queue_check_workspaces (the_window_manager);
}

typedef struct
{
  GWeakRef workspace;
  GWeakRef window;
} GraceData;

static void
grace_data_free (GraceData *data)
{
  g_weak_ref_clear (&data->workspace);
  g_weak_ref_clear (&data->window);
  g_free (data);
}

static gboolean
on_grace_time_over (gpointer user_data)
{
  GraceData *data = user_data;
  MetaWorkspace *workspace = g_weak_ref_get (&data->workspace);
  MetaWindow *window = g_weak_ref_get (&data->window);

  if (workspace)
    {
      WorkspaceData *wd = workspace_data (workspace);

      if (wd->last_removed_window == window)
        {
          if (wd->last_removed_window)
            g_object_remove_weak_pointer (G_OBJECT (wd->last_removed_window),
                                          (gpointer *) &wd->last_removed_window);
          wd->last_removed_window = NULL;
          queue_check_workspaces (the_window_manager);
        }
    }

  g_clear_object (&workspace);
  g_clear_object (&window);
  return G_SOURCE_REMOVE;
}

static void
on_workspace_window_removed (MetaWorkspace      *workspace,
                             MetaWindow         *window,
                             ShellWindowManager *self)
{
  WorkspaceData *data = workspace_data (workspace);
  GraceData *grace;

  if (data->last_removed_window)
    g_object_remove_weak_pointer (G_OBJECT (data->last_removed_window),
                                  (gpointer *) &data->last_removed_window);
  data->last_removed_window = window;
  g_object_add_weak_pointer (G_OBJECT (window), (gpointer *) &data->last_removed_window);
  queue_check_workspaces (self);

  grace = g_new0 (GraceData, 1);
  g_weak_ref_init (&grace->workspace, workspace);
  g_weak_ref_init (&grace->window, window);
  g_source_set_name_by_id (g_timeout_add_full (G_PRIORITY_DEFAULT, LAST_WINDOW_GRACE_TIME, on_grace_time_over,
                      grace, (GDestroyNotify) grace_data_free),
                           "[nitronic-shell] window manager resize grace");
}

static void
on_monitor_window_changed (MetaDisplay        *display,
                           int                 monitor,
                           MetaWindow         *window,
                           ShellWindowManager *self)
{
  /* A window moving to or from the primary monitor can make a workspace
   * (non-)empty */
  if (monitor == shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    queue_check_workspaces (self);
}

static void
on_n_workspaces_changed (ShellWindowManager *self)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  guint old_n = self->workspaces->len;
  guint new_n = meta_workspace_manager_get_n_workspaces (manager);

  if (old_n == new_n)
    return;

  if (new_n > old_n)
    {
      /* Workspaces are only added at the end */
      for (guint w = old_n; w < new_n; w++)
        {
          MetaWorkspace *workspace = meta_workspace_manager_get_workspace_by_index (manager, w);

          g_ptr_array_add (self->workspaces, g_object_ref (workspace));
          g_signal_connect_swapped (workspace, "window-added",
                                    G_CALLBACK (queue_check_workspaces), self);
          g_signal_connect (workspace, "window-removed",
                            G_CALLBACK (on_workspace_window_removed), self);
        }
    }
  else
    {
      /* Workspaces are only removed in a row */
      guint removed_index = 0;
      guint removed_n = old_n - new_n;

      for (guint w = 0; w < old_n; w++)
        {
          if (w >= new_n ||
              g_ptr_array_index (self->workspaces, w) !=
              meta_workspace_manager_get_workspace_by_index (manager, w))
            {
              removed_index = w;
              break;
            }
        }

      for (guint w = removed_index; w < removed_index + removed_n && w < old_n; w++)
        g_signal_handlers_disconnect_by_data (g_ptr_array_index (self->workspaces, w), self);
      g_ptr_array_remove_range (self->workspaces, removed_index,
                                MIN (removed_n, old_n - removed_index));
    }

  queue_check_workspaces (self);
}

static int
compare_workspace_index (gconstpointer a,
                         gconstpointer b)
{
  return meta_workspace_index (*(MetaWorkspace **) a) -
         meta_workspace_index (*(MetaWorkspace **) b);
}

static void
on_workspaces_reordered (ShellWindowManager *self)
{
  g_ptr_array_sort (self->workspaces, compare_workspace_index);
}

static void
start_workspace_tracker (ShellWindowManager *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());

  self->has_tracker = TRUE;
  self->workspaces = g_ptr_array_new_with_free_func (g_object_unref);

  g_signal_connect_swapped (shell_window_tracker_get_default (), "startup-sequence-changed",
                            G_CALLBACK (queue_check_workspaces), self);
  g_signal_connect_swapped (manager, "notify::n-workspaces",
                            G_CALLBACK (on_n_workspaces_changed), self);
  g_signal_connect_swapped (manager, "workspaces-reordered",
                            G_CALLBACK (on_workspaces_reordered), self);
  g_signal_connect (display, "window-entered-monitor",
                    G_CALLBACK (on_monitor_window_changed), self);
  g_signal_connect (display, "window-left-monitor",
                    G_CALLBACK (on_monitor_window_changed), self);

  self->workspace_settings = g_settings_new (COMPOSITOR_SCHEMA);
  g_signal_connect_swapped (self->workspace_settings, "changed::dynamic-workspaces",
                            G_CALLBACK (queue_check_workspaces), self);

  on_n_workspaces_changed (self);
}

/* Clients still open at exit (a logout with windows up) leave their
 * workspaces while the context is destroyed, after the global is gone: the
 * tracker stops with the shell, as GNOME's did with its JS context. */
static void
stop_workspace_tracker (ShellWindowManager *self)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (global);

  if (!self->has_tracker)
    return;
  self->has_tracker = FALSE;

  for (guint w = 0; w < self->workspaces->len; w++)
    {
      MetaWorkspace *workspace = g_ptr_array_index (self->workspaces, w);

      g_signal_handlers_disconnect_by_data (workspace, self);
      g_clear_handle_id (&workspace_data (workspace)->keep_alive_id, g_source_remove);
    }
  g_signal_handlers_disconnect_by_func (shell_window_tracker_get_default (),
                                        queue_check_workspaces, self);
  g_signal_handlers_disconnect_by_func (manager, on_n_workspaces_changed, self);
  g_signal_handlers_disconnect_by_func (manager, on_workspaces_reordered, self);
  g_signal_handlers_disconnect_by_func (display, on_monitor_window_changed, self);
  g_signal_handlers_disconnect_by_func (self->workspace_settings, queue_check_workspaces, self);
  if (self->check_workspaces_id)
    {
      meta_laters_remove (shell_global_get_laters (global), self->check_workspaces_id);
      self->check_workspaces_id = 0;
    }
}

/* Window dimmer: darkens windows with an attached modal dialog */

static void
dimmer_sync_enabled (ClutterEffect *effect,
                     gboolean       dimmed)
{
  ClutterActor *actor = clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (effect));
  gboolean animating = actor &&
    clutter_actor_get_transition (actor, "@effects." WINDOW_DIMMER_EFFECT_NAME ".brightness") != NULL;

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (effect),
                                  meta_prefs_get_attach_modal_dialogs () &&
                                  (animating || dimmed));
}

static void
on_dim_stopped (ClutterActor *actor,
                gboolean      finished,
                gpointer      user_data)
{
  ClutterEffect *effect = clutter_actor_get_effect (actor, WINDOW_DIMMER_EFFECT_NAME);

  if (effect)
    dimmer_sync_enabled (effect, GPOINTER_TO_INT (user_data));
}

static void
set_window_dimmed (MetaWindow *window,
                   gboolean    dimmed,
                   gboolean    animate)
{
  ClutterActor *actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  ClutterEffect *effect;
  GValue value = G_VALUE_INIT;
  CoglColor color;
  guint8 val;

  if (!actor)
    return;

  effect = clutter_actor_get_effect (actor, WINDOW_DIMMER_EFFECT_NAME);
  if (!effect)
    {
      effect = g_object_new (CLUTTER_TYPE_BRIGHTNESS_CONTRAST_EFFECT,
                             "name", WINDOW_DIMMER_EFFECT_NAME,
                             "enabled", FALSE,
                             NULL);
      clutter_actor_add_effect (actor, effect);
    }

  val = (guint8) (127 * (1 + (dimmed ? 1 : 0) * DIM_BRIGHTNESS));
  cogl_color_init_from_4f (&color, val / 255.0f, val / 255.0f, val / 255.0f, 1.0f);

  g_value_init (&value, COGL_TYPE_COLOR);
  g_value_set_boxed (&value, &color);
  shell_ease_property (actor, "@effects." WINDOW_DIMMER_EFFECT_NAME ".brightness", &value,
                       animate ? (dimmed ? DIM_TIME : UNDIM_TIME) : 0,
                       CLUTTER_EASE_OUT_QUAD, on_dim_stopped, GINT_TO_POINTER (dimmed));
  g_value_unset (&value);

  dimmer_sync_enabled (effect, dimmed);
}

static gboolean should_animate (ShellWindowManager *self);
static void     shell_window_manager_skip_next_effect_for_window (ShellWindowManager *self,
                                                                  MetaWindow         *window);

static void
check_dimming (ShellWindowManager *self,
               MetaWindow         *window)
{
  gboolean should_dim, dimmed;

  if (!window)
    return;

  should_dim = meta_window_has_attached_dialogs (window);
  dimmed = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (window), "shell-dimmed"));

  if (should_dim == dimmed)
    return;

  g_object_set_data (G_OBJECT (window), "shell-dimmed", GINT_TO_POINTER (should_dim));
  set_window_dimmed (window, should_dim, should_animate (self));
}

/* Workspace switch animation */

typedef struct
{
  MetaWindowActor *window_actor;
  ClutterActor *clone;
} WindowRecord;

#define SHELL_TYPE_WORKSPACE_GROUP (shell_workspace_group_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspaceGroup, shell_workspace_group,
                      SHELL, WORKSPACE_GROUP, ClutterActor)

struct _ShellWorkspaceGroup
{
  ClutterActor parent_instance;

  MetaWorkspace *workspace;
  ShellLayoutMonitor *monitor;
  MetaWindow *moving_window;
  gboolean background_only;
  GPtrArray *records;
  ClutterActor *background;
  ShellBackgroundManager *bg_manager;
};

G_DEFINE_FINAL_TYPE (ShellWorkspaceGroup, shell_workspace_group, CLUTTER_TYPE_ACTOR)

static gboolean
window_on_monitor (ShellWorkspaceGroup *self,
                   MetaWindow          *window)
{
  MtkRectangle geometry, frame, intersection;

  meta_display_get_monitor_geometry (shell_global_get_display (shell_global_get ()),
                                     shell_layout_monitor_get_index (self->monitor),
                                     &geometry);
  meta_window_get_frame_rect (window, &frame);

  return mtk_rectangle_intersect (&frame, &geometry, &intersection);
}

static gboolean
workspace_group_should_show (ShellWorkspaceGroup *self,
                             MetaWindow          *window)
{
  gboolean is_desktop = meta_window_get_window_type (window) == META_WINDOW_DESKTOP;
  gboolean sticky;

  if (self->background_only)
    return is_desktop && window_on_monitor (self, window);

  if (is_desktop || meta_window_is_override_redirect (window) ||
      !window_on_monitor (self, window))
    return FALSE;

  sticky = meta_window_is_on_all_workspaces (window) || window == self->moving_window;

  /* Without a workspace, show the windows on all workspaces */
  if (!self->workspace)
    return sticky;

  return !sticky && meta_window_located_on_workspace (window, self->workspace);
}

static void
sync_clone_visibility (ClutterActor *clone)
{
  ClutterActor *source = clutter_clone_get_source (CLUTTER_CLONE (clone));
  MetaWindow *window = meta_window_actor_get_meta_window (META_WINDOW_ACTOR (source));

  shell_actor_set_visible (clone, meta_window_showing_on_its_workspace (window));
}

static void
on_record_window_destroyed (MetaWindowActor     *actor,
                            ShellWorkspaceGroup *self)
{
  for (guint i = 0; i < self->records->len; i++)
    {
      WindowRecord *record = g_ptr_array_index (self->records, i);

      if (record->window_actor == actor)
        {
          clutter_actor_destroy (record->clone);
          g_ptr_array_remove_index (self->records, i);
          return;
        }
    }
}

static void
on_record_minimized (MetaWindow   *window,
                     GParamSpec   *pspec,
                     ClutterActor *clone)
{
  sync_clone_visibility (clone);
}

static void
workspace_group_create_windows (ShellWorkspaceGroup *self)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  int mx = shell_layout_monitor_get_x (self->monitor);
  int my = shell_layout_monitor_get_y (self->monitor);

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindowActor *actor = l->data;
      MetaWindow *window = meta_window_actor_get_meta_window (actor);
      WindowRecord *record;
      ClutterActor *clone;

      if (!workspace_group_should_show (self, window))
        continue;

      clone = clutter_clone_new (CLUTTER_ACTOR (actor));
      clutter_actor_set_position (clone,
                                  clutter_actor_get_x (CLUTTER_ACTOR (actor)) - mx,
                                  clutter_actor_get_y (CLUTTER_ACTOR (actor)) - my);
      clutter_actor_add_child (CLUTTER_ACTOR (self), clone);

      record = g_new0 (WindowRecord, 1);
      record->window_actor = actor;
      record->clone = clone;
      g_ptr_array_add (self->records, record);

      g_signal_connect_object (actor, "destroy",
                               G_CALLBACK (on_record_window_destroyed), self, 0);
      g_signal_connect_object (window, "notify::minimized",
                               G_CALLBACK (on_record_minimized), clone, 0);
      sync_clone_visibility (clone);
    }
}

static void
on_group_restacked (ShellWorkspaceGroup *self)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());
  ClutterActor *last = self->background;

  /* Follow the stacking order of the window actors */
  for (GList *l = actors; l; l = l->next)
    {
      for (guint i = 0; i < self->records->len; i++)
        {
          WindowRecord *record = g_ptr_array_index (self->records, i);

          if (record->window_actor != l->data)
            continue;

          clutter_actor_set_child_above_sibling (CLUTTER_ACTOR (self), record->clone, last);
          last = record->clone;
        }
    }
}

static ClutterActor *workspace_background_new (MetaWorkspace      *workspace,
                                               ShellLayoutMonitor *monitor);

static ShellWorkspaceGroup *
workspace_group_new (MetaWorkspace      *workspace,
                     ShellLayoutMonitor *monitor,
                     MetaWindow         *moving_window,
                     gboolean            background_only)
{
  ShellWorkspaceGroup *self =
    g_object_new (SHELL_TYPE_WORKSPACE_GROUP,
                  "width", (float) shell_layout_monitor_get_width (monitor),
                  "height", (float) shell_layout_monitor_get_height (monitor),
                  "clip-to-allocation", TRUE,
                  NULL);

  self->workspace = workspace;
  self->monitor = g_object_ref (monitor);
  self->moving_window = moving_window;
  self->background_only = background_only;

  if (background_only)
    {
      ClutterActor *group = meta_background_group_new ();

      clutter_actor_add_child (CLUTTER_ACTOR (self), group);
      self->bg_manager = g_object_new (SHELL_TYPE_BACKGROUND_MANAGER,
                                       "container", group,
                                       "monitor-index", shell_layout_monitor_get_index (monitor),
                                       "control-position", FALSE,
                                       NULL);
    }
  else if (workspace)
    {
      self->background = workspace_background_new (workspace, monitor);
      clutter_actor_add_child (CLUTTER_ACTOR (self), self->background);
    }

  workspace_group_create_windows (self);

  if (!background_only)
    g_signal_connect_object (shell_global_get_display (shell_global_get ()), "restacked",
                             G_CALLBACK (on_group_restacked), self, G_CONNECT_SWAPPED);

  return self;
}

static ClutterActor *
workspace_background_new (MetaWorkspace      *workspace,
                          ShellLayoutMonitor *monitor)
{
  return CLUTTER_ACTOR (workspace_group_new (workspace, monitor, NULL, TRUE));
}

static void
shell_workspace_group_destroy (ClutterActor *actor)
{
  ShellWorkspaceGroup *self = SHELL_WORKSPACE_GROUP (actor);

  while (self->records->len > 0)
    {
      WindowRecord *record = g_ptr_array_index (self->records, self->records->len - 1);

      clutter_actor_destroy (record->clone);
      g_ptr_array_remove_index (self->records, self->records->len - 1);
    }

  if (self->bg_manager)
    {
      shell_background_manager_destroy (self->bg_manager);
      g_clear_object (&self->bg_manager);
    }

  CLUTTER_ACTOR_CLASS (shell_workspace_group_parent_class)->destroy (actor);
}

static void
shell_workspace_group_finalize (GObject *object)
{
  ShellWorkspaceGroup *self = SHELL_WORKSPACE_GROUP (object);

  g_ptr_array_unref (self->records);
  g_clear_object (&self->monitor);

  G_OBJECT_CLASS (shell_workspace_group_parent_class)->finalize (object);
}

static void
shell_workspace_group_class_init (ShellWorkspaceGroupClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_workspace_group_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_workspace_group_destroy;
}

static void
shell_workspace_group_init (ShellWorkspaceGroup *self)
{
  self->records = g_ptr_array_new_with_free_func (g_free);
}

/* All workspaces of one monitor in a row, slid by "progress" */

#define SHELL_TYPE_MONITOR_GROUP (shell_monitor_group_get_type ())
G_DECLARE_FINAL_TYPE (ShellMonitorGroup, shell_monitor_group,
                      SHELL, MONITOR_GROUP, StWidget)

struct _ShellMonitorGroup
{
  StWidget parent_instance;

  ShellLayoutMonitor *monitor;
  ClutterActor *container;
  GPtrArray *groups; /* ShellWorkspaceGroup */
  GArray *indices;
  StAdjustment *workspaces_adjustment;
};

enum
{
  MONITOR_PROP_0,
  MONITOR_PROP_PROGRESS,
  MONITOR_N_PROPS
};

static GParamSpec *monitor_props[MONITOR_N_PROPS];

G_DEFINE_FINAL_TYPE (ShellMonitorGroup, shell_monitor_group, ST_TYPE_WIDGET)

static gboolean
layout_vertical (void)
{
  return meta_workspace_manager_get_layout_rows (shell_global_get_workspace_manager (shell_global_get ())) == -1;
}

static float
monitor_group_base_distance (ShellMonitorGroup *self)
{
  float spacing = WORKSPACE_SPACING * shell_global_get_scale_factor (shell_global_get ());

  if (layout_vertical ())
    return shell_layout_monitor_get_height (self->monitor) + spacing;
  else
    return shell_layout_monitor_get_width (self->monitor) + spacing;
}

static gboolean
monitor_group_rtl (ShellMonitorGroup *self)
{
  return shell_util_is_rtl (CLUTTER_ACTOR (self));
}

static double
monitor_group_get_progress (ShellMonitorGroup *self)
{
  float base = monitor_group_base_distance (self);

  if (layout_vertical ())
    return -clutter_actor_get_y (self->container) / base;
  else if (monitor_group_rtl (self))
    return clutter_actor_get_x (self->container) / base;
  else
    return -clutter_actor_get_x (self->container) / base;
}

static void
monitor_group_set_progress (ShellMonitorGroup *self,
                            double             p)
{
  float base = monitor_group_base_distance (self);

  if (layout_vertical ())
    clutter_actor_set_y (self->container, -roundf (p * base));
  else if (monitor_group_rtl (self))
    clutter_actor_set_x (self->container, roundf (p * base));
  else
    clutter_actor_set_x (self->container, -roundf (p * base));

  g_object_notify_by_pspec (G_OBJECT (self), monitor_props[MONITOR_PROP_PROGRESS]);
}

static double
group_progress (ShellMonitorGroup *self,
                ClutterActor      *group)
{
  float base = monitor_group_base_distance (self);

  if (layout_vertical ())
    return clutter_actor_get_y (group) / base;
  else if (monitor_group_rtl (self))
    return -clutter_actor_get_x (group) / base;
  else
    return clutter_actor_get_x (group) / base;
}

static double
monitor_group_workspace_progress (ShellMonitorGroup *self,
                                  MetaWorkspace     *workspace)
{
  int index = meta_workspace_index (workspace);

  for (guint i = 0; i < self->groups->len; i++)
    {
      ShellWorkspaceGroup *group = g_ptr_array_index (self->groups, i);

      if (meta_workspace_index (group->workspace) == index)
        return group_progress (self, CLUTTER_ACTOR (group));
    }

  return 0;
}

static GArray *
monitor_group_snap_points (ShellMonitorGroup *self)
{
  GArray *points = g_array_new (FALSE, FALSE, sizeof (double));

  for (guint i = 0; i < self->groups->len; i++)
    {
      double p = group_progress (self, g_ptr_array_index (self->groups, i));

      g_array_append_val (points, p);
    }

  return points;
}

static MetaWorkspace *
monitor_group_closest_workspace (ShellMonitorGroup *self,
                                 double             progress)
{
  g_autoptr (GArray) points = monitor_group_snap_points (self);
  double min = G_MAXDOUBLE;
  guint index = 0;

  for (guint i = 0; i < points->len; i++)
    {
      double d = fabs (g_array_index (points, double, i) - progress);

      if (d < min)
        {
          min = d;
          index = i;
        }
    }

  return SHELL_WORKSPACE_GROUP (g_ptr_array_index (self->groups, index))->workspace;
}

static double
monitor_group_interpolate (ShellMonitorGroup *self,
                           double             progress,
                           ShellMonitorGroup *base)
{
  g_autoptr (GArray) points1 = NULL;
  g_autoptr (GArray) points2 = NULL;
  int upper = -1, lower = -1;
  double p_upper, p_lower, t;

  if (self == base)
    return progress;

  points1 = monitor_group_snap_points (base);
  points2 = monitor_group_snap_points (self);

  for (guint i = 0; i < points1->len; i++)
    {
      if (g_array_index (points1, double, i) >= progress)
        {
          upper = i;
          break;
        }
    }
  for (int i = (int) points1->len - 1; i >= 0; i--)
    {
      if (g_array_index (points1, double, i) <= progress)
        {
          lower = i;
          break;
        }
    }

  if (upper < 0 || lower < 0 || upper >= (int) points2->len || lower >= (int) points2->len)
    return progress;

  p_upper = g_array_index (points1, double, upper);
  p_lower = g_array_index (points1, double, lower);
  if (p_upper == p_lower)
    return g_array_index (points2, double, upper);

  t = (progress - p_lower) / (p_upper - p_lower);
  return g_array_index (points2, double, lower) +
         (g_array_index (points2, double, upper) - g_array_index (points2, double, lower)) * t;
}

static gboolean
transform_progress_to_value (GBinding     *binding,
                             const GValue *from,
                             GValue       *to,
                             gpointer      user_data)
{
  ShellMonitorGroup *self = user_data;
  double source = g_value_get_double (from);
  int n = self->indices->len;
  int lo = CLAMP ((int) floor (source), 0, n - 1);
  int hi = CLAMP ((int) ceil (source), 0, n - 1);
  double a = g_array_index (self->indices, int, lo);
  double b = g_array_index (self->indices, int, hi);

  g_value_set_double (to, a + (b - a) * fmod (source, 1.0));
  return TRUE;
}

static ShellMonitorGroup *
monitor_group_new (ShellLayoutMonitor *monitor,
                   GArray             *workspace_indices,
                   MetaWindow         *moving_window)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  ShellMonitorGroup *self = g_object_new (SHELL_TYPE_MONITOR_GROUP,
                                          "clip-to-allocation", TRUE,
                                          "style-class", "workspace-animation",
                                          NULL);
  int monitor_index = shell_layout_monitor_get_index (monitor);
  gboolean vertical = layout_vertical ();
  float base, x = 0, y = 0;

  self->monitor = g_object_ref (monitor);
  self->indices = g_array_copy (workspace_indices);

  clutter_actor_add_constraint (CLUTTER_ACTOR (self),
                                g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT,
                                              "index", monitor_index, NULL));

  self->container = clutter_actor_new ();
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->container);

  clutter_actor_add_child (CLUTTER_ACTOR (self),
                           CLUTTER_ACTOR (workspace_group_new (NULL, monitor, moving_window, FALSE)));

  base = monitor_group_base_distance (self);

  for (guint k = 0; k < workspace_indices->len; k++)
    {
      int i = g_array_index (workspace_indices, int, k);
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (manager, i);
      ShellWorkspaceGroup *group;
      gboolean fullscreen = FALSE;
      GList *windows;

      if (!ws)
        continue;

      windows = meta_workspace_list_windows (ws);
      for (GList *l = windows; l; l = l->next)
        {
          if (meta_window_get_monitor (l->data) == monitor_index &&
              meta_window_is_fullscreen (l->data))
            fullscreen = TRUE;
        }
      g_list_free (windows);

      /* Shift windows by the top bar's height, so there is no gap between
       * them while switching; fullscreen windows hide the bar */
      if (i > 0 && vertical && !fullscreen &&
          monitor_index == shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
        y -= clutter_actor_get_height (shell_layout_manager_get_panel_box (shell_layout_manager_get_default ()));

      group = workspace_group_new (ws, monitor, moving_window, FALSE);
      g_ptr_array_add (self->groups, group);
      clutter_actor_add_child (self->container, CLUTTER_ACTOR (group));
      clutter_actor_set_position (CLUTTER_ACTOR (group), x, y);

      if (vertical)
        y += base;
      else if (shell_util_is_rtl (NULL))
        x -= base;
      else
        x += base;
    }

  monitor_group_set_progress (self,
                              monitor_group_workspace_progress (self,
                                                                meta_workspace_manager_get_active_workspace (manager)));

  if (monitor_index == shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    {
      self->workspaces_adjustment =
        shell_window_manager_create_workspaces_adjustment (the_window_manager,
                                                           CLUTTER_ACTOR (self));
      g_object_bind_property_full (self, "progress",
                                   self->workspaces_adjustment, "value",
                                   G_BINDING_SYNC_CREATE,
                                   transform_progress_to_value, NULL, self, NULL);
    }

  return self;
}

static void
shell_monitor_group_destroy (ClutterActor *actor)
{
  ShellMonitorGroup *self = SHELL_MONITOR_GROUP (actor);

  g_clear_object (&self->workspaces_adjustment);

  CLUTTER_ACTOR_CLASS (shell_monitor_group_parent_class)->destroy (actor);
}

static void
shell_monitor_group_finalize (GObject *object)
{
  ShellMonitorGroup *self = SHELL_MONITOR_GROUP (object);

  g_ptr_array_unref (self->groups);
  g_array_unref (self->indices);
  g_clear_object (&self->monitor);

  G_OBJECT_CLASS (shell_monitor_group_parent_class)->finalize (object);
}

static void
shell_monitor_group_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  switch (prop_id)
    {
    case MONITOR_PROP_PROGRESS:
      g_value_set_double (value, monitor_group_get_progress (SHELL_MONITOR_GROUP (object)));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_monitor_group_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case MONITOR_PROP_PROGRESS:
      monitor_group_set_progress (SHELL_MONITOR_GROUP (object), g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_monitor_group_class_init (ShellMonitorGroupClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_monitor_group_finalize;
  object_class->get_property = shell_monitor_group_get_property;
  object_class->set_property = shell_monitor_group_set_property;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_monitor_group_destroy;

  monitor_props[MONITOR_PROP_PROGRESS] =
    g_param_spec_double ("progress", NULL, NULL, -G_MAXDOUBLE, G_MAXDOUBLE, 0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                         G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, MONITOR_N_PROPS, monitor_props);
}

static void
shell_monitor_group_init (ShellMonitorGroup *self)
{
  self->groups = g_ptr_array_new ();
}

typedef struct _SwitchData
{
  GPtrArray *monitors; /* ShellMonitorGroup */
  ShellMonitorGroup *base_monitor_group;
  gboolean gesture_activated;
  gboolean in_progress;
} SwitchData;

static void
prepare_workspace_switch (ShellWindowManager *self,
                          GArray             *workspace_indices)
{
  g_autoptr (GArray) all = NULL;
  gboolean only_primary = meta_prefs_get_workspaces_only_on_primary ();
  int primary = shell_layout_manager_get_primary_index (shell_layout_manager_get_default ());
  g_autoptr (GList) monitors = NULL;

  if (self->switch_data)
    return;

  self->switch_data = g_new0 (SwitchData, 1);
  self->switch_data->monitors = g_ptr_array_new ();

  if (!workspace_indices)
    {
      int n = meta_workspace_manager_get_n_workspaces (shell_global_get_workspace_manager (shell_global_get ()));

      all = g_array_new (FALSE, FALSE, sizeof (int));
      for (int i = 0; i < n; i++)
        g_array_append_val (all, i);
      workspace_indices = all;
    }

  monitors = shell_layout_manager_get_monitors (shell_layout_manager_get_default ());
  for (GList *l = monitors; l; l = l->next)
    {
      ShellMonitorGroup *group;

      if (only_primary && shell_layout_monitor_get_index (l->data) != primary)
        continue;

      group = monitor_group_new (l->data, workspace_indices, self->moving_window);
      clutter_actor_insert_child_above (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()),
                                        CLUTTER_ACTOR (group),
                                        shell_global_get_window_group (shell_global_get ()));
      g_ptr_array_add (self->switch_data->monitors, group);
    }

  shell_window_manager_block_workspace_updates (self);
  meta_compositor_disable_unredirect (shell_global_get_compositor (shell_global_get ()));
  self->grab = shell_global_push_modal (shell_global_get (),
                                        CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())),
                                        SHELL_ACTION_MODE_NORMAL);
}

static void
finish_workspace_switch (ShellWindowManager *self,
                         SwitchData         *data)
{
  shell_window_manager_unblock_workspace_updates (self);
  meta_compositor_enable_unredirect (shell_global_get_compositor (shell_global_get ()));

  if (self->grab)
    {
      shell_global_pop_modal (shell_global_get (), self->grab);
      self->grab = NULL;
    }

  if (self->switch_data == data)
    self->switch_data = NULL;

  for (guint i = 0; i < data->monitors->len; i++)
    clutter_actor_destroy (g_ptr_array_index (data->monitors, i));
  g_ptr_array_unref (data->monitors);
  g_free (data);

  self->moving_window = NULL;
}

static void switch_workspace_done (ShellWindowManager *self);

static void
on_switch_animation_done (ClutterActor *actor,
                          gboolean      finished,
                          gpointer      user_data)
{
  ShellWindowManager *self = user_data;

  if (!finished)
    return;

  if (self->switch_data)
    finish_workspace_switch (self, self->switch_data);
  switch_workspace_done (self);
  shell_swipe_tracker_set_enabled (self->swipe_tracker, TRUE);
}

static void
ease_monitor_group (ShellMonitorGroup *group,
                    MetaWorkspace     *from_ws,
                    MetaWorkspace     *to_ws,
                    ShellEaseDone      done,
                    gpointer           user_data)
{
  GValue value = G_VALUE_INIT;

  monitor_group_set_progress (group, monitor_group_workspace_progress (group, from_ws));

  g_value_init (&value, G_TYPE_DOUBLE);
  g_value_set_double (&value, monitor_group_workspace_progress (group, to_ws));
  shell_ease_property (CLUTTER_ACTOR (group), "progress", &value, WINDOW_ANIMATION_TIME,
                       CLUTTER_EASE_OUT_CUBIC, done, user_data);
  g_value_unset (&value);
}

static void
animate_switch (ShellWindowManager *self,
                int                 from,
                int                 to,
                MetaMotionDirection direction)
{
  g_autoptr (GArray) indices = g_array_new (FALSE, FALSE, sizeof (int));
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *from_ws, *to_ws;
  int primary = shell_layout_manager_get_primary_index (shell_layout_manager_get_default ());
  ShellMonitorGroup *finisher = NULL;
  SwitchData *data;

  shell_swipe_tracker_set_enabled (self->swipe_tracker, FALSE);

  switch (direction)
    {
    case META_MOTION_UP:
    case META_MOTION_LEFT:
    case META_MOTION_UP_LEFT:
    case META_MOTION_UP_RIGHT:
      g_array_append_val (indices, to);
      g_array_append_val (indices, from);
      break;
    case META_MOTION_DOWN:
    case META_MOTION_RIGHT:
    case META_MOTION_DOWN_LEFT:
    case META_MOTION_DOWN_RIGHT:
      g_array_append_val (indices, from);
      g_array_append_val (indices, to);
      break;
    }

  if (shell_util_is_rtl (NULL) && direction != META_MOTION_UP && direction != META_MOTION_DOWN &&
      indices->len == 2)
    {
      int a = g_array_index (indices, int, 0);

      g_array_index (indices, int, 0) = g_array_index (indices, int, 1);
      g_array_index (indices, int, 1) = a;
    }

  prepare_workspace_switch (self, indices);
  self->switch_data->in_progress = TRUE;

  from_ws = meta_workspace_manager_get_workspace_by_index (manager, from);
  to_ws = meta_workspace_manager_get_workspace_by_index (manager, to);

  /* The primary group's ease ends the switch and destroys every group, and
   * it can end at once (an unmapped group, no animation time): ease it
   * last, and read nothing of the switch after it. */
  data = self->switch_data;
  for (guint i = 0; i < data->monitors->len; i++)
    {
      ShellMonitorGroup *group = g_ptr_array_index (data->monitors, i);

      if (!finisher || shell_layout_monitor_get_index (group->monitor) == primary)
        finisher = group;
    }

  for (guint i = 0; i < data->monitors->len; i++)
    {
      ShellMonitorGroup *group = g_ptr_array_index (data->monitors, i);

      if (group != finisher)
        ease_monitor_group (group, from_ws, to_ws, NULL, NULL);
    }
  if (finisher)
    ease_monitor_group (finisher, from_ws, to_ws, on_switch_animation_done, self);
}

static ShellMonitorGroup *
find_monitor_group (ShellWindowManager *self,
                    int                 monitor)
{
  for (guint i = 0; i < self->switch_data->monitors->len; i++)
    {
      ShellMonitorGroup *group = g_ptr_array_index (self->switch_data->monitors, i);

      if (shell_layout_monitor_get_index (group->monitor) == monitor)
        return group;
    }

  return NULL;
}

static void
on_switch_gesture_begin (ShellSwipeTracker  *tracker,
                         guint               monitor,
                         ShellWindowManager *self)
{
  ShellMonitorGroup *group;
  g_autoptr (GArray) points = NULL;
  double progress, cancel_progress;

  if (meta_prefs_get_workspaces_only_on_primary () &&
      (int) monitor != shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    return;

  shell_swipe_tracker_set_orientation (tracker, layout_vertical ()
                                                ? CLUTTER_ORIENTATION_VERTICAL
                                                : CLUTTER_ORIENTATION_HORIZONTAL);

  if (self->switch_data && self->switch_data->gesture_activated)
    {
      for (guint i = 0; i < self->switch_data->monitors->len; i++)
        clutter_actor_remove_all_transitions (g_ptr_array_index (self->switch_data->monitors, i));
    }
  else
    {
      prepare_workspace_switch (self, NULL);
    }

  group = find_monitor_group (self, monitor);
  if (!group)
    return;

  progress = monitor_group_get_progress (group);
  cancel_progress = monitor_group_workspace_progress (group,
                                                      monitor_group_closest_workspace (group, progress));
  points = monitor_group_snap_points (group);
  self->switch_data->base_monitor_group = group;

  shell_swipe_tracker_confirm_swipe (tracker, monitor_group_base_distance (group),
                                     (const double *) points->data, points->len,
                                     progress, cancel_progress);
}

static void
on_switch_gesture_update (ShellSwipeTracker  *tracker,
                          double              progress,
                          ShellWindowManager *self)
{
  if (!self->switch_data || !self->switch_data->base_monitor_group)
    return;

  for (guint i = 0; i < self->switch_data->monitors->len; i++)
    {
      ShellMonitorGroup *group = g_ptr_array_index (self->switch_data->monitors, i);

      monitor_group_set_progress (group,
                                  monitor_group_interpolate (group, progress,
                                                             self->switch_data->base_monitor_group));
    }
}

typedef struct
{
  ShellWindowManager *self;
  SwitchData *data;
  MetaWorkspace *workspace;
  guint32 time;
} GestureEnd;

static void
on_gesture_switch_done (ClutterActor *actor,
                        gboolean      finished,
                        gpointer      user_data)
{
  GestureEnd *end = user_data;

  if (finished)
    {
      if (!shell_util_workspace_is_active (end->workspace))
        meta_workspace_activate (end->workspace, end->time);
      if (end->self->switch_data == end->data)
        finish_workspace_switch (end->self, end->data);
    }

  g_object_unref (end->workspace);
  g_free (end);
}

static void
on_switch_gesture_end (ShellSwipeTracker  *tracker,
                       guint64             duration,
                       double              end_progress,
                       ShellWindowManager *self)
{
  SwitchData *data = self->switch_data;
  ShellMonitorGroup *primary_group = NULL;
  MetaWorkspace *new_ws;
  guint32 end_time;
  int primary = shell_layout_manager_get_primary_index (shell_layout_manager_get_default ());

  if (!data || !data->base_monitor_group)
    return;

  data->gesture_activated = TRUE;
  new_ws = monitor_group_closest_workspace (data->base_monitor_group, end_progress);
  end_time = clutter_get_current_event_time ();

  /* As in animate_switch(): the primary group's ease can end the switch at
   * once and free @data, so it goes last. */
  for (guint i = 0; i < data->monitors->len; i++)
    {
      ShellMonitorGroup *group = g_ptr_array_index (data->monitors, i);

      if (!primary_group || shell_layout_monitor_get_index (group->monitor) == primary)
        primary_group = group;
    }

  for (guint i = 0; i < data->monitors->len; i++)
    {
      ShellMonitorGroup *group = g_ptr_array_index (data->monitors, i);
      GValue value = G_VALUE_INIT;

      if (group == primary_group)
        continue;
      g_value_init (&value, G_TYPE_DOUBLE);
      g_value_set_double (&value, monitor_group_workspace_progress (group, new_ws));
      shell_ease_property (CLUTTER_ACTOR (group), "progress", &value, duration,
                           CLUTTER_EASE_OUT_CUBIC, NULL, NULL);
      g_value_unset (&value);
    }

  if (primary_group)
    {
      GestureEnd *end = g_new0 (GestureEnd, 1);
      GValue value = G_VALUE_INIT;

      end->self = self;
      end->data = data;
      end->workspace = g_object_ref (new_ws);
      end->time = end_time;
      g_value_init (&value, G_TYPE_DOUBLE);
      g_value_set_double (&value, monitor_group_workspace_progress (primary_group, new_ws));
      shell_ease_property (CLUTTER_ACTOR (primary_group), "progress", &value, duration,
                           CLUTTER_EASE_OUT_CUBIC, on_gesture_switch_done, end);
      g_value_unset (&value);
    }
}

static gboolean
gesture_active (ShellWindowManager *self)
{
  return self->switch_data && self->switch_data->gesture_activated;
}

static void
cancel_switch_animation (ShellWindowManager *self)
{
  if (!self->switch_data || self->switch_data->gesture_activated)
    return;

  finish_workspace_switch (self, self->switch_data);
}

/* Window effects */

static gboolean
should_animate (ShellWindowManager *self)
{
  gboolean overview_open = self->overview_visible && !self->overview_closing;

  return !(overview_open || gesture_active (self));
}

static MetaWindowType
animation_window_type (MetaWindowActor *actor)
{
  MetaWindow *window = meta_window_actor_get_meta_window (actor);
  MetaWindowType type = meta_window_get_window_type (window);

  if (type != META_WINDOW_NORMAL ||
      meta_window_get_client_type (window) == META_WINDOW_CLIENT_TYPE_X11)
    return type;

  /* Wayland doesn't use the dialog type, but transients should animate
   * like dialogs */
  return meta_window_get_transient_for (window) ? META_WINDOW_DIALOG : type;
}

/* Whether @actor may animate now, leaving a skip asked for it in place */
static gboolean
can_animate_actor (ShellWindowManager *self,
                   MetaWindowActor    *actor)
{
  return !g_hash_table_contains (self->skipped_actors, actor) &&
         should_animate (self) &&
         meta_window_actor_get_texture (actor) != NULL;
}

static gboolean
should_animate_actor (ShellWindowManager *self,
                      MetaWindowActor    *actor,
                      gboolean            dialogs)
{
  MetaWindowType type;

  if (g_hash_table_remove (self->skipped_actors, actor))
    return FALSE;

  if (!can_animate_actor (self, actor))
    return FALSE;

  type = animation_window_type (actor);
  return type == META_WINDOW_NORMAL ||
         (dialogs && (type == META_WINDOW_DIALOG || type == META_WINDOW_MODAL_DIALOG));
}

static void
reset_actor (ClutterActor *actor)
{
  clutter_actor_remove_all_transitions (actor);
  clutter_actor_set_scale (actor, 1.0, 1.0);
  clutter_actor_set_opacity (actor, 255);
  clutter_actor_set_pivot_point (actor, 0, 0);
}

static void
minimize_done (ShellWindowManager *self,
               MetaWindowActor    *actor)
{
  if (g_hash_table_remove (self->minimizing, actor))
    {
      reset_actor (CLUTTER_ACTOR (actor));
      meta_plugin_minimize_completed (self->plugin, actor);
    }
}

static void
on_minimize_stopped (ClutterActor *actor,
                     gboolean      finished,
                     gpointer      user_data)
{
  minimize_done (user_data, META_WINDOW_ACTOR (actor));
}

static void
ease_window (ClutterActor  *actor,
             float          opacity,
             gboolean       set_scale,
             float          scale_x,
             float          scale_y,
             gboolean       set_position,
             float          x,
             float          y,
             guint          duration,
             ClutterAnimationMode mode,
             ShellEaseDone  done,
             gpointer       user_data)
{
  /* The done callback goes on the first transition, they all end together */
  if (opacity >= 0)
    {
      shell_ease_opacity (actor, (guint8) opacity, duration, mode, done, user_data);
      done = NULL;
    }
  if (set_scale)
    {
      shell_ease_float (actor, "scale-x", scale_x, duration, mode, done, user_data);
      done = NULL;
      shell_ease_float (actor, "scale-y", scale_y, duration, mode, NULL, NULL);
    }
  if (set_position)
    {
      shell_ease_float (actor, "x", x, duration, mode, done, user_data);
      done = NULL;
      shell_ease_float (actor, "y", y, duration, mode, NULL, NULL);
    }
}

static void
minimize_window (ShellWindowManager *self,
                 MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  MtkRectangle geom;

  if (!should_animate_actor (self, window_actor, TRUE))
    {
      meta_plugin_minimize_completed (self->plugin, window_actor);
      return;
    }

  clutter_actor_set_scale (actor, 1.0, 1.0);
  g_hash_table_add (self->minimizing, window_actor);

  if (meta_window_is_monitor_sized (window) || !shell_ease_use_motion ())
    {
      ease_window (actor, 0, FALSE, 0, 0, FALSE, 0, 0,
                   MINIMIZE_WINDOW_ANIMATION_TIME, MINIMIZE_WINDOW_ANIMATION_MODE,
                   on_minimize_stopped, self);
      return;
    }

  if (meta_window_get_icon_geometry (window, &geom))
    {
      ease_window (actor, 0,
                   TRUE, geom.width / clutter_actor_get_width (actor),
                   geom.height / clutter_actor_get_height (actor),
                   TRUE, geom.x, geom.y,
                   MINIMIZE_WINDOW_ANIMATION_TIME, MINIMIZE_WINDOW_ANIMATION_MODE,
                   on_minimize_stopped, self);
    }
  else
    {
      ShellLayoutMonitor *monitor =
        shell_layout_manager_get_monitor (shell_layout_manager_get_default (),
                                          meta_window_get_monitor (window));
      float x;

      if (!monitor)
        {
          minimize_done (self, window_actor);
          return;
        }

      x = shell_layout_monitor_get_x (monitor);
      if (shell_util_is_rtl (NULL))
        x += shell_layout_monitor_get_width (monitor);

      ease_window (actor, 0, TRUE, 0, 0, TRUE, x, shell_layout_monitor_get_y (monitor),
                   MINIMIZE_WINDOW_ANIMATION_TIME, MINIMIZE_WINDOW_ANIMATION_MODE,
                   on_minimize_stopped, self);
    }
}

static void
unminimize_done (ShellWindowManager *self,
                 MetaWindowActor    *actor)
{
  if (g_hash_table_remove (self->unminimizing, actor))
    {
      reset_actor (CLUTTER_ACTOR (actor));
      meta_plugin_unminimize_completed (self->plugin, actor);
    }
}

static void
on_unminimize_stopped (ClutterActor *actor,
                       gboolean      finished,
                       gpointer      user_data)
{
  unminimize_done (user_data, META_WINDOW_ACTOR (actor));
}

static void
unminimize_window (ShellWindowManager *self,
                   MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  MtkRectangle geom, rect;

  if (!should_animate_actor (self, window_actor, TRUE))
    {
      meta_plugin_unminimize_completed (self->plugin, window_actor);
      return;
    }

  g_hash_table_add (self->unminimizing, window_actor);

  if (meta_window_is_monitor_sized (window) || !shell_ease_use_motion ())
    {
      clutter_actor_set_opacity (actor, 0);
      clutter_actor_set_scale (actor, 1.0, 1.0);
      ease_window (actor, 255, FALSE, 0, 0, FALSE, 0, 0,
                   MINIMIZE_WINDOW_ANIMATION_TIME, MINIMIZE_WINDOW_ANIMATION_MODE,
                   on_unminimize_stopped, self);
      return;
    }

  if (meta_window_get_icon_geometry (window, &geom))
    {
      clutter_actor_set_position (actor, geom.x, geom.y);
      clutter_actor_set_scale (actor,
                               geom.width / clutter_actor_get_width (actor),
                               geom.height / clutter_actor_get_height (actor));
    }
  else
    {
      ShellLayoutMonitor *monitor =
        shell_layout_manager_get_monitor (shell_layout_manager_get_default (),
                                          meta_window_get_monitor (window));
      float x;

      if (!monitor)
        {
          clutter_actor_show (actor);
          unminimize_done (self, window_actor);
          return;
        }

      x = shell_layout_monitor_get_x (monitor);
      if (shell_util_is_rtl (NULL))
        x += shell_layout_monitor_get_width (monitor);
      clutter_actor_set_position (actor, x, shell_layout_monitor_get_y (monitor));
      clutter_actor_set_scale (actor, 0, 0);
    }

  meta_window_get_buffer_rect (window, &rect);
  clutter_actor_show (actor);
  ease_window (actor, -1, TRUE, 1, 1, TRUE, rect.x, rect.y,
               MINIMIZE_WINDOW_ANIMATION_TIME, MINIMIZE_WINDOW_ANIMATION_MODE,
               on_unminimize_stopped, self);
}

typedef struct
{
  ClutterActor *clone;
  MtkRectangle old_rect;
  gboolean frozen;
  gulong destroy_id;
  gboolean counted;  /* the compositor's size change, which it counts */
  guint timeout_id;  /* ours: ends it if the size never changes */
  gboolean waiting_final; /* ours: the shell hasn't made its last request yet */
  MtkRectangle target;    /* ours: the frame asked for */
  MtkRectangle eased_to;  /* the frame the running ease ends at */
  gboolean retargeting;   /* replacing the running ease, whose end isn't the end */
  gulong thawed_id;       /* waiting for the thaw to show the new size */
} ResizeInfo;

static gboolean
clear_animation_info (ShellWindowManager *self,
                      MetaWindowActor    *actor)
{
  ResizeInfo *info = g_hash_table_lookup (self->animation_info, actor);

  if (!info)
    return FALSE;

  g_clear_signal_handler (&info->destroy_id, actor);
  g_clear_signal_handler (&info->thawed_id, actor);
  g_clear_handle_id (&info->timeout_id, g_source_remove);
  clutter_actor_destroy (info->clone);
  g_object_unref (info->clone);
  if (info->frozen)
    meta_window_actor_thaw (actor);
  g_hash_table_remove (self->animation_info, actor);

  return TRUE;
}

static void
size_change_done (ShellWindowManager *self,
                  MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  ResizeInfo *info = g_hash_table_lookup (self->animation_info, window_actor);
  gboolean counted = !info || info->counted;

  if (g_hash_table_remove (self->resizing, window_actor))
    {
      clutter_actor_remove_all_transitions (actor);
      clutter_actor_set_scale (actor, 1.0, 1.0);
      clutter_actor_set_translation (actor, 0, 0, 0);
      clear_animation_info (self, window_actor);
      if (counted)
        meta_plugin_size_change_completed (self->plugin, window_actor);
    }

  if (g_hash_table_remove (self->resize_pending, window_actor))
    {
      /* A retargeted animation holds the window where it appeared */
      clutter_actor_remove_all_transitions (actor);
      clutter_actor_set_scale (actor, 1.0, 1.0);
      clutter_actor_set_translation (actor, 0, 0, 0);
      clear_animation_info (self, window_actor);
      if (counted)
        meta_plugin_size_change_completed (self->plugin, window_actor);
    }
}

static void
on_animated_actor_destroyed (MetaWindowActor    *actor,
                             ShellWindowManager *self)
{
  clear_animation_info (self, actor);
}

static ResizeInfo *begin_resize_animation (ShellWindowManager *self,
                                           MetaWindowActor    *window_actor,
                                           const MtkRectangle *paint_rect,
                                           const MtkRectangle *old_frame_rect,
                                           gboolean            counted);

static void
size_change_window (ShellWindowManager *self,
                    MetaWindowActor    *window_actor,
                    MetaSizeChange      which_change,
                    MtkRectangle       *old_frame_rect,
                    MtkRectangle       *old_buffer_rect)
{
  MetaWindowType type = animation_window_type (window_actor);

  if (!should_animate_actor (self, window_actor, FALSE) || type != META_WINDOW_NORMAL ||
      old_frame_rect->width <= 0 || old_frame_rect->height <= 0)
    {
      meta_plugin_size_change_completed (self->plugin, window_actor);
      return;
    }

  begin_resize_animation (self, window_actor, old_frame_rect, old_frame_rect, TRUE);
}

/* Freezes @window_actor and puts a clone of its @paint_rect at
 * @old_frame_rect; the clone fades as the actor scales to its new size
 * once that comes (size_changed_window) */
static ResizeInfo *
begin_resize_animation (ShellWindowManager *self,
                        MetaWindowActor    *window_actor,
                        const MtkRectangle *paint_rect,
                        const MtkRectangle *old_frame_rect,
                        gboolean            counted)
{
  ClutterContent *content;
  ClutterActor *clone;
  ResizeInfo *info;
  gboolean old_counted;

  /* A clone of the window at the old position, while the actor is frozen */
  content = meta_window_actor_paint_to_content (window_actor, (MtkRectangle *) paint_rect, NULL);
  clone = g_object_new (ST_TYPE_WIDGET, "content", content, NULL);
  g_clear_object (&content);
  clutter_actor_set_offscreen_redirect (clone, CLUTTER_OFFSCREEN_REDIRECT_ALWAYS);
  clutter_actor_set_position (clone, old_frame_rect->x, old_frame_rect->y);
  clutter_actor_set_size (clone, old_frame_rect->width, old_frame_rect->height);

  meta_window_actor_freeze (window_actor);

  info = g_hash_table_lookup (self->animation_info, window_actor);
  old_counted = info && info->counted;
  if (clear_animation_info (self, window_actor) && old_counted)
    {
      g_message ("Window manager: old animation info removed from window actor %p", window_actor);
      meta_plugin_size_change_completed (self->plugin, window_actor);
    }

  info = g_new0 (ResizeInfo, 1);
  info->clone = g_object_ref_sink (clone);
  info->old_rect = *old_frame_rect;
  info->frozen = TRUE;
  info->counted = counted;
  info->destroy_id = g_signal_connect (window_actor, "destroy",
                                       G_CALLBACK (on_animated_actor_destroyed), self);
  g_hash_table_insert (self->animation_info, window_actor, info);
  g_hash_table_add (self->resize_pending, window_actor);
  return info;
}

static void
on_size_changed_stopped (ClutterActor *actor,
                         gboolean      finished,
                         gpointer      user_data)
{
  ShellWindowManager *self = user_data;
  ResizeInfo *info = g_hash_table_lookup (self->animation_info, actor);

  if (info && info->retargeting)
    return;
  size_change_done (self, META_WINDOW_ACTOR (actor));
}

/* Ours easing, and the window took another size (a client answering an
 * earlier request after the last one): ease on from where it appears to
 * the new frame instead of jumping */
static void
retarget_running_ease (ShellWindowManager *self,
                       MetaWindowActor    *window_actor,
                       ResizeInfo         *info)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MtkRectangle now, from;
  double sx, sy;
  float tx, ty;

  meta_window_get_frame_rect (meta_window_actor_get_meta_window (window_actor), &now);
  if (mtk_rectangle_equal (&now, &info->eased_to) || now.width <= 0 || now.height <= 0)
    return;

  clutter_actor_get_scale (actor, &sx, &sy);
  clutter_actor_get_translation (actor, &tx, &ty, NULL);
  from = (MtkRectangle) {
    (int) round (info->eased_to.x + tx),
    (int) round (info->eased_to.y + ty),
    (int) round (info->eased_to.width * sx),
    (int) round (info->eased_to.height * sy),
  };
  info->eased_to = now;

  info->retargeting = TRUE;
  ease_window (info->clone, 0, TRUE, (float) now.width / info->old_rect.width,
               (float) now.height / info->old_rect.height, TRUE, now.x, now.y,
               WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  clutter_actor_set_translation (actor, from.x - now.x, from.y - now.y, 0);
  clutter_actor_set_scale (actor, (double) from.width / now.width, (double) from.height / now.height);
  shell_ease_float (actor, "scale-x", 1, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                    on_size_changed_stopped, self);
  shell_ease_float (actor, "scale-y", 1, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "translation-x", 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "translation-y", 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  info = g_hash_table_lookup (self->animation_info, window_actor);
  if (info)
    info->retargeting = FALSE;
}

static void
on_size_change_thawed (MetaWindowActor    *window_actor,
                       ShellWindowManager *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  ResizeInfo *info = g_hash_table_lookup (self->animation_info, window_actor);
  MtkRectangle source, target;
  float scale_x, scale_y;

  if (!info)
    return;
  g_clear_signal_handler (&info->thawed_id, window_actor);

  source = info->old_rect;
  if (shell_ease_use_motion ())
    meta_window_get_frame_rect (meta_window_actor_get_meta_window (window_actor), &target);
  else
    target = source;

  scale_x = (float) target.width / source.width;
  scale_y = (float) target.height / source.height;
  info->eased_to = target;

  g_hash_table_remove (self->resize_pending, window_actor);
  g_hash_table_add (self->resizing, window_actor);

  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()),
                           info->clone);

  /* Scale and fade out the clone */
  ease_window (info->clone, 0, TRUE, scale_x, scale_y, TRUE, target.x, target.y,
               WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  /* Size the actor like the clone, then scale it to its new size. When
   * the ease doesn't animate, its end clears the info */
  clutter_actor_set_translation (actor, source.x - target.x, source.y - target.y, 0);
  clutter_actor_set_scale (actor, 1 / scale_x, 1 / scale_y);

  shell_ease_float (actor, "scale-x", 1, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                    on_size_changed_stopped, self);
  shell_ease_float (actor, "scale-y", 1, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                    NULL, NULL);
  shell_ease_float (actor, "translation-x", 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                    NULL, NULL);
  shell_ease_float (actor, "translation-y", 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                    NULL, NULL);
}

static void
size_changed_window (ShellWindowManager *self,
                     MetaWindowActor    *window_actor)
{
  ResizeInfo *info = g_hash_table_lookup (self->animation_info, window_actor);

  if (!info)
    return;
  if (g_hash_table_contains (self->resizing, window_actor))
    {
      if (!info->counted)
        retarget_running_ease (self, window_actor, info);
      return;
    }

  /* Ours eases once the last request has been made: the sizes the window
   * passes through before it are part of one motion */
  if (info->waiting_final)
    return;

  /* The ease starts once the actor shows the new size: an Xwayland window
   * keeps its old size after the thaw until its buffer of the new size
   * lands, and an ease set up for the new size would scale the old one */
  if (info->thawed_id)
    return;
  info->thawed_id = g_signal_connect (window_actor, "thawed",
                                      G_CALLBACK (on_size_change_thawed), self);

  /* Unfreeze now, or the scale would apply to the old texture size */
  info->frozen = FALSE;
  meta_window_actor_thaw (window_actor);
}

static void
map_done (ShellWindowManager *self,
          MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);

  if (g_hash_table_remove (self->mapping, window_actor))
    {
      reset_actor (actor);
      clutter_actor_set_translation (actor, 0, 0, 0);
      meta_plugin_map_completed (self->plugin, window_actor);
    }
}

static void
on_map_stopped (ClutterActor *actor,
                gboolean      finished,
                gpointer      user_data)
{
  map_done (user_data, META_WINDOW_ACTOR (actor));
}

static void
start_map_animation (ShellWindowManager *self,
                     MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  gboolean dialog = animation_window_type (window_actor) != META_WINDOW_NORMAL;

  if (!g_hash_table_contains (self->mapping, window_actor))
    return;

  ease_window (actor, 255, TRUE, 1, 1, FALSE, 0, 0,
               dialog ? DIALOG_SHOW_WINDOW_ANIMATION_TIME : SHOW_WINDOW_ANIMATION_TIME,
               dialog ? CLUTTER_EASE_OUT_QUAD : CLUTTER_EASE_OUT_EXPO,
               on_map_stopped, self);
}

static void
on_window_type_changed (MetaWindow      *window,
                        GParamSpec      *pspec,
                        MetaWindowActor *actor)
{
  MetaWindowType type = meta_window_get_window_type (window);
  MetaWindowType old = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (actor), "shell-window-type"));

  if (type == old)
    return;

  if (type == META_WINDOW_MODAL_DIALOG || old == META_WINDOW_MODAL_DIALOG)
    check_dimming (the_window_manager, meta_window_get_transient_for (window));

  g_object_set_data (G_OBJECT (actor), "shell-window-type", GINT_TO_POINTER (type));
}

static void
on_mapped_window_unmanaged (MetaWindow         *window,
                            ShellWindowManager *self)
{
  check_dimming (self, meta_window_get_transient_for (window));
}

static void
map_window (ShellWindowManager *self,
            MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);

  g_object_set_data (G_OBJECT (window_actor), "shell-window-type",
                     GINT_TO_POINTER (meta_window_get_window_type (window)));
  g_signal_connect_object (window, "notify::window-type",
                           G_CALLBACK (on_window_type_changed), window_actor, 0);
  g_signal_connect_object (window, "unmanaged",
                           G_CALLBACK (on_mapped_window_unmanaged), self, 0);

  if (meta_window_is_attached_dialog (window))
    check_dimming (self, meta_window_get_transient_for (window));

  if (!should_animate_actor (self, window_actor, TRUE))
    {
      meta_plugin_map_completed (self->plugin, window_actor);
      return;
    }

  switch (animation_window_type (window_actor))
    {
    case META_WINDOW_NORMAL:
      clutter_actor_set_pivot_point (actor, 0.5, 1.0);
      if (shell_ease_use_motion ())
        clutter_actor_set_scale (actor, 0.01, 0.05);
      clutter_actor_set_opacity (actor, 0);
      break;
    case META_WINDOW_MODAL_DIALOG:
    case META_WINDOW_DIALOG:
      clutter_actor_set_pivot_point (actor, 0.5, 0.5);
      if (shell_ease_use_motion ())
        {
          clutter_actor_set_scale (actor, 1.0, 0);
          clutter_actor_set_opacity (actor, 0);
        }
      break;
    default:
      meta_plugin_map_completed (self->plugin, window_actor);
      return;
    }

  clutter_actor_show (actor);
  g_hash_table_add (self->mapping, window_actor);

  /* Wait for the overview to be gone */
  if (!self->overview_visible)
    start_map_animation (self, window_actor);
}

static void
start_pending_map_animations (ShellWindowManager *self)
{
  GHashTableIter iter;
  gpointer actor;
  g_autoptr (GPtrArray) actors = g_ptr_array_new ();

  g_hash_table_iter_init (&iter, self->mapping);
  while (g_hash_table_iter_next (&iter, &actor, NULL))
    {
      if (!clutter_actor_get_transition (actor, "opacity") &&
          !clutter_actor_get_transition (actor, "scale-x"))
        g_ptr_array_add (actors, actor);
    }

  for (guint i = 0; i < actors->len; i++)
    start_map_animation (self, g_ptr_array_index (actors, i));
}

static void
destroy_done (ShellWindowManager *self,
              MetaWindowActor    *window_actor)
{
  if (g_hash_table_remove (self->destroying, window_actor))
    {
      MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
      MetaWindow *parent = window ? meta_window_get_transient_for (window) : NULL;

      if (parent)
        g_signal_handlers_disconnect_by_data (parent, window_actor);
      meta_plugin_destroy_completed (self->plugin, window_actor);
    }
}

static void
on_destroy_stopped (ClutterActor *actor,
                    gboolean      finished,
                    gpointer      user_data)
{
  destroy_done (user_data, META_WINDOW_ACTOR (actor));
}

static void
on_dialog_parent_unmanaged (MetaWindow      *parent,
                            MetaWindowActor *actor)
{
  clutter_actor_remove_all_transitions (CLUTTER_ACTOR (actor));
  destroy_done (the_window_manager, actor);
}

static void
destroy_window (ShellWindowManager *self,
                MetaWindowActor    *window_actor)
{
  ClutterActor *actor = CLUTTER_ACTOR (window_actor);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  gboolean motion = shell_ease_use_motion ();

  g_signal_handlers_disconnect_by_data (window, window_actor);

  if (meta_window_is_attached_dialog (window))
    check_dimming (self, meta_window_get_transient_for (window));

  if (!should_animate_actor (self, window_actor, TRUE))
    {
      meta_plugin_destroy_completed (self->plugin, window_actor);
      return;
    }

  switch (animation_window_type (window_actor))
    {
    case META_WINDOW_NORMAL:
      clutter_actor_set_pivot_point (actor, 0.5, 0.5);
      g_hash_table_add (self->destroying, window_actor);
      ease_window (actor, 0, TRUE, motion ? 0.8 : 1.0, motion ? 0.8 : 1.0, FALSE, 0, 0,
                   DESTROY_WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                   on_destroy_stopped, self);
      break;
    case META_WINDOW_MODAL_DIALOG:
    case META_WINDOW_DIALOG:
      clutter_actor_set_pivot_point (actor, 0.5, 0.5);
      g_hash_table_add (self->destroying, window_actor);

      if (meta_window_is_attached_dialog (window))
        g_signal_connect_object (meta_window_get_transient_for (window), "unmanaged",
                                 G_CALLBACK (on_dialog_parent_unmanaged), window_actor, 0);

      if (motion)
        shell_ease_float (actor, "scale-y", 0, DIALOG_DESTROY_WINDOW_ANIMATION_TIME,
                          CLUTTER_EASE_OUT_QUAD, on_destroy_stopped, self);
      else
        shell_ease_opacity (actor, 0, DIALOG_DESTROY_WINDOW_ANIMATION_TIME,
                            CLUTTER_EASE_OUT_QUAD, on_destroy_stopped, self);
      break;
    default:
      meta_plugin_destroy_completed (self->plugin, window_actor);
    }
}

static void
kill_window_effects (ShellWindowManager *self,
                     MetaWindowActor    *actor)
{
  ResizeInfo *info = g_hash_table_lookup (self->animation_info, actor);

  minimize_done (self, actor);
  map_done (self, actor);
  destroy_done (self, actor);
  /* Our own motion through an unmaximize outlives the compositor's
   * effect for it, which is skipped */
  if (!(info && !info->counted && info->waiting_final &&
        g_hash_table_contains (self->skipped_actors, actor)))
    size_change_done (self, actor);
}

static void
switch_workspace_done (ShellWindowManager *self)
{
  if (!self->switch_in_progress)
    return;

  meta_plugin_switch_workspace_completed (self->plugin);
  self->switch_in_progress = FALSE;
}

static void
switch_workspace (ShellWindowManager  *self,
                  int                  from,
                  int                  to,
                  MetaMotionDirection  direction)
{
  if (!shell_session_mode_get_has_workspaces (shell_session_mode_get_default ()) || !should_animate (self))
    {
      meta_plugin_switch_workspace_completed (self->plugin);
      return;
    }

  self->switch_in_progress = TRUE;
  animate_switch (self, from, to, direction);
}

static void
kill_switch_workspace (ShellWindowManager *self)
{
  cancel_switch_animation (self);
  switch_workspace_done (self);
}

/* Tile preview */

static void
tile_preview_reset (ShellWindowManager *self)
{
  clutter_actor_hide (self->tile_preview);
  self->tile_preview_monitor = -1;
}

static void
on_tile_preview_closed (ClutterActor *preview,
                        gboolean      finished,
                        gpointer      user_data)
{
  if (finished)
    tile_preview_reset (user_data);
}

static void
show_tile_preview (ShellWindowManager *self,
                   MetaWindow         *window,
                   MtkRectangle       *tile_rect,
                   int                 monitor_index)
{
  ClutterActor *preview, *window_actor;
  ShellLayoutMonitor *monitor;
  gboolean change_monitor;
  int mx, my, mw, mh;
  g_autoptr (GString) style = g_string_new ("tile-preview");

  window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  if (!window_actor)
    return;

  if (!self->tile_preview)
    {
      self->tile_preview = g_object_new (ST_TYPE_WIDGET, NULL);
      clutter_actor_add_child (shell_global_get_window_group (shell_global_get ()), self->tile_preview);
      tile_preview_reset (self);
    }
  preview = self->tile_preview;

  clutter_actor_set_child_below_sibling (shell_global_get_window_group (shell_global_get ()),
                                         preview, window_actor);

  if (self->tile_preview_monitor >= 0 && mtk_rectangle_equal (&self->tile_preview_rect, tile_rect))
    return;

  monitor = shell_layout_manager_get_monitor (shell_layout_manager_get_default (), monitor_index);
  if (!monitor)
    return;

  change_monitor = self->tile_preview_monitor != monitor_index;
  self->tile_preview_monitor = monitor_index;
  self->tile_preview_rect = *tile_rect;

  mx = shell_layout_monitor_get_x (monitor);
  my = shell_layout_monitor_get_y (monitor);
  mw = shell_layout_monitor_get_width (monitor);
  mh = shell_layout_monitor_get_height (monitor);

  if (monitor_index == shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    g_string_append (style, " on-primary");
  if (tile_rect->x == mx)
    g_string_append (style, " tile-preview-left");
  if (tile_rect->x + tile_rect->width == mx + mw)
    g_string_append (style, " tile-preview-right");
  st_widget_set_style_class_name (ST_WIDGET (preview), style->str);

  if (!self->tile_preview_showing || change_monitor)
    {
      MtkRectangle monitor_rect = { mx, my, mw, mh };
      MtkRectangle frame, rect = { 0 };

      meta_window_get_frame_rect (window, &frame);
      mtk_rectangle_intersect (&frame, &monitor_rect, &rect);
      clutter_actor_set_size (preview, rect.width, rect.height);
      clutter_actor_set_position (preview, rect.x, rect.y);
      clutter_actor_set_opacity (preview, 0);
    }

  self->tile_preview_showing = TRUE;
  clutter_actor_show (preview);
  shell_ease_opacity (preview, 255, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (preview, "x", tile_rect->x, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (preview, "y", tile_rect->y, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (preview, "width", tile_rect->width, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (preview, "height", tile_rect->height, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
hide_tile_preview (ShellWindowManager *self)
{
  ClutterActor *preview = self->tile_preview;

  if (!preview || !self->tile_preview_showing)
    return;

  self->tile_preview_showing = FALSE;
  shell_ease_opacity (preview, 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_tile_preview_closed, self);
}

/* Window menu */

typedef struct
{
  MetaWindow *window;
  MetaWorkspace *workspace;
  MetaMotionDirection direction;
  int monitor;
} MenuAction;

static void
window_menu_screenshot (ClutterEvent *event,
                        gpointer      user_data)
{
  MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (user_data));
  g_autoptr (GError) error = NULL;
  g_autoptr (ClutterContent) content = NULL;

  if (!actor)
    return;

  content = meta_window_actor_paint_to_content (actor, NULL, &error);
  if (!content)
    {
      g_warning ("Window manager: error capturing screenshot: %s", error->message);
      return;
    }

  shell_screenshot_ui_capture_texture (clutter_texture_content_get_texture (CLUTTER_TEXTURE_CONTENT (content)));
}

static void
window_menu_minimize (ClutterEvent *event,
                      gpointer      user_data)
{
  meta_window_minimize (user_data);
}

static void
window_menu_maximize (ClutterEvent *event,
                      gpointer      user_data)
{
  if (meta_window_is_maximized (user_data))
    meta_window_unmaximize (user_data);
  else
    meta_window_maximize (user_data);
}

static void
window_menu_grab (MetaWindow   *window,
                  MetaGrabOp    op,
                  ClutterEvent *event)
{
  ClutterStage *stage = shell_global_get_stage (shell_global_get ());
  ClutterBackend *backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  ClutterSprite *sprite = event ? clutter_backend_get_sprite (backend, stage, event) : NULL;

  if (!sprite)
    sprite = clutter_backend_get_pointer_sprite (backend, stage);

  meta_window_begin_grab_op (window, op, sprite,
                             event ? clutter_event_get_time (event) : shell_global_get_current_time (shell_global_get ()),
                             NULL);
}

static void
window_menu_move (ClutterEvent *event,
                  gpointer      user_data)
{
  window_menu_grab (user_data, META_GRAB_OP_KEYBOARD_MOVING, event);
}

static void
window_menu_resize (ClutterEvent *event,
                    gpointer      user_data)
{
  window_menu_grab (user_data, META_GRAB_OP_KEYBOARD_RESIZING_UNKNOWN, event);
}

static void
window_menu_above (ClutterEvent *event,
                   gpointer      user_data)
{
  if (meta_window_is_above (user_data))
    meta_window_unmake_above (user_data);
  else
    meta_window_make_above (user_data);
}

static void
window_menu_stick (ClutterEvent *event,
                   gpointer      user_data)
{
  if (meta_window_is_on_all_workspaces (user_data))
    meta_window_unstick (user_data);
  else
    meta_window_stick (user_data);
}

static void
window_menu_to_workspace (ClutterEvent *event,
                          gpointer      user_data)
{
  MenuAction *action = user_data;

  meta_window_change_workspace (action->window, action->workspace);
}

static void
window_menu_to_monitor (ClutterEvent *event,
                        gpointer      user_data)
{
  MenuAction *action = user_data;

  meta_window_move_to_monitor (action->window, action->monitor);
}

static void
window_menu_close (ClutterEvent *event,
                   gpointer      user_data)
{
  meta_window_delete (user_data, event ? clutter_event_get_time (event) : shell_global_get_current_time (shell_global_get ()));
}

static ShellPopupMenuItem *
window_menu_add (ShellPopupMenuBase       *menu,
                 const char               *label,
                 ShellPopupMenuActionFunc  callback,
                 gpointer                  data,
                 GDestroyNotify            destroy)
{
  ShellPopupMenuItem *item = shell_popup_menu_base_add_action (menu, label, callback, data, destroy);

  shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (item),
                                           SHELL_POPUP_ORNAMENT_NONE);
  return item;
}

static void
set_sensitive (ShellPopupMenuItem *item,
               gboolean            sensitive)
{
  if (!sensitive)
    shell_popup_base_menu_item_set_sensitive (SHELL_POPUP_BASE_MENU_ITEM (item), FALSE);
}

static MenuAction *
menu_action_new (MetaWindow *window)
{
  MenuAction *action = g_new0 (MenuAction, 1);

  action->window = window;
  return action;
}

static void
build_window_menu (ShellPopupMenuBase *menu,
                   MetaWindow         *window)
{
  MetaWindowType type = meta_window_get_window_type (window);
  MetaDisplay *d = shell_global_get_display (shell_global_get ());
  ShellPopupMenuItem *item;
  int n_monitors, monitor;

  /* Translators: entry in the window right click menu. */
  window_menu_add (menu, C_("window-menu", "Take Screenshot"), window_menu_screenshot, window, NULL);

  item = window_menu_add (menu, _("Hide"), window_menu_minimize, window, NULL);
  set_sensitive (item, meta_window_can_minimize (window));

  item = window_menu_add (menu, meta_window_is_maximized (window) ? _("Restore") : _("Maximize"),
                          window_menu_maximize, window, NULL);
  set_sensitive (item, meta_window_can_maximize (window));

  item = window_menu_add (menu, _("Move"), window_menu_move, window, NULL);
  set_sensitive (item, meta_window_allows_move (window));

  item = window_menu_add (menu, _("Resize"), window_menu_resize, window, NULL);
  set_sensitive (item, meta_window_allows_resize (window));

  item = window_menu_add (menu, _("Always on Top"), window_menu_above, window, NULL);
  if (meta_window_is_above (window))
    shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (item),
                                             SHELL_POPUP_ORNAMENT_CHECK);
  set_sensitive (item, !(meta_window_is_maximized (window) ||
                         type == META_WINDOW_DOCK || type == META_WINDOW_DESKTOP ||
                         type == META_WINDOW_SPLASHSCREEN));

  if (shell_session_mode_get_has_workspaces (shell_session_mode_get_default ()) &&
      (!meta_prefs_get_workspaces_only_on_primary () || meta_window_is_on_primary_monitor (window)))
    {
      gboolean sticky = meta_window_is_on_all_workspaces (window);

      item = window_menu_add (menu, _("Always on Visible Workspace"), window_menu_stick, window, NULL);
      if (sticky)
        shell_popup_base_menu_item_set_ornament (SHELL_POPUP_BASE_MENU_ITEM (item),
                                                 SHELL_POPUP_ORNAMENT_CHECK);
      set_sensitive (item, !meta_window_is_always_on_all_workspaces (window));

      if (!sticky)
        {
          static const struct
          {
            MetaMotionDirection direction;
            const char *label;
          } moves[] = {
            { META_MOTION_LEFT, N_("Move to Workspace Left") },
            { META_MOTION_RIGHT, N_("Move to Workspace Right") },
            { META_MOTION_UP, N_("Move to Workspace Up") },
            { META_MOTION_DOWN, N_("Move to Workspace Down") },
          };
          MetaWorkspace *workspace = meta_window_get_workspace (window);

          for (guint i = 0; workspace && i < G_N_ELEMENTS (moves); i++)
            {
              MetaWorkspace *neighbor = meta_workspace_get_neighbor (workspace, moves[i].direction);
              MenuAction *action;

              if (neighbor == workspace)
                continue;

              action = menu_action_new (window);
              action->workspace = neighbor;
              window_menu_add (menu, _(moves[i].label), window_menu_to_workspace, action, g_free);
            }
        }
    }

  n_monitors = meta_display_get_n_monitors (d);
  monitor = meta_window_get_monitor (window);
  if (n_monitors > 1 && monitor >= 0)
    {
      static const struct
      {
        MetaDisplayDirection direction;
        const char *label;
      } moves[] = {
        { META_DISPLAY_UP, N_("Move to Monitor Up") },
        { META_DISPLAY_DOWN, N_("Move to Monitor Down") },
        { META_DISPLAY_LEFT, N_("Move to Monitor Left") },
        { META_DISPLAY_RIGHT, N_("Move to Monitor Right") },
      };

      shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);

      for (guint i = 0; i < G_N_ELEMENTS (moves); i++)
        {
          int neighbor = meta_display_get_monitor_neighbor_index (d, monitor, moves[i].direction);
          MenuAction *action;

          if (neighbor == -1)
            continue;

          action = menu_action_new (window);
          action->monitor = neighbor;
          window_menu_add (menu, _(moves[i].label), window_menu_to_monitor, action, g_free);
        }
    }

  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);

  item = window_menu_add (menu, _("Close"), window_menu_close, window, NULL);
  set_sensitive (item, meta_window_can_close (window));
}

static void
on_menu_source_clicked (ClutterGesture     *gesture,
                        ShellWindowManager *self)
{
  ShellPopupMenuBase *menu = shell_popup_menu_manager_get_active_menu (self->menu_manager);

  if (menu)
    shell_popup_menu_base_toggle (menu);
}

static void
on_window_menu_activate (ShellPopupMenuBase *menu,
                         gpointer            item,
                         MetaWindow         *window)
{
  meta_window_check_alive (window, shell_global_get_current_time (shell_global_get ()));
}

static void
on_window_menu_window_unmanaged (MetaWindow         *window,
                                 ShellPopupMenuBase *menu)
{
  shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_NONE);
}

static void
on_window_menu_open_state (ShellPopupMenuBase *menu,
                           gboolean            open,
                           ShellWindowManager *self)
{
  MetaWindow *window;

  if (open)
    return;

  clutter_actor_hide (self->menu_source);

  window = g_object_get_data (G_OBJECT (menu), "shell-window");
  if (window)
    g_signal_handlers_disconnect_by_func (window, on_window_menu_window_unmanaged, menu);

  shell_popup_menu_base_destroy (menu);
  g_object_unref (menu);
}

static void
show_window_menu (ShellWindowManager *self,
                  MetaWindow         *window,
                  MetaWindowMenuType  type,
                  MtkRectangle       *rect)
{
  ShellPopupMenuBase *menu;

  if (!shell_session_mode_get_has_wm_menus (shell_session_mode_get_default ()))
    return;

  if (type != META_WINDOW_MENU_WM)
    {
      g_warning ("Window manager: unsupported window menu type");
      return;
    }

  if (!self->menu_manager)
    {
      ClutterAction *click = clutter_click_gesture_new ();

      self->menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);
      self->menu_source = g_object_new (ST_TYPE_WIDGET, "reactive", TRUE, "visible", FALSE, NULL);
      clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (click), TRUE);
      g_signal_connect (click, "recognize", G_CALLBACK (on_menu_source_clicked), self);
      clutter_actor_add_action (self->menu_source, click);
      clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), self->menu_source);
    }

  menu = SHELL_POPUP_MENU_BASE (shell_popup_menu_new (self->menu_source, 0, ST_SIDE_TOP));
  st_widget_add_style_class_name (ST_WIDGET (shell_popup_menu_base_get_actor (menu)), "window-menu");
  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()),
                           shell_popup_menu_base_get_actor (menu));
  clutter_actor_hide (shell_popup_menu_base_get_actor (menu));
  build_window_menu (menu, window);

  shell_popup_menu_manager_add_menu (self->menu_manager, menu, -1);

  g_object_set_data (G_OBJECT (menu), "shell-window", window);
  g_signal_connect (menu, "activate", G_CALLBACK (on_window_menu_activate), window);
  g_signal_connect (window, "unmanaged", G_CALLBACK (on_window_menu_window_unmanaged), menu);

  clutter_actor_set_size (self->menu_source, MAX (1, rect->width), MAX (1, rect->height));
  clutter_actor_set_position (self->menu_source, rect->x, rect->y);
  clutter_actor_show (self->menu_source);

  shell_popup_menu_base_open (menu, SHELL_POPUP_ANIMATION_FADE);
  st_widget_navigate_focus (ST_WIDGET (shell_popup_menu_base_get_actor (menu)), NULL,
                            ST_DIR_TAB_FORWARD, FALSE);
  g_signal_connect (menu, "open-state-changed", G_CALLBACK (on_window_menu_open_state), self);
}

/* Keybindings */

static void
start_switcher (MetaDisplay        *d,
                MetaWindow         *window,
                const ClutterEvent *event,
                MetaKeyBinding     *binding,
                gpointer            user_data)
{
  ShellWindowManager *self = user_data;
  const char *name = meta_key_binding_get_name (binding);
  ShellSwitcherPopup *popup;

  if (g_str_has_prefix (name, "switch-applications") || g_str_has_prefix (name, "switch-group"))
    popup = SHELL_SWITCHER_POPUP (shell_app_switcher_popup_new ());
  else if (g_str_has_prefix (name, "switch-windows"))
    popup = SHELL_SWITCHER_POPUP (shell_window_switcher_popup_new ());
  else if (g_str_has_prefix (name, "cycle-windows"))
    popup = SHELL_SWITCHER_POPUP (shell_cycler_popup_new_for_windows ());
  else if (g_str_has_prefix (name, "cycle-group"))
    popup = SHELL_SWITCHER_POPUP (shell_cycler_popup_new_for_group ());
  else if (g_str_equal (name, "switch-monitor"))
    popup = SHELL_SWITCHER_POPUP (shell_switch_monitor_popup_new ());
  else
    return;

  /* Never show the tab and workspace popups at once */
  if (self->workspace_switcher_popup)
    clutter_actor_destroy (CLUTTER_ACTOR (self->workspace_switcher_popup));

  if (SHELL_IS_CYCLER_POPUP (popup))
    {
      g_signal_connect_swapped (popup, "unminimizing",
                                G_CALLBACK (shell_window_manager_skip_next_effect_for_window), self);
      g_signal_connect_swapped (popup, "move-window",
                                G_CALLBACK (shell_window_manager_action_move_window), self);
    }

  if (!shell_switcher_popup_show (popup, meta_key_binding_is_reversed (binding), name,
                                  meta_key_binding_get_mask (binding)))
    clutter_actor_destroy (CLUTTER_ACTOR (popup));
}

static void
start_a11y_switcher (MetaDisplay        *d,
                     MetaWindow         *window,
                     const ClutterEvent *event,
                     MetaKeyBinding     *binding,
                     gpointer            user_data)
{
  ShellWindowManager *self = user_data;

  shell_ctrl_alt_tab_manager_popup (shell_ctrl_alt_tab_manager_get_default (),
                                    meta_key_binding_is_reversed (binding),
                                    meta_key_binding_get_name (binding),
                                    meta_key_binding_get_mask (binding),
                                    !self->overview_visible);
}

static void
on_workspace_popup_destroyed (ShellWindowManager *self)
{
  shell_window_manager_unblock_workspace_updates (self);
  self->workspace_switcher_popup = NULL;
  self->is_workspace_prepended = FALSE;
}

static void
show_workspace_switcher (MetaDisplay        *d,
                         MetaWindow         *window,
                         const ClutterEvent *event,
                         MetaKeyBinding     *binding,
                         gpointer            user_data)
{
  ShellWindowManager *self = user_data;
  MetaWorkspaceManager *manager = meta_display_get_workspace_manager (d);
  g_auto (GStrv) parts = NULL;
  const char *action, *target;
  MetaWorkspace *new_ws = NULL;
  MetaMotionDirection direction = 0;
  gboolean have_direction = FALSE;
  gboolean vertical = meta_workspace_manager_get_layout_rows (manager) == -1;
  gboolean rtl = shell_util_is_rtl (NULL);
  int n = meta_workspace_manager_get_n_workspaces (manager);
  char *end = NULL;
  long number;

  if (!shell_session_mode_get_has_workspaces (shell_session_mode_get_default ()) || n == 1)
    return;

  /* "switch-to-workspace-left", "move-to-workspace-3", ... */
  parts = g_strsplit (meta_key_binding_get_name (binding), "-", 4);
  if (g_strv_length (parts) < 4)
    return;
  action = parts[0];
  target = parts[3];

  if (g_str_equal (action, "move"))
    {
      /* Moving a window that cannot be unstuck makes no sense, and would be
       * confusing when a workspace is added at the start or end */
      if (!window || meta_window_is_always_on_all_workspaces (window) ||
          (meta_prefs_get_workspaces_only_on_primary () &&
           meta_window_get_monitor (window) != shell_layout_manager_get_primary_index (shell_layout_manager_get_default ())))
        return;
    }

  number = strtol (target, &end, 10);

  if (g_str_equal (target, "last"))
    {
      direction = vertical ? META_MOTION_DOWN : rtl ? META_MOTION_LEFT : META_MOTION_RIGHT;
      have_direction = TRUE;
      new_ws = meta_workspace_manager_get_workspace_by_index (manager, n - 1);
    }
  else if (end == target || *end != '\0')
    {
      const char *prepend_target = vertical ? "up" : rtl ? "right" : "left";

      /* Prepend a new workspace dynamically */
      if (meta_workspace_manager_get_active_workspace_index (manager) == 0 &&
          g_str_equal (action, "move") && g_str_equal (target, prepend_target) &&
          !self->is_workspace_prepended)
        {
          shell_window_manager_insert_workspace (self, 0);
          self->is_workspace_prepended = TRUE;
        }

      if (g_str_equal (target, "up"))
        direction = META_MOTION_UP;
      else if (g_str_equal (target, "down"))
        direction = META_MOTION_DOWN;
      else if (g_str_equal (target, "left"))
        direction = META_MOTION_LEFT;
      else if (g_str_equal (target, "right"))
        direction = META_MOTION_RIGHT;
      else
        return;
      have_direction = TRUE;

      new_ws = meta_workspace_get_neighbor (meta_workspace_manager_get_active_workspace (manager),
                                            direction);
    }
  else if (number > 0 && number <= n)
    {
      number--;
      new_ws = meta_workspace_manager_get_workspace_by_index (manager, number);

      if (meta_workspace_manager_get_active_workspace_index (manager) > number)
        direction = vertical ? META_MOTION_UP : rtl ? META_MOTION_RIGHT : META_MOTION_LEFT;
      else
        direction = vertical ? META_MOTION_DOWN : rtl ? META_MOTION_LEFT : META_MOTION_RIGHT;
      have_direction = TRUE;
    }

  if (!have_direction || !new_ws)
    return;

  if (meta_workspace_manager_get_layout_rows (manager) == -1 &&
      direction != META_MOTION_UP && direction != META_MOTION_DOWN)
    return;

  if (meta_workspace_manager_get_layout_columns (manager) == -1 &&
      direction != META_MOTION_LEFT && direction != META_MOTION_RIGHT)
    return;

  if (g_str_equal (action, "switch"))
    shell_window_manager_action_move_workspace (self, new_ws);
  else
    shell_window_manager_action_move_window (self, window, new_ws);

  if (!self->overview_visible)
    {
      if (!self->workspace_switcher_popup)
        {
          shell_window_manager_block_workspace_updates (self);
          self->workspace_switcher_popup =
            shell_workspace_switcher_popup_new (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()));
          g_signal_connect_swapped (self->workspace_switcher_popup, "destroy",
                                    G_CALLBACK (on_workspace_popup_destroyed), self);
        }
      shell_workspace_switcher_popup_display (self->workspace_switcher_popup,
                                              meta_workspace_index (new_ws));
    }
}

static void
set_custom_handler (ShellWindowManager *self,
                    const char         *name,
                    guint               modes,
                    MetaKeyHandlerFunc  handler)
{
  if (meta_keybindings_set_custom_handler (name, handler, self, NULL))
    shell_window_manager_allow_keybinding (self, name, modes);
}

static void
setup_keybindings (ShellWindowManager *self)
{
  guint normal_overview = SHELL_ACTION_MODE_NORMAL | SHELL_ACTION_MODE_OVERVIEW;
  guint everywhere = normal_overview | SHELL_ACTION_MODE_LOCK_SCREEN |
                     SHELL_ACTION_MODE_UNLOCK_SCREEN | SHELL_ACTION_MODE_LOGIN_SCREEN;
  static const char *directions[] = { "left", "right", "up", "down" };
  static const char *switchers[] = {
    "switch-applications", "switch-group", "switch-applications-backward",
    "switch-group-backward", "switch-windows", "switch-windows-backward",
    "cycle-windows", "cycle-windows-backward", "cycle-group", "cycle-group-backward",
  };

  for (int i = 1; i <= 12; i++)
    {
      g_autofree char *session = g_strdup_printf ("switch-to-session-%d", i);
      g_autofree char *switch_to = g_strdup_printf ("switch-to-workspace-%d", i);
      g_autofree char *move_to = g_strdup_printf ("move-to-workspace-%d", i);

      shell_window_manager_allow_keybinding (self, session, SHELL_ACTION_MODE_ALL);
      set_custom_handler (self, switch_to, normal_overview, show_workspace_switcher);
      set_custom_handler (self, move_to, SHELL_ACTION_MODE_NORMAL, show_workspace_switcher);
    }

  for (guint i = 0; i < G_N_ELEMENTS (directions); i++)
    {
      g_autofree char *switch_to = g_strdup_printf ("switch-to-workspace-%s", directions[i]);
      g_autofree char *move_to = g_strdup_printf ("move-to-workspace-%s", directions[i]);

      set_custom_handler (self, switch_to, normal_overview, show_workspace_switcher);
      set_custom_handler (self, move_to, normal_overview, show_workspace_switcher);
    }

  set_custom_handler (self, "switch-to-workspace-last", normal_overview, show_workspace_switcher);
  set_custom_handler (self, "move-to-workspace-last", SHELL_ACTION_MODE_NORMAL, show_workspace_switcher);

  for (guint i = 0; i < G_N_ELEMENTS (switchers); i++)
    set_custom_handler (self, switchers[i], SHELL_ACTION_MODE_NORMAL, start_switcher);

  set_custom_handler (self, "switch-panels", everywhere, start_a11y_switcher);
  set_custom_handler (self, "switch-panels-backward", everywhere, start_a11y_switcher);
  set_custom_handler (self, "switch-monitor", normal_overview, start_switcher);
}

/* Scrolling, popups and the X server */

static void
on_scroll_timeout (gpointer user_data)
{
  ShellWindowManager *self = user_data;

  self->can_scroll = TRUE;
}

static gboolean
on_stage_scroll (ClutterActor       *stage,
                 ClutterEvent       *event,
                 ShellWindowManager *self)
{
  ClutterModifierType modifiers;

  if ((SHELL_ACTION_MODE_NORMAL & shell_global_get_action_mode (shell_global_get ())) == 0)
    return CLUTTER_EVENT_PROPAGATE;

  if (shell_swipe_tracker_can_handle_scroll_event (self->swipe_tracker, event))
    return CLUTTER_EVENT_PROPAGATE;

  modifiers = meta_display_get_compositor_modifiers (shell_global_get_display (shell_global_get ()));
  if ((clutter_event_get_state (event) & modifiers) != modifiers)
    return CLUTTER_EVENT_PROPAGATE;

  return shell_window_manager_handle_workspace_scroll (self, event);
}

static gboolean
on_show_resize_popup (MetaDisplay        *d,
                      gboolean            show,
                      MtkRectangle       *rect,
                      int                 display_w,
                      int                 display_h,
                      ShellWindowManager *self)
{
  g_autofree char *text = NULL;
  ClutterActor *label;

  if (!show)
    {
      g_clear_pointer (&self->resize_popup, clutter_actor_destroy);
      return FALSE;
    }

  if (!self->resize_popup)
    {
      self->resize_popup = g_object_new (ST_TYPE_WIDGET,
                                         "layout-manager", clutter_bin_layout_new (),
                                         NULL);
      label = g_object_new (ST_TYPE_LABEL,
                            "style-class", "resize-popup",
                            "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            "x-expand", TRUE,
                            "y-expand", TRUE,
                            NULL);
      clutter_actor_add_child (self->resize_popup, label);
      clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), self->resize_popup);
    }

  label = clutter_actor_get_first_child (self->resize_popup);
  /* Translators: This represents the size of a window. The first number is
   * the width of the window and the second is the height. */
  text = g_strdup_printf (_("%d × %d"), display_w, display_h);
  st_label_set_text (ST_LABEL (label), text);

  clutter_actor_set_position (self->resize_popup, rect->x, rect->y);
  clutter_actor_set_size (self->resize_popup, rect->width, rect->height);
  return FALSE;
}

static void
on_show_osd (MetaDisplay        *d,
             int                 monitor,
             const char         *icon_name,
             const char         *label,
             ShellWindowManager *self)
{
  g_autoptr (GIcon) icon = g_icon_new_for_string (icon_name, NULL);

  shell_osd_window_manager_show_one (shell_osd_window_manager_get_default (),
                                     monitor, icon, label, -1, -1);
}

static void
on_x11_services_started (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  g_autoptr (GError) error = NULL;
  gboolean status = TRUE;

  if (!shell_util_start_systemd_unit_finish (result, &error))
    {
      /* NOT_SUPPORTED means nitronic-session, not systemd, did it all */
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
        {
          g_message ("Window manager: error starting X11 services: %s", error->message);
          status = FALSE;
        }
    }

  g_task_return_boolean (task, status);
}

static gboolean
on_init_xserver (MetaDisplay        *d,
                 GTask              *task,
                 ShellWindowManager *self)
{
  const char *xim[] = { "--xim", NULL };

  shell_ibus_manager_restart_daemon (shell_ibus_manager_get_default (), xim);
  shell_util_start_systemd_unit ("nitronic-session-x11-services-ready.target", "fail",
                                 NULL, on_x11_services_started, g_object_ref (task));
  return TRUE;
}

static void
on_x11_services_stopped (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!shell_util_stop_systemd_unit_finish (result, &error) &&
      !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
    g_message ("Window manager: error stopping X11 services: %s", error->message);
}

static void
on_x11_display_closing (MetaDisplay        *d,
                        ShellWindowManager *self)
{
  shell_util_stop_systemd_unit ("nitronic-session-x11-services.target", "fail",
                                NULL, on_x11_services_stopped, NULL);
  shell_ibus_manager_restart_daemon (shell_ibus_manager_get_default (), NULL);
}

/* The display closes Xwayland while the context is destroyed, after the
 * global is gone; restarting ibus-daemon then is pointless and reads the
 * global. GNOME's JS did the same restart on its way out. */
static void sync_unfullscreen_gesture (ClutterActorMeta *gesture);

static void
on_global_shutdown (ShellWindowManager *self)
{
  MetaDisplay *d = shell_global_get_display (shell_global_get ());

  g_signal_handlers_disconnect_by_func (d, on_init_xserver, self);
  g_signal_handlers_disconnect_by_func (d, on_x11_display_closing, self);
  /* The gesture goes with the stage; the display outlives both */
  g_signal_handlers_disconnect_matched (d, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                        sync_unfullscreen_gesture, NULL);
  stop_workspace_tracker (self);
}

static gboolean
on_unfullscreen_may_recognize (ClutterGesture *gesture)
{
  return (SHELL_ACTION_MODE_NORMAL & shell_global_get_action_mode (shell_global_get ())) != 0;
}

static void
on_unfullscreen_end (ClutterGesture *gesture)
{
  MetaWindow *window = meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));

  if (window)
    meta_window_unmake_fullscreen (window);
}

static void
sync_unfullscreen_gesture (ClutterActorMeta *gesture)
{
  MetaWindow *window = meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));

  clutter_actor_meta_set_enabled (gesture, window && meta_window_is_fullscreen (window));
}

/* The compositor plugin's entry points (shell-plugin.c). Until the window
 * manager starts, effects complete at once and the rest do nothing. */

/**
 * _shell_window_manager_set_plugin: (skip)
 * @self: the window manager
 * @plugin: the compositor plugin, which effects report completion to
 */
void
_shell_window_manager_set_plugin (ShellWindowManager *self,
                                  MetaPlugin         *plugin)
{
  self->plugin = plugin;
}

void
_shell_window_manager_minimize (ShellWindowManager *self,
                                MetaWindowActor    *actor)
{
  if (self->started)
    minimize_window (self, actor);
  else
    meta_plugin_minimize_completed (self->plugin, actor);
}

void
_shell_window_manager_unminimize (ShellWindowManager *self,
                                  MetaWindowActor    *actor)
{
  if (self->started)
    unminimize_window (self, actor);
  else
    meta_plugin_unminimize_completed (self->plugin, actor);
}

typedef struct
{
  ShellWindowManager *self;
  MetaWindowActor *actor;
} PendingResize;

static gboolean
on_resize_timeout (gpointer data)
{
  PendingResize *p = data;
  ResizeInfo *info = g_hash_table_lookup (p->self->animation_info, p->actor);

  if (info)
    info->timeout_id = 0;
  if (g_hash_table_contains (p->self->resize_pending, p->actor))
    size_change_done (p->self, p->actor);
  return G_SOURCE_REMOVE;
}

static gboolean
move_later (gpointer data)
{
  ClutterActor *actor = data;

  shell_ease_float (actor, "translation-x", 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (actor, "translation-y", 0, WINDOW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  return G_SOURCE_REMOVE;
}

static void
start_resize_timeout (ShellWindowManager *self,
                      MetaWindowActor    *actor,
                      ResizeInfo         *info,
                      guint               ms)
{
  PendingResize *p = g_new0 (PendingResize, 1);

  p->self = self;
  p->actor = actor;
  g_clear_handle_id (&info->timeout_id, g_source_remove);
  info->timeout_id = g_timeout_add_full (G_PRIORITY_DEFAULT, ms, on_resize_timeout, p, g_free);
  g_source_set_name_by_id (info->timeout_id, "[nitronic-shell] tiled window resize");
}

/* Where @actor shows its window's frame now, scaled and offset by an
 * animation under way */
static MtkRectangle
visible_frame (MetaWindowActor *actor)
{
  ClutterActor *a = CLUTTER_ACTOR (actor);
  MtkRectangle frame;
  float x, y, width, height, tx, ty, px, py;
  double sx, sy;

  meta_window_get_frame_rect (meta_window_actor_get_meta_window (actor), &frame);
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

/**
 * shell_window_manager_animate_frame_change:
 * @self: the #ShellWindowManager
 * @window: a window about to be moved or resized by the shell
 * @old_frame: its frame now
 * @new_frame: the frame it is being given
 * @flags: %SHELL_FRAME_CHANGE_SKIP_EFFECT when a step on the way (an
 *   unmaximize) would run the compositor's own effect, which is skipped
 *
 * Animates @window from where it appears to @new_frame as the compositor's
 * own size changes (maximize, tiling) animate; the tiling manager's moves
 * use it. Call before moving the window; a resize then stays frozen
 * through every size it passes on the way until
 * shell_window_manager_frame_change_requested () says the last request is
 * made, so it makes one motion. Called again while the window is still
 * easing, the new motion starts from where the window appears.
 */
void
shell_window_manager_animate_frame_change (ShellWindowManager   *self,
                                           MetaWindow           *window,
                                           const MtkRectangle   *old_frame,
                                           const MtkRectangle   *new_frame,
                                           ShellFrameChangeFlags flags)
{
  MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));
  ClutterActor *a = CLUTTER_ACTOR (actor);
  ResizeInfo *info;
  MtkRectangle from = *old_frame, paint = *old_frame;
  gboolean moving;

  if (!actor || !self->started || !shell_ease_use_motion () ||
      !can_animate_actor (self, actor) ||
      animation_window_type (actor) != META_WINDOW_NORMAL ||
      old_frame->width <= 0 || old_frame->height <= 0 ||
      mtk_rectangle_equal (old_frame, new_frame))
    return;

  /* A nudge gives way to the real motion */
  if (clutter_actor_get_transition (a, NUDGE_TRANSITION))
    {
      clutter_actor_remove_transition (a, NUDGE_TRANSITION);
      clutter_actor_set_translation (a, 0, 0, 0);
      clutter_actor_set_opacity (a, 255);
    }

  info = g_hash_table_lookup (self->animation_info, actor);

  /* Still waiting for the size of an earlier request: that motion goes
   * on to the new frame instead */
  if (info && g_hash_table_contains (self->resize_pending, actor))
    {
      if (info->counted)
        return;
      info->waiting_final = TRUE;
      info->target = *new_frame;
      start_resize_timeout (self, actor, info, 2000);
      if (flags & SHELL_FRAME_CHANGE_SKIP_EFFECT)
        shell_window_manager_skip_next_effect (self, a);
      return;
    }

  /* Easing: start from where the window appears, holding it there */
  moving = clutter_actor_get_transition (a, "translation-x") != NULL;
  if (g_hash_table_contains (self->resizing, actor) || moving)
    {
      gboolean counted = info && info->counted;

      from = visible_frame (actor);
      g_hash_table_remove (self->resizing, actor);
      clutter_actor_remove_all_transitions (a);
      clear_animation_info (self, actor);
      if (counted)
        meta_plugin_size_change_completed (self->plugin, actor);
    }

  if (from.width == new_frame->width && from.height == new_frame->height &&
      !(flags & SHELL_FRAME_CHANGE_SKIP_EFFECT))
    {
      /* A move: the actor slides from where it was once it's there */
      clutter_actor_set_translation (a, from.x - new_frame->x, from.y - new_frame->y, 0);
      meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                       move_later, g_object_ref (actor), g_object_unref);
      return;
    }

  info = begin_resize_animation (self, actor, &paint, &from, FALSE);
  info->waiting_final = TRUE;
  info->target = *new_frame;
  if (flags & SHELL_FRAME_CHANGE_SKIP_EFFECT)
    shell_window_manager_skip_next_effect (self, a);
  /* A client that never takes the size must not stay frozen */
  start_resize_timeout (self, actor, info, 2000);
}

/**
 * shell_window_manager_nudge:
 * @self: the #ShellWindowManager
 * @window: the window a key had nothing to do for
 * @dx: -1, 0 or 1: the key's way across
 * @dy: -1, 0 or 1: the key's way down
 *
 * Gives @window a small push the key's way and back (a blink, with
 * reduced motion), so a key that has nowhere to send it (the last tile, a
 * window too big for the next) is seen to have landed. Nothing while the
 * window is already in motion.
 */
void
shell_window_manager_nudge (ShellWindowManager *self,
                            MetaWindow         *window,
                            int                 dx,
                            int                 dy)
{
  MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));
  ClutterActor *a = CLUTTER_ACTOR (actor);
  ClutterTransition *transition;
  const char *property = dx != 0 ? "translation-x" : "translation-y";
  float reach = NUDGE_DISTANCE * (dx != 0 ? dx : dy);

  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (!actor || !self->started || (dx == 0 && dy == 0) ||
      !can_animate_actor (self, actor) ||
      g_hash_table_contains (self->animation_info, actor) ||
      g_hash_table_contains (self->resizing, actor) ||
      clutter_actor_get_transition (a, "translation-x") ||
      clutter_actor_get_transition (a, NUDGE_TRANSITION))
    return;

  if (shell_ease_use_motion ())
    {
      transition = clutter_keyframe_transition_new (property);
      clutter_transition_set_from (transition, G_TYPE_FLOAT, 0.0f);
      clutter_transition_set_to (transition, G_TYPE_FLOAT, 0.0f);
      clutter_keyframe_transition_set (CLUTTER_KEYFRAME_TRANSITION (transition), G_TYPE_FLOAT, 1,
                                       0.3, reach, CLUTTER_EASE_OUT_QUAD);
    }
  else
    {
      /* Reduced motion: a blink instead of a push */
      transition = clutter_keyframe_transition_new ("opacity");
      clutter_transition_set_from (transition, G_TYPE_UINT, 255);
      clutter_transition_set_to (transition, G_TYPE_UINT, 255);
      clutter_keyframe_transition_set (CLUTTER_KEYFRAME_TRANSITION (transition), G_TYPE_UINT, 1,
                                       0.3, NUDGE_DIM_OPACITY, CLUTTER_EASE_OUT_QUAD);
    }
  clutter_timeline_set_duration (CLUTTER_TIMELINE (transition), NUDGE_MS);
  clutter_timeline_set_progress_mode (CLUTTER_TIMELINE (transition), CLUTTER_EASE_IN_OUT_QUAD);
  clutter_transition_set_remove_on_complete (transition, TRUE);
  clutter_actor_add_transition (a, NUDGE_TRANSITION, transition);
  g_object_unref (transition);
}

/**
 * shell_window_manager_frame_change_requested:
 * @self: the #ShellWindowManager
 * @window: a window shell_window_manager_animate_frame_change () animates
 *
 * Says the last move or resize for the animation has been asked for: it
 * eases now if the window already has its frame (an X11 window takes it
 * as it is asked, size increments and all), else on the window's next
 * size change.
 */
void
shell_window_manager_frame_change_requested (ShellWindowManager *self,
                                             MetaWindow         *window)
{
  MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));
  ResizeInfo *info = actor ? g_hash_table_lookup (self->animation_info, actor) : NULL;
  MtkRectangle frame;

  if (!info || info->counted || !info->waiting_final ||
      !g_hash_table_contains (self->resize_pending, actor))
    return;

  info->waiting_final = FALSE;
  start_resize_timeout (self, actor, info, 1000);
  meta_window_get_frame_rect (window, &frame);
  if (meta_window_get_client_type (window) == META_WINDOW_CLIENT_TYPE_X11 ||
      mtk_rectangle_equal (&frame, &info->target))
    size_changed_window (self, actor);
}

void
_shell_window_manager_size_change (ShellWindowManager *self,
                                   MetaWindowActor    *actor,
                                   MetaSizeChange      which_change,
                                   MtkRectangle       *old_frame_rect,
                                   MtkRectangle       *old_buffer_rect)
{
  if (self->started)
    size_change_window (self, actor, which_change, old_frame_rect, old_buffer_rect);
  else
    meta_plugin_size_change_completed (self->plugin, actor);
}

void
_shell_window_manager_size_changed (ShellWindowManager *self,
                                    MetaWindowActor    *actor)
{
  if (self->started)
    size_changed_window (self, actor);
}

void
_shell_window_manager_map (ShellWindowManager *self,
                           MetaWindowActor    *actor)
{
  if (self->started)
    map_window (self, actor);
  else
    meta_plugin_map_completed (self->plugin, actor);
}

void
_shell_window_manager_destroy (ShellWindowManager *self,
                               MetaWindowActor    *actor)
{
  if (self->started)
    destroy_window (self, actor);
  else
    meta_plugin_destroy_completed (self->plugin, actor);
}

void
_shell_window_manager_switch_workspace (ShellWindowManager  *self,
                                        int                  from,
                                        int                  to,
                                        MetaMotionDirection  direction)
{
  if (self->started)
    switch_workspace (self, from, to, direction);
  else
    meta_plugin_switch_workspace_completed (self->plugin);

  if (self->has_tracker)
    queue_check_workspaces (self);
  g_signal_emit (self, signals[SWITCH_WORKSPACE], 0, from, to, direction);
}

void
_shell_window_manager_kill_window_effects (ShellWindowManager *self,
                                           MetaWindowActor    *actor)
{
  if (self->started)
    kill_window_effects (self, actor);
}

void
_shell_window_manager_kill_switch_workspace (ShellWindowManager *self)
{
  if (self->started)
    kill_switch_workspace (self);
}

void
_shell_window_manager_show_tile_preview (ShellWindowManager *self,
                                         MetaWindow         *window,
                                         MtkRectangle       *tile_rect,
                                         int                 tile_monitor)
{
  if (self->started)
    show_tile_preview (self, window, tile_rect, tile_monitor);
}

void
_shell_window_manager_hide_tile_preview (ShellWindowManager *self)
{
  if (self->started)
    hide_tile_preview (self);
}

void
_shell_window_manager_show_window_menu (ShellWindowManager *self,
                                        MetaWindow         *window,
                                        MetaWindowMenuType  menu,
                                        MtkRectangle       *rect)
{
  if (self->started)
    show_window_menu (self, window, menu, rect);
}

void
_shell_window_manager_confirm_display_change (ShellWindowManager *self)
{
  if (self->started)
    shell_modal_dialog_open (SHELL_MODAL_DIALOG (shell_display_change_dialog_new ()));
}

/**
 * _shell_window_manager_complete_display_change: (skip)
 * @self: the window manager
 * @ok: whether to keep the new display configuration
 *
 * Gives the compositor the user's answer to the display change dialog.
 */
void
_shell_window_manager_complete_display_change (ShellWindowManager *self,
                                               gboolean            ok)
{
  meta_plugin_complete_display_change (self->plugin, ok);
}

MetaCloseDialog *
_shell_window_manager_create_close_dialog (ShellWindowManager *self,
                                           MetaWindow         *window)
{
  return shell_close_dialog_new (window);
}

MetaInhibitShortcutsDialog *
_shell_window_manager_create_inhibit_shortcuts_dialog (ShellWindowManager *self,
                                                       MetaWindow         *window)
{
  return shell_inhibit_shortcuts_dialog_new (window);
}

/* Whether the compositor should drop @binding in the current action mode */
gboolean
_shell_window_manager_filter_keybinding (ShellWindowManager *self,
                                         MetaKeyBinding     *binding)
{
  ShellActionMode mode = shell_global_get_action_mode (shell_global_get ());

  if (mode == SHELL_ACTION_MODE_NONE)
    return TRUE;

  /* There's little sense in implementing a keybinding in mutter and not
   * having it work in NORMAL mode; handle this case generically so we don't
   * have to explicitly allow all builtin keybindings in NORMAL mode.
   */
  if (mode == SHELL_ACTION_MODE_NORMAL && meta_key_binding_is_builtin (binding))
    return FALSE;

  return !(shell_window_manager_get_allowed_keybinding_modes (self, meta_key_binding_get_name (binding)) &
           mode);
}

/* Keybindings */

/**
 * shell_window_manager_allow_keybinding:
 * @self: the window manager
 * @name: a keybinding name
 * @modes: the #ShellActionMode flags in which @name may run
 *
 * Sets which action modes the keybinding @name is handled in.
 */
void
shell_window_manager_allow_keybinding (ShellWindowManager *self,
                                       const char         *name,
                                       guint               modes)
{
  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));
  g_return_if_fail (name != NULL);

  if (modes == SHELL_ACTION_MODE_NONE)
    g_hash_table_remove (self->allowed_keybindings, name);
  else
    g_hash_table_insert (self->allowed_keybindings, g_strdup (name), GUINT_TO_POINTER (modes));
}

/**
 * shell_window_manager_get_allowed_keybinding_modes:
 * @self: the window manager
 * @name: a keybinding name
 *
 * Returns: the action modes @name is allowed in
 */
guint
shell_window_manager_get_allowed_keybinding_modes (ShellWindowManager *self,
                                                   const char         *name)
{
  g_return_val_if_fail (SHELL_IS_WINDOW_MANAGER (self), SHELL_ACTION_MODE_NONE);

  return GPOINTER_TO_UINT (g_hash_table_lookup (self->allowed_keybindings, name));
}

/**
 * shell_window_manager_add_keybinding:
 * @self: the window manager
 * @name: the keybinding's settings key
 * @settings: the #GSettings holding @name
 * @flags: #MetaKeyBindingFlags
 * @modes: the #ShellActionMode flags in which the binding runs
 * @handler: (scope notified) (closure user_data) (destroy free_data): the handler
 * @user_data: data for @handler
 * @free_data: frees @user_data
 *
 * Adds a keybinding through the display and allows it in @modes.
 *
 * Returns: the keybinding action, or %META_KEYBINDING_ACTION_NONE
 */
guint
shell_window_manager_add_keybinding (ShellWindowManager  *self,
                                     const char          *name,
                                     GSettings           *settings,
                                     MetaKeyBindingFlags  flags,
                                     guint                modes,
                                     MetaKeyHandlerFunc   handler,
                                     gpointer             user_data,
                                     GDestroyNotify       free_data)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  guint action;

  g_return_val_if_fail (SHELL_IS_WINDOW_MANAGER (self), META_KEYBINDING_ACTION_NONE);

  action = meta_display_add_keybinding (display, name, settings, flags, handler, user_data, free_data);
  if (action != META_KEYBINDING_ACTION_NONE)
    shell_window_manager_allow_keybinding (self, name, modes);

  return action;
}

/**
 * shell_window_manager_remove_keybinding:
 * @self: the window manager
 * @name: the keybinding name
 *
 * Removes a keybinding added with shell_window_manager_add_keybinding ().
 */
void
shell_window_manager_remove_keybinding (ShellWindowManager *self,
                                        const char         *name)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (meta_display_remove_keybinding (display, name))
    shell_window_manager_allow_keybinding (self, name, SHELL_ACTION_MODE_NONE);
}

/* Public API */

/**
 * shell_window_manager_get_default:
 *
 * Returns: (transfer none): the window manager
 */
ShellWindowManager *
shell_window_manager_get_default (void)
{
  if (!the_window_manager)
    the_window_manager = g_object_new (SHELL_TYPE_WINDOW_MANAGER, NULL);

  return the_window_manager;
}

/**
 * shell_window_manager_start:
 * @self: a #ShellWindowManager
 *
 * Takes over the window effects, keybindings and workspaces.
 */
void
shell_window_manager_start (ShellWindowManager *self)
{
  MetaDisplay *d = shell_global_get_display (shell_global_get ());
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterAction *top_drag;

  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (self->started)
    return;
  self->started = TRUE;

  setup_keybindings (self);

  g_signal_connect (stage, "scroll-event", G_CALLBACK (on_stage_scroll), self);
  g_signal_connect (d, "show-resize-popup", G_CALLBACK (on_show_resize_popup), self);
  g_signal_connect (d, "show-osd", G_CALLBACK (on_show_osd), self);
  g_signal_connect (d, "init-xserver", G_CALLBACK (on_init_xserver), self);
  g_signal_connect (d, "x11-display-closing", G_CALLBACK (on_x11_display_closing), self);
  g_signal_connect_object (shell_global_get (), "shutdown", G_CALLBACK (on_global_shutdown), self,
                           G_CONNECT_SWAPPED);

  if (shell_session_mode_get_has_workspaces (shell_session_mode_get_default ()))
    start_workspace_tracker (self);

  top_drag = g_object_new (SHELL_TYPE_EDGE_DRAG_GESTURE,
                           "name", "Window unfullscreen top drag",
                           "side", ST_SIDE_TOP,
                           NULL);
  g_signal_connect (top_drag, "may-recognize", G_CALLBACK (on_unfullscreen_may_recognize), NULL);
  g_signal_connect (top_drag, "end", G_CALLBACK (on_unfullscreen_end), NULL);
  g_signal_connect_object (d, "notify::focus-window",
                           G_CALLBACK (sync_unfullscreen_gesture), top_drag, G_CONNECT_SWAPPED);
  g_signal_connect_object (d, "in-fullscreen-changed",
                           G_CALLBACK (sync_unfullscreen_gesture), top_drag, G_CONNECT_SWAPPED);
  sync_unfullscreen_gesture (CLUTTER_ACTOR_META (top_drag));
  clutter_actor_add_action (stage, top_drag);

  self->swipe_tracker = shell_swipe_tracker_new (stage, CLUTTER_ORIENTATION_HORIZONTAL,
                                                 SHELL_ACTION_MODE_NORMAL, FALSE, TRUE,
                                                 CLUTTER_PHASE_CAPTURE,
                                                 "WorkspaceAnimation swipe tracker");
  g_signal_connect (self->swipe_tracker, "begin", G_CALLBACK (on_switch_gesture_begin), self);
  g_signal_connect (self->swipe_tracker, "update", G_CALLBACK (on_switch_gesture_update), self);
  g_signal_connect (self->swipe_tracker, "end", G_CALLBACK (on_switch_gesture_end), self);
  g_object_bind_property (d, "compositor-modifiers",
                          self->swipe_tracker, "scroll-modifiers",
                          G_BINDING_SYNC_CREATE);
}

/**
 * shell_window_manager_insert_workspace:
 * @self: a #ShellWindowManager
 * @pos: where the new workspace goes
 *
 * Inserts an empty workspace by moving the windows from @pos on to the
 * next workspace.
 */
void
shell_window_manager_insert_workspace (ShellWindowManager *self,
                                       int                 pos)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  g_autoptr (GList) actors = NULL;
  int active;

  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (!meta_prefs_get_dynamic_workspaces ())
    return;

  meta_workspace_manager_append_new_workspace (manager, FALSE, shell_global_get_current_time (shell_global_get ()));

  actors = shell_global_get_window_actors (shell_global_get ());
  for (GList *l = actors; l; l = l->next)
    {
      MetaWindow *window = meta_window_actor_get_meta_window (l->data);
      MetaWorkspace *workspace;
      int index;

      /* Transients follow their parent, override-redirect windows have no
       * workspace and moving sticky windows would unstick them */
      if (meta_window_get_transient_for (window) ||
          meta_window_is_override_redirect (window) ||
          meta_window_is_on_all_workspaces (window))
        continue;

      workspace = meta_window_get_workspace (window);
      index = workspace ? meta_workspace_index (workspace) : -1;
      if (index < pos)
        continue;

      meta_window_change_workspace_by_index (window, index + 1, TRUE);
    }

  /* With the new workspace before the active one, follow its windows */
  active = meta_workspace_manager_get_active_workspace_index (manager);
  if (active >= pos)
    {
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (manager, active + 1);

      if (ws)
        meta_workspace_activate (ws, shell_global_get_current_time (shell_global_get ()));
    }
}

/**
 * shell_window_manager_keep_workspace_alive:
 * @self: a #ShellWindowManager
 * @workspace: the workspace
 * @duration: how long, in milliseconds
 *
 * Keeps @workspace from being removed while empty for a while.
 */
void
shell_window_manager_keep_workspace_alive (ShellWindowManager *self,
                                           MetaWorkspace      *workspace,
                                           guint               duration)
{
  WorkspaceData *data;

  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (!self->has_tracker)
    return;

  data = workspace_data (workspace);
  g_clear_handle_id (&data->keep_alive_id, g_source_remove);
  data->keep_alive_id = g_timeout_add_once (duration, on_keep_alive_done, workspace);
  g_source_set_name_by_id (data->keep_alive_id, "[nitronic-shell] keep workspace alive");
}

/**
 * shell_window_manager_block_workspace_updates:
 * @self: a #ShellWindowManager
 *
 * Stops adding and removing workspaces until unblocked.
 */
void
shell_window_manager_block_workspace_updates (ShellWindowManager *self)
{
  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (++self->block_count > 1)
    return;

  self->pause_workspace_check = TRUE;
}

/**
 * shell_window_manager_unblock_workspace_updates:
 * @self: a #ShellWindowManager
 */
void
shell_window_manager_unblock_workspace_updates (ShellWindowManager *self)
{
  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (self->block_count == 0)
    {
      g_warning ("Window manager: unmatched call to unblock_workspace_updates()");
      return;
    }

  if (--self->block_count != 0)
    return;

  self->pause_workspace_check = FALSE;
}

/**
 * shell_window_manager_skip_next_effect:
 * @self: a #ShellWindowManager
 * @actor: a window actor
 *
 * Makes the next effect on @actor happen without animation.
 */
void
shell_window_manager_skip_next_effect (ShellWindowManager *self,
                                       ClutterActor       *actor)
{
  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (actor)
    g_hash_table_add (self->skipped_actors, actor);
}

static void
shell_window_manager_skip_next_effect_for_window (ShellWindowManager *self,
                                                  MetaWindow         *window)
{
  shell_window_manager_skip_next_effect (self,
                                         CLUTTER_ACTOR (meta_window_get_compositor_private (window)));
}

/**
 * shell_window_manager_action_move_workspace:
 * @self: a #ShellWindowManager
 * @workspace: the workspace to go to
 */
void
shell_window_manager_action_move_workspace (ShellWindowManager *self,
                                            MetaWorkspace      *workspace)
{
  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (!shell_session_mode_get_has_workspaces (shell_session_mode_get_default ()) || !workspace)
    return;

  if (!shell_util_workspace_is_active (workspace))
    meta_workspace_activate (workspace, shell_global_get_current_time (shell_global_get ()));
}

/**
 * shell_window_manager_action_move_window:
 * @self: a #ShellWindowManager
 * @window: the window to move
 * @workspace: the workspace to move it to, and go to
 */
void
shell_window_manager_action_move_window (ShellWindowManager *self,
                                         MetaWindow         *window,
                                         MetaWorkspace      *workspace)
{
  g_return_if_fail (SHELL_IS_WINDOW_MANAGER (self));

  if (!shell_session_mode_get_has_workspaces (shell_session_mode_get_default ()) || !workspace)
    return;

  if (shell_util_workspace_is_active (workspace))
    return;

  /* No effect for windows that are always on all workspaces */
  self->moving_window = window;
  meta_window_change_workspace (window, workspace);

  meta_display_clear_mouse_mode (shell_global_get_display (shell_global_get ()));
  meta_workspace_activate_with_focus (workspace, window, shell_global_get_current_time (shell_global_get ()));
}

/**
 * shell_window_manager_handle_workspace_scroll:
 * @self: a #ShellWindowManager
 * @event: a scroll event
 *
 * Switches workspace by a scroll step.
 *
 * Returns: whether the event was handled
 */
gboolean
shell_window_manager_handle_workspace_scroll (ShellWindowManager *self,
                                              const ClutterEvent *event)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *active, *ws;
  gboolean vertical = layout_vertical ();
  gboolean rtl = shell_util_is_rtl (NULL);

  g_return_val_if_fail (SHELL_IS_WINDOW_MANAGER (self), CLUTTER_EVENT_PROPAGATE);

  if (!self->can_scroll || clutter_event_type (event) != CLUTTER_SCROLL)
    return CLUTTER_EVENT_PROPAGATE;

  active = meta_workspace_manager_get_active_workspace (manager);

  switch (clutter_event_get_scroll_direction (event))
    {
    case CLUTTER_SCROLL_UP:
      ws = meta_workspace_get_neighbor (active, vertical ? META_MOTION_UP
                                                         : rtl ? META_MOTION_RIGHT : META_MOTION_LEFT);
      break;
    case CLUTTER_SCROLL_DOWN:
      ws = meta_workspace_get_neighbor (active, vertical ? META_MOTION_DOWN
                                                         : rtl ? META_MOTION_LEFT : META_MOTION_RIGHT);
      break;
    case CLUTTER_SCROLL_LEFT:
      ws = meta_workspace_get_neighbor (active, META_MOTION_LEFT);
      break;
    case CLUTTER_SCROLL_RIGHT:
      ws = meta_workspace_get_neighbor (active, META_MOTION_RIGHT);
      break;
    default:
      return CLUTTER_EVENT_PROPAGATE;
    }

  shell_window_manager_action_move_workspace (self, ws);

  self->can_scroll = FALSE;
  g_source_set_name_by_id (g_timeout_add_once (SCROLL_TIMEOUT_TIME, on_scroll_timeout, self),
                           "[nitronic-shell] window manager workspace scroll");

  return CLUTTER_EVENT_STOP;
}

static void
set_overview_visible (ShellWindowManager *self,
                      gboolean            visible)
{
  if (self->overview_visible == visible)
    return;

  self->overview_visible = visible;

  if (self->swipe_tracker)
    {
      if (visible)
        {
          /* A finished gesture switch ends when the overview shows */
          if (self->switch_data)
            {
              if (self->switch_data->gesture_activated)
                finish_workspace_switch (self, self->switch_data);
              shell_swipe_tracker_set_enabled (self->swipe_tracker, FALSE);
            }
        }
    }

  if (!visible)
    start_pending_map_animations (self);

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_OVERVIEW_VISIBLE]);
}

static void
set_overview_closing (ShellWindowManager *self,
                      gboolean            closing)
{
  if (self->overview_closing == closing)
    return;

  self->overview_closing = closing;

  if (closing && self->swipe_tracker)
    shell_swipe_tracker_set_enabled (self->swipe_tracker, TRUE);

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_OVERVIEW_CLOSING]);
}

static void
shell_window_manager_get_property (GObject    *object,
                                   guint       prop_id,
                                   GValue     *value,
                                   GParamSpec *pspec)
{
  ShellWindowManager *self = SHELL_WINDOW_MANAGER (object);

  switch (prop_id)
    {
    case PROP_OVERVIEW_VISIBLE:
      g_value_set_boolean (value, self->overview_visible);
      break;
    case PROP_OVERVIEW_CLOSING:
      g_value_set_boolean (value, self->overview_closing);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_window_manager_set_property (GObject      *object,
                                   guint         prop_id,
                                   const GValue *value,
                                   GParamSpec   *pspec)
{
  ShellWindowManager *self = SHELL_WINDOW_MANAGER (object);

  switch (prop_id)
    {
    case PROP_OVERVIEW_VISIBLE:
      set_overview_visible (self, g_value_get_boolean (value));
      break;
    case PROP_OVERVIEW_CLOSING:
      set_overview_closing (self, g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_window_manager_class_init (ShellWindowManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_window_manager_get_property;
  object_class->set_property = shell_window_manager_set_property;

  /**
   * ShellWindowManager:overview-visible:
   *
   * Whether the overview is showing, shown or hiding; window animations
   * wait for it to be gone.
   */
  props[PROP_OVERVIEW_VISIBLE] =
    g_param_spec_boolean ("overview-visible", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                          G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellWindowManager:overview-closing:
   *
   * Whether the overview is animating out.
   */
  props[PROP_OVERVIEW_CLOSING] =
    g_param_spec_boolean ("overview-closing", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                          G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellWindowManager::switch-workspace:
   * @self: the window manager
   * @from: the index of the workspace switched from
   * @to: the index of the workspace switched to
   * @direction: a #MetaMotionDirection
   *
   * Emitted when the compositor switches workspace, after the window
   * manager has started animating the switch.
   */
  signals[SWITCH_WORKSPACE] =
    g_signal_new ("switch-workspace", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 3, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT);
}

static void
shell_window_manager_init (ShellWindowManager *self)
{
  self->minimizing = g_hash_table_new (NULL, NULL);
  self->unminimizing = g_hash_table_new (NULL, NULL);
  self->mapping = g_hash_table_new (NULL, NULL);
  self->resizing = g_hash_table_new (NULL, NULL);
  self->resize_pending = g_hash_table_new (NULL, NULL);
  self->destroying = g_hash_table_new (NULL, NULL);
  self->skipped_actors = g_hash_table_new (NULL, NULL);
  self->animation_info = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  self->workspace_adjustments = g_ptr_array_new ();
  self->can_scroll = TRUE;
  self->allowed_keybindings = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
}
