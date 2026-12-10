/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A workspace in the window picker: its background and its window
 * previews, laid out in a grid or where the windows are on screen.
 * Replaces js/ui/workspace.js.
 */

#include "config.h"

#include <math.h>
#include <meta/display.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>

#include "shell-dnd.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "shell-util.h"
#include "shell-window-layout-strategy.h"
#include "shell-window-preview.h"
#include "shell-workspace.h"
#include "shell-workspace-background.h"

#define WINDOW_REPOSITIONING_DELAY 750
#define WINDOW_ADD_ANIMATION_TIME 250
#define ALLOCATION_ANIMATION_TIME 200

/* ShellWorkspaceLayout */

typedef struct
{
  MetaWindow *meta_window;
  gulong size_changed_id;
  gulong destroy_id;
  ClutterTransition *current_transition;
} WindowInfo;

struct _ShellWorkspaceLayout
{
  ClutterLayoutManager parent_instance;

  double spacing;
  gboolean layout_frozen;

  MetaWorkspace *meta_workspace;
  int monitor_index;
  ShellOverviewAdjustment *overview_adjustment;

  ClutterActor *container;
  GHashTable *windows;          /* ShellWindowPreview → WindowInfo */
  GPtrArray *sorted_windows;    /* ShellWindowPreview, by stable sequence */
  gboolean has_last_box;
  ClutterActorBox last_box;
  ClutterActorBox window_slots_box;
  GArray *window_slots;         /* ShellLayoutSlot, data: ShellWindowPreview */
  ShellWindowLayout *layout;
  gboolean needs_layout;
  gboolean jump;                /* the next layout change isn't animated */

  StAdjustment *state_adjustment;
  MtkRectangle workarea;
};

G_DEFINE_FINAL_TYPE (ShellWorkspaceLayout, shell_workspace_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

enum
{
  LAYOUT_PROP_0,
  LAYOUT_PROP_SPACING,
  LAYOUT_N_PROPS
};

static GParamSpec *layout_props[LAYOUT_N_PROPS];

static void on_layout_window_destroy (ShellWindowPreview *window, ShellWorkspaceLayout *self);

static void
sync_opacity (ShellWorkspaceLayout *self, ClutterActor *actor, MetaWindow *window)
{
  /* Both ways: a kept preview's window may have been restored */
  if (!meta_window_showing_on_its_workspace (window))
    clutter_actor_set_opacity (actor, st_adjustment_get_value (self->state_adjustment) * 255);
  else
    clutter_actor_set_opacity (actor, 255);
}

static void
sync_overlay (ShellWorkspaceLayout *self, ShellWindowPreview *preview)
{
  gboolean active = self->meta_workspace ? shell_util_workspace_is_active (self->meta_workspace) : TRUE;

  shell_window_preview_set_overlay_enabled (preview,
                                            active && st_adjustment_get_value (self->state_adjustment) == 1);
}

static void
sync_overlays (ShellWorkspaceLayout *self)
{
  GHashTableIter iter;
  gpointer preview;

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, &preview, NULL))
    sync_overlay (self, preview);
}

static void
on_state_changed (ShellWorkspaceLayout *self)
{
  GHashTableIter iter;
  gpointer preview, value;

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, &preview, &value))
    sync_opacity (self, preview, ((WindowInfo *) value)->meta_window);

  sync_overlays (self);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static ShellWindowPreview *
first_window (ShellWorkspaceLayout *self)
{
  return self->sorted_windows->len ? g_ptr_array_index (self->sorted_windows, 0) : NULL;
}

/* All previews have the same chrome sizes: use the first one */
static float
chrome_oversize (ShellWindowPreview *window)
{
  float top, bottom, left, right;

  shell_window_preview_chrome_heights (window, &top, &bottom);
  shell_window_preview_chrome_widths (window, &left, &right);
  return MAX (MAX (top, bottom), MAX (left, right));
}

static void
create_best_layout (ShellWorkspaceLayout *self)
{
  ShellWindowPreview *first = first_window (self);
  ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (shell_layout_manager_get_default (), self->monitor_index);
  float spacing = self->spacing + (first ? chrome_oversize (first) : 0);
  g_autofree ShellLayoutWindow *windows = g_new0 (ShellLayoutWindow, MAX (self->sorted_windows->len, 1));
  graphene_rect_t area = GRAPHENE_RECT_INIT (self->workarea.x, self->workarea.y,
                                             self->workarea.width, self->workarea.height);

  for (guint i = 0; i < self->sorted_windows->len; i++)
    {
      ShellWindowPreview *preview = g_ptr_array_index (self->sorted_windows, i);

      shell_window_preview_get_bounding_box (preview, &windows[i].bounding_box);
      windows[i].data = preview;
    }

  g_clear_pointer (&self->layout, shell_window_layout_free);
  /* The largest scale that fits the largest row or tallest column */
  self->layout = shell_window_layout_new_best (windows, self->sorted_windows->len,
                                               monitor ? shell_layout_monitor_get_height (monitor) : 1,
                                               spacing, spacing, &area);
}

static void
compute_window_slots (ShellWorkspaceLayout *self, const ClutterActorBox *box)
{
  ClutterActorBox container_box = *box;
  ShellWindowPreview *first = first_window (self);
  graphene_rect_t area;

  g_clear_pointer (&self->window_slots, g_array_unref);

  if (first && self->container)
    {
      /* Keep the chrome below the last row on the monitor */
      ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (shell_layout_manager_get_default (), self->monitor_index);
      float oversize = chrome_oversize (first);
      graphene_point3d_t bottom = GRAPHENE_POINT3D_INIT (0, container_box.y2, 0), transformed;
      float free_space, top_overlap, bottom_overlap;

      clutter_actor_apply_transform_to_point (self->container, &bottom, &transformed);
      free_space = monitor
        ? (shell_layout_monitor_get_y (monitor) + shell_layout_monitor_get_height (monitor)) - transformed.y
        : G_MAXFLOAT;

      shell_window_preview_overlap_heights (first, &top_overlap, &bottom_overlap);
      if (bottom_overlap + oversize > free_space)
        container_box.y2 -= bottom_overlap + oversize - free_space;
    }

  if (!self->layout)
    {
      self->window_slots = g_array_new (FALSE, FALSE, sizeof (ShellLayoutSlot));
      return;
    }

  graphene_rect_init (&area, (int) container_box.x1, (int) container_box.y1,
                      (int) clutter_actor_box_get_width (&container_box),
                      (int) clutter_actor_box_get_height (&container_box));
  self->window_slots = shell_window_layout_get_slots (self->layout, &area);
}

static void
update_workarea (ShellWorkspaceLayout *self)
{
  shell_layout_manager_get_work_area_for_monitor (shell_layout_manager_get_default (),
                                                  self->monitor_index, &self->workarea);
}

static void
on_workareas_changed (ShellWorkspaceLayout *self)
{
  update_workarea (self);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
shell_workspace_layout_set_container (ClutterLayoutManager *manager,
                                      ClutterActor         *container)
{
  ShellWorkspaceLayout *self = SHELL_WORKSPACE_LAYOUT (manager);
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  g_signal_handlers_disconnect_by_func (display, on_workareas_changed, self);
  self->container = container;
  if (container)
    {
      update_workarea (self);
      g_signal_connect_object (display, "workareas-changed",
                               G_CALLBACK (on_workareas_changed), self, G_CONNECT_SWAPPED);
    }
  g_object_set (self->state_adjustment, "actor", container, NULL);
}

static void
shell_workspace_layout_get_preferred_width (ClutterLayoutManager *manager,
                                            ClutterActor         *container,
                                            float                 for_height,
                                            float                *min_width,
                                            float                *nat_width)
{
  float width, height;

  shell_util_get_inner_size (container, &SHELL_WORKSPACE_LAYOUT (manager)->workarea, &width, &height);
  if (min_width)
    *min_width = 0;
  if (nat_width)
    *nat_width = for_height < 0 || height <= 0 ? width : for_height * (width / height);
}

static void
shell_workspace_layout_get_preferred_height (ClutterLayoutManager *manager,
                                             ClutterActor         *container,
                                             float                 for_width,
                                             float                *min_height,
                                             float                *nat_height)
{
  float width, height;

  shell_util_get_inner_size (container, &SHELL_WORKSPACE_LAYOUT (manager)->workarea, &width, &height);
  if (min_height)
    *min_height = 0;
  if (nat_height)
    *nat_height = for_width < 0 || width <= 0 ? height : for_width / (width / height);
}

static void
on_transition_stopped (ClutterTransition *transition, gboolean finished, WindowInfo *info)
{
  if (info->current_transition == transition)
    g_clear_object (&info->current_transition);
}

static void
shell_workspace_layout_allocate (ClutterLayoutManager  *manager,
                                 ClutterActor          *container,
                                 const ClutterActorBox *box)
{
  ShellWorkspaceLayout *self = SHELL_WORKSPACE_LAYOUT (manager);
  ShellOverview *overview = shell_overview_get_default ();
  gboolean animation_in_progress = shell_overview_get_animation_in_progress (overview);
  ClutterActorBox container_box;
  float container_width, container_height;
  gboolean container_allocation_changed;
  gboolean in_session_transition, layout_changed = FALSE;
  ShellWindowPreview *first;
  double current_state, state_value, slots_scale, allocation_scale;

  clutter_actor_get_allocation_box (container, &container_box);
  clutter_actor_box_get_size (&container_box, &container_width, &container_height);
  container_allocation_changed = !self->has_last_box ||
                                 !clutter_actor_box_equal (&self->last_box, &container_box);

  /* A new container size invalidates the frozen slots, unless the
   * overview animates: then the allocation grows a bit every frame and
   * windows would snap to new positions while closing */
  if (self->layout_frozen && container_allocation_changed && !animation_in_progress)
    {
      self->layout_frozen = FALSE;
    }

  shell_overview_adjustment_get_state_transition_params (self->overview_adjustment,
                                                         &current_state, NULL, NULL, NULL);
  in_session_transition = current_state <= SHELL_CONTROLS_STATE_WINDOW_PICKER;

  first = first_window (self);
  if (in_session_transition || !first)
    {
      clutter_actor_remove_clip (container);
    }
  else
    {
      float top, bottom_oversize;
      float extra_height_progress = current_state - SHELL_CONTROLS_STATE_WINDOW_PICKER;

      shell_window_preview_chrome_heights (first, &top, &bottom_oversize);
      clutter_actor_set_clip (container, container_box.x1, container_box.y1, container_width,
                              container_height + bottom_oversize * (1 - extra_height_progress));
    }

  if (!self->layout_frozen || !self->has_last_box)
    {
      if (self->needs_layout)
        {
          create_best_layout (self);
          self->needs_layout = FALSE;
          layout_changed = TRUE;
        }

      if (layout_changed || container_allocation_changed || !self->window_slots)
        {
          self->window_slots_box = *box;
          compute_window_slots (self, &self->window_slots_box);
        }
    }

  slots_scale = clutter_actor_box_get_width (&self->window_slots_box) > 0
    ? clutter_actor_box_get_width (box) / clutter_actor_box_get_width (&self->window_slots_box) : 1;
  state_value = st_adjustment_get_value (self->state_adjustment);
  allocation_scale = self->workarea.width > 0 ? container_width / self->workarea.width : 1;

  for (guint i = 0; self->window_slots && i < self->window_slots->len; i++)
    {
      ShellLayoutSlot *slot = &g_array_index (self->window_slots, ShellLayoutSlot, i);
      ClutterActor *child = slot->data;
      WindowInfo *info = g_hash_table_lookup (self->windows, child);
      float x, y, width, height;
      float ws_x, ws_y, ws_width, ws_height;
      ClutterActorBox child_box;

      if (!info || !clutter_actor_is_visible (child))
        continue;

      x = slot->x * slots_scale;
      y = slot->y * slots_scale;
      width = slot->width * slots_scale;
      height = slot->height * slots_scale;

      if (meta_window_showing_on_its_workspace (info->meta_window))
        {
          graphene_rect_t bbox;

          shell_window_preview_get_bounding_box (SHELL_WINDOW_PREVIEW (child), &bbox);
          ws_x = (bbox.origin.x - self->workarea.x) * allocation_scale;
          ws_y = (bbox.origin.y - self->workarea.y) * allocation_scale;
          ws_width = bbox.size.width * allocation_scale;
          ws_height = bbox.size.height * allocation_scale;
        }
      else
        {
          ws_x = self->workarea.x * allocation_scale;
          ws_y = self->workarea.y * allocation_scale;
          ws_width = 0;
          ws_height = 0;
        }

      /* Between the session and the window picker, the floating size
       * must not drop below the target layout size */
      if (in_session_transition)
        {
          ws_width = MAX (ws_width, width);
          ws_height = MAX (ws_height, height);
        }

      x = shell_util_lerp (ws_x, x, state_value);
      y = shell_util_lerp (ws_y, y, state_value);
      width = shell_util_lerp (ws_width, width, state_value);
      height = shell_util_lerp (ws_height, height, state_value);

      clutter_actor_box_init (&child_box, x, y, x + width, y + height);

      if (info->current_transition)
        {
          g_auto (GValue) value = G_VALUE_INIT;
          ClutterActorBox current;

          g_value_init (&value, CLUTTER_TYPE_ACTOR_BOX);
          g_value_set_boxed (&value, &child_box);
          clutter_interval_set_final_value (clutter_transition_get_interval (info->current_transition), &value);

          /* The timeline may not have updated before this allocation:
           * still clear needs_allocation, through the fast path in
           * clutter_actor_allocate() that keeps the transition */
          clutter_actor_get_allocation_box (child, &current);
          clutter_actor_allocate (child, &current);
          continue;
        }

      /* Animate layout changes (reshuffles), not container size changes:
       * when the container size is animated, children must not lag */
      if (layout_changed && !animation_in_progress && !self->jump)
        {
          ClutterTransition *transition;

          clutter_actor_save_easing_state (child);
          clutter_actor_set_easing_mode (child, CLUTTER_EASE_OUT_QUAD);
          clutter_actor_set_easing_duration (child, ALLOCATION_ANIMATION_TIME);
          clutter_actor_allocate (child, &child_box);
          clutter_actor_restore_easing_state (child);

          transition = clutter_actor_get_transition (child, "allocation");
          if (transition)
            {
              info->current_transition = g_object_ref (transition);
              g_signal_connect (transition, "stopped", G_CALLBACK (on_transition_stopped), info);
            }
        }
      else
        {
          clutter_actor_allocate (child, &child_box);
        }
    }

  self->last_box = container_box;
  self->has_last_box = TRUE;
  self->jump = FALSE;
}

static void
window_info_free (WindowInfo *info)
{
  g_clear_signal_handler (&info->size_changed_id, info->meta_window);
  if (info->current_transition)
    {
      g_signal_handlers_disconnect_by_func (info->current_transition, on_transition_stopped, info);
      g_clear_object (&info->current_transition);
    }
  g_clear_object (&info->meta_window);
  g_free (info);
}

static void
shell_workspace_layout_dispose (GObject *object)
{
  ShellWorkspaceLayout *self = SHELL_WORKSPACE_LAYOUT (object);
  GHashTableIter iter;
  gpointer window;

  /* Previews destroyed later must not reach us */
  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, &window, NULL))
    g_signal_handlers_disconnect_by_func (window, on_layout_window_destroy, self);
  g_hash_table_remove_all (self->windows);
  g_ptr_array_set_size (self->sorted_windows, 0);

  G_OBJECT_CLASS (shell_workspace_layout_parent_class)->dispose (object);
}

static void
shell_workspace_layout_finalize (GObject *object)
{
  ShellWorkspaceLayout *self = SHELL_WORKSPACE_LAYOUT (object);

  g_hash_table_unref (self->windows);
  g_ptr_array_unref (self->sorted_windows);
  g_clear_pointer (&self->window_slots, g_array_unref);
  g_clear_pointer (&self->layout, shell_window_layout_free);
  g_clear_object (&self->state_adjustment);
  g_clear_object (&self->overview_adjustment);
  g_clear_object (&self->meta_workspace);

  G_OBJECT_CLASS (shell_workspace_layout_parent_class)->finalize (object);
}

static void
set_spacing (ShellWorkspaceLayout *self, double spacing)
{
  if (self->spacing == spacing)
    return;

  self->spacing = spacing;
  self->needs_layout = TRUE;
  g_object_notify_by_pspec (G_OBJECT (self), layout_props[LAYOUT_PROP_SPACING]);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
set_layout_frozen (ShellWorkspaceLayout *self, gboolean frozen)
{
  if (self->layout_frozen == !!frozen)
    return;

  self->layout_frozen = !!frozen;
  if (!self->layout_frozen)
    clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
shell_workspace_layout_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellWorkspaceLayout *self = SHELL_WORKSPACE_LAYOUT (object);

  switch (prop_id)
    {
    case LAYOUT_PROP_SPACING:
      g_value_set_double (value, self->spacing);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_workspace_layout_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellWorkspaceLayout *self = SHELL_WORKSPACE_LAYOUT (object);

  switch (prop_id)
    {
    case LAYOUT_PROP_SPACING:
      set_spacing (self, g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_workspace_layout_class_init (ShellWorkspaceLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  object_class->dispose = shell_workspace_layout_dispose;
  object_class->finalize = shell_workspace_layout_finalize;
  object_class->get_property = shell_workspace_layout_get_property;
  object_class->set_property = shell_workspace_layout_set_property;

  layout_class->set_container = shell_workspace_layout_set_container;
  layout_class->get_preferred_width = shell_workspace_layout_get_preferred_width;
  layout_class->get_preferred_height = shell_workspace_layout_get_preferred_height;
  layout_class->allocate = shell_workspace_layout_allocate;

  layout_props[LAYOUT_PROP_SPACING] =
    g_param_spec_double ("spacing", NULL, NULL, 0, G_MAXDOUBLE, 20,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  /* Keep the window slots: windows removed stay shown, added ones wait */
  g_object_class_install_properties (object_class, LAYOUT_N_PROPS, layout_props);
}

static void
shell_workspace_layout_init (ShellWorkspaceLayout *self)
{
  self->spacing = 20;
  self->windows = g_hash_table_new_full (NULL, NULL, NULL, (GDestroyNotify) window_info_free);
  self->sorted_windows = g_ptr_array_new ();
  self->needs_layout = TRUE;

  self->state_adjustment = g_object_new (ST_TYPE_ADJUSTMENT,
                                         "value", 0.0, "lower", 0.0, "upper", 1.0, NULL);
  g_signal_connect_object (self->state_adjustment, "notify::value",
                           G_CALLBACK (on_state_changed), self, G_CONNECT_SWAPPED);
}

static ShellWorkspaceLayout *
shell_workspace_layout_new (MetaWorkspace           *meta_workspace,
                            int                      monitor_index,
                            ShellOverviewAdjustment *overview_adjustment)
{
  ShellWorkspaceLayout *self = g_object_new (SHELL_TYPE_WORKSPACE_LAYOUT, NULL);

  self->meta_workspace = meta_workspace ? g_object_ref (meta_workspace) : NULL;
  self->monitor_index = monitor_index;
  self->overview_adjustment = g_object_ref (overview_adjustment);
  update_workarea (self);
  return self;
}

static void layout_remove_window (ShellWorkspaceLayout *self, ShellWindowPreview *window);

static void
on_window_size_changed (ShellWorkspaceLayout *self)
{
  self->needs_layout = TRUE;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
on_layout_window_destroy (ShellWindowPreview *window, ShellWorkspaceLayout *self)
{
  layout_remove_window (self, window);
}

static int
compare_stable_sequence (gconstpointer a, gconstpointer b)
{
  MetaWindow *wa = shell_window_preview_get_meta_window (*(ShellWindowPreview **) a);
  MetaWindow *wb = shell_window_preview_get_meta_window (*(ShellWindowPreview **) b);

  return (int) meta_window_get_stable_sequence (wa) - (int) meta_window_get_stable_sequence (wb);
}

/* Shown at once unless the layout is frozen */
static void
layout_add_window (ShellWorkspaceLayout *self, ShellWindowPreview *window, MetaWindow *meta_window)
{
  WindowInfo *info;

  if (g_hash_table_contains (self->windows, window))
    return;

  info = g_new0 (WindowInfo, 1);
  info->meta_window = g_object_ref (meta_window);
  info->size_changed_id = g_signal_connect_swapped (meta_window, "size-changed",
                                                    G_CALLBACK (on_window_size_changed), self);
  g_hash_table_insert (self->windows, window, info);
  g_signal_connect_object (window, "destroy", G_CALLBACK (on_layout_window_destroy), self, 0);

  g_ptr_array_add (self->sorted_windows, window);
  g_ptr_array_sort (self->sorted_windows, compare_stable_sequence);

  sync_opacity (self, CLUTTER_ACTOR (window), meta_window);
  sync_overlay (self, window);
  clutter_actor_add_child (self->container, CLUTTER_ACTOR (window));

  self->needs_layout = TRUE;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

/* A frozen layout keeps showing the window until it thaws */
static void
layout_remove_window (ShellWorkspaceLayout *self, ShellWindowPreview *window)
{
  WindowInfo *info = g_hash_table_lookup (self->windows, window);

  if (!info)
    return;

  g_signal_handlers_disconnect_by_func (window, on_layout_window_destroy, self);
  if (info->current_transition)
    clutter_actor_remove_transition (CLUTTER_ACTOR (window), "allocation");

  g_object_ref (window);
  g_hash_table_remove (self->windows, window);
  g_ptr_array_remove (self->sorted_windows, window);

  /* The next allocation may keep the frozen slots: drop this one now */
  for (guint i = 0; self->window_slots && i < self->window_slots->len; i++)
    {
      if (g_array_index (self->window_slots, ShellLayoutSlot, i).data == window)
        {
          g_array_remove_index (self->window_slots, i);
          break;
        }
    }

  /* DND may have reparented it */
  if (clutter_actor_get_parent (CLUTTER_ACTOR (window)) == self->container)
    clutter_actor_remove_child (self->container, CLUTTER_ACTOR (window));
  g_object_unref (window);

  self->needs_layout = TRUE;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

/* Kept while the overview is hidden: windows' size changes are taken
 * up at the next show, in one new layout */
static void
layout_set_tracking (ShellWorkspaceLayout *self, gboolean tracking)
{
  GHashTableIter iter;
  gpointer key, value;

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      WindowInfo *info = value;

      if (tracking)
        {
          sync_opacity (self, key, info->meta_window);
          g_signal_handler_unblock (info->meta_window, info->size_changed_id);
        }
      else
        g_signal_handler_block (info->meta_window, info->size_changed_id);
    }

  if (!tracking)
    return;

  self->jump = TRUE;
  self->needs_layout = TRUE;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static int
stack_index (GHashTable *indices, ShellWindowPreview *window)
{
  MetaWindow *meta_window = shell_window_preview_get_meta_window (window);

  return GPOINTER_TO_INT (g_hash_table_lookup (indices,
                                               GUINT_TO_POINTER (meta_window_get_stable_sequence (meta_window))));
}

static void
layout_sync_stacking (ShellWorkspaceLayout *self, GHashTable *indices)
{
  g_autoptr (GPtrArray) windows = g_ptr_array_new ();
  ShellWindowPreview *last = NULL;
  GHashTableIter iter;
  gpointer window;

  g_hash_table_iter_init (&iter, self->windows);
  while (g_hash_table_iter_next (&iter, &window, NULL))
    g_ptr_array_add (windows, window);

  /* Insertion sort by stacking index: few windows */
  for (guint i = 1; i < windows->len; i++)
    {
      gpointer w = windows->pdata[i];
      int idx = stack_index (indices, w);
      guint j = i;

      while (j > 0 && stack_index (indices, windows->pdata[j - 1]) > idx)
        {
          windows->pdata[j] = windows->pdata[j - 1];
          j--;
        }
      windows->pdata[j] = w;
    }

  for (guint i = 0; i < windows->len; i++)
    {
      shell_window_preview_set_stack_above (windows->pdata[i], last);
      last = windows->pdata[i];
    }

  self->needs_layout = TRUE;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

/* Empty while the windows float where they are on screen */
static GList *
layout_get_focus_chain (ShellWorkspaceLayout *self)
{
  GList *chain = NULL;

  if (st_adjustment_get_value (self->state_adjustment) == 0 || !self->window_slots)
    return NULL;

  for (guint i = 0; i < self->window_slots->len; i++)
    chain = g_list_prepend (chain, g_array_index (self->window_slots, ShellLayoutSlot, i).data);
  return g_list_reverse (chain);
}

/* ShellWorkspace */

typedef struct
{
  GWeakRef workspace;
  MetaWindow *window;
} AddLater;

struct _ShellWorkspace
{
  StWidget parent_instance;

  MetaWorkspace *meta_workspace;
  int monitor_index;
  ShellOverviewAdjustment *overview_adjustment;

  ShellWorkspaceLayout *layout;
  ShellWorkspaceBackground *background;
  ClutterActor *container;

  GHashTable *skip_taskbar_signals;  /* MetaWindow → handler id */
  GPtrArray *windows;                /* ShellWindowPreview */
  guint layout_frozen_id;
  float frozen_pointer_x, frozen_pointer_y;
  gulong overview_hidden_id;
  gboolean untracked;                /* hidden: previews kept, no window signals */
};

static void shell_workspace_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellWorkspace, shell_workspace, ST_TYPE_WIDGET,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                      shell_workspace_drop_target_init))

static void do_add_window (ShellWorkspace *self, MetaWindow *window, gboolean animate);

static gboolean
should_leave_overview (ShellWorkspace *self)
{
  if (!self->meta_workspace || shell_util_workspace_is_active (self->meta_workspace))
    return TRUE;

  return st_adjustment_get_value (ST_ADJUSTMENT (self->overview_adjustment)) >
         SHELL_CONTROLS_STATE_WINDOW_PICKER;
}

static int
lookup_index (ShellWorkspace *self, MetaWindow *window)
{
  for (guint i = 0; i < self->windows->len; i++)
    {
      if (shell_window_preview_get_meta_window (g_ptr_array_index (self->windows, i)) == window)
        return i;
    }
  return -1;
}

static gboolean
is_my_window (ShellWorkspace *self, MetaWindow *window)
{
  gboolean on_workspace = !self->meta_workspace ||
                          meta_window_located_on_workspace (window, self->meta_workspace);

  return on_workspace && meta_window_get_monitor (window) == self->monitor_index;
}

/* Returns a reference: the clone may have no parent left */
static ShellWindowPreview *
remove_window_clone (ShellWorkspace *self, MetaWindow *window)
{
  int index = lookup_index (self, window);
  ShellWindowPreview *clone;

  if (index < 0)
    return NULL;

  clone = g_object_ref (g_ptr_array_index (self->windows, index));
  layout_remove_window (self->layout, clone);
  g_ptr_array_remove_index (self->windows, index);
  return clone;
}

static gboolean
layout_frozen_timeout (gpointer data)
{
  ShellWorkspace *self = data;
  ShellGlobal *global = shell_global_get ();
  int x, y;
  gboolean moved;
  ClutterActor *under;
  gboolean over_window = FALSE;

  shell_global_get_pointer (global, &x, &y, NULL);
  moved = x != self->frozen_pointer_x || y != self->frozen_pointer_y;
  under = clutter_stage_get_actor_at_pos (shell_global_get_stage (global), CLUTTER_PICK_REACTIVE, x, y);

  for (guint i = 0; under && i < self->windows->len; i++)
    {
      if (clutter_actor_contains (g_ptr_array_index (self->windows, i), under))
        over_window = TRUE;
    }

  if ((moved && under && clutter_actor_contains (CLUTTER_ACTOR (self), under)) || over_window)
    {
      self->frozen_pointer_x = x;
      self->frozen_pointer_y = y;
      return G_SOURCE_CONTINUE;
    }

  set_layout_frozen (self->layout, FALSE);
  self->layout_frozen_id = 0;
  return G_SOURCE_REMOVE;
}

static void
do_remove_window (ShellWorkspace *self, MetaWindow *window)
{
  ShellWindowPreview *clone = remove_window_clone (self, window);
  int x, y;

  if (!clone)
    return;

  clutter_actor_destroy (CLUTTER_ACTOR (clone));
  g_object_unref (clone);

  /* Closed while the overview is hidden: the next show lays out anew */
  if (self->untracked)
    return;

  /* Do not shuffle windows under the user: reposition once the pointer
   * rested 750 ms or left the workspace */
  set_layout_frozen (self->layout, TRUE);

  g_clear_handle_id (&self->layout_frozen_id, g_source_remove);

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  self->frozen_pointer_x = x;
  self->frozen_pointer_y = y;

  self->layout_frozen_id = g_timeout_add (WINDOW_REPOSITIONING_DELAY, layout_frozen_timeout, self);
  g_source_set_name_by_id (self->layout_frozen_id, "[nitronic-shell] workspace layout frozen");
}

static void
on_clone_selected (ShellWindowPreview *clone, guint time, ShellWorkspace *self)
{
  int ws_index = self->meta_workspace ? meta_workspace_index (self->meta_workspace) : -1;

  if (should_leave_overview (self))
    shell_overview_activate_window (shell_overview_get_default (),
                                    shell_window_preview_get_meta_window (clone), time, ws_index);
  else if (self->meta_workspace)
    meta_workspace_activate (self->meta_workspace, time);
}

static void
on_clone_drag_begin (ShellWindowPreview *clone)
{
  shell_overview_begin_window_drag (shell_overview_get_default (),
                                    shell_window_preview_get_meta_window (clone));
}

static void
on_clone_drag_cancelled (ShellWindowPreview *clone)
{
  shell_overview_cancelled_window_drag (shell_overview_get_default (),
                                        shell_window_preview_get_meta_window (clone));
}

static void
on_clone_drag_end (ShellWindowPreview *clone)
{
  shell_overview_end_window_drag (shell_overview_get_default (),
                                  shell_window_preview_get_meta_window (clone));
}

static void
on_clone_show_chrome (ShellWindowPreview *clone, ShellWorkspace *self)
{
  ClutterActor *focus = clutter_stage_get_key_focus (shell_global_get_stage (shell_global_get ()));

  if (!focus || clutter_actor_contains (CLUTTER_ACTOR (self), focus))
    clutter_actor_grab_key_focus (CLUTTER_ACTOR (clone));

  for (guint i = 0; i < self->windows->len; i++)
    {
      ShellWindowPreview *other = g_ptr_array_index (self->windows, i);

      if (other != clone)
        shell_window_preview_hide_overlay (other, TRUE);
    }
}

static void
on_clone_destroy (ShellWindowPreview *clone, ShellWorkspace *self)
{
  do_remove_window (self, shell_window_preview_get_meta_window (clone));
}

static ShellWindowPreview *
add_window_clone (ShellWorkspace *self, MetaWindow *window)
{
  ShellWindowPreview *clone = shell_window_preview_new (window, SHELL_DROP_TARGET (self),
                                                        self->overview_adjustment);

  g_signal_connect_object (clone, "selected", G_CALLBACK (on_clone_selected), self, 0);
  g_signal_connect (clone, "drag-begin", G_CALLBACK (on_clone_drag_begin), NULL);
  g_signal_connect (clone, "drag-cancelled", G_CALLBACK (on_clone_drag_cancelled), NULL);
  g_signal_connect (clone, "drag-end", G_CALLBACK (on_clone_drag_end), NULL);
  g_signal_connect_object (clone, "show-chrome", G_CALLBACK (on_clone_show_chrome), self, 0);
  g_signal_connect_object (clone, "destroy", G_CALLBACK (on_clone_destroy), self, 0);

  layout_add_window (self->layout, clone, window);

  shell_window_preview_set_stack_above (clone,
                                        self->windows->len ? g_ptr_array_index (self->windows,
                                                                                self->windows->len - 1)
                                                           : NULL);
  g_ptr_array_add (self->windows, clone);

  return clone;
}

static void
on_skip_taskbar_changed (MetaWindow *window, GParamSpec *pspec, ShellWorkspace *self)
{
  if (meta_window_is_skip_taskbar (window))
    do_remove_window (self, window);
  else
    do_add_window (self, window, TRUE);
}

static void
reset_pivot (ClutterActor *actor, gboolean finished, gpointer data)
{
  clutter_actor_set_pivot_point (actor, 0, 0);
}

static void
add_later_free (AddLater *later)
{
  g_weak_ref_clear (&later->workspace);
  g_object_unref (later->window);
  g_free (later);
}

static gboolean
add_later (gpointer data)
{
  AddLater *later = data;
  g_autoptr (ShellWorkspace) self = g_weak_ref_get (&later->workspace);

  if (self && !self->untracked &&
      meta_window_get_compositor_private (later->window) &&
      meta_window_get_workspace (later->window) == self->meta_workspace)
    do_add_window (self, later->window, TRUE);
  return G_SOURCE_REMOVE;
}

/* @animate: the window appeared while the overview shows; the previews
 * built as it opens just are there */
static void
do_add_window (ShellWorkspace *self, MetaWindow *window, gboolean animate)
{
  ShellWindowPreview *clone;

  if (!meta_window_get_compositor_private (window))
    {
      /* New windows join a workspace before the compositor knows them */
      AddLater *later = g_new0 (AddLater, 1);
      guint id;

      g_weak_ref_init (&later->workspace, self);
      later->window = g_object_ref (window);
      id = g_idle_add_full (G_PRIORITY_DEFAULT, add_later,
                            later, (GDestroyNotify) add_later_free);
      g_source_set_name_by_id (id, "[nitronic-shell] workspace add window");
      return;
    }

  if (!is_my_window (self, window))
    return;

  if (!g_hash_table_contains (self->skip_taskbar_signals, window))
    g_hash_table_insert (self->skip_taskbar_signals, g_object_ref (window),
                         GSIZE_TO_POINTER (g_signal_connect (window, "notify::skip-taskbar",
                                                             G_CALLBACK (on_skip_taskbar_changed), self)));

  /* Already here: kept from the last open, or it was on all workspaces
   * and moved to this one */
  if (lookup_index (self, window) >= 0)
    return;

  if (meta_window_is_skip_taskbar (window))
    {
      MetaWindow *parent;
      int index;

      if (!meta_window_get_transient_for (window))
        return;

      /* The top-most ancestor handles all transients; one not created
       * yet takes care of the dialog when added */
      parent = meta_window_find_root_ancestor (window);
      index = lookup_index (self, parent);
      if (index >= 0)
        shell_window_preview_add_dialog (g_ptr_array_index (self->windows, index), window);
      return;
    }

  clone = add_window_clone (self, window);
  if (!animate)
    return;

  clutter_actor_set_pivot_point (CLUTTER_ACTOR (clone), 0.5f, 0.5f);
  clutter_actor_set_scale (CLUTTER_ACTOR (clone), 0, 0);
  shell_ease_float (CLUTTER_ACTOR (clone), "scale-x", 1, WINDOW_ADD_ANIMATION_TIME,
                    CLUTTER_EASE_OUT_QUAD, reset_pivot, NULL);
  shell_ease_float (CLUTTER_ACTOR (clone), "scale-y", 1, WINDOW_ADD_ANIMATION_TIME,
                    CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  /* After a window closed, show the new one immediately */
  if (self->layout_frozen_id)
    {
      set_layout_frozen (self->layout, FALSE);
      g_clear_handle_id (&self->layout_frozen_id, g_source_remove);
    }
}

static void
on_window_added (MetaWorkspace *workspace, MetaWindow *window, ShellWorkspace *self)
{
  if (!shell_overview_get_closing (shell_overview_get_default ()))
    do_add_window (self, window, TRUE);
}

static void
on_window_removed (MetaWorkspace *workspace, MetaWindow *window, ShellWorkspace *self)
{
  do_remove_window (self, window);
}

static void
on_window_entered_monitor (MetaDisplay *display, int monitor, MetaWindow *window, ShellWorkspace *self)
{
  if (monitor == self->monitor_index && !shell_overview_get_closing (shell_overview_get_default ()))
    do_add_window (self, window, TRUE);
}

static void
on_window_left_monitor (MetaDisplay *display, int monitor, MetaWindow *window, ShellWorkspace *self)
{
  if (monitor == self->monitor_index)
    do_remove_window (self, window);
}

static void
clear_skip_taskbar_signals (ShellWorkspace *self)
{
  GHashTableIter iter;
  gpointer window, id;

  g_hash_table_iter_init (&iter, self->skip_taskbar_signals);
  while (g_hash_table_iter_next (&iter, &window, &id))
    {
      g_signal_handler_disconnect (window, GPOINTER_TO_SIZE (id));
      g_hash_table_iter_remove (&iter);
    }
}

static void
on_overview_hidden (ShellWorkspace *self)
{
  set_layout_frozen (self->layout, FALSE);
}

static void
on_click (ShellWorkspace *self)
{
  /* Switch to an inactive workspace, leave the overview from the active */
  gboolean leave = should_leave_overview (self);

  if (self->meta_workspace)
    meta_workspace_activate (self->meta_workspace,
                             shell_global_get_current_time (shell_global_get ()));
  if (leave)
    shell_overview_hide (shell_overview_get_default ());
}

static void
shell_workspace_style_changed (StWidget *widget)
{
  ShellWorkspace *self = SHELL_WORKSPACE (widget);
  StThemeNode *node = st_widget_get_theme_node (widget);

  ST_WIDGET_CLASS (shell_workspace_parent_class)->style_changed (widget);
  set_spacing (self->layout, st_theme_node_get_length (node, "spacing"));
}

static GList *
shell_workspace_get_focus_chain (StWidget *widget)
{
  return layout_get_focus_chain (SHELL_WORKSPACE (widget)->layout);
}

/* The previews of the windows the overview shows */
static void
add_windows (ShellWorkspace *self)
{
  GList *actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    do_add_window (self, meta_window_actor_get_meta_window (l->data), FALSE);
  g_list_free (actors);
}

static void
block_window_signals (ShellWorkspace *self,
                      gboolean        block)
{
  gpointer instances[] = {
    shell_global_get_display (shell_global_get ()),
    self->meta_workspace,
  };

  for (guint i = 0; i < G_N_ELEMENTS (instances); i++)
    {
      if (!instances[i])
        continue;
      if (block)
        g_signal_handlers_block_matched (instances[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
      else
        g_signal_handlers_unblock_matched (instances[i], G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self);
    }
}

/**
 * shell_workspace_set_tracking:
 * @self: a #ShellWorkspace
 * @tracking: whether the overview shows the workspace
 *
 * A workspace kept while the overview is hidden keeps its window
 * previews but stops following windows, so nothing runs for it until it
 * shows again; then it drops the previews of windows that left, adds
 * those of windows that came, and lays them out anew in the windows'
 * current sizes and stacking.
 */
void
shell_workspace_set_tracking (ShellWorkspace *self,
                              gboolean        tracking)
{
  if (self->untracked == !tracking)
    return;

  self->untracked = !tracking;
  block_window_signals (self, !tracking);

  if (tracking)
    {
      g_autoptr (GHashTable) indices = g_hash_table_new (NULL, NULL);
      GList *stack = shell_global_get_window_actors (shell_global_get ());
      int i = 0;

      /* Drop the previews of windows that left meanwhile, add those of
       * windows that came */
      for (guint w = self->windows->len; w-- > 0;)
        {
          ShellWindowPreview *clone = g_ptr_array_index (self->windows, w);
          MetaWindow *window = shell_window_preview_get_meta_window (clone);

          if (is_my_window (self, window) && !meta_window_is_skip_taskbar (window))
            continue;
          clone = remove_window_clone (self, window);
          clutter_actor_destroy (CLUTTER_ACTOR (clone));
          g_object_unref (clone);
        }

      for (guint w = 0; w < self->windows->len; w++)
        shell_window_preview_set_tracking (g_ptr_array_index (self->windows, w), TRUE);
      layout_set_tracking (self->layout, TRUE);
      add_windows (self);

      for (GList *l = stack; l; l = l->next, i++)
        g_hash_table_insert (indices,
                             GUINT_TO_POINTER (meta_window_get_stable_sequence (meta_window_actor_get_meta_window (l->data))),
                             GINT_TO_POINTER (i));
      g_list_free (stack);
      layout_sync_stacking (self->layout, indices);
      return;
    }

  clear_skip_taskbar_signals (self);
  g_clear_handle_id (&self->layout_frozen_id, g_source_remove);
  g_clear_signal_handler (&self->overview_hidden_id, shell_overview_get_default ());
  set_layout_frozen (self->layout, FALSE);

  /* The previews are kept, still: their windows' changes are taken up
   * at the next show */
  layout_set_tracking (self->layout, FALSE);
  for (guint w = 0; w < self->windows->len; w++)
    shell_window_preview_set_tracking (g_ptr_array_index (self->windows, w), FALSE);
}

/* A reference held elsewhere may keep us alive past destruction: stop
 * following windows */
static void
workspace_cleanup (ShellWorkspace *self)
{
  clear_skip_taskbar_signals (self);
  g_clear_handle_id (&self->layout_frozen_id, g_source_remove);
  g_clear_signal_handler (&self->overview_hidden_id, shell_overview_get_default ());

  if (self->meta_workspace)
    {
      g_signal_handlers_disconnect_by_data (self->meta_workspace, self);
      if (self->layout)
        g_signal_handlers_disconnect_by_data (self->meta_workspace, self->layout);
    }
  g_signal_handlers_disconnect_by_data (shell_global_get_display (shell_global_get ()), self);

  /* Clones destroyed later must not reach us */
  for (guint i = 0; i < self->windows->len; i++)
    g_signal_handlers_disconnect_by_data (g_ptr_array_index (self->windows, i), self);
  g_ptr_array_set_size (self->windows, 0);
}

static void
shell_workspace_destroy (ClutterActor *actor)
{
  workspace_cleanup (SHELL_WORKSPACE (actor));

  CLUTTER_ACTOR_CLASS (shell_workspace_parent_class)->destroy (actor);
}

static void
shell_workspace_dispose (GObject *object)
{
  ShellWorkspace *self = SHELL_WORKSPACE (object);

  workspace_cleanup (self);

  G_OBJECT_CLASS (shell_workspace_parent_class)->dispose (object);
}

static void
shell_workspace_finalize (GObject *object)
{
  ShellWorkspace *self = SHELL_WORKSPACE (object);

  g_hash_table_unref (self->skip_taskbar_signals);
  g_ptr_array_unref (self->windows);
  g_clear_object (&self->meta_workspace);
  g_clear_object (&self->overview_adjustment);

  G_OBJECT_CLASS (shell_workspace_parent_class)->finalize (object);
}

static void
shell_workspace_class_init (ShellWorkspaceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->dispose = shell_workspace_dispose;
  object_class->finalize = shell_workspace_finalize;
  actor_class->destroy = shell_workspace_destroy;
  widget_class->style_changed = shell_workspace_style_changed;
  widget_class->get_focus_chain = shell_workspace_get_focus_chain;
}

static void
shell_workspace_init (ShellWorkspace *self)
{
  self->skip_taskbar_signals = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  self->windows = g_ptr_array_new ();
}

/**
 * shell_workspace_new:
 * @meta_workspace: (nullable): the workspace, %NULL for windows on all
 *   workspaces of a monitor without workspaces
 * @monitor_index: the monitor
 * @overview_adjustment: the overview state
 *
 * Returns: (transfer floating): a new #ShellWorkspace
 */
ShellWorkspace *
shell_workspace_new (MetaWorkspace           *meta_workspace,
                     int                      monitor_index,
                     ShellOverviewAdjustment *overview_adjustment)
{
  ShellWorkspace *self = g_object_new (SHELL_TYPE_WORKSPACE,
                                       "style-class", "window-picker",
                                       "layout-manager", clutter_bin_layout_new (),
                                       NULL);
  ShellGlobal *global = shell_global_get ();
  ClutterAction *click;

  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self), 0.5f, 0.5f);

  self->meta_workspace = meta_workspace ? g_object_ref (meta_workspace) : NULL;
  self->monitor_index = monitor_index;
  self->overview_adjustment = g_object_ref (overview_adjustment);

  self->layout = shell_workspace_layout_new (meta_workspace, monitor_index, overview_adjustment);

  self->background = shell_workspace_background_new (monitor_index, self->layout->state_adjustment);
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->background));

  self->container = clutter_actor_new ();
  clutter_actor_set_reactive (self->container, TRUE);
  clutter_actor_set_x_expand (self->container, TRUE);
  clutter_actor_set_y_expand (self->container, TRUE);
  clutter_actor_set_layout_manager (self->container, CLUTTER_LAYOUT_MANAGER (self->layout));
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->container);

  if (monitor_index != shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()))
    st_widget_add_style_class_name (ST_WIDGET (self), "external-monitor");

  click = clutter_click_gesture_new ();
  g_object_set (click, "required-button", CLUTTER_BUTTON_PRIMARY, NULL);
  g_signal_connect_object (click, "recognize", G_CALLBACK (on_click), self, G_CONNECT_SWAPPED);
  g_object_bind_property (self, "mapped", click, "enabled", G_BINDING_SYNC_CREATE);
  clutter_actor_add_action (self->container, click);

  shell_dnd_set_delegate (CLUTTER_ACTOR (self), G_OBJECT (self));

  /* Track window changes after the window tracker processed them */
  if (meta_workspace)
    {
      g_signal_connect_object (meta_workspace, "window-added",
                               G_CALLBACK (on_window_added), self, G_CONNECT_AFTER);
      g_signal_connect_object (meta_workspace, "window-removed",
                               G_CALLBACK (on_window_removed), self, G_CONNECT_AFTER);
      g_signal_connect_object (meta_workspace, "notify::active",
                               G_CALLBACK (sync_overlays), self->layout, G_CONNECT_SWAPPED);
    }
  g_signal_connect_object (shell_global_get_display (global), "window-entered-monitor",
                           G_CALLBACK (on_window_entered_monitor), self, G_CONNECT_AFTER);
  g_signal_connect_object (shell_global_get_display (global), "window-left-monitor",
                           G_CALLBACK (on_window_left_monitor), self, G_CONNECT_AFTER);

  add_windows (self);

  return self;
}

MetaWorkspace *
shell_workspace_get_meta_workspace (ShellWorkspace *self)
{
  return self->meta_workspace;
}

/**
 * shell_workspace_get_state_adjustment:
 * @self: a #ShellWorkspace
 *
 * Returns: (transfer none): 0 for windows where they are, 1 for the grid
 */
StAdjustment *
shell_workspace_get_state_adjustment (ShellWorkspace *self)
{
  return self->layout->state_adjustment;
}

/**
 * shell_workspace_sync_stacking:
 * @self: a #ShellWorkspace
 * @stack_indices: (element-type guint int): stacking index by stable sequence
 */
void
shell_workspace_sync_stacking (ShellWorkspace *self,
                               GHashTable     *stack_indices)
{
  layout_sync_stacking (self->layout, stack_indices);
}

void
shell_workspace_prepare_to_leave_overview (ShellWorkspace *self)
{
  clear_skip_taskbar_signals (self);

  for (guint i = 0; i < self->windows->len; i++)
    clutter_actor_remove_all_transitions (g_ptr_array_index (self->windows, i));

  g_clear_handle_id (&self->layout_frozen_id, g_source_remove);

  set_layout_frozen (self->layout, TRUE);
  if (!self->overview_hidden_id)
    self->overview_hidden_id = g_signal_connect_swapped (shell_overview_get_default (), "hidden",
                                                         G_CALLBACK (on_overview_hidden), self);
}

/* Drops: windows from elsewhere move here, apps open a new window here */

static ShellDragMotionResult
workspace_handle_drag_over (ShellDropTarget *target,
                            GObject         *source,
                            ClutterActor    *drag_actor,
                            float            x,
                            float            y,
                            guint32          time)
{
  ShellWorkspace *self = SHELL_WORKSPACE (target);
  MetaWindow *window = shell_dnd_source_get_meta_window (source);
  ShellApp *app = shell_dnd_source_get_app (source);

  if (window && !is_my_window (self, window))
    return SHELL_DRAG_MOTION_RESULT_MOVE_DROP;
  if (app && shell_app_can_open_new_window (app))
    return SHELL_DRAG_MOTION_RESULT_COPY_DROP;

  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static gboolean
workspace_accept_drop (ShellDropTarget *target,
                       GObject         *source,
                       ClutterActor    *drag_actor,
                       float            x,
                       float            y,
                       guint32          time)
{
  ShellWorkspace *self = SHELL_WORKSPACE (target);
  MetaWorkspaceManager *wsm = shell_global_get_workspace_manager (shell_global_get ());
  int workspace_index = self->meta_workspace
    ? meta_workspace_index (self->meta_workspace)
    : meta_workspace_manager_get_active_workspace_index (wsm);
  MetaWindow *window = shell_dnd_source_get_meta_window (source);
  ShellApp *app = shell_dnd_source_get_app (source);

  if (window)
    {
      if (is_my_window (self, window))
        return FALSE;

      shell_move_window_to_monitor_and_workspace (window, self->monitor_index, workspace_index, FALSE);
      return TRUE;
    }
  else if (app && shell_app_can_open_new_window (app))
    {
      shell_drag_source_animate_launch_at_pos (SHELL_DRAG_SOURCE (source),
                                               clutter_actor_get_x (drag_actor),
                                               clutter_actor_get_y (drag_actor));
      shell_app_open_new_window (app, workspace_index);
      return TRUE;
    }

  return FALSE;
}

static void
shell_workspace_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = workspace_handle_drag_over;
  iface->accept_drop = workspace_accept_drop;
}
