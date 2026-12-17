/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The keyboard switchers: Alt+Tab (apps, with a window list per app),
 * the window switcher, the window and app-window cyclers, the display
 * switcher and Ctrl+Alt+Tab (top bar, dash, windows ...).
 * Replaces js/ui/switcherPopup.js, js/ui/altTab.js, js/ui/ctrlAltTab.js and
 * js/ui/switchMonitor.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-switcher-popup.h"

#include "shell-app-system.h"
#include "shell-blur-manager.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-osd-window-manager.h"
#include "shell-session-mode.h"
#include "shell-window-tracker.h"
#include "shell-util.h"

#define POPUP_DELAY_TIMEOUT 150
#define POPUP_SCROLL_TIME 100
#define POPUP_FADE_OUT_TIME 100
#define DISABLE_HOVER_TIMEOUT 500
#define NO_MODS_TIMEOUT 1500

#define APP_ICON_HOVER_TIMEOUT 200
#define THUMBNAIL_DEFAULT_SIZE 256
#define THUMBNAIL_POPUP_TIME 500
#define THUMBNAIL_FADE_TIME 100
#define WINDOW_PREVIEW_SIZE 128
#define APP_ICON_SIZE 96
#define APP_ICON_SIZE_SMALL 48

static const int base_icon_sizes[] = { 96, 64, 48, 32, 22 };

enum
{
  APP_ICON_MODE_THUMBNAIL_ONLY = 1,
  APP_ICON_MODE_APP_ICON_ONLY = 2,
  APP_ICON_MODE_BOTH = 3,
};

static int
mod (int a, int b)
{
  return b > 0 ? ((a % b) + b) % b : 0;
}

static guint
primary_modifier (guint mask)
{
  guint primary = 1;

  if (mask == 0)
    return 0;

  while (mask > 1)
    {
      mask >>= 1;
      primary <<= 1;
    }
  return primary;
}

static gboolean
get_primary_monitor (MtkRectangle *rect)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  int primary = meta_display_get_primary_monitor (display);

  if (primary < 0)
    {
      *rect = (MtkRectangle) { 0, 0, 0, 0 };
      return FALSE;
    }
  meta_display_get_monitor_geometry (display, primary, rect);
  return TRUE;
}

static void
activate_window (MetaWindow *window, guint32 time)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *workspace = meta_window_get_workspace (window);

  if (!time)
    time = shell_global_get_current_time (shell_global_get ());

  if (workspace && workspace != meta_workspace_manager_get_active_workspace (manager))
    meta_workspace_activate_with_focus (workspace, window, time);
  else
    meta_window_activate (window, time);

  /* Hides the overview and closes the menus */
  shell_global_launching_from_menu (shell_global_get ());
}

/* The windows of a workspace (or all) in MRU order, attached dialogs as
 * their parent, without skip-taskbar windows */
static GPtrArray *
get_windows (MetaWorkspace *workspace)
{
  GPtrArray *result = g_ptr_array_new_with_free_func (g_object_unref);
  GList *windows = meta_display_get_tab_list (shell_global_get_display (shell_global_get ()),
                                              META_TAB_LIST_NORMAL_ALL, workspace);

  for (GList *l = windows; l; l = l->next)
    {
      MetaWindow *window = l->data;

      if (meta_window_is_attached_dialog (window) && meta_window_get_transient_for (window))
        window = meta_window_get_transient_for (window);

      if (meta_window_is_skip_taskbar (window) || g_ptr_array_find (result, window, NULL))
        continue;
      g_ptr_array_add (result, g_object_ref (window));
    }
  g_list_free (windows);
  return result;
}

static MetaWorkspace *
current_workspace_if (const char *schema)
{
  g_autoptr (GSettings) settings = g_settings_new (schema);

  if (!g_settings_get_boolean (settings, "current-workspace-only"))
    return NULL;
  return meta_workspace_manager_get_active_workspace (
    shell_global_get_workspace_manager (shell_global_get ()));
}

static ClutterActor *
create_window_clone (ClutterActor *window_actor, float size)
{
  float width, height, scale;

  clutter_actor_get_size (window_actor, &width, &height);
  scale = MIN (1.0, MIN (size / width, size / height));
  return g_object_new (CLUTTER_TYPE_CLONE,
                       "source", window_actor,
                       "width", width * scale,
                       "height", height * scale,
                       "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       NULL);
}

/* The arrows' short side in logical px (GNOME drew them 4 × 8) */
#define SWITCHER_ARROW_DEPTH 4

static void
draw_arrow (StDrawingArea *area, StSide side)
{
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (area));
  CoglColor border, body;
  guint width, height;
  cairo_t *cr;

  st_theme_node_get_border_color (node, side, &border);
  st_theme_node_get_foreground_color (node, &body);
  st_drawing_area_get_surface_size (area, &width, &height);
  cr = st_drawing_area_get_context (area);

  cairo_set_line_width (cr, 1.0);
  shell_util_cairo_set_source_color (cr, &border);

  switch (side)
    {
    case ST_SIDE_TOP:
      cairo_move_to (cr, 0, height);
      cairo_line_to (cr, (int) (width * 0.5), 0);
      cairo_line_to (cr, width, height);
      break;
    case ST_SIDE_BOTTOM:
      cairo_move_to (cr, width, 0);
      cairo_line_to (cr, (int) (width * 0.5), height);
      cairo_line_to (cr, 0, 0);
      break;
    case ST_SIDE_LEFT:
      cairo_move_to (cr, width, height);
      cairo_line_to (cr, 0, (int) (height * 0.5));
      cairo_line_to (cr, width, 0);
      break;
    case ST_SIDE_RIGHT:
      cairo_move_to (cr, 0, 0);
      cairo_line_to (cr, width, (int) (height * 0.5));
      cairo_line_to (cr, 0, height);
      break;
    }

  cairo_stroke_preserve (cr);
  shell_util_cairo_set_source_color (cr, &body);
  cairo_fill (cr);
}

static void
on_arrow_repaint (StDrawingArea *area, gpointer side)
{
  draw_arrow (area, GPOINTER_TO_INT (side));
}

static ClutterActor *
make_arrow (StSide side, gboolean highlighted)
{
  ClutterActor *arrow = g_object_new (ST_TYPE_DRAWING_AREA, "style-class", "switcher-arrow", NULL);

  if (highlighted)
    st_widget_add_style_pseudo_class (ST_WIDGET (arrow), "highlighted");
  g_signal_connect (arrow, "repaint", G_CALLBACK (on_arrow_repaint), GINT_TO_POINTER (side));
  return arrow;
}

/* SwitcherButton: an item; square ones are as wide as they're high */

#define SHELL_TYPE_SWITCHER_BUTTON (shell_switcher_button_get_type ())
G_DECLARE_FINAL_TYPE (ShellSwitcherButton, shell_switcher_button, SHELL, SWITCHER_BUTTON, StButton)

struct _ShellSwitcherButton
{
  StButton parent_instance;
  gboolean square;
};

G_DEFINE_FINAL_TYPE (ShellSwitcherButton, shell_switcher_button, ST_TYPE_BUTTON)

static void
switcher_button_get_preferred_width (ClutterActor *actor,
                                     float         for_height,
                                     float        *min_p,
                                     float        *nat_p)
{
  if (SHELL_SWITCHER_BUTTON (actor)->square)
    clutter_actor_get_preferred_height (actor, -1, min_p, nat_p);
  else
    CLUTTER_ACTOR_CLASS (shell_switcher_button_parent_class)->get_preferred_width (actor, for_height,
                                                                                   min_p, nat_p);
}

static void
shell_switcher_button_class_init (ShellSwitcherButtonClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->get_preferred_width = switcher_button_get_preferred_width;
}

static void
shell_switcher_button_init (ShellSwitcherButton *self)
{
}

/* SwitcherList: the row of items, scrolling when it doesn't fit */

#define SHELL_TYPE_SWITCHER_LIST (shell_switcher_list_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellSwitcherList, shell_switcher_list, SHELL, SWITCHER_LIST, StWidget)

struct _ShellSwitcherListClass
{
  StWidgetClass parent_class;

  void (* highlight)   (ShellSwitcherList *self,
                        int                index,
                        gboolean           just_outline);
  void (* item_motion) (ShellSwitcherList *self,
                        int                index);
};

typedef struct
{
  ClutterActor *list;
  ClutterActor *scroll_view;
  ClutterActor *left_arrow;
  ClutterActor *right_arrow;
  GPtrArray *items; /* ShellSwitcherButton */
  int highlighted;
  gboolean square_items;
  gboolean scrollable_left;
  gboolean scrollable_right;
} ShellSwitcherListPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellSwitcherList, shell_switcher_list, ST_TYPE_WIDGET)

enum
{
  LIST_ITEM_ACTIVATED,
  LIST_ITEM_ENTERED,
  LIST_ITEM_REMOVED,
  LIST_N_SIGNALS
};

static guint list_signals[LIST_N_SIGNALS];

#define LIST_PRIV(l) ((ShellSwitcherListPrivate *) shell_switcher_list_get_instance_private (SHELL_SWITCHER_LIST (l)))

static int
switcher_list_get_n_items (ShellSwitcherList *self)
{
  return LIST_PRIV (self)->items->len;
}

static ClutterActor *
switcher_list_get_item (ShellSwitcherList *self, int index)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);

  if (index < 0 || index >= (int) priv->items->len)
    return NULL;
  return g_ptr_array_index (priv->items, index);
}

static int
switcher_list_index_of (ShellSwitcherList *self, ClutterActor *item)
{
  guint index;

  return g_ptr_array_find (LIST_PRIV (self)->items, item, &index) ? (int) index : -1;
}

static void
on_item_clicked (ClutterActor *item, int button, ShellSwitcherList *self)
{
  g_signal_emit (self, list_signals[LIST_ITEM_ACTIVATED], 0, switcher_list_index_of (self, item));
}

static void
switcher_list_item_entered (ShellSwitcherList *self, int index)
{
  g_signal_emit (self, list_signals[LIST_ITEM_ENTERED], 0, index);
}

static void
switcher_list_real_item_motion (ShellSwitcherList *self, int index)
{
  /* Avoid reentrancy */
  if (index != LIST_PRIV (self)->highlighted)
    switcher_list_item_entered (self, index);
}

static gboolean
on_item_motion (ClutterMotionController *controller,
                ClutterSprite           *sprite,
                float                    x,
                float                    y,
                ShellSwitcherList       *self)
{
  ClutterActor *item = clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (controller));

  SHELL_SWITCHER_LIST_GET_CLASS (self)->item_motion (self, switcher_list_index_of (self, item));
  return CLUTTER_EVENT_PROPAGATE;
}

static ClutterActor *
switcher_list_add_item (ShellSwitcherList *self, ClutterActor *child, ClutterActor *label)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  ShellSwitcherButton *button = g_object_new (SHELL_TYPE_SWITCHER_BUTTON,
                                              "style-class", "item-box",
                                              "reactive", TRUE,
                                              NULL);
  ClutterAction *motion = clutter_motion_controller_new ();

  button->square = priv->square_items;
  st_bin_set_child (ST_BIN (button), child);
  clutter_actor_add_child (priv->list, CLUTTER_ACTOR (button));

  g_signal_connect (button, "clicked", G_CALLBACK (on_item_clicked), self);
  g_signal_connect (motion, "motion", G_CALLBACK (on_item_motion), self);
  clutter_actor_add_action (CLUTTER_ACTOR (button), motion);

  st_widget_set_label_actor (ST_WIDGET (button), label);
  g_ptr_array_add (priv->items, button);
  return CLUTTER_ACTOR (button);
}

static void
switcher_list_remove_item (ShellSwitcherList *self, int index)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  ClutterActor *item = switcher_list_get_item (self, index);

  if (!item)
    return;

  g_ptr_array_remove_index (priv->items, index);
  if (priv->highlighted == index)
    priv->highlighted = -1;
  else if (priv->highlighted > index)
    priv->highlighted--;
  clutter_actor_destroy (item);
  g_signal_emit (self, list_signals[LIST_ITEM_REMOVED], 0, index);
}

static void
switcher_list_scroll_to (ShellSwitcherList *self, int index, gboolean to_right)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  StAdjustment *adjustment = st_scroll_view_get_hadjustment (ST_SCROLL_VIEW (priv->scroll_view));
  ClutterActor *item = switcher_list_get_item (self, index);
  double value, upper, page_size;
  ClutterActorBox box;

  st_adjustment_get_values (adjustment, &value, NULL, &upper, NULL, NULL, &page_size);
  clutter_actor_get_allocation_box (item, &box);

  if (box.x1 < value)
    value = MAX (0, box.x1);
  else if (box.x2 > value + page_size)
    value = MIN (upper, box.x2 - page_size);

  /* The arrows show where more items are */
  if (to_right)
    {
      priv->scrollable_left = TRUE;
      if (index == (int) priv->items->len - 1)
        priv->scrollable_right = FALSE;
    }
  else
    {
      priv->scrollable_right = TRUE;
      if (index == 0)
        priv->scrollable_left = FALSE;
    }

  shell_ease_adjustment (adjustment, value, POPUP_SCROLL_TIME, CLUTTER_EASE_OUT_QUAD);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
switcher_list_real_highlight (ShellSwitcherList *self, int index, gboolean just_outline)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  ClutterActor *old = switcher_list_get_item (self, priv->highlighted);
  ClutterActor *item = switcher_list_get_item (self, index);
  StAdjustment *adjustment;
  float abs_x, pos_x, pos_y, container_width;
  ClutterActorBox box;
  double value;

  if (old)
    {
      st_widget_remove_style_pseudo_class (ST_WIDGET (old), "selected");
      st_widget_remove_style_pseudo_class (ST_WIDGET (old), "highlighted");
    }

  if (item)
    st_widget_add_style_pseudo_class (ST_WIDGET (item), just_outline ? "highlighted" : "selected");

  priv->highlighted = index;
  if (!item)
    return;

  adjustment = st_scroll_view_get_hadjustment (ST_SCROLL_VIEW (priv->scroll_view));
  value = st_adjustment_get_value (adjustment);
  clutter_actor_get_transformed_position (item, &abs_x, NULL);
  clutter_actor_transform_stage_point (CLUTTER_ACTOR (self), abs_x, 0, &pos_x, &pos_y);
  clutter_actor_get_transformed_size (CLUTTER_ACTOR (self), &container_width, NULL);
  clutter_actor_get_allocation_box (item, &box);

  if (pos_x + clutter_actor_get_width (item) > container_width)
    switcher_list_scroll_to (self, index, TRUE);
  else if (box.x1 - value < 0)
    switcher_list_scroll_to (self, index, FALSE);
}

static void
switcher_list_highlight (ShellSwitcherList *self, int index, gboolean just_outline)
{
  SHELL_SWITCHER_LIST_GET_CLASS (self)->highlight (self, index, just_outline);
}

static void
switcher_list_max_child_width (ShellSwitcherList *self, float for_height, float *min_p, float *nat_p)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  float max_min = 0, max_nat = 0;

  for (guint i = 0; i < priv->items->len; i++)
    {
      ClutterActor *item = g_ptr_array_index (priv->items, i);
      float child_min, child_nat;

      clutter_actor_get_preferred_width (item, for_height, &child_min, &child_nat);
      max_min = MAX (max_min, child_min);
      max_nat = MAX (max_nat, child_nat);

      if (priv->square_items)
        {
          clutter_actor_get_preferred_height (item, -1, &child_min, &child_nat);
          max_min = MAX (max_min, child_min);
          max_nat = MAX (max_nat, child_nat);
        }
    }

  if (min_p)
    *min_p = max_min;
  if (nat_p)
    *nat_p = max_nat;
}

static void
switcher_list_get_preferred_width (ClutterActor *actor,
                                   float         for_height,
                                   float        *min_p,
                                   float        *nat_p)
{
  ShellSwitcherList *self = SHELL_SWITCHER_LIST (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float max_child_min, min_list_width;

  switcher_list_max_child_width (self, for_height, &max_child_min, NULL);
  clutter_actor_get_preferred_width (LIST_PRIV (self)->list, for_height, &min_list_width, NULL);

  /* At least one item, at most the whole list */
  *min_p = max_child_min;
  *nat_p = min_list_width;
  st_theme_node_adjust_preferred_width (node, min_p, nat_p);
}

static void
switcher_list_get_preferred_height (ClutterActor *actor,
                                    float         for_width,
                                    float        *min_p,
                                    float        *nat_p)
{
  ShellSwitcherList *self = SHELL_SWITCHER_LIST (actor);
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float max_min = 0, max_nat = 0;

  for (guint i = 0; i < priv->items->len; i++)
    {
      float child_min, child_nat;

      clutter_actor_get_preferred_height (g_ptr_array_index (priv->items, i), -1,
                                          &child_min, &child_nat);
      max_min = MAX (max_min, child_min);
      max_nat = MAX (max_nat, child_nat);
    }

  if (priv->square_items)
    {
      float child_min;

      switcher_list_max_child_width (self, -1, &child_min, NULL);
      max_min = MAX (max_min, child_min);
      max_nat = max_min;
    }

  *min_p = max_min;
  *nat_p = max_nat;
  st_theme_node_adjust_preferred_height (node, min_p, nat_p);
}

static void
switcher_list_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  ClutterActorBox content_box, child_box;
  float width, height, min_list_width, left_padding, right_padding, arrow_width, arrow_height;
  gboolean scrollable;

  clutter_actor_set_allocation (actor, box);

  st_theme_node_get_content_box (node, box, &content_box);
  width = content_box.x2 - content_box.x1;
  height = content_box.y2 - content_box.y1;
  left_padding = st_theme_node_get_padding (node, ST_SIDE_LEFT);
  right_padding = st_theme_node_get_padding (node, ST_SIDE_RIGHT);

  clutter_actor_get_preferred_width (priv->list, height, &min_list_width, NULL);
  scrollable = min_list_width > width;

  clutter_actor_allocate (priv->scroll_view, &content_box);

  /* A fixed size, not a share of the padding: the theme's padding is free to
   * shrink without the arrows going with it. Each sits centred in its side's
   * padding. */
  arrow_width = SWITCHER_ARROW_DEPTH * shell_global_get_scale_factor (shell_global_get ());
  arrow_height = arrow_width * 2;
  child_box.x1 = (int) ((left_padding - arrow_width) / 2);
  child_box.y1 = (int) ((box->y2 - box->y1 - arrow_height) / 2);
  child_box.x2 = child_box.x1 + arrow_width;
  child_box.y2 = child_box.y1 + arrow_height;
  clutter_actor_allocate (priv->left_arrow, &child_box);
  clutter_actor_set_opacity (priv->left_arrow, priv->scrollable_left && scrollable ? 255 : 0);

  child_box.x1 = (int) ((box->x2 - box->x1) - right_padding + (right_padding - arrow_width) / 2);
  child_box.y1 = (int) ((box->y2 - box->y1 - arrow_height) / 2);
  child_box.x2 = child_box.x1 + arrow_width;
  child_box.y2 = child_box.y1 + arrow_height;
  clutter_actor_allocate (priv->right_arrow, &child_box);
  clutter_actor_set_opacity (priv->right_arrow, priv->scrollable_right && scrollable ? 255 : 0);
}

static void
on_list_style_changed (StWidget *list)
{
  double spacing = 0;

  st_theme_node_lookup_length (st_widget_get_theme_node (list), "spacing", FALSE, &spacing);
  clutter_box_layout_set_spacing (CLUTTER_BOX_LAYOUT (clutter_actor_get_layout_manager (CLUTTER_ACTOR (list))),
                                  (guint) spacing);
}

static void
shell_switcher_list_finalize (GObject *object)
{
  g_ptr_array_unref (LIST_PRIV (object)->items);

  G_OBJECT_CLASS (shell_switcher_list_parent_class)->finalize (object);
}

static void
shell_switcher_list_class_init (ShellSwitcherListClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = shell_switcher_list_finalize;
  actor_class->get_preferred_width = switcher_list_get_preferred_width;
  actor_class->get_preferred_height = switcher_list_get_preferred_height;
  actor_class->allocate = switcher_list_allocate;
  klass->highlight = switcher_list_real_highlight;
  klass->item_motion = switcher_list_real_item_motion;

  list_signals[LIST_ITEM_ACTIVATED] =
    g_signal_new ("item-activated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
  list_signals[LIST_ITEM_ENTERED] =
    g_signal_new ("item-entered", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
  list_signals[LIST_ITEM_REMOVED] =
    g_signal_new ("item-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
}

static void
shell_switcher_list_init (ShellSwitcherList *self)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);

  priv->items = g_ptr_array_new ();
  priv->highlighted = -1;
  priv->scrollable_right = TRUE;

  st_widget_set_style_class_name (ST_WIDGET (self), "switcher-list");
  shell_blur_manager_add (shell_blur_manager_get_default (), CLUTTER_ACTOR (self),
                          SHELL_BLUR_TARGET_SWITCHER);

  priv->list = g_object_new (ST_TYPE_BOX_LAYOUT,
                             "style-class", "switcher-list-item-container",
                             "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                             "x-expand", TRUE,
                             "y-expand", TRUE,
                             NULL);
  g_signal_connect (priv->list, "style-changed", G_CALLBACK (on_list_style_changed), NULL);

  priv->scroll_view = g_object_new (ST_TYPE_SCROLL_VIEW,
                                    "style-class", "hfade",
                                    "enable-mouse-scrolling", FALSE,
                                    "enable-touch-scrolling", FALSE,
                                    "hscrollbar-policy", ST_POLICY_NEVER,
                                    "vscrollbar-policy", ST_POLICY_NEVER,
                                    "child", priv->list,
                                    NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), priv->scroll_view);

  /* Whether there is more to scroll to on either side */
  priv->left_arrow = make_arrow (ST_SIDE_LEFT, TRUE);
  priv->right_arrow = make_arrow (ST_SIDE_RIGHT, TRUE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), priv->left_arrow);
  clutter_actor_add_child (CLUTTER_ACTOR (self), priv->right_arrow);
}

static void
switcher_list_set_square_items (ShellSwitcherList *self, gboolean square)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);

  priv->square_items = square;
  clutter_box_layout_set_homogeneous (CLUTTER_BOX_LAYOUT (clutter_actor_get_layout_manager (priv->list)),
                                      square);
}

/* ShellSwitcherPopup */

typedef struct
{
  ShellSwitcherList *switcher_list;
  int selected_index;
  gboolean have_modal;
  ClutterGrab *grab;
  guint modifier_mask;
  gboolean mouse_active;
  guint motion_timeout_id;
  guint initial_delay_timeout_id;
  guint no_mods_timeout_id;
} ShellSwitcherPopupPrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (ShellSwitcherPopup, shell_switcher_popup, ST_TYPE_WIDGET)

#define POPUP_PRIV(p) ((ShellSwitcherPopupPrivate *) shell_switcher_popup_get_instance_private (SHELL_SWITCHER_POPUP (p)))

static int
popup_n_items (ShellSwitcherPopup *self)
{
  return SHELL_SWITCHER_POPUP_GET_CLASS (self)->get_n_items (self);
}

static void
popup_select (ShellSwitcherPopup *self, int n)
{
  SHELL_SWITCHER_POPUP_GET_CLASS (self)->select (self, n);
}

static int
popup_next (ShellSwitcherPopup *self)
{
  return mod (POPUP_PRIV (self)->selected_index + 1, popup_n_items (self));
}

static int
popup_previous (ShellSwitcherPopup *self)
{
  return mod (POPUP_PRIV (self)->selected_index - 1, popup_n_items (self));
}

static void
popup_finish (ShellSwitcherPopup *self, guint32 timestamp)
{
  SHELL_SWITCHER_POPUP_GET_CLASS (self)->finish (self, timestamp);
}

static void
popup_set_switcher_list (ShellSwitcherPopup *self, ShellSwitcherList *list)
{
  POPUP_PRIV (self)->switcher_list = g_object_ref_sink (list);
}

static void
on_mouse_timed_out (gpointer data)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (data);

  priv->motion_timeout_id = 0;
  priv->mouse_active = TRUE;
}

static void
disable_hover (ShellSwitcherPopup *self)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  priv->mouse_active = FALSE;
  g_clear_handle_id (&priv->motion_timeout_id, g_source_remove);
  priv->motion_timeout_id = g_timeout_add_once (DISABLE_HOVER_TIMEOUT, on_mouse_timed_out, self);
  g_source_set_name_by_id (priv->motion_timeout_id, "[nitronic-shell] switcher hover");
}

static void
on_no_mods_timeout (gpointer data)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (data);

  priv->no_mods_timeout_id = 0;
  popup_finish (data, meta_display_get_current_time_roundtrip (shell_global_get_display (shell_global_get ())));
}

static void
reset_no_mods_timeout (ShellSwitcherPopup *self)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  g_clear_handle_id (&priv->no_mods_timeout_id, g_source_remove);
  priv->no_mods_timeout_id = g_timeout_add_once (NO_MODS_TIMEOUT, on_no_mods_timeout, self);
  g_source_set_name_by_id (priv->no_mods_timeout_id, "[nitronic-shell] switcher no modifiers");
}

static void
pop_modal (ShellSwitcherPopup *self)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  if (!priv->have_modal)
    return;

  shell_global_pop_modal (shell_global_get (), priv->grab);
  priv->grab = NULL;
  priv->have_modal = FALSE;
}

static void
on_fade_out_done (ClutterActor *actor, gboolean finished, gpointer data)
{
  /* The popup is gone either way; an interrupted fade destroys it later */
  shell_ease_destroy_actor (actor, finished, data);
}

void
shell_switcher_popup_fade_and_destroy (ShellSwitcherPopup *self)
{
  pop_modal (self);
  if (clutter_actor_get_opacity (CLUTTER_ACTOR (self)) > 0)
    shell_ease_opacity (CLUTTER_ACTOR (self), 0, POPUP_FADE_OUT_TIME, CLUTTER_EASE_OUT_QUAD,
                        on_fade_out_done, NULL);
  else
    clutter_actor_destroy (CLUTTER_ACTOR (self));
}

static void
reveal (ShellSwitcherPopup *self)
{
  ShellOsdWindowManager *osd = shell_osd_window_manager_get_default ();

  if (osd)
    shell_osd_window_manager_hide_all (osd);
  clutter_actor_set_opacity (CLUTTER_ACTOR (self), 255);
}

static void
show_immediately (ShellSwitcherPopup *self)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  if (!priv->initial_delay_timeout_id)
    return;

  g_clear_handle_id (&priv->initial_delay_timeout_id, g_source_remove);
  reveal (self);
}

static void
on_initial_delay (gpointer data)
{
  POPUP_PRIV (data)->initial_delay_timeout_id = 0;
  reveal (data);
}

static gboolean
on_key_press (ClutterKeyController *controller, ShellSwitcherPopup *self)
{
  ClutterModifierType pressed = 0, latched = 0, locked = 0;
  uint32_t keysym = 0, keycode = 0;
  guint action;

  clutter_key_controller_get_key (controller, &keysym, &keycode, NULL);
  clutter_key_controller_get_state (controller, &pressed, &latched, &locked);
  action = meta_display_get_keybinding_action (shell_global_get_display (shell_global_get ()), keycode,
                                               pressed | latched | locked);

  disable_hover (self);

  if (SHELL_SWITCHER_POPUP_GET_CLASS (self)->key_press_handler (self, keysym, action) != CLUTTER_EVENT_PROPAGATE)
    {
      show_immediately (self);
      return CLUTTER_EVENT_STOP;
    }

  /* Only closes when not part of the popup's own shortcut */
  if (keysym == CLUTTER_KEY_Escape || keysym == CLUTTER_KEY_Tab)
    shell_switcher_popup_fade_and_destroy (self);

  /* Explicitly choosing the current item, for popups without a modifier */
  if (keysym == CLUTTER_KEY_space || keysym == CLUTTER_KEY_Return ||
      keysym == CLUTTER_KEY_KP_Enter || keysym == CLUTTER_KEY_ISO_Enter)
    popup_finish (self, clutter_get_current_event_time ());

  return CLUTTER_EVENT_STOP;
}

static gboolean
on_modifier_change (ClutterKeyController *controller, ShellSwitcherPopup *self)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  if (priv->modifier_mask)
    {
      ClutterModifierType pressed = 0, latched = 0, locked = 0;

      clutter_key_controller_get_state (controller, &pressed, &latched, &locked);
      if (((pressed | latched | locked) & priv->modifier_mask) == 0)
        popup_finish (self, clutter_get_current_event_time ());
    }
  else
    {
      reset_no_mods_timeout (self);
    }
  return CLUTTER_EVENT_STOP;
}

static void
on_scroll (ClutterScrollController *controller,
           ClutterSprite           *sprite,
           ClutterScrollSource      source,
           double                   dx,
           double                   dy,
           ShellSwitcherPopup      *self)
{
  disable_hover (self);
  SHELL_SWITCHER_POPUP_GET_CLASS (self)->scroll_handler (self,
                                                         dy > 0 ? CLUTTER_SCROLL_DOWN : CLUTTER_SCROLL_UP);
}

static gboolean
on_long_press_may_recognize (ClutterPressGesture *gesture, ShellSwitcherPopup *self)
{
  graphene_point_t coords;
  ClutterActor *actor;

  clutter_press_gesture_get_coords_abs (gesture, &coords);
  actor = clutter_stage_get_actor_at_pos (shell_global_get_stage (shell_global_get ()),
                                          CLUTTER_PICK_REACTIVE, coords.x, coords.y);
  return SHELL_SWITCHER_POPUP_GET_CLASS (self)->is_actor_outside (self, actor);
}

static void
on_list_item_activated (ShellSwitcherList *list, int n, ShellSwitcherPopup *self)
{
  SHELL_SWITCHER_POPUP_GET_CLASS (self)->item_activated (self, n);
  popup_finish (self, shell_global_get_current_time (shell_global_get ()));
}

static void
on_list_item_entered (ShellSwitcherList *list, int n, ShellSwitcherPopup *self)
{
  if (!POPUP_PRIV (self)->mouse_active)
    return;
  SHELL_SWITCHER_POPUP_GET_CLASS (self)->item_entered (self, n);
}

static void
on_list_item_removed (ShellSwitcherList *list, int n, ShellSwitcherPopup *self)
{
  SHELL_SWITCHER_POPUP_GET_CLASS (self)->item_removed (self, n);
}

static gboolean
real_show_popup (ShellSwitcherPopup *self,
                 gboolean            backward,
                 const char         *binding,
                 guint               mask)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActorBox box;

  if (popup_n_items (self) == 0)
    return FALSE;

  priv->grab = shell_global_push_modal (shell_global_get (), actor, SHELL_ACTION_MODE_NONE);
  priv->have_modal = TRUE;
  priv->modifier_mask = primary_modifier (mask);

  clutter_actor_add_child (actor, CLUTTER_ACTOR (priv->switcher_list));
  g_signal_connect_object (priv->switcher_list, "item-activated",
                           G_CALLBACK (on_list_item_activated), self, 0);
  g_signal_connect_object (priv->switcher_list, "item-entered",
                           G_CALLBACK (on_list_item_entered), self, 0);
  g_signal_connect_object (priv->switcher_list, "item-removed",
                           G_CALLBACK (on_list_item_removed), self, 0);

  /* Allocated now, so selecting knows whether to scroll */
  clutter_actor_set_opacity (actor, 0);
  clutter_actor_show (actor);
  clutter_actor_get_allocation_box (actor, &box);

  SHELL_SWITCHER_POPUP_GET_CLASS (self)->initial_selection (self, backward, binding);

  /* The modifier may have been released before the grab */
  if (priv->modifier_mask)
    {
      ClutterModifierType mods = 0;

      shell_global_get_pointer (shell_global_get (), NULL, NULL, &mods);
      if (!(mods & priv->modifier_mask))
        {
          popup_finish (self, shell_global_get_current_time (shell_global_get ()));
          return TRUE;
        }
    }
  else
    {
      reset_no_mods_timeout (self);
    }

  /* Shown after a moment, so quick Alt+Tab presses don't flash it */
  priv->initial_delay_timeout_id = g_timeout_add_once (POPUP_DELAY_TIMEOUT, on_initial_delay, self);
  g_source_set_name_by_id (priv->initial_delay_timeout_id, "[nitronic-shell] switcher delay");
  return TRUE;
}

/**
 * shell_switcher_popup_show:
 * @backward: whether the shortcut goes backward
 * @binding: the name of the shortcut
 * @mask: the modifiers of the shortcut; the popup closes when released
 *
 * Returns: %FALSE if there is nothing to switch to; destroy the popup then
 */
gboolean
shell_switcher_popup_show (ShellSwitcherPopup *self,
                           gboolean            backward,
                           const char         *binding,
                           guint               mask)
{
  return SHELL_SWITCHER_POPUP_GET_CLASS (self)->show_popup (self, backward, binding, mask);
}

static int
real_get_n_items (ShellSwitcherPopup *self)
{
  ShellSwitcherList *list = POPUP_PRIV (self)->switcher_list;

  return list ? switcher_list_get_n_items (list) : 0;
}

static void
real_initial_selection (ShellSwitcherPopup *self, gboolean backward, const char *binding)
{
  int n = popup_n_items (self);

  if (backward)
    popup_select (self, n - 1);
  else if (n == 1)
    popup_select (self, 0);
  else
    popup_select (self, 1);
}

static gboolean
real_key_press_handler (ShellSwitcherPopup *self, guint keysym, guint action)
{
  return CLUTTER_EVENT_PROPAGATE;
}

static void
real_scroll_handler (ShellSwitcherPopup *self, ClutterScrollDirection direction)
{
  if (direction == CLUTTER_SCROLL_UP)
    popup_select (self, popup_previous (self));
  else if (direction == CLUTTER_SCROLL_DOWN)
    popup_select (self, popup_next (self));
}

static void
real_item_activated (ShellSwitcherPopup *self, int n)
{
  popup_select (self, n);
}

static void
real_item_removed (ShellSwitcherPopup *self, int n)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);
  int count = popup_n_items (self);

  if (count == 0)
    {
      shell_switcher_popup_fade_and_destroy (self);
      return;
    }

  if (n < priv->selected_index)
    popup_select (self, priv->selected_index - 1);
  else if (n == priv->selected_index)
    popup_select (self, MIN (n, count - 1));
}

static void
real_select (ShellSwitcherPopup *self, int n)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  priv->selected_index = n;
  switcher_list_highlight (priv->switcher_list, n, FALSE);
}

static void
real_finish (ShellSwitcherPopup *self, guint32 timestamp)
{
  shell_switcher_popup_fade_and_destroy (self);
}

static gboolean
real_is_actor_outside (ShellSwitcherPopup *self, ClutterActor *actor)
{
  ShellSwitcherList *list = POPUP_PRIV (self)->switcher_list;

  return !list || !clutter_actor_contains (CLUTTER_ACTOR (list), actor);
}

static void
switcher_popup_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float left_padding, right_padding, nat_width, nat_height;
  ClutterActorBox child_box;
  MtkRectangle primary;

  clutter_actor_set_allocation (actor, box);
  if (!priv->switcher_list || !clutter_actor_get_parent (CLUTTER_ACTOR (priv->switcher_list)))
    return;

  get_primary_monitor (&primary);
  left_padding = st_theme_node_get_padding (node, ST_SIDE_LEFT);
  right_padding = st_theme_node_get_padding (node, ST_SIDE_RIGHT);

  /* A size whose icons don't overflow the screen */
  clutter_actor_get_preferred_height (CLUTTER_ACTOR (priv->switcher_list),
                                      primary.width - (left_padding + right_padding),
                                      NULL, &nat_height);
  clutter_actor_get_preferred_width (CLUTTER_ACTOR (priv->switcher_list), nat_height, NULL, &nat_width);
  child_box.x1 = MAX (primary.x + left_padding, primary.x + (int) ((primary.width - nat_width) / 2));
  child_box.x2 = MIN (primary.x + primary.width - right_padding, child_box.x1 + nat_width);
  child_box.y1 = primary.y + (int) ((primary.height - nat_height) / 2);
  child_box.y2 = child_box.y1 + nat_height;
  clutter_actor_allocate (CLUTTER_ACTOR (priv->switcher_list), &child_box);
}

static void
on_system_modal_opened (ShellSwitcherPopup *self)
{
  clutter_actor_destroy (CLUTTER_ACTOR (self));
}

static void
shell_switcher_popup_destroy (ClutterActor *actor)
{
  ShellSwitcherPopup *self = SHELL_SWITCHER_POPUP (actor);
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  pop_modal (self);
  g_clear_handle_id (&priv->motion_timeout_id, g_source_remove);
  g_clear_handle_id (&priv->initial_delay_timeout_id, g_source_remove);
  g_clear_handle_id (&priv->no_mods_timeout_id, g_source_remove);

  /* The list may not be a child (yet) */
  if (priv->switcher_list)
    {
      clutter_actor_destroy (CLUTTER_ACTOR (priv->switcher_list));
      g_clear_object (&priv->switcher_list);
    }

  if (CLUTTER_ACTOR_CLASS (shell_switcher_popup_parent_class)->destroy)
    CLUTTER_ACTOR_CLASS (shell_switcher_popup_parent_class)->destroy (actor);
}

static void
shell_switcher_popup_class_init (ShellSwitcherPopupClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->allocate = switcher_popup_allocate;
  actor_class->destroy = shell_switcher_popup_destroy;

  klass->show_popup = real_show_popup;
  klass->get_n_items = real_get_n_items;
  klass->initial_selection = real_initial_selection;
  klass->key_press_handler = real_key_press_handler;
  klass->scroll_handler = real_scroll_handler;
  klass->item_activated = real_item_activated;
  klass->item_entered = real_item_activated;
  klass->item_removed = real_item_removed;
  klass->select = real_select;
  klass->finish = real_finish;
  klass->is_actor_outside = real_is_actor_outside;
}

static void
shell_switcher_popup_init (ShellSwitcherPopup *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterAction *long_press, *keys, *scroll;

  st_widget_set_style_class_name (ST_WIDGET (self), "switcher-popup");
  clutter_actor_set_reactive (actor, TRUE);
  clutter_actor_hide (actor);

  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), actor);
  g_signal_connect_object (shell_global_get (), "system-modal-opened",
                           G_CALLBACK (on_system_modal_opened), self, G_CONNECT_SWAPPED);

  clutter_actor_add_constraint (actor, clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));

  /* A click outside closes it */
  long_press = clutter_long_press_gesture_new ();
  clutter_press_gesture_set_long_press_duration_ms (CLUTTER_PRESS_GESTURE (long_press), 0);
  g_signal_connect (long_press, "may-recognize", G_CALLBACK (on_long_press_may_recognize), self);
  g_signal_connect_swapped (long_press, "recognize",
                            G_CALLBACK (shell_switcher_popup_fade_and_destroy), self);
  clutter_actor_add_action (actor, long_press);

  keys = clutter_key_controller_new (NULL);
  g_signal_connect (keys, "key-press", G_CALLBACK (on_key_press), self);
  g_signal_connect (keys, "modifier-change", G_CALLBACK (on_modifier_change), self);
  clutter_actor_add_action (actor, keys);

  scroll = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_NONE);
  g_signal_connect (scroll, "scroll", G_CALLBACK (on_scroll), self);
  clutter_actor_add_action (actor, scroll);

  /* Hover is off at first, so the item under the pointer isn't taken */
  disable_hover (self);
}

/* App switcher (Alt+Tab) */

#define SHELL_TYPE_SWITCHER_APP_ICON (shell_switcher_app_icon_get_type ())
G_DECLARE_FINAL_TYPE (ShellSwitcherAppIcon, shell_switcher_app_icon, SHELL, SWITCHER_APP_ICON, StBoxLayout)

struct _ShellSwitcherAppIcon
{
  StBoxLayout parent_instance;

  ShellApp *app;
  ClutterActor *icon_bin;
  ClutterActor *icon;
  ClutterActor *label;
  GPtrArray *cached_windows; /* MetaWindow */
};

G_DEFINE_FINAL_TYPE (ShellSwitcherAppIcon, shell_switcher_app_icon, ST_TYPE_BOX_LAYOUT)

static void
shell_switcher_app_icon_dispose (GObject *object)
{
  ShellSwitcherAppIcon *self = SHELL_SWITCHER_APP_ICON (object);

  g_clear_object (&self->app);
  g_clear_pointer (&self->cached_windows, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_switcher_app_icon_parent_class)->dispose (object);
}

static void
shell_switcher_app_icon_class_init (ShellSwitcherAppIconClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_switcher_app_icon_dispose;
}

static void
shell_switcher_app_icon_init (ShellSwitcherAppIcon *self)
{
}

static ShellSwitcherAppIcon *
switcher_app_icon_new (ShellApp *app)
{
  ShellSwitcherAppIcon *self = g_object_new (SHELL_TYPE_SWITCHER_APP_ICON,
                                             "style-class", "alt-tab-app",
                                             "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                             NULL);

  self->app = g_object_ref (app);
  self->cached_windows = g_ptr_array_new_with_free_func (g_object_unref);
  self->icon_bin = g_object_new (ST_TYPE_BIN, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->icon_bin);
  self->label = g_object_new (ST_TYPE_LABEL,
                              "text", shell_app_get_name (app),
                              "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->label);
  return self;
}

static void
switcher_app_icon_set_size (ShellSwitcherAppIcon *self, int size)
{
  self->icon = shell_app_create_icon_texture (self->app, size);
  st_bin_set_child (ST_BIN (self->icon_bin), self->icon);
}

/* AppSwitcher: the apps, with arrows under those with several windows */

#define SHELL_TYPE_APP_SWITCHER (shell_app_switcher_get_type ())
G_DECLARE_FINAL_TYPE (ShellAppSwitcher, shell_app_switcher, SHELL, APP_SWITCHER, ShellSwitcherList)

struct _ShellAppSwitcher
{
  ShellSwitcherList parent_instance;

  ShellAppSwitcherPopup *popup; /* weak */
  GPtrArray *icons;  /* ShellSwitcherAppIcon */
  GPtrArray *arrows; /* StDrawingArea */
  int icon_size;
  int delayed_highlighted;
  guint mouse_timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellAppSwitcher, shell_app_switcher, SHELL_TYPE_SWITCHER_LIST)

struct _ShellAppSwitcherPopup
{
  ShellSwitcherPopup parent_instance;

  ShellAppSwitcher *app_switcher;
  ShellSwitcherList *thumbnails;
  guint thumbnail_timeout_id;
  int current_window;
  gboolean thumbnails_focused;
  gboolean thumbnails_visible;
};

G_DEFINE_FINAL_TYPE (ShellAppSwitcherPopup, shell_app_switcher_popup, SHELL_TYPE_SWITCHER_POPUP)

static void
app_switcher_set_icon_size (ShellAppSwitcher *self)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  StThemeNode *node, *parent_node;
  ClutterActor *parent = clutter_actor_get_parent (CLUTTER_ACTOR (self));
  float label_height, icon_spacing, total_spacing, avail_width;
  int scale = shell_global_get_scale_factor (shell_global_get ()), icon_size = base_icon_sizes[0];
  MtkRectangle primary;
  double spacing = 0;
  guint j = 0;

  if (self->icons->len == 0)
    return;

  while (priv->items->len > 1 &&
         !st_widget_has_style_class_name (g_ptr_array_index (priv->items, j), "item-box") &&
         j < priv->items->len - 1)
    j++;

  node = st_widget_get_theme_node (g_ptr_array_index (priv->items, j));
  st_widget_ensure_style (ST_WIDGET (priv->list));
  st_theme_node_lookup_length (st_widget_get_theme_node (ST_WIDGET (priv->list)), "spacing", FALSE, &spacing);

  clutter_actor_get_preferred_height (SHELL_SWITCHER_APP_ICON (g_ptr_array_index (self->icons, j))->label,
                                      -1, NULL, &label_height);
  icon_spacing = label_height + st_theme_node_get_horizontal_padding (node) +
                 st_theme_node_get_border_width (node, ST_SIDE_LEFT) +
                 st_theme_node_get_border_width (node, ST_SIDE_RIGHT);
  total_spacing = spacing * (priv->items->len - 1);

  /* The whole screen is assumed */
  get_primary_monitor (&primary);
  parent_node = parent ? st_widget_get_theme_node (ST_WIDGET (parent)) : NULL;
  avail_width = primary.width -
                (parent_node ? st_theme_node_get_horizontal_padding (parent_node) : 0) -
                st_theme_node_get_horizontal_padding (st_widget_get_theme_node (ST_WIDGET (self)));

  if (priv->items->len > 1)
    {
      for (guint i = 0; i < G_N_ELEMENTS (base_icon_sizes); i++)
        {
          float height = base_icon_sizes[i] * scale + icon_spacing;

          icon_size = base_icon_sizes[i];
          if (height * priv->items->len + total_spacing <= avail_width)
            break;
        }
    }

  self->icon_size = icon_size;
  for (guint i = 0; i < self->icons->len; i++)
    {
      ShellSwitcherAppIcon *icon = g_ptr_array_index (self->icons, i);

      if (icon->icon)
        break;
      switcher_app_icon_set_size (icon, icon_size);
    }
}

static void
app_switcher_get_preferred_height (ClutterActor *actor,
                                   float         for_width,
                                   float        *min_p,
                                   float        *nat_p)
{
  ShellAppSwitcher *self = SHELL_APP_SWITCHER (actor);

  if (!self->icon_size)
    app_switcher_set_icon_size (self);

  CLUTTER_ACTOR_CLASS (shell_app_switcher_parent_class)->get_preferred_height (actor, for_width,
                                                                               min_p, nat_p);
}

static void
app_switcher_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellAppSwitcher *self = SHELL_APP_SWITCHER (actor);
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  ClutterActorBox content_box;
  float arrow_height, arrow_width, bottom_padding;

  CLUTTER_ACTOR_CLASS (shell_app_switcher_parent_class)->allocate (actor, box);

  st_theme_node_get_content_box (node, box, &content_box);
  arrow_height = SWITCHER_ARROW_DEPTH * shell_global_get_scale_factor (shell_global_get ());
  arrow_width = arrow_height * 2;
  /* Centred in the bottom padding, under the item */
  bottom_padding = st_theme_node_get_padding (node, ST_SIDE_BOTTOM);

  /* Each arrow under its item */
  for (guint i = 0; i < priv->items->len && i < self->arrows->len; i++)
    {
      ClutterActorBox item_box, child_box;

      clutter_actor_get_allocation_box (g_ptr_array_index (priv->items, i), &item_box);
      child_box.x1 = content_box.x1 + (int) (item_box.x1 + (item_box.x2 - item_box.x1 - arrow_width) / 2);
      child_box.x2 = child_box.x1 + arrow_width;
      child_box.y1 = content_box.y2 + (int) ((bottom_padding - arrow_height) / 2);
      child_box.y2 = child_box.y1 + arrow_height;
      clutter_actor_allocate (g_ptr_array_index (self->arrows, i), &child_box);
    }
}

static void
app_switcher_enter_item (gpointer data)
{
  ShellAppSwitcher *self = data;
  int index = self->delayed_highlighted;
  ClutterActor *item = switcher_list_get_item (SHELL_SWITCHER_LIST (self), index);
  ClutterActor *picked;
  int x, y;

  self->mouse_timeout_id = 0;
  self->delayed_highlighted = -1;

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  picked = clutter_stage_get_actor_at_pos (shell_global_get_stage (shell_global_get ()),
                                           CLUTTER_PICK_ALL, x, y);
  if (item && clutter_actor_contains (item, picked))
    switcher_list_item_entered (SHELL_SWITCHER_LIST (self), index);
}

/* With the window list open, entering another app waits a little */
static void
app_switcher_item_motion (ShellSwitcherList *list, int index)
{
  ShellAppSwitcher *self = SHELL_APP_SWITCHER (list);

  if (index == LIST_PRIV (list)->highlighted || index == self->delayed_highlighted)
    return;

  if (self->mouse_timeout_id)
    {
      g_clear_handle_id (&self->mouse_timeout_id, g_source_remove);
      self->delayed_highlighted = -1;
    }

  if (self->popup && self->popup->thumbnails_visible)
    {
      self->delayed_highlighted = index;
      self->mouse_timeout_id = g_timeout_add_once (APP_ICON_HOVER_TIMEOUT, app_switcher_enter_item, self);
      g_source_set_name_by_id (self->mouse_timeout_id, "[nitronic-shell] app switcher hover");
    }
  else
    {
      switcher_list_item_entered (list, index);
    }
}

/* Apps with one window show their arrow only while their window list is
 * open; apps with several show a dim arrow, bright when highlighted. */
static void
app_switcher_highlight (ShellSwitcherList *list, int n, gboolean just_outline)
{
  ShellAppSwitcher *self = SHELL_APP_SWITCHER (list);
  int highlighted = LIST_PRIV (list)->highlighted;

  if (highlighted >= 0 && highlighted < (int) self->icons->len)
    {
      ShellSwitcherAppIcon *icon = g_ptr_array_index (self->icons, highlighted);
      ClutterActor *arrow = g_ptr_array_index (self->arrows, highlighted);

      if (icon->cached_windows->len == 1)
        clutter_actor_hide (arrow);
      else
        st_widget_remove_style_pseudo_class (ST_WIDGET (arrow), "highlighted");
    }

  SHELL_SWITCHER_LIST_CLASS (shell_app_switcher_parent_class)->highlight (list, n, just_outline);

  highlighted = LIST_PRIV (list)->highlighted;
  if (highlighted >= 0 && highlighted < (int) self->icons->len)
    {
      ShellSwitcherAppIcon *icon = g_ptr_array_index (self->icons, highlighted);
      ClutterActor *arrow = g_ptr_array_index (self->arrows, highlighted);

      if (just_outline && icon->cached_windows->len == 1)
        clutter_actor_show (arrow);
      else
        st_widget_add_style_pseudo_class (ST_WIDGET (arrow), "highlighted");
    }
}

static void
app_switcher_remove_icon (ShellAppSwitcher *self, ShellApp *app)
{
  int index = -1;

  for (guint i = 0; i < self->icons->len; i++)
    if (SHELL_SWITCHER_APP_ICON (g_ptr_array_index (self->icons, i))->app == app)
      index = i;
  if (index < 0)
    return;

  clutter_actor_destroy (g_ptr_array_index (self->arrows, index));
  g_ptr_array_remove_index (self->arrows, index);
  g_ptr_array_remove_index (self->icons, index);
  switcher_list_remove_item (SHELL_SWITCHER_LIST (self), index);
}

static void
on_app_state_changed (ShellApp *app, GParamSpec *pspec, ShellAppSwitcher *self)
{
  if (shell_app_get_state (app) != SHELL_APP_STATE_RUNNING)
    app_switcher_remove_icon (self, app);
}

static void
app_switcher_add_icon (ShellAppSwitcher *self, ShellSwitcherAppIcon *icon)
{
  ClutterActor *item, *arrow;

  g_ptr_array_add (self->icons, icon);
  item = switcher_list_add_item (SHELL_SWITCHER_LIST (self), CLUTTER_ACTOR (icon), icon->label);

  g_signal_connect_object (icon->app, "notify::state", G_CALLBACK (on_app_state_changed), self, 0);

  arrow = make_arrow (ST_SIDE_BOTTOM, FALSE);
  clutter_actor_add_child (CLUTTER_ACTOR (self), arrow);
  g_ptr_array_add (self->arrows, arrow);

  if (icon->cached_windows->len == 1)
    clutter_actor_hide (arrow);
  else
    clutter_actor_add_accessible_state (item, ATK_STATE_EXPANDABLE);
}

static void
shell_app_switcher_dispose (GObject *object)
{
  ShellAppSwitcher *self = SHELL_APP_SWITCHER (object);

  g_clear_handle_id (&self->mouse_timeout_id, g_source_remove);
  g_clear_pointer (&self->icons, g_ptr_array_unref);
  g_clear_pointer (&self->arrows, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_app_switcher_parent_class)->dispose (object);
}

static void
shell_app_switcher_class_init (ShellAppSwitcherClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  ShellSwitcherListClass *list_class = SHELL_SWITCHER_LIST_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = shell_app_switcher_dispose;
  actor_class->get_preferred_height = app_switcher_get_preferred_height;
  actor_class->allocate = app_switcher_allocate;
  list_class->highlight = app_switcher_highlight;
  list_class->item_motion = app_switcher_item_motion;
}

static void
shell_app_switcher_init (ShellAppSwitcher *self)
{
  self->icons = g_ptr_array_new ();
  self->arrows = g_ptr_array_new ();
  self->delayed_highlighted = -1;
}

static ShellAppSwitcher *
app_switcher_new (ShellAppSwitcherPopup *popup)
{
  ShellAppSwitcher *self = g_object_new (SHELL_TYPE_APP_SWITCHER, NULL);
  ShellWindowTracker *tracker = shell_window_tracker_get_default ();
  g_autoptr (GPtrArray) all_windows =
    get_windows (current_workspace_if ("io.github.bagel55.Nitronic.Shell.app-switcher"));
  GSList *apps = shell_app_system_get_running (shell_app_system_get_default ());

  switcher_list_set_square_items (SHELL_SWITCHER_LIST (self), TRUE);
  self->popup = popup;

  for (GSList *l = apps; l; l = l->next)
    {
      ShellSwitcherAppIcon *icon = switcher_app_icon_new (l->data);

      /* The window list is taken now; it doesn't follow changes */
      for (guint i = 0; i < all_windows->len; i++)
        {
          MetaWindow *window = g_ptr_array_index (all_windows, i);
          g_autoptr (ShellApp) app = shell_window_tracker_get_window_app (tracker, window);

          if (app == icon->app)
            g_ptr_array_add (icon->cached_windows, g_object_ref (window));
        }

      if (icon->cached_windows->len > 0)
        {
          app_switcher_add_icon (self, icon);
        }
      else
        {
          g_object_ref_sink (icon);
          g_object_unref (icon);
        }
    }
  g_slist_free (apps);
  return self;
}

/* ThumbnailSwitcher: the windows of the selected app */

#define SHELL_TYPE_THUMBNAIL_SWITCHER (shell_thumbnail_switcher_get_type ())
G_DECLARE_FINAL_TYPE (ShellThumbnailSwitcher, shell_thumbnail_switcher,
                      SHELL, THUMBNAIL_SWITCHER, ShellSwitcherList)

struct _ShellThumbnailSwitcher
{
  ShellSwitcherList parent_instance;

  GPtrArray *labels;         /* StLabel */
  GPtrArray *thumbnail_bins; /* StBin, until clones are added */
  GPtrArray *clones;         /* ClutterClone, NULL for a window with no actor */
  GPtrArray *windows;        /* MetaWindow */
  gboolean clones_added;
};

G_DEFINE_FINAL_TYPE (ShellThumbnailSwitcher, shell_thumbnail_switcher, SHELL_TYPE_SWITCHER_LIST)

/* Whether @window is closing: unmanaged, or its actor only playing the close
 * effect. Such a window gets no thumbnail and can't be deleted again. */
static gboolean
window_is_closing (MetaWindow *window)
{
  MetaWindowActor *actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));

  return !actor || meta_window_actor_is_destroyed (actor);
}

static void
thumbnail_switcher_remove_thumbnail (ShellThumbnailSwitcher *self, guint index)
{
  if (index < self->clones->len)
    g_ptr_array_remove_index (self->clones, index);
  if (index < self->thumbnail_bins->len)
    g_ptr_array_remove_index (self->thumbnail_bins, index);
  g_ptr_array_remove_index (self->windows, index);
  g_ptr_array_remove_index (self->labels, index);
  switcher_list_remove_item (SHELL_SWITCHER_LIST (self), index);

  if (self->windows->len > 0)
    switcher_list_highlight (SHELL_SWITCHER_LIST (self), mod (index, self->windows->len), FALSE);
  else
    clutter_actor_destroy (CLUTTER_ACTOR (self));
}

static void
on_window_actor_destroy (ClutterActor *window_actor, ShellThumbnailSwitcher *self)
{
  for (guint i = 0; i < self->clones->len; i++)
    {
      ClutterActor *clone = g_ptr_array_index (self->clones, i);

      if (clone && clutter_clone_get_source (CLUTTER_CLONE (clone)) == window_actor)
        {
          thumbnail_switcher_remove_thumbnail (self, i);
          return;
        }
    }
}

/* A closing window leaves the list when it starts unmanaging, not when its
 * actor goes after the close effect, so W can't delete it a second time.
 * Connected when the list is made, so a window that closes before the
 * thumbnails are drawn leaves too. */
static void
on_window_unmanaging (MetaWindow *window, ShellThumbnailSwitcher *self)
{
  guint index;

  if (g_ptr_array_find (self->windows, window, &index))
    thumbnail_switcher_remove_thumbnail (self, index);
}

static void
thumbnail_switcher_add_clones (ShellThumbnailSwitcher *self, float avail_height)
{
  ShellSwitcherListPrivate *priv = LIST_PRIV (self);
  StThemeNode *item_node, *node, *box_node;
  float total_padding, label_height, bin_height, thumbnail_size;
  ClutterActor *first;
  double spacing = 0;

  if (self->clones_added || priv->items->len == 0)
    return;
  self->clones_added = TRUE;

  first = g_ptr_array_index (priv->items, 0);
  item_node = st_widget_get_theme_node (ST_WIDGET (first));
  node = st_widget_get_theme_node (ST_WIDGET (self));
  box_node = st_widget_get_theme_node (ST_WIDGET (st_bin_get_child (ST_BIN (first))));
  st_theme_node_lookup_length (box_node, "spacing", FALSE, &spacing);

  total_padding = st_theme_node_get_horizontal_padding (item_node) +
                  st_theme_node_get_vertical_padding (item_node) +
                  st_theme_node_get_horizontal_padding (node) +
                  st_theme_node_get_vertical_padding (node);
  clutter_actor_get_preferred_height (g_ptr_array_index (self->labels, 0), -1, NULL, &label_height);
  thumbnail_size = THUMBNAIL_DEFAULT_SIZE * shell_global_get_scale_factor (shell_global_get ());

  avail_height = MIN (avail_height - label_height - total_padding - spacing, thumbnail_size);
  bin_height = avail_height + st_theme_node_get_vertical_padding (item_node) +
               st_theme_node_get_vertical_padding (node) - spacing;
  bin_height = MIN (thumbnail_size, bin_height);

  for (guint i = 0; i < self->thumbnail_bins->len; i++)
    {
      MetaWindow *window = g_ptr_array_index (self->windows, i);
      ClutterActor *window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
      ClutterActor *bin = g_ptr_array_index (self->thumbnail_bins, i);
      ClutterActor *clone;

      /* Kept index for index with the windows; a closing window has left
       * the list through its unmanaging handler, so this is only a window
       * the compositor never gave an actor */
      if (window_is_closing (window))
        {
          g_ptr_array_add (self->clones, NULL);
          continue;
        }

      clone = create_window_clone (window_actor, thumbnail_size);
      clutter_actor_set_height (bin, bin_height);
      st_bin_set_child (ST_BIN (bin), clone);

      g_signal_connect_object (window_actor, "destroy",
                               G_CALLBACK (on_window_actor_destroy), self, 0);
      g_ptr_array_add (self->clones, clone);
    }

  g_ptr_array_set_size (self->thumbnail_bins, 0);
}

static void
shell_thumbnail_switcher_dispose (GObject *object)
{
  ShellThumbnailSwitcher *self = SHELL_THUMBNAIL_SWITCHER (object);

  g_clear_pointer (&self->labels, g_ptr_array_unref);
  g_clear_pointer (&self->thumbnail_bins, g_ptr_array_unref);
  g_clear_pointer (&self->clones, g_ptr_array_unref);
  g_clear_pointer (&self->windows, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_thumbnail_switcher_parent_class)->dispose (object);
}

static void
shell_thumbnail_switcher_class_init (ShellThumbnailSwitcherClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_thumbnail_switcher_dispose;
}

static void
shell_thumbnail_switcher_init (ShellThumbnailSwitcher *self)
{
  self->labels = g_ptr_array_new ();
  self->thumbnail_bins = g_ptr_array_new ();
  self->clones = g_ptr_array_new ();
  self->windows = g_ptr_array_new_with_free_func (g_object_unref);
}

static ShellThumbnailSwitcher *
thumbnail_switcher_new (GPtrArray *windows)
{
  ShellThumbnailSwitcher *self = g_object_new (SHELL_TYPE_THUMBNAIL_SWITCHER, NULL);

  switcher_list_set_square_items (SHELL_SWITCHER_LIST (self), FALSE);

  for (guint i = 0; i < windows->len; i++)
    {
      MetaWindow *window = g_ptr_array_index (windows, i);
      ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                        "style-class", "thumbnail-box",
                                        "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                        NULL);
      ClutterActor *bin = g_object_new (ST_TYPE_BIN, "style-class", "thumbnail", NULL);
      ClutterActor *name = g_object_new (ST_TYPE_LABEL,
                                         "text", meta_window_get_title (window),
                                         "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                         NULL);

      clutter_actor_add_child (box, bin);
      clutter_actor_add_child (box, name);
      g_ptr_array_add (self->thumbnail_bins, bin);
      g_ptr_array_add (self->labels, name);
      g_ptr_array_add (self->windows, g_object_ref (window));
      switcher_list_add_item (SHELL_SWITCHER_LIST (self), box, name);
      g_signal_connect_object (window, "unmanaging",
                               G_CALLBACK (on_window_unmanaging), self, 0);
    }
  return self;
}

/* ShellAppSwitcherPopup */

static ShellSwitcherAppIcon *
selected_app_icon (ShellAppSwitcherPopup *self)
{
  int index = POPUP_PRIV (self)->selected_index;

  if (index < 0 || index >= (int) self->app_switcher->icons->len)
    return NULL;
  return g_ptr_array_index (self->app_switcher->icons, index);
}

static int
app_icon_n_windows (ShellAppSwitcherPopup *self, int index)
{
  if (index < 0 || index >= (int) self->app_switcher->icons->len)
    return 0;
  return SHELL_SWITCHER_APP_ICON (g_ptr_array_index (self->app_switcher->icons, index))->cached_windows->len;
}

static void app_popup_select_full (ShellAppSwitcherPopup *self, int app, int window, gboolean force_app_focus);

static void
on_thumbnail_activated (ShellSwitcherList *list, int n, ShellAppSwitcherPopup *self)
{
  ShellSwitcherAppIcon *icon = selected_app_icon (self);

  if (icon && n >= 0 && n < (int) icon->cached_windows->len)
    activate_window (g_ptr_array_index (icon->cached_windows, n), 0);
  shell_switcher_popup_fade_and_destroy (SHELL_SWITCHER_POPUP (self));
}

static void
on_thumbnail_entered (ShellSwitcherList *list, int n, ShellAppSwitcherPopup *self)
{
  if (!POPUP_PRIV (self)->mouse_active)
    return;
  app_popup_select_full (self, POPUP_PRIV (self)->selected_index, n, FALSE);
}

static void
on_thumbnail_removed (ShellSwitcherList *list, int n, ShellAppSwitcherPopup *self)
{
  ShellSwitcherAppIcon *icon = selected_app_icon (self);

  /* The thumbnails were made from this list (GNOME shared one array): drop
   * the closed window from it too, so W, Alt-release and clicks index the
   * windows still shown */
  if (icon && n >= 0 && n < (int) icon->cached_windows->len)
    g_ptr_array_remove_index (icon->cached_windows, n);

  if (icon && icon->cached_windows->len > 0)
    app_popup_select_full (self, POPUP_PRIV (self)->selected_index,
                           MIN (n, (int) icon->cached_windows->len - 1), FALSE);
}

static void
on_thumbnails_destroyed (ShellSwitcherList *list, ShellAppSwitcherPopup *self)
{
  if (self->thumbnails == list)
    {
      self->thumbnails = NULL;
      self->thumbnails_focused = FALSE;
    }
}

static void
on_thumbnails_shown (ClutterActor *actor, gboolean finished, gpointer data)
{
  if (finished)
    SHELL_APP_SWITCHER_POPUP (clutter_actor_get_parent (actor))->thumbnails_visible = TRUE;
}

static void
app_popup_create_thumbnails (ShellAppSwitcherPopup *self)
{
  ShellSwitcherAppIcon *icon = selected_app_icon (self);
  ClutterActorBox box;

  if (!icon)
    return;

  /* The list was taken when the popup opened: a window the app closed since
   * (or is still fading out) gets no thumbnail */
  for (guint i = icon->cached_windows->len; i > 0; i--)
    if (window_is_closing (g_ptr_array_index (icon->cached_windows, i - 1)))
      g_ptr_array_remove_index (icon->cached_windows, i - 1);
  if (icon->cached_windows->len == 0)
    return;

  self->thumbnails = SHELL_SWITCHER_LIST (thumbnail_switcher_new (icon->cached_windows));
  g_signal_connect_object (self->thumbnails, "item-activated", G_CALLBACK (on_thumbnail_activated), self, 0);
  g_signal_connect_object (self->thumbnails, "item-entered", G_CALLBACK (on_thumbnail_entered), self, 0);
  g_signal_connect_object (self->thumbnails, "item-removed", G_CALLBACK (on_thumbnail_removed), self, 0);
  g_signal_connect_object (self->thumbnails, "destroy", G_CALLBACK (on_thumbnails_destroyed), self, 0);

  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->thumbnails));

  /* Allocated now, so selecting knows whether to scroll */
  clutter_actor_get_allocation_box (CLUTTER_ACTOR (self->thumbnails), &box);

  clutter_actor_set_opacity (CLUTTER_ACTOR (self->thumbnails), 0);
  shell_ease_opacity (CLUTTER_ACTOR (self->thumbnails), 255, THUMBNAIL_FADE_TIME,
                      CLUTTER_EASE_OUT_QUAD, on_thumbnails_shown, NULL);

  clutter_actor_add_accessible_state (switcher_list_get_item (SHELL_SWITCHER_LIST (self->app_switcher),
                                                              POPUP_PRIV (self)->selected_index),
                                      ATK_STATE_EXPANDED);
}

static void
on_thumbnails_hidden (ClutterActor *actor, gboolean finished, gpointer data)
{
  ShellAppSwitcherPopup *self = data;

  /* The thumbnails were already dropped; an interrupted fade destroys
   * them later */
  shell_ease_destroy_actor (actor, finished, NULL);
  self->thumbnails_visible = FALSE;
  g_object_unref (self);
}

static void
app_popup_destroy_thumbnails (ShellAppSwitcherPopup *self)
{
  ClutterActor *thumbnails = CLUTTER_ACTOR (g_steal_pointer (&self->thumbnails));
  ClutterActor *item;

  g_signal_handlers_disconnect_by_data (thumbnails, self);
  shell_ease_opacity (thumbnails, 0, THUMBNAIL_FADE_TIME, CLUTTER_EASE_OUT_QUAD,
                      on_thumbnails_hidden, g_object_ref (self));

  item = switcher_list_get_item (SHELL_SWITCHER_LIST (self->app_switcher), POPUP_PRIV (self)->selected_index);
  if (item)
    clutter_actor_remove_accessible_state (item, ATK_STATE_EXPANDED);
}

static void
on_timeout_popup_thumbnails (gpointer data)
{
  ShellAppSwitcherPopup *self = data;

  self->thumbnail_timeout_id = 0;
  if (!self->thumbnails)
    app_popup_create_thumbnails (self);
  self->thumbnails_focused = FALSE;
}

/*
 * Selects @app and, unless -1, its @window. Without a window, the app is
 * highlighted and its window list, if any, closed; for apps with several
 * windows it opens after a moment unless @force_app_focus. With a window,
 * the app is outlined and the window list opens, focused and with the
 * window highlighted; @force_app_focus keeps the focus on the app list.
 */
static void
app_popup_select_full (ShellAppSwitcherPopup *self, int app, int window, gboolean force_app_focus)
{
  ShellSwitcherPopupPrivate *priv = POPUP_PRIV (self);

  if (app != priv->selected_index || window < 0)
    {
      if (self->thumbnails)
        app_popup_destroy_thumbnails (self);
    }

  g_clear_handle_id (&self->thumbnail_timeout_id, g_source_remove);

  self->thumbnails_focused = window >= 0 && !force_app_focus;

  priv->selected_index = app;
  self->current_window = window;
  switcher_list_highlight (SHELL_SWITCHER_LIST (self->app_switcher), app, self->thumbnails_focused);

  if (window >= 0)
    {
      if (!self->thumbnails)
        app_popup_create_thumbnails (self);
      /* Creating the list drops windows closed since the popup opened */
      window = MIN (window, app_icon_n_windows (self, app) - 1);
      self->current_window = window;
      if (self->thumbnails && window >= 0)
        switcher_list_highlight (self->thumbnails, window, force_app_focus);
    }
  else if (app_icon_n_windows (self, app) > 1 && !force_app_focus)
    {
      self->thumbnail_timeout_id = g_timeout_add_once (THUMBNAIL_POPUP_TIME,
                                                       on_timeout_popup_thumbnails, self);
      g_source_set_name_by_id (self->thumbnail_timeout_id, "[nitronic-shell] app switcher windows");
    }
}

static void
app_popup_select (ShellSwitcherPopup *popup, int n)
{
  app_popup_select_full (SHELL_APP_SWITCHER_POPUP (popup), n, -1, FALSE);
}

static int
app_popup_next_window (ShellAppSwitcherPopup *self)
{
  /* From no window, the second one */
  if (self->current_window == -1)
    self->current_window = 0;
  return mod (self->current_window + 1, app_icon_n_windows (self, POPUP_PRIV (self)->selected_index));
}

static int
app_popup_previous_window (ShellAppSwitcherPopup *self)
{
  if (self->current_window == -1)
    self->current_window = 1;
  return mod (self->current_window - 1, app_icon_n_windows (self, POPUP_PRIV (self)->selected_index));
}

static void
app_popup_initial_selection (ShellSwitcherPopup *popup, gboolean backward, const char *binding)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (popup);
  int n = popup_n_items (popup);
  int first_windows = app_icon_n_windows (self, 0);

  if (g_strcmp0 (binding, "switch-group") == 0)
    {
      if (backward)
        app_popup_select_full (self, 0, first_windows - 1, FALSE);
      else if (first_windows > 1)
        app_popup_select_full (self, 0, 1, FALSE);
      else
        app_popup_select_full (self, 0, 0, FALSE);
    }
  else if (g_strcmp0 (binding, "switch-group-backward") == 0)
    {
      app_popup_select_full (self, 0, first_windows - 1, FALSE);
    }
  else if (g_strcmp0 (binding, "switch-applications-backward") == 0)
    {
      popup_select (popup, n - 1);
    }
  else if (n == 1)
    {
      popup_select (popup, 0);
    }
  else if (backward)
    {
      popup_select (popup, n - 1);
    }
  else
    {
      popup_select (popup, 1);
    }
}

static gboolean
app_popup_key_press_handler (ShellSwitcherPopup *popup, guint keysym, guint action)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (popup);
  gboolean rtl = shell_util_is_rtl (NULL);
  int selected = POPUP_PRIV (popup)->selected_index;

  if (action == META_KEYBINDING_ACTION_SWITCH_GROUP)
    {
      if (!self->thumbnails_focused)
        app_popup_select_full (self, selected, 0, FALSE);
      else
        app_popup_select_full (self, selected, app_popup_next_window (self), FALSE);
    }
  else if (action == META_KEYBINDING_ACTION_SWITCH_GROUP_BACKWARD)
    {
      app_popup_select_full (self, selected, app_popup_previous_window (self), FALSE);
    }
  else if (action == META_KEYBINDING_ACTION_SWITCH_APPLICATIONS)
    {
      popup_select (popup, popup_next (popup));
    }
  else if (action == META_KEYBINDING_ACTION_SWITCH_APPLICATIONS_BACKWARD)
    {
      popup_select (popup, popup_previous (popup));
    }
  else if (keysym == CLUTTER_KEY_q || keysym == CLUTTER_KEY_Q)
    {
      ShellSwitcherAppIcon *icon = selected_app_icon (self);

      if (icon)
        shell_app_request_quit (icon->app);
    }
  else if (self->thumbnails_focused)
    {
      if (keysym == CLUTTER_KEY_Left)
        app_popup_select_full (self, selected,
                               rtl ? app_popup_next_window (self) : app_popup_previous_window (self), FALSE);
      else if (keysym == CLUTTER_KEY_Right)
        app_popup_select_full (self, selected,
                               rtl ? app_popup_previous_window (self) : app_popup_next_window (self), FALSE);
      else if (keysym == CLUTTER_KEY_Up)
        app_popup_select_full (self, selected, -1, TRUE);   /* back to the app, as GNOME: previews close */
      else if (keysym == CLUTTER_KEY_w || keysym == CLUTTER_KEY_W || keysym == CLUTTER_KEY_F4)
        {
          ShellSwitcherAppIcon *icon = selected_app_icon (self);

          MetaWindow *window = icon && self->current_window >= 0 &&
                               self->current_window < (int) icon->cached_windows->len
            ? g_ptr_array_index (icon->cached_windows, self->current_window)
            : NULL;

          if (window && !window_is_closing (window))
            meta_window_delete (window, shell_global_get_current_time (shell_global_get ()));
        }
      else
        return CLUTTER_EVENT_PROPAGATE;
    }
  else if (keysym == CLUTTER_KEY_Left)
    {
      popup_select (popup, rtl ? popup_next (popup) : popup_previous (popup));
    }
  else if (keysym == CLUTTER_KEY_Right)
    {
      popup_select (popup, rtl ? popup_previous (popup) : popup_next (popup));
    }
  else if (keysym == CLUTTER_KEY_Down)
    {
      app_popup_select_full (self, selected, 0, FALSE);
    }
  else
    {
      return CLUTTER_EVENT_PROPAGATE;
    }

  return CLUTTER_EVENT_STOP;
}

static void
app_popup_scroll_handler (ShellSwitcherPopup *popup, ClutterScrollDirection direction)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (popup);
  int selected = POPUP_PRIV (popup)->selected_index;
  int n_windows = app_icon_n_windows (self, selected);

  if (direction == CLUTTER_SCROLL_UP)
    {
      if (self->thumbnails_focused)
        {
          if (self->current_window == 0 || self->current_window == -1)
            popup_select (popup, popup_previous (popup));
          else
            app_popup_select_full (self, selected, app_popup_previous_window (self), FALSE);
        }
      else if (n_windows > 1)
        {
          app_popup_select_full (self, selected, n_windows - 1, FALSE);
        }
      else
        {
          popup_select (popup, popup_previous (popup));
        }
    }
  else if (direction == CLUTTER_SCROLL_DOWN)
    {
      if (self->thumbnails_focused)
        {
          if (self->current_window == n_windows - 1)
            popup_select (popup, popup_next (popup));
          else
            app_popup_select_full (self, selected, app_popup_next_window (self), FALSE);
        }
      else if (n_windows > 1)
        {
          app_popup_select_full (self, selected, 0, FALSE);
        }
      else
        {
          popup_select (popup, popup_next (popup));
        }
    }
}

static void
app_popup_item_activated (ShellSwitcherPopup *popup, int n)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (popup);

  /* A click on the selected app takes its selected window */
  if (n == POPUP_PRIV (popup)->selected_index && self->current_window >= 0)
    app_popup_select_full (self, n, self->current_window, FALSE);
  else
    popup_select (popup, n);
}

static void
app_popup_finish (ShellSwitcherPopup *popup, guint32 timestamp)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (popup);
  ShellSwitcherAppIcon *icon = selected_app_icon (self);

  if (icon && icon->cached_windows->len > 0)
    {
      if (self->current_window < 0)
        shell_app_activate_window (icon->app, g_ptr_array_index (icon->cached_windows, 0), timestamp);
      else if (self->current_window < (int) icon->cached_windows->len)
        activate_window (g_ptr_array_index (icon->cached_windows, self->current_window), timestamp);
    }

  SHELL_SWITCHER_POPUP_CLASS (shell_app_switcher_popup_parent_class)->finish (popup, timestamp);
}

static gboolean
app_popup_is_actor_outside (ShellSwitcherPopup *popup, ClutterActor *actor)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (popup);

  return SHELL_SWITCHER_POPUP_CLASS (shell_app_switcher_popup_parent_class)->is_actor_outside (popup, actor) &&
         !(self->thumbnails && clutter_actor_contains (CLUTTER_ACTOR (self->thumbnails), actor));
}

static void
app_popup_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float left_padding, right_padding, bottom_padding, h_padding, pos_x, center, nat_width, nat_height;
  ClutterActorBox list_box, child_box;
  ClutterActor *icon;
  MtkRectangle primary;
  double spacing = 0;

  CLUTTER_ACTOR_CLASS (shell_app_switcher_popup_parent_class)->allocate (actor, box);

  if (!self->thumbnails)
    return;

  /* Under the selected app, kept on screen */
  get_primary_monitor (&primary);
  left_padding = st_theme_node_get_padding (node, ST_SIDE_LEFT);
  right_padding = st_theme_node_get_padding (node, ST_SIDE_RIGHT);
  bottom_padding = st_theme_node_get_padding (node, ST_SIDE_BOTTOM);
  h_padding = left_padding + right_padding;

  icon = switcher_list_get_item (SHELL_SWITCHER_LIST (self->app_switcher), POPUP_PRIV (self)->selected_index);
  if (!icon)
    return;
  clutter_actor_get_transformed_position (icon, &pos_x, NULL);
  center = pos_x + clutter_actor_get_width (icon) / 2;
  clutter_actor_get_preferred_width (CLUTTER_ACTOR (self->thumbnails), -1, NULL, &nat_width);

  child_box.x1 = MAX (primary.x + left_padding, (int) (center - nat_width / 2));
  if (child_box.x1 + nat_width > primary.x + primary.width - h_padding)
    {
      float offset = child_box.x1 + nat_width - primary.width + h_padding;

      child_box.x1 = MAX (primary.x + left_padding, child_box.x1 - offset - h_padding);
    }

  st_theme_node_lookup_length (node, "spacing", FALSE, &spacing);
  clutter_actor_get_allocation_box (CLUTTER_ACTOR (self->app_switcher), &list_box);

  child_box.x2 = child_box.x1 + nat_width;
  if (child_box.x2 > primary.x + primary.width - right_padding)
    child_box.x2 = primary.x + primary.width - right_padding;
  child_box.y1 = list_box.y2 + spacing;
  thumbnail_switcher_add_clones (SHELL_THUMBNAIL_SWITCHER (self->thumbnails),
                                 primary.y + primary.height - bottom_padding - child_box.y1);
  clutter_actor_get_preferred_height (CLUTTER_ACTOR (self->thumbnails), -1, NULL, &nat_height);
  child_box.y2 = child_box.y1 + nat_height;
  clutter_actor_allocate (CLUTTER_ACTOR (self->thumbnails), &child_box);
}

static void
app_popup_destroy (ClutterActor *actor)
{
  ShellAppSwitcherPopup *self = SHELL_APP_SWITCHER_POPUP (actor);

  g_clear_handle_id (&self->thumbnail_timeout_id, g_source_remove);
  /* The parent's destroy frees the list; destroy can run again from a
   * later dispose, so leave no pointer to it behind. */
  if (self->app_switcher)
    self->app_switcher->popup = NULL;
  self->app_switcher = NULL;

  CLUTTER_ACTOR_CLASS (shell_app_switcher_popup_parent_class)->destroy (actor);
}

static void
shell_app_switcher_popup_class_init (ShellAppSwitcherPopupClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  ShellSwitcherPopupClass *popup_class = SHELL_SWITCHER_POPUP_CLASS (klass);

  actor_class->allocate = app_popup_allocate;
  actor_class->destroy = app_popup_destroy;
  popup_class->initial_selection = app_popup_initial_selection;
  popup_class->key_press_handler = app_popup_key_press_handler;
  popup_class->scroll_handler = app_popup_scroll_handler;
  popup_class->item_activated = app_popup_item_activated;
  popup_class->select = app_popup_select;
  popup_class->finish = app_popup_finish;
  popup_class->is_actor_outside = app_popup_is_actor_outside;
}

static void
shell_app_switcher_popup_init (ShellAppSwitcherPopup *self)
{
  self->current_window = -1;
}

/**
 * shell_app_switcher_popup_new:
 *
 * Returns: (transfer none): the Alt+Tab popup, in the UI; show it, or
 *   destroy it when that fails
 */
ShellAppSwitcherPopup *
shell_app_switcher_popup_new (void)
{
  ShellAppSwitcherPopup *self = g_object_new (SHELL_TYPE_APP_SWITCHER_POPUP, NULL);

  self->app_switcher = app_switcher_new (self);
  popup_set_switcher_list (SHELL_SWITCHER_POPUP (self), SHELL_SWITCHER_LIST (self->app_switcher));
  return self;
}

/* Window switcher */

#define SHELL_TYPE_SWITCHER_WINDOW_ICON (shell_switcher_window_icon_get_type ())
G_DECLARE_FINAL_TYPE (ShellSwitcherWindowIcon, shell_switcher_window_icon,
                      SHELL, SWITCHER_WINDOW_ICON, StBoxLayout)

struct _ShellSwitcherWindowIcon
{
  StBoxLayout parent_instance;

  MetaWindow *window;
  ClutterActor *label;
};

G_DEFINE_FINAL_TYPE (ShellSwitcherWindowIcon, shell_switcher_window_icon, ST_TYPE_BOX_LAYOUT)

static void
shell_switcher_window_icon_dispose (GObject *object)
{
  g_clear_object (&SHELL_SWITCHER_WINDOW_ICON (object)->window);

  G_OBJECT_CLASS (shell_switcher_window_icon_parent_class)->dispose (object);
}

static void
shell_switcher_window_icon_class_init (ShellSwitcherWindowIconClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_switcher_window_icon_dispose;
}

static void
shell_switcher_window_icon_init (ShellSwitcherWindowIcon *self)
{
}

static ClutterActor *
create_app_icon (ShellApp *app, int size)
{
  ClutterActor *icon = app
    ? shell_app_create_icon_texture (app, size)
    : g_object_new (ST_TYPE_ICON, "icon-name", "application-x-executable", "icon-size", size, NULL);

  g_object_set (icon,
                "x-expand", TRUE, "y-expand", TRUE,
                "x-align", CLUTTER_ACTOR_ALIGN_END, "y-align", CLUTTER_ACTOR_ALIGN_END,
                NULL);
  return icon;
}

static ShellSwitcherWindowIcon *
switcher_window_icon_new (MetaWindow *window, int mode)
{
  ShellSwitcherWindowIcon *self = g_object_new (SHELL_TYPE_SWITCHER_WINDOW_ICON,
                                                "style-class", "alt-tab-app",
                                                "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                                NULL);
  ClutterActor *window_actor = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
  ShellApp *app = shell_window_tracker_get_window_app (shell_window_tracker_get_default (), window);
  ClutterActor *icon = g_object_new (ST_TYPE_WIDGET, "layout-manager", clutter_bin_layout_new (), NULL);
  int scale = shell_global_get_scale_factor (shell_global_get ());
  int size;

  self->window = g_object_ref (window);
  clutter_actor_add_child (CLUTTER_ACTOR (self), icon);
  self->label = g_object_new (ST_TYPE_LABEL, "text", meta_window_get_title (window), NULL);

  switch (mode)
    {
    case APP_ICON_MODE_THUMBNAIL_ONLY:
      size = WINDOW_PREVIEW_SIZE;
      if (window_actor)
        clutter_actor_add_child (icon, create_window_clone (window_actor, size * scale));
      break;
    case APP_ICON_MODE_BOTH:
      size = WINDOW_PREVIEW_SIZE;
      if (window_actor)
        clutter_actor_add_child (icon, create_window_clone (window_actor, size * scale));
      if (app)
        clutter_actor_add_child (icon, create_app_icon (app, APP_ICON_SIZE_SMALL));
      break;
    case APP_ICON_MODE_APP_ICON_ONLY:
    default:
      size = APP_ICON_SIZE;
      clutter_actor_add_child (icon, create_app_icon (app, size));
      break;
    }

  clutter_actor_set_size (icon, size * scale, size * scale);
  g_clear_object (&app);
  return self;
}

#define SHELL_TYPE_WINDOW_SWITCHER (shell_window_switcher_get_type ())
G_DECLARE_FINAL_TYPE (ShellWindowSwitcher, shell_window_switcher, SHELL, WINDOW_SWITCHER, ShellSwitcherList)

struct _ShellWindowSwitcher
{
  ShellSwitcherList parent_instance;

  ClutterActor *label;
  GPtrArray *icons; /* ShellSwitcherWindowIcon */
};

G_DEFINE_FINAL_TYPE (ShellWindowSwitcher, shell_window_switcher, SHELL_TYPE_SWITCHER_LIST)

static void
window_switcher_get_preferred_height (ClutterActor *actor,
                                      float         for_width,
                                      float        *min_p,
                                      float        *nat_p)
{
  ShellWindowSwitcher *self = SHELL_WINDOW_SWITCHER (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float spacing = st_theme_node_get_padding (node, ST_SIDE_BOTTOM);
  float label_min, label_nat;

  CLUTTER_ACTOR_CLASS (shell_window_switcher_parent_class)->get_preferred_height (actor, for_width,
                                                                                  min_p, nat_p);
  clutter_actor_get_preferred_height (self->label, -1, &label_min, &label_nat);
  *min_p += label_min + spacing;
  *nat_p += label_nat + spacing;
}

static void
window_switcher_allocate (ClutterActor *actor, const ClutterActorBox *box)
{
  ShellWindowSwitcher *self = SHELL_WINDOW_SWITCHER (actor);
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  float label_height = clutter_actor_get_height (self->label);
  float total_label_height = label_height + st_theme_node_get_padding (node, ST_SIDE_BOTTOM);
  ClutterActorBox content_box, list_box = *box, child_box;

  st_theme_node_get_content_box (node, box, &content_box);

  /* The list above the label */
  list_box.y2 -= total_label_height;
  CLUTTER_ACTOR_CLASS (shell_window_switcher_parent_class)->allocate (actor, &list_box);
  clutter_actor_set_allocation (actor, box);

  child_box.x1 = content_box.x1;
  child_box.x2 = content_box.x2;
  child_box.y2 = content_box.y2;
  child_box.y1 = child_box.y2 - label_height;
  clutter_actor_allocate (self->label, &child_box);
}

static void
window_switcher_highlight (ShellSwitcherList *list, int index, gboolean just_outline)
{
  ShellWindowSwitcher *self = SHELL_WINDOW_SWITCHER (list);

  SHELL_SWITCHER_LIST_CLASS (shell_window_switcher_parent_class)->highlight (list, index, just_outline);

  if (index < 0 || index >= (int) self->icons->len)
    st_label_set_text (ST_LABEL (self->label), "");
  else
    st_label_set_text (ST_LABEL (self->label),
                       st_label_get_text (ST_LABEL (SHELL_SWITCHER_WINDOW_ICON (
                         g_ptr_array_index (self->icons, index))->label)));
}

static void
on_window_unmanaged (MetaWindow *window, ShellWindowSwitcher *self)
{
  for (guint i = 0; i < self->icons->len; i++)
    {
      if (SHELL_SWITCHER_WINDOW_ICON (g_ptr_array_index (self->icons, i))->window == window)
        {
          g_ptr_array_remove_index (self->icons, i);
          switcher_list_remove_item (SHELL_SWITCHER_LIST (self), i);
          return;
        }
    }
}

static void
shell_window_switcher_dispose (GObject *object)
{
  g_clear_pointer (&SHELL_WINDOW_SWITCHER (object)->icons, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_window_switcher_parent_class)->dispose (object);
}

static void
shell_window_switcher_class_init (ShellWindowSwitcherClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = shell_window_switcher_dispose;
  actor_class->get_preferred_height = window_switcher_get_preferred_height;
  actor_class->allocate = window_switcher_allocate;
  SHELL_SWITCHER_LIST_CLASS (klass)->highlight = window_switcher_highlight;
}

static void
shell_window_switcher_init (ShellWindowSwitcher *self)
{
  self->icons = g_ptr_array_new ();
}

static ShellWindowSwitcher *
window_switcher_new (GPtrArray *windows, int mode)
{
  ShellWindowSwitcher *self = g_object_new (SHELL_TYPE_WINDOW_SWITCHER, NULL);

  switcher_list_set_square_items (SHELL_SWITCHER_LIST (self), TRUE);
  self->label = g_object_new (ST_TYPE_LABEL,
                              "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->label);

  for (guint i = 0; i < windows->len; i++)
    {
      ShellSwitcherWindowIcon *icon = switcher_window_icon_new (g_ptr_array_index (windows, i), mode);

      switcher_list_add_item (SHELL_SWITCHER_LIST (self), CLUTTER_ACTOR (icon), icon->label);
      g_ptr_array_add (self->icons, icon);
      g_signal_connect_object (icon->window, "unmanaged", G_CALLBACK (on_window_unmanaged), self, 0);
    }
  return self;
}

struct _ShellWindowSwitcherPopup
{
  ShellSwitcherPopup parent_instance;

  ShellWindowSwitcher *window_switcher;
};

G_DEFINE_FINAL_TYPE (ShellWindowSwitcherPopup, shell_window_switcher_popup, SHELL_TYPE_SWITCHER_POPUP)

static MetaWindow *
window_popup_get_window (ShellWindowSwitcherPopup *self, int index)
{
  GPtrArray *icons = self->window_switcher->icons;

  if (index < 0 || index >= (int) icons->len)
    return NULL;
  return SHELL_SWITCHER_WINDOW_ICON (g_ptr_array_index (icons, index))->window;
}

static gboolean
window_popup_key_press_handler (ShellSwitcherPopup *popup, guint keysym, guint action)
{
  ShellWindowSwitcherPopup *self = SHELL_WINDOW_SWITCHER_POPUP (popup);
  gboolean rtl = shell_util_is_rtl (NULL);

  if (action == META_KEYBINDING_ACTION_SWITCH_WINDOWS)
    popup_select (popup, popup_next (popup));
  else if (action == META_KEYBINDING_ACTION_SWITCH_WINDOWS_BACKWARD)
    popup_select (popup, popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Left)
    popup_select (popup, rtl ? popup_next (popup) : popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Right)
    popup_select (popup, rtl ? popup_previous (popup) : popup_next (popup));
  else if (keysym == CLUTTER_KEY_w || keysym == CLUTTER_KEY_W || keysym == CLUTTER_KEY_F4)
    {
      MetaWindow *window = window_popup_get_window (self, POPUP_PRIV (popup)->selected_index);

      if (window && !window_is_closing (window))
        meta_window_delete (window, shell_global_get_current_time (shell_global_get ()));
    }
  else
    return CLUTTER_EVENT_PROPAGATE;

  return CLUTTER_EVENT_STOP;
}

static void
window_popup_finish (ShellSwitcherPopup *popup, guint32 timestamp)
{
  MetaWindow *window = window_popup_get_window (SHELL_WINDOW_SWITCHER_POPUP (popup),
                                                POPUP_PRIV (popup)->selected_index);

  if (window)
    activate_window (window, 0);

  SHELL_SWITCHER_POPUP_CLASS (shell_window_switcher_popup_parent_class)->finish (popup, timestamp);
}

static void
shell_window_switcher_popup_class_init (ShellWindowSwitcherPopupClass *klass)
{
  ShellSwitcherPopupClass *popup_class = SHELL_SWITCHER_POPUP_CLASS (klass);

  popup_class->key_press_handler = window_popup_key_press_handler;
  popup_class->finish = window_popup_finish;
}

static void
shell_window_switcher_popup_init (ShellWindowSwitcherPopup *self)
{
}

/**
 * shell_window_switcher_popup_new:
 *
 * Returns: (transfer none): the window switcher popup, in the UI
 */
ShellWindowSwitcherPopup *
shell_window_switcher_popup_new (void)
{
  ShellWindowSwitcherPopup *self = g_object_new (SHELL_TYPE_WINDOW_SWITCHER_POPUP, NULL);
  g_autoptr (GSettings) settings = g_settings_new ("io.github.bagel55.Nitronic.Shell.window-switcher");
  g_autoptr (GPtrArray) windows =
    get_windows (current_workspace_if ("io.github.bagel55.Nitronic.Shell.window-switcher"));

  self->window_switcher = window_switcher_new (windows, g_settings_get_enum (settings, "app-icon-mode"));
  popup_set_switcher_list (SHELL_SWITCHER_POPUP (self), SHELL_SWITCHER_LIST (self->window_switcher));
  return self;
}

/* Cyclers: no popup, the selected window itself is raised and outlined */

#define SHELL_TYPE_CYCLER_HIGHLIGHT (shell_cycler_highlight_get_type ())
G_DECLARE_FINAL_TYPE (ShellCyclerHighlight, shell_cycler_highlight, SHELL, CYCLER_HIGHLIGHT, StWidget)

struct _ShellCyclerHighlight
{
  StWidget parent_instance;

  MetaWindow *window;
  ClutterActor *clone;
  ClutterActor *highlight;
};

G_DEFINE_FINAL_TYPE (ShellCyclerHighlight, shell_cycler_highlight, ST_TYPE_WIDGET)

static void
cycler_highlight_size_changed (ShellCyclerHighlight *self)
{
  MtkRectangle buffer_rect, rect;

  meta_window_get_buffer_rect (self->window, &buffer_rect);
  meta_window_get_frame_rect (self->window, &rect);
  clutter_actor_set_size (self->highlight, rect.width, rect.height);
  clutter_actor_set_position (self->highlight, rect.x - buffer_rect.x, rect.y - buffer_rect.y);
  clutter_actor_show (self->highlight);
}

static void
cycler_highlight_set_window (ShellCyclerHighlight *self, MetaWindow *window)
{
  ClutterActor *source = clutter_clone_get_source (CLUTTER_CLONE (self->clone));
  ClutterActor *window_actor;

  if (self->window == window)
    return;

  if (self->window)
    g_signal_handlers_disconnect_by_data (self->window, self);
  g_set_object (&self->window, window);

  if (source && META_IS_WINDOW_ACTOR (source))
    meta_window_actor_sync_visibility (META_WINDOW_ACTOR (source));

  window_actor = window ? CLUTTER_ACTOR (meta_window_get_compositor_private (window)) : NULL;
  if (window_actor)
    clutter_actor_hide (window_actor);
  clutter_clone_set_source (CLUTTER_CLONE (self->clone), window_actor);

  if (window)
    {
      cycler_highlight_size_changed (self);
      g_signal_connect_object (window, "size-changed",
                               G_CALLBACK (cycler_highlight_size_changed), self, G_CONNECT_SWAPPED);
    }
  else
    {
      clutter_actor_set_size (self->highlight, 0, 0);
      clutter_actor_hide (self->highlight);
    }
}

static void
cycler_highlight_destroy (ClutterActor *actor)
{
  ShellCyclerHighlight *self = SHELL_CYCLER_HIGHLIGHT (actor);

  /* Destroy can run twice; the children are gone after the first */
  if (self->clone)
    cycler_highlight_set_window (self, NULL);
  self->clone = NULL;
  self->highlight = NULL;

  CLUTTER_ACTOR_CLASS (shell_cycler_highlight_parent_class)->destroy (actor);
}

static void
shell_cycler_highlight_class_init (ShellCyclerHighlightClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = cycler_highlight_destroy;
}

static void
shell_cycler_highlight_init (ShellCyclerHighlight *self)
{
  ClutterConstraint *constraint = clutter_bind_constraint_new (NULL, CLUTTER_BIND_ALL, 0);

  clutter_actor_set_layout_manager (CLUTTER_ACTOR (self), clutter_bin_layout_new ());
  self->clone = clutter_clone_new (NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->clone);
  self->highlight = g_object_new (ST_TYPE_WIDGET, "style-class", "cycler-highlight", NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->highlight);

  g_object_bind_property (self->clone, "source", constraint, "source", G_BINDING_DEFAULT);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self), constraint);
}

struct _ShellCyclerPopup
{
  ShellSwitcherPopup parent_instance;

  gboolean group;
  GPtrArray *windows;
  ShellCyclerHighlight *highlight;
};

G_DEFINE_FINAL_TYPE (ShellCyclerPopup, shell_cycler_popup, SHELL_TYPE_SWITCHER_POPUP)

enum
{
  CYCLER_UNMINIMIZING,
  CYCLER_MOVE_WINDOW,
  CYCLER_N_SIGNALS
};

static guint cycler_signals[CYCLER_N_SIGNALS];

static int
cycler_get_n_items (ShellSwitcherPopup *popup)
{
  return SHELL_CYCLER_POPUP (popup)->windows->len;
}

static void
cycler_select (ShellSwitcherPopup *popup, int n)
{
  ShellCyclerPopup *self = SHELL_CYCLER_POPUP (popup);
  ClutterActor *window_group = shell_global_get_window_group (shell_global_get ());

  POPUP_PRIV (popup)->selected_index = n;
  if (n < 0 || n >= (int) self->windows->len)
    return;

  cycler_highlight_set_window (self->highlight, g_ptr_array_index (self->windows, n));
  clutter_actor_set_child_above_sibling (window_group, CLUTTER_ACTOR (self->highlight), NULL);
}

static gboolean
cycler_key_press_handler (ShellSwitcherPopup *popup, guint keysym, guint action)
{
  ShellCyclerPopup *self = SHELL_CYCLER_POPUP (popup);
  guint next = self->group ? META_KEYBINDING_ACTION_CYCLE_GROUP : META_KEYBINDING_ACTION_CYCLE_WINDOWS;
  guint prev = self->group ? META_KEYBINDING_ACTION_CYCLE_GROUP_BACKWARD
                           : META_KEYBINDING_ACTION_CYCLE_WINDOWS_BACKWARD;

  if (action == next)
    popup_select (popup, popup_next (popup));
  else if (action == prev)
    popup_select (popup, popup_previous (popup));
  else
    return CLUTTER_EVENT_PROPAGATE;

  return CLUTTER_EVENT_STOP;
}

static void
cycler_finish (ShellSwitcherPopup *popup, guint32 timestamp)
{
  ShellCyclerPopup *self = SHELL_CYCLER_POPUP (popup);
  int index = POPUP_PRIV (popup)->selected_index;
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *active, *workspace;
  MetaWindow *window;
  gboolean minimized = FALSE;

  if (index < 0 || index >= (int) self->windows->len)
    {
      SHELL_SWITCHER_POPUP_CLASS (shell_cycler_popup_parent_class)->finish (popup, timestamp);
      return;
    }

  window = g_ptr_array_index (self->windows, index);
  workspace = meta_window_get_workspace (window);
  active = meta_workspace_manager_get_active_workspace (manager);

  g_object_get (window, "minimized", &minimized, NULL);
  if (minimized)
    {
      g_signal_emit (self, cycler_signals[CYCLER_UNMINIMIZING], 0, window);
      meta_window_unminimize (window);
    }

  if (active == workspace || !workspace)
    {
      activate_window (window, 0);
    }
  else
    {
      /* Activated here rather than sliding in with its workspace, then
       * moved back there */
      meta_workspace_activate_with_focus (active, window, shell_global_get_current_time (shell_global_get ()));
      g_signal_emit (self, cycler_signals[CYCLER_MOVE_WINDOW], 0, window, workspace);
    }

  SHELL_SWITCHER_POPUP_CLASS (shell_cycler_popup_parent_class)->finish (popup, timestamp);
}

static void
cycler_destroy (ClutterActor *actor)
{
  ShellCyclerPopup *self = SHELL_CYCLER_POPUP (actor);

  if (self->highlight)
    clutter_actor_destroy (CLUTTER_ACTOR (g_steal_pointer (&self->highlight)));
  g_clear_pointer (&self->windows, g_ptr_array_unref);

  CLUTTER_ACTOR_CLASS (shell_cycler_popup_parent_class)->destroy (actor);
}

static void
shell_cycler_popup_class_init (ShellCyclerPopupClass *klass)
{
  ShellSwitcherPopupClass *popup_class = SHELL_SWITCHER_POPUP_CLASS (klass);

  CLUTTER_ACTOR_CLASS (klass)->destroy = cycler_destroy;
  popup_class->get_n_items = cycler_get_n_items;
  popup_class->select = cycler_select;
  popup_class->key_press_handler = cycler_key_press_handler;
  popup_class->finish = cycler_finish;

  /**
   * ShellCyclerPopup::unminimizing:
   * @window: the chosen window, about to unminimize
   */
  cycler_signals[CYCLER_UNMINIMIZING] =
    g_signal_new ("unminimizing", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, META_TYPE_WINDOW);
  /**
   * ShellCyclerPopup::move-window:
   * @window: the chosen window, activated on the active workspace
   * @workspace: its own workspace, to move it back to
   */
  cycler_signals[CYCLER_MOVE_WINDOW] =
    g_signal_new ("move-window", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 2, META_TYPE_WINDOW, META_TYPE_WORKSPACE);
}

static void
shell_cycler_popup_init (ShellCyclerPopup *self)
{
}

static ShellCyclerPopup *
cycler_popup_new (gboolean group)
{
  ShellCyclerPopup *self = g_object_new (SHELL_TYPE_CYCLER_POPUP, NULL);

  self->group = group;
  if (group)
    {
      ShellApp *app = shell_window_tracker_get_focus_app (shell_window_tracker_get_default ());
      MetaWorkspace *workspace = current_workspace_if ("io.github.bagel55.Nitronic.Shell.app-switcher");
      GSList *windows = app ? shell_app_get_windows (app) : NULL;

      self->windows = g_ptr_array_new_with_free_func (g_object_unref);
      for (GSList *l = windows; l; l = l->next)
        if (!workspace || meta_window_located_on_workspace (l->data, workspace))
          g_ptr_array_add (self->windows, g_object_ref (l->data));
      g_slist_free (windows);   /* app is borrowed from the tracker */
    }
  else
    {
      self->windows = get_windows (current_workspace_if ("io.github.bagel55.Nitronic.Shell.window-switcher"));
    }

  self->highlight = g_object_new (SHELL_TYPE_CYCLER_HIGHLIGHT, NULL);
  clutter_actor_add_child (shell_global_get_window_group (shell_global_get ()),
                           CLUTTER_ACTOR (self->highlight));

  /* Nothing to show; an empty list keeps the popup's layout happy */
  popup_set_switcher_list (SHELL_SWITCHER_POPUP (self),
                           g_object_new (SHELL_TYPE_SWITCHER_LIST, NULL));
  return self;
}

/**
 * shell_cycler_popup_new_for_windows:
 *
 * Returns: (transfer none): cycles through the windows, in the UI
 */
ShellCyclerPopup *
shell_cycler_popup_new_for_windows (void)
{
  return cycler_popup_new (FALSE);
}

/**
 * shell_cycler_popup_new_for_group:
 *
 * Returns: (transfer none): cycles through the focused app's windows, in the UI
 */
ShellCyclerPopup *
shell_cycler_popup_new_for_group (void)
{
  return cycler_popup_new (TRUE);
}

/* Display switcher */

typedef struct
{
  const char *icon;
  const char *label;
  MetaMonitorSwitchConfigType config;
} MonitorItem;

struct _ShellSwitchMonitorPopup
{
  ShellSwitcherPopup parent_instance;

  GArray *items;
};

G_DEFINE_FINAL_TYPE (ShellSwitchMonitorPopup, shell_switch_monitor_popup, SHELL_TYPE_SWITCHER_POPUP)

static MetaMonitorManager *
get_monitor_manager (void)
{
  return meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));
}

static gboolean
monitor_popup_show (ShellSwitcherPopup *popup, gboolean backward, const char *binding, guint mask)
{
  if (!meta_monitor_manager_can_switch_config (get_monitor_manager ()))
    return FALSE;

  return SHELL_SWITCHER_POPUP_CLASS (shell_switch_monitor_popup_parent_class)->show_popup (popup, backward,
                                                                                         binding, mask);
}

static void
monitor_popup_initial_selection (ShellSwitcherPopup *popup, gboolean backward, const char *binding)
{
  int current = meta_monitor_manager_get_switch_config (get_monitor_manager ());

  popup_select (popup, mod (current + 1, popup_n_items (popup)));
}

static gboolean
monitor_popup_key_press_handler (ShellSwitcherPopup *popup, guint keysym, guint action)
{
  if (action == META_KEYBINDING_ACTION_SWITCH_MONITOR)
    popup_select (popup, popup_next (popup));
  else if (keysym == CLUTTER_KEY_Left)
    popup_select (popup, popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Right)
    popup_select (popup, popup_next (popup));
  else
    return CLUTTER_EVENT_PROPAGATE;

  return CLUTTER_EVENT_STOP;
}

static void
monitor_popup_finish (ShellSwitcherPopup *popup, guint32 timestamp)
{
  ShellSwitchMonitorPopup *self = SHELL_SWITCH_MONITOR_POPUP (popup);
  int index = POPUP_PRIV (popup)->selected_index;
  MetaMonitorSwitchConfigType config = META_MONITOR_SWITCH_CONFIG_UNKNOWN;

  if (index >= 0 && index < (int) self->items->len)
    config = g_array_index (self->items, MonitorItem, index).config;

  SHELL_SWITCHER_POPUP_CLASS (shell_switch_monitor_popup_parent_class)->finish (popup, timestamp);

  if (config != META_MONITOR_SWITCH_CONFIG_UNKNOWN)
    meta_monitor_manager_switch_config (get_monitor_manager (), config);
}

static void
monitor_popup_destroy (ClutterActor *actor)
{
  g_clear_pointer (&SHELL_SWITCH_MONITOR_POPUP (actor)->items, g_array_unref);

  CLUTTER_ACTOR_CLASS (shell_switch_monitor_popup_parent_class)->destroy (actor);
}

static void
shell_switch_monitor_popup_class_init (ShellSwitchMonitorPopupClass *klass)
{
  ShellSwitcherPopupClass *popup_class = SHELL_SWITCHER_POPUP_CLASS (klass);

  CLUTTER_ACTOR_CLASS (klass)->destroy = monitor_popup_destroy;
  popup_class->show_popup = monitor_popup_show;
  popup_class->initial_selection = monitor_popup_initial_selection;
  popup_class->key_press_handler = monitor_popup_key_press_handler;
  popup_class->finish = monitor_popup_finish;
}

static void
shell_switch_monitor_popup_init (ShellSwitchMonitorPopup *self)
{
}

static ClutterActor *
make_icon_box (ClutterActor *icon, const char *text, ClutterActor **label_out)
{
  ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "alt-tab-app",
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    NULL);
  ClutterActor *label = g_object_new (ST_TYPE_LABEL,
                                      "text", text,
                                      "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                      NULL);

  clutter_actor_add_child (box, icon);
  clutter_actor_add_child (box, label);
  *label_out = label;
  return box;
}

/**
 * shell_switch_monitor_popup_new:
 *
 * Returns: (transfer none): the display layout switcher, in the UI
 */
ShellSwitchMonitorPopup *
shell_switch_monitor_popup_new (void)
{
  ShellSwitchMonitorPopup *self = g_object_new (SHELL_TYPE_SWITCH_MONITOR_POPUP, NULL);
  ShellSwitcherList *list = g_object_new (SHELL_TYPE_SWITCHER_LIST, NULL);
  gboolean builtin = FALSE;
  MonitorItem items[] = {
    /* Translators: this is for display mirroring i.e. cloning.
     * Try to keep it under around 15 characters.
     */
    { "shell-display-mirror-symbolic", N_("Mirror"), META_MONITOR_SWITCH_CONFIG_ALL_MIRROR },
    /* Translators: this is for the desktop spanning displays.
     * Try to keep it under around 15 characters.
     */
    { "shell-display-extend-all-symbolic", N_("Join Displays"), META_MONITOR_SWITCH_CONFIG_ALL_LINEAR },
    /* Translators: this is for using only external displays.
     * Try to keep it under around 15 characters.
     */
    { "shell-display-external-only-symbolic", N_("External Only"), META_MONITOR_SWITCH_CONFIG_EXTERNAL },
    /* Translators: this is for using only the laptop display.
     * Try to keep it under around 15 characters.
     */
    { "shell-display-built-in-only-symbolic", N_("Built-in Only"), META_MONITOR_SWITCH_CONFIG_BUILTIN },
  };

  g_object_get (get_monitor_manager (), "has-builtin-panel", &builtin, NULL);
  self->items = g_array_new (FALSE, FALSE, sizeof (MonitorItem));
  g_array_append_vals (self->items, items, builtin ? 4 : 2);

  switcher_list_set_square_items (list, TRUE);
  for (guint i = 0; i < self->items->len; i++)
    {
      MonitorItem *item = &g_array_index (self->items, MonitorItem, i);
      ClutterActor *icon = g_object_new (ST_TYPE_ICON,
                                         "icon-name", item->icon,
                                         "icon-size", APP_ICON_SIZE,
                                         NULL);
      ClutterActor *label, *box = make_icon_box (icon, _(item->label), &label);

      switcher_list_add_item (list, box, label);
    }

  popup_set_switcher_list (SHELL_SWITCHER_POPUP (self), list);
  return self;
}

/* Input source switcher */

struct _ShellInputSourcePopup
{
  ShellSwitcherPopup parent_instance;

  guint action;
  guint action_backward;
};

G_DEFINE_FINAL_TYPE (ShellInputSourcePopup, shell_input_source_popup, SHELL_TYPE_SWITCHER_POPUP)

enum
{
  INPUT_SOURCE_SELECTED,
  INPUT_SOURCE_N_SIGNALS
};

static guint input_source_signals[INPUT_SOURCE_N_SIGNALS];

static gboolean
input_source_key_press_handler (ShellSwitcherPopup *popup, guint keysym, guint action)
{
  ShellInputSourcePopup *self = SHELL_INPUT_SOURCE_POPUP (popup);

  if (action == self->action)
    popup_select (popup, popup_next (popup));
  else if (action == self->action_backward)
    popup_select (popup, popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Left)
    popup_select (popup, popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Right)
    popup_select (popup, popup_next (popup));
  else
    return CLUTTER_EVENT_PROPAGATE;

  return CLUTTER_EVENT_STOP;
}

static void
input_source_finish (ShellSwitcherPopup *popup, guint32 timestamp)
{
  int index = POPUP_PRIV (popup)->selected_index;

  g_object_ref (popup);
  SHELL_SWITCHER_POPUP_CLASS (shell_input_source_popup_parent_class)->finish (popup, timestamp);
  g_signal_emit (popup, input_source_signals[INPUT_SOURCE_SELECTED], 0, index);
  g_object_unref (popup);
}

static void
shell_input_source_popup_class_init (ShellInputSourcePopupClass *klass)
{
  ShellSwitcherPopupClass *popup_class = SHELL_SWITCHER_POPUP_CLASS (klass);

  popup_class->key_press_handler = input_source_key_press_handler;
  popup_class->finish = input_source_finish;

  /**
   * ShellInputSourcePopup::selected:
   * @index: the chosen input source
   */
  input_source_signals[INPUT_SOURCE_SELECTED] =
    g_signal_new ("selected", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
}

static void
shell_input_source_popup_init (ShellInputSourcePopup *self)
{
}

/**
 * shell_input_source_popup_new:
 * @short_names: (array zero-terminated=1): the sources' symbols
 * @display_names: (array zero-terminated=1): the sources' names
 * @action: the keybinding action going forward
 * @action_backward: the keybinding action going backward
 *
 * Returns: (transfer none): the input source switcher, in the UI; it emits
 *   ::selected with the chosen source
 */
ShellInputSourcePopup *
shell_input_source_popup_new (const char * const *short_names,
                              const char * const *display_names,
                              guint               action,
                              guint               action_backward)
{
  ShellInputSourcePopup *self = g_object_new (SHELL_TYPE_INPUT_SOURCE_POPUP, NULL);
  ShellSwitcherList *list = g_object_new (SHELL_TYPE_SWITCHER_LIST, NULL);

  self->action = action;
  self->action_backward = action_backward;
  switcher_list_set_square_items (list, TRUE);

  for (guint i = 0; short_names && short_names[i] && display_names && display_names[i]; i++)
    {
      ClutterActor *box = g_object_new (ST_TYPE_BOX_LAYOUT,
                                        "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                        NULL);
      ClutterActor *symbol = g_object_new (ST_TYPE_LABEL,
                                           "text", short_names[i],
                                           "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                           "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                           NULL);
      ClutterActor *bin = g_object_new (ST_TYPE_BIN,
                                        "style-class", "input-source-switcher-symbol",
                                        "child", symbol,
                                        NULL);
      ClutterActor *text = g_object_new (ST_TYPE_LABEL,
                                         "text", display_names[i],
                                         "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                         NULL);

      clutter_actor_add_child (box, bin);
      clutter_actor_add_child (box, text);
      switcher_list_add_item (list, box, text);
    }

  popup_set_switcher_list (SHELL_SWITCHER_POPUP (self), list);
  return self;
}

/* Ctrl+Alt+Tab */

#define POPUP_APPICON_SIZE 96

typedef struct
{
  ClutterActor *root;  /* weak, NULL for windows */
  ClutterActor *proxy;
  char *name;
  char *icon_name;
  ClutterActor *icon_actor;
  ShellCtrlAltTabSortGroup sort_group;
  ShellCtrlAltTabFocusFunc focus_func;
  gpointer user_data;
  GDestroyNotify destroy;
  MetaWindow *window;
  gatomicrefcount ref_count;
} CtrlAltTabItem;

static CtrlAltTabItem *
item_ref (CtrlAltTabItem *item)
{
  g_atomic_ref_count_inc (&item->ref_count);
  return item;
}

static void
item_unref (CtrlAltTabItem *item)
{
  if (!g_atomic_ref_count_dec (&item->ref_count))
    return;

  if (item->destroy)
    item->destroy (item->user_data);
  g_free (item->name);
  g_free (item->icon_name);
  g_clear_object (&item->icon_actor);
  g_clear_object (&item->window);
  g_clear_object (&item->proxy);
  g_free (item);
}

struct _ShellCtrlAltTabManager
{
  GObject parent_instance;

  GPtrArray *items; /* CtrlAltTabItem */
  ClutterActor *popup;
};

G_DEFINE_FINAL_TYPE (ShellCtrlAltTabManager, shell_ctrl_alt_tab_manager, G_TYPE_OBJECT)

static void
focus_item (CtrlAltTabItem *item, guint32 timestamp)
{
  if (item->window)
    activate_window (item->window, timestamp);
  else if (item->focus_func)
    item->focus_func (timestamp, item->user_data);
  else if (item->root && ST_IS_WIDGET (item->root))
    st_widget_navigate_focus (ST_WIDGET (item->root), NULL, ST_DIR_TAB_FORWARD, FALSE);
}

/* CtrlAltTabPopup */

#define SHELL_TYPE_CTRL_ALT_TAB_POPUP (shell_ctrl_alt_tab_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellCtrlAltTabPopup, shell_ctrl_alt_tab_popup,
                      SHELL, CTRL_ALT_TAB_POPUP, ShellSwitcherPopup)

struct _ShellCtrlAltTabPopup
{
  ShellSwitcherPopup parent_instance;

  GPtrArray *items;
};

G_DEFINE_FINAL_TYPE (ShellCtrlAltTabPopup, shell_ctrl_alt_tab_popup, SHELL_TYPE_SWITCHER_POPUP)

static gboolean
cat_popup_key_press_handler (ShellSwitcherPopup *popup, guint keysym, guint action)
{
  if (action == META_KEYBINDING_ACTION_SWITCH_PANELS)
    popup_select (popup, popup_next (popup));
  else if (action == META_KEYBINDING_ACTION_SWITCH_PANELS_BACKWARD)
    popup_select (popup, popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Left)
    popup_select (popup, popup_previous (popup));
  else if (keysym == CLUTTER_KEY_Right)
    popup_select (popup, popup_next (popup));
  else
    return CLUTTER_EVENT_PROPAGATE;

  return CLUTTER_EVENT_STOP;
}

static void
cat_popup_finish (ShellSwitcherPopup *popup, guint32 timestamp)
{
  ShellCtrlAltTabPopup *self = SHELL_CTRL_ALT_TAB_POPUP (popup);
  int index = POPUP_PRIV (popup)->selected_index;
  CtrlAltTabItem *item = NULL;

  if (index >= 0 && index < (int) self->items->len)
    item = item_ref (g_ptr_array_index (self->items, index));

  SHELL_SWITCHER_POPUP_CLASS (shell_ctrl_alt_tab_popup_parent_class)->finish (popup, timestamp);

  if (item)
    {
      focus_item (item, timestamp);
      item_unref (item);
    }
}

static void
cat_popup_destroy (ClutterActor *actor)
{
  g_clear_pointer (&SHELL_CTRL_ALT_TAB_POPUP (actor)->items, g_ptr_array_unref);

  CLUTTER_ACTOR_CLASS (shell_ctrl_alt_tab_popup_parent_class)->destroy (actor);
}

static void
shell_ctrl_alt_tab_popup_class_init (ShellCtrlAltTabPopupClass *klass)
{
  ShellSwitcherPopupClass *popup_class = SHELL_SWITCHER_POPUP_CLASS (klass);

  CLUTTER_ACTOR_CLASS (klass)->destroy = cat_popup_destroy;
  popup_class->key_press_handler = cat_popup_key_press_handler;
  popup_class->finish = cat_popup_finish;
}

static void
shell_ctrl_alt_tab_popup_init (ShellCtrlAltTabPopup *self)
{
}

static ShellCtrlAltTabPopup *
ctrl_alt_tab_popup_new (GPtrArray *items)
{
  ShellCtrlAltTabPopup *self = g_object_new (SHELL_TYPE_CTRL_ALT_TAB_POPUP, NULL);
  ShellSwitcherList *list = g_object_new (SHELL_TYPE_SWITCHER_LIST, NULL);

  self->items = g_ptr_array_ref (items);
  switcher_list_set_square_items (list, TRUE);

  for (guint i = 0; i < items->len; i++)
    {
      CtrlAltTabItem *item = g_ptr_array_index (items, i);
      ClutterActor *icon = item->icon_actor
        ? g_object_ref (item->icon_actor)
        : g_object_new (ST_TYPE_ICON, "icon-name", item->icon_name, "icon-size", POPUP_APPICON_SIZE, NULL);
      ClutterActor *label, *box = make_icon_box (icon, item->name, &label);

      if (item->icon_actor)
        g_object_unref (icon);
      switcher_list_add_item (list, box, label);
    }

  popup_set_switcher_list (SHELL_SWITCHER_POPUP (self), list);
  return self;
}

static void
on_root_destroyed (ClutterActor *root, ShellCtrlAltTabManager *self)
{
  shell_ctrl_alt_tab_manager_remove_group (self, root);
}

static void
focus_windows (guint32 timestamp, gpointer data)
{
  meta_display_focus_default_window (shell_global_get_display (shell_global_get ()), timestamp);
}

static void
shell_ctrl_alt_tab_manager_finalize (GObject *object)
{
  g_ptr_array_unref (SHELL_CTRL_ALT_TAB_MANAGER (object)->items);

  G_OBJECT_CLASS (shell_ctrl_alt_tab_manager_parent_class)->finalize (object);
}

static void
shell_ctrl_alt_tab_manager_class_init (ShellCtrlAltTabManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_ctrl_alt_tab_manager_finalize;
}

static void
shell_ctrl_alt_tab_manager_init (ShellCtrlAltTabManager *self)
{
  self->items = g_ptr_array_new_with_free_func ((GDestroyNotify) item_unref);
}

/**
 * shell_ctrl_alt_tab_manager_get_default:
 *
 * Returns: (transfer none): the Ctrl+Alt+Tab manager
 */
ShellCtrlAltTabManager *
shell_ctrl_alt_tab_manager_get_default (void)
{
  static ShellCtrlAltTabManager *manager;

  if (!manager)
    {
      manager = g_object_new (SHELL_TYPE_CTRL_ALT_TAB_MANAGER, NULL);
      shell_ctrl_alt_tab_manager_add_group_full (manager,
                                                 shell_global_get_window_group (shell_global_get ()),
                                                 _("Windows"), "shell-focus-windows-symbolic",
                                                 SHELL_CTRL_ALT_TAB_SORT_GROUP_TOP, NULL,
                                                 focus_windows, NULL, NULL);
    }
  return manager;
}

/**
 * shell_ctrl_alt_tab_manager_add_group:
 * @root: the group's root; it's removed with the root
 * @name: shown in the popup
 * @icon_name: shown in the popup
 * @sort_group: where in the popup
 *
 * Adds a focus group that Ctrl+Alt+Tab can move the keyboard focus to.
 */
void
shell_ctrl_alt_tab_manager_add_group (ShellCtrlAltTabManager   *self,
                                      ClutterActor             *root,
                                      const char               *name,
                                      const char               *icon_name,
                                      ShellCtrlAltTabSortGroup  sort_group)
{
  shell_ctrl_alt_tab_manager_add_group_full (self, root, name, icon_name, sort_group,
                                             NULL, NULL, NULL, NULL);
}

/**
 * shell_ctrl_alt_tab_manager_add_group_full:
 * @root: the group's root; it's removed with the root
 * @name: shown in the popup
 * @icon_name: shown in the popup
 * @sort_group: where in the popup
 * @proxy: (nullable): the actor whose position and mapping stand for the
 *   group, @root if %NULL
 * @focus_func: (nullable) (scope notified) (closure user_data) (destroy destroy):
 *   focuses the group, instead of moving the keyboard focus into @root
 * @user_data: data for @focus_func
 * @destroy: frees @user_data
 */
void
shell_ctrl_alt_tab_manager_add_group_full (ShellCtrlAltTabManager   *self,
                                           ClutterActor             *root,
                                           const char               *name,
                                           const char               *icon_name,
                                           ShellCtrlAltTabSortGroup  sort_group,
                                           ClutterActor             *proxy,
                                           ShellCtrlAltTabFocusFunc  focus_func,
                                           gpointer                  user_data,
                                           GDestroyNotify            destroy)
{
  CtrlAltTabItem *item = g_new0 (CtrlAltTabItem, 1);

  g_atomic_ref_count_init (&item->ref_count);
  item->root = root;
  item->proxy = g_object_ref (proxy ? proxy : root);
  item->name = g_strdup (name);
  item->icon_name = g_strdup (icon_name);
  item->sort_group = sort_group;
  item->focus_func = focus_func;
  item->user_data = user_data;
  item->destroy = destroy;
  g_ptr_array_add (self->items, item);

  g_signal_connect_object (root, "destroy", G_CALLBACK (on_root_destroyed), self, 0);
  if (ST_IS_WIDGET (root))
    st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (root));
}

void
shell_ctrl_alt_tab_manager_remove_group (ShellCtrlAltTabManager *self,
                                         ClutterActor           *root)
{
  if (ST_IS_WIDGET (root))
    st_focus_manager_remove_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (root));

  for (guint i = 0; i < self->items->len; i++)
    {
      CtrlAltTabItem *item = g_ptr_array_index (self->items, i);

      if (item->root == root)
        {
          g_signal_handlers_disconnect_by_func (root, on_root_destroyed, self);
          g_ptr_array_remove_index (self->items, i);
          return;
        }
    }
}

/* The top bar first, the rest by position, so the popup matches the screen */
static gint
compare_items (gconstpointer a, gconstpointer b)
{
  const CtrlAltTabItem *ia = *(CtrlAltTabItem **) a, *ib = *(CtrlAltTabItem **) b;
  float ax, bx;

  if (ia->sort_group != ib->sort_group)
    return (int) ia->sort_group - (int) ib->sort_group;

  clutter_actor_get_transformed_position (ia->proxy, &ax, NULL);
  clutter_actor_get_transformed_position (ib->proxy, &bx, NULL);
  return ax < bx ? -1 : ax > bx ? 1 : 0;
}

static void
on_popup_destroyed (ClutterActor *popup, ShellCtrlAltTabManager *self)
{
  if (self->popup == popup)
    self->popup = NULL;
}

/**
 * shell_ctrl_alt_tab_manager_popup:
 * @backward: whether the shortcut goes backward
 * @binding: the name of the shortcut
 * @mask: the modifiers of the shortcut
 * @include_windows: also list the windows (not in the overview)
 *
 * Shows the Ctrl+Alt+Tab popup with the visible focus groups.
 */
void
shell_ctrl_alt_tab_manager_popup (ShellCtrlAltTabManager *self,
                                  gboolean                backward,
                                  const char             *binding,
                                  guint                   mask,
                                  gboolean                include_windows)
{
  g_autoptr (GPtrArray) items = g_ptr_array_new_with_free_func ((GDestroyNotify) item_unref);

  /* The focus groups currently shown */
  for (guint i = 0; i < self->items->len; i++)
    {
      CtrlAltTabItem *item = g_ptr_array_index (self->items, i);

      if (clutter_actor_is_mapped (item->proxy))
        g_ptr_array_add (items, item_ref (item));
    }

  /* And the windows a Ctrl+Alt+Tab list always had */
  if (shell_session_mode_get_has_windows (shell_session_mode_get_default ()) && include_windows)
    {
      MetaWorkspace *active = meta_workspace_manager_get_active_workspace (
        shell_global_get_workspace_manager (shell_global_get ()));
      GList *windows = meta_display_get_tab_list (shell_global_get_display (shell_global_get ()),
                                                  META_TAB_LIST_DOCKS, active);
      ShellWindowTracker *tracker = shell_window_tracker_get_default ();

      for (GList *l = windows; l; l = l->next)
        {
          MetaWindow *window = l->data;
          ClutterActor *proxy = CLUTTER_ACTOR (meta_window_get_compositor_private (window));
          CtrlAltTabItem *item;

          if (!proxy)
            continue;

          item = g_new0 (CtrlAltTabItem, 1);
          g_atomic_ref_count_init (&item->ref_count);
          item->name = g_strdup (meta_window_get_title (window));
          item->proxy = g_object_ref (proxy);
          item->window = g_object_ref (window);
          item->sort_group = SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE;

          if (meta_window_get_window_type (window) == META_WINDOW_DESKTOP)
            {
              item->icon_name = g_strdup ("shell-focus-desktop-symbolic");
            }
          else
            {
              g_autoptr (ShellApp) app = shell_window_tracker_get_window_app (tracker, window);

              if (app)
                item->icon_actor = g_object_ref_sink (shell_app_create_icon_texture (app, POPUP_APPICON_SIZE));
              else
                item->icon_name = g_strdup ("application-x-executable");
            }
          g_ptr_array_add (items, item);
        }
      g_list_free (windows);
    }

  if (items->len == 0 || self->popup)
    return;

  g_ptr_array_sort (items, compare_items);

  self->popup = CLUTTER_ACTOR (ctrl_alt_tab_popup_new (items));
  g_signal_connect_object (self->popup, "destroy", G_CALLBACK (on_popup_destroyed), self, 0);
  if (!shell_switcher_popup_show (SHELL_SWITCHER_POPUP (self->popup), backward, binding, mask))
    clutter_actor_destroy (self->popup);
}
