/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The icons of the app grid and the paged grid laying them out.
 * Replaces js/ui/iconGrid.js.
 */

#include "config.h"

#include <math.h>
#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-app-display.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-icon-grid.h"
#include "shell-layout-manager.h"
#include "shell-util.h"

#define PAGE_SWITCH_TIME 300

#define APPICON_ANIMATION_OUT_SCALE 3
#define APPICON_ANIMATION_OUT_TIME 250

#define ICON_POSITION_DELAY 10

static const int icon_sizes[] = { 96, 64, 48, 32, 24, 16 };
#define ICON_SIZE_LARGE 96
#define ICON_SIZE_TINY 16

static const ShellIconGridMode default_grid_modes[] = {
  { 8, 3 },
  { 6, 4 },
  { 4, 6 },
  { 3, 8 },
};

/* ShellBaseIcon */

struct _ShellBaseIcon
{
  ShellSquareBin parent_instance;

  ClutterActor *box;
  StBin *icon_bin;
  StLabel *label;

  int icon_size;
  gboolean set_size_manually;

  ShellBaseIconCreateFunc create_icon;
  gpointer create_icon_data;
  GDestroyNotify create_icon_destroy;
};

G_DEFINE_FINAL_TYPE (ShellBaseIcon, shell_base_icon, SHELL_TYPE_SQUARE_BIN)

static void
create_icon_texture (ShellBaseIcon *self,
                     int            size)
{
  ClutterActor *old = st_bin_get_child (self->icon_bin);

  if (old)
    clutter_actor_destroy (old);
  self->icon_size = size;

  st_bin_set_child (self->icon_bin,
                    self->create_icon ? self->create_icon (size, self->create_icon_data) : NULL);
}

static void
on_icon_theme_changed (ShellBaseIcon *self)
{
  /* StIcons update by themselves */
  if (!ST_IS_ICON (st_bin_get_child (self->icon_bin)))
    create_icon_texture (self, self->icon_size);
}

static void
shell_base_icon_style_changed (StWidget *widget)
{
  ShellBaseIcon *self = SHELL_BASE_ICON (widget);
  int size;

  ST_WIDGET_CLASS (shell_base_icon_parent_class)->style_changed (widget);

  if (self->set_size_manually)
    {
      size = self->icon_size;
    }
  else
    {
      StThemeNode *node = st_widget_get_theme_node (widget);
      double len;

      if (st_theme_node_lookup_length (node, "icon-size", FALSE, &len))
        size = (int) (len / shell_global_get_scale_factor (shell_global_get ()));
      else
        size = SHELL_ICON_GRID_ICON_SIZE;
    }

  if (self->icon_size == size && st_bin_get_child (self->icon_bin))
    return;

  create_icon_texture (self, size);
}

static void
shell_base_icon_finalize (GObject *object)
{
  ShellBaseIcon *self = SHELL_BASE_ICON (object);

  if (self->create_icon_destroy)
    self->create_icon_destroy (self->create_icon_data);

  G_OBJECT_CLASS (shell_base_icon_parent_class)->finalize (object);
}

static void
shell_base_icon_class_init (ShellBaseIconClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->finalize = shell_base_icon_finalize;
  widget_class->style_changed = shell_base_icon_style_changed;
}

static void
shell_base_icon_init (ShellBaseIcon *self)
{
  self->icon_size = SHELL_ICON_GRID_ICON_SIZE;
}

/**
 * shell_base_icon_new:
 * @label: the label text
 * @show_label: whether to show the label
 * @set_size_manually: whether the size comes from
 *   shell_base_icon_set_icon_size() instead of the icon-size style
 * @create_icon: makes the icon actor at a size
 * @user_data: data for @create_icon
 * @destroy: frees @user_data
 *
 * Returns: a new #ShellBaseIcon
 */
ShellBaseIcon *
shell_base_icon_new (const char              *label,
                     gboolean                 show_label,
                     gboolean                 set_size_manually,
                     ShellBaseIconCreateFunc  create_icon,
                     gpointer                 user_data,
                     GDestroyNotify           destroy)
{
  ShellBaseIcon *self;

  self = g_object_new (SHELL_TYPE_BASE_ICON,
                       "style-class", show_label
                                      ? "overview-icon overview-icon-with-label"
                                      : "overview-icon",
                       NULL);

  self->create_icon = create_icon;
  self->create_icon_data = user_data;
  self->create_icon_destroy = destroy;
  self->set_size_manually = set_size_manually;

  self->box = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            "x-expand", TRUE,
                            "y-expand", TRUE,
                            NULL);
  st_bin_set_child (ST_BIN (self), self->box);

  self->icon_bin = g_object_new (ST_TYPE_BIN, "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (self->box, CLUTTER_ACTOR (self->icon_bin));

  if (show_label)
    {
      ClutterText *text;

      self->label = ST_LABEL (st_label_new (label));
      text = (st_label_get_clutter_text (self->label));
      g_object_set (text,
                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                    "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                    NULL);
      clutter_actor_add_child (self->box, CLUTTER_ACTOR (self->label));
    }

  g_signal_connect_object (st_texture_cache_get_default (), "icon-theme-changed",
                           G_CALLBACK (on_icon_theme_changed), self, G_CONNECT_SWAPPED);

  return self;
}

void
shell_base_icon_set_icon_size (ShellBaseIcon *self,
                               int            size)
{
  g_return_if_fail (SHELL_IS_BASE_ICON (self));
  g_return_if_fail (self->set_size_manually);

  if (size == self->icon_size && st_bin_get_child (self->icon_bin))
    return;

  create_icon_texture (self, size);
}

ClutterActor *
shell_base_icon_get_icon (ShellBaseIcon *self)
{
  return st_bin_get_child (self->icon_bin);
}

StLabel *
shell_base_icon_get_label (ShellBaseIcon *self)
{
  return self->label;
}

void
shell_base_icon_set_label_text (ShellBaseIcon *self,
                                const char    *text)
{
  if (self->label)
    st_label_set_text (self->label, text);
}

void
shell_base_icon_update (ShellBaseIcon *self)
{
  create_icon_texture (self, self->icon_size);
}

void
shell_zoom_out_actor_at_pos (ClutterActor *actor,
                             float         x,
                             float         y)
{
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  ShellLayoutMonitor *monitor = shell_layout_manager_find_monitor_for_actor (layout, actor);
  ClutterActor *clone;
  float width, height, scaled_width, scaled_height, scaled_x, scaled_y;
  float contained_x, contained_y;
  int mx, my, mw, mh;

  if (!monitor)
    return;

  clone = clutter_clone_new (actor);
  clutter_actor_set_reactive (clone, FALSE);
  clutter_actor_get_transformed_size (actor, &width, &height);
  clutter_actor_set_size (clone, width, height);
  clutter_actor_set_position (clone, x, y);
  clutter_actor_set_opacity (clone, 255);
  clutter_actor_set_pivot_point (clone, 0.5, 0.5);
  clutter_actor_add_child (shell_layout_manager_get_ui_group (layout), clone);

  /* Avoid monitor edges to not zoom outside the current monitor */
  mx = shell_layout_monitor_get_x (monitor);
  my = shell_layout_monitor_get_y (monitor);
  mw = shell_layout_monitor_get_width (monitor);
  mh = shell_layout_monitor_get_height (monitor);
  scaled_width = width * APPICON_ANIMATION_OUT_SCALE;
  scaled_height = height * APPICON_ANIMATION_OUT_SCALE;
  scaled_x = x - (scaled_width - width) / 2;
  scaled_y = y - (scaled_height - height) / 2;
  contained_x = CLAMP (scaled_x, mx, mx + mw - scaled_width);
  contained_y = CLAMP (scaled_y, my, my + mh - scaled_height);

  shell_ease_float (clone, "scale-x", APPICON_ANIMATION_OUT_SCALE,
                    APPICON_ANIMATION_OUT_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (clone, "scale-y", APPICON_ANIMATION_OUT_SCALE,
                    APPICON_ANIMATION_OUT_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (clone, "translation-x", contained_x - scaled_x,
                    APPICON_ANIMATION_OUT_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_float (clone, "translation-y", contained_y - scaled_y,
                    APPICON_ANIMATION_OUT_TIME, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_opacity (clone, 0, APPICON_ANIMATION_OUT_TIME, CLUTTER_EASE_OUT_QUAD,
                      shell_ease_destroy_actor, NULL);
}

void
shell_zoom_out_actor (ClutterActor *actor)
{
  float x, y;

  clutter_actor_get_transformed_position (actor, &x, &y);
  shell_zoom_out_actor_at_pos (actor, x, y);
}

void
shell_base_icon_animate_zoom_out (ShellBaseIcon *self)
{
  /* Animate only the child instead of the entire actor, so the styles
   * like hover and running are not applied while animating */
  ClutterActor *child = st_bin_get_child (ST_BIN (self));

  if (child)
    shell_zoom_out_actor (child);
}

void
shell_base_icon_animate_zoom_out_at_pos (ShellBaseIcon *self,
                                         float          x,
                                         float          y)
{
  ClutterActor *child = st_bin_get_child (ST_BIN (self));

  if (child)
    shell_zoom_out_actor_at_pos (child, x, y);
}

/* IconGridLayout */

typedef struct
{
  GPtrArray *children;          /* ClutterActor, not owned */
  GPtrArray *visible_children;
} Page;

typedef struct
{
  int page_index;
  gulong destroy_id;
  gulong visible_id;
  gulong queue_relayout_id;
} ItemData;

#define SHELL_TYPE_ICON_GRID_LAYOUT (shell_icon_grid_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellIconGridLayout, shell_icon_grid_layout,
                      SHELL, ICON_GRID_LAYOUT, ClutterLayoutManager)

struct _ShellIconGridLayout
{
  ClutterLayoutManager parent_instance;

  ClutterActor *container;   /* weak */

  gboolean allow_incomplete_pages;
  int column_spacing;
  int row_spacing;
  int columns_per_page;
  int rows_per_page;
  int fixed_icon_size;
  int max_column_spacing;
  int max_row_spacing;
  ClutterOrientation orientation;
  ClutterActorAlign page_halign;
  ClutterActorAlign page_valign;
  ClutterActorAlign last_row_align;
  ClutterMargin page_padding;

  int icon_size;
  gboolean page_size_changed;
  gboolean should_ease_items;
  float page_width;
  float page_height;

  GPtrArray *pages;          /* Page */
  GHashTable *items;         /* ClutterActor → ItemData */

  guint update_icon_sizes_later_id;
  float children_max_size;
};

enum
{
  LAYOUT_PAGES_CHANGED,
  N_LAYOUT_SIGNALS,
};

static guint layout_signals[N_LAYOUT_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellIconGridLayout, shell_icon_grid_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void add_item_to_page (ShellIconGridLayout *self,
                              ClutterActor        *item,
                              int                  page_index,
                              int                  index);
static void remove_item_data (ShellIconGridLayout *self,
                              ClutterActor        *item);

static void
page_free (gpointer data)
{
  Page *page = data;

  g_ptr_array_unref (page->children);
  g_ptr_array_unref (page->visible_children);
  g_free (page);
}

static Page *
get_page (ShellIconGridLayout *self,
          int                  index)
{
  return g_ptr_array_index (self->pages, index);
}

static void
set_item_icon_size (ClutterActor *item,
                    int           size)
{
  ShellBaseIcon *icon = shell_app_view_item_get_icon (SHELL_APP_VIEW_ITEM (item));

  if (icon)
    shell_base_icon_set_icon_size (icon, size);
}

static int
find_best_icon_size (ShellIconGridLayout *self)
{
  int n_columns = self->columns_per_page;
  int n_rows = self->rows_per_page;
  float column_spacing_per_page = self->column_spacing * (n_columns - 1);
  float row_spacing_per_page = self->row_spacing * (n_rows - 1);
  ClutterActor *first_item;

  if (self->fixed_icon_size != -1)
    return self->fixed_icon_size;

  first_item = self->container ? clutter_actor_get_first_child (self->container) : NULL;

  for (guint i = 0; i < G_N_ELEMENTS (icon_sizes); i++)
    {
      int size = icon_sizes[i];
      float used_width, used_height, empty_h, empty_v;

      if (first_item)
        {
          float w, h, item_size;

          set_item_icon_size (first_item, size);
          clutter_actor_get_preferred_size (first_item, NULL, NULL, &w, &h);
          item_size = MAX (w, h);
          used_width = item_size * n_columns;
          used_height = item_size * n_rows;
        }
      else
        {
          used_width = size * n_columns;
          used_height = size * n_rows;
        }

      empty_h = self->page_width - used_width - column_spacing_per_page -
                self->page_padding.left - self->page_padding.right;
      empty_v = self->page_height - used_height - row_spacing_per_page -
                self->page_padding.top - self->page_padding.bottom;

      if (empty_h >= 0 && empty_v > 0)
        return size;
    }

  return ICON_SIZE_TINY;
}

static float
get_children_max_size (ShellIconGridLayout *self)
{
  if (self->children_max_size < 0)
    {
      float min_width = 0, min_height = 0;

      for (guint p = 0; p < self->pages->len; p++)
        {
          Page *page = get_page (self, p);

          for (guint i = 0; i < page->visible_children->len; i++)
            {
              ClutterActor *item = page->visible_children->pdata[i];
              float w, h;

              clutter_actor_get_preferred_height (item, -1, &h, NULL);
              clutter_actor_get_preferred_width (item, -1, &w, NULL);
              min_width = MAX (min_width, w);
              min_height = MAX (min_height, h);
            }
        }

      self->children_max_size = MAX (min_width, min_height);
    }

  return self->children_max_size;
}

static void
update_visible_children_for_page (ShellIconGridLayout *self,
                                  int                  page_index)
{
  Page *page = get_page (self, page_index);

  g_ptr_array_set_size (page->visible_children, 0);
  for (guint i = 0; i < page->children->len; i++)
    {
      ClutterActor *child = page->children->pdata[i];

      if (clutter_actor_is_visible (child))
        g_ptr_array_add (page->visible_children, child);
    }
}

static void
unlink_item (ShellIconGridLayout *self,
             ClutterActor        *item)
{
  ItemData *data = g_hash_table_lookup (self->items, item);

  g_clear_signal_handler (&data->destroy_id, item);
  g_clear_signal_handler (&data->visible_id, item);
  g_clear_signal_handler (&data->queue_relayout_id, item);
  g_hash_table_remove (self->items, item);
}

static void
remove_page (ShellIconGridLayout *self,
             int                  page_index)
{
  Page *page = get_page (self, page_index);
  GHashTableIter iter;
  ItemData *data;

  /* Make sure to not leave any icon left here */
  for (guint i = 0; i < page->children->len; i++)
    unlink_item (self, page->children->pdata[i]);

  /* Adjust the page indexes of items after this page */
  g_hash_table_iter_init (&iter, self->items);
  while (g_hash_table_iter_next (&iter, NULL, (gpointer *) &data))
    {
      if (data->page_index > page_index)
        data->page_index--;
    }

  g_ptr_array_remove_index (self->pages, page_index);
  g_signal_emit (self, layout_signals[LAYOUT_PAGES_CHANGED], 0);
}

static void
fill_item_vacancies (ShellIconGridLayout *self,
                     int                  page_index)
{
  Page *page, *next_page;
  int items_per_page = self->columns_per_page * self->rows_per_page;
  int n_missing;
  g_autoptr (GPtrArray) moved = NULL;

  if (page_index >= (int) self->pages->len - 1)
    return;

  page = get_page (self, page_index);
  /* No reduce needed */
  if ((int) page->visible_children->len == items_per_page)
    return;

  next_page = get_page (self, page_index + 1);
  n_missing = MIN (items_per_page - (int) page->visible_children->len,
                   (int) next_page->visible_children->len);

  /* Append to the current page the first items of the next page */
  moved = g_ptr_array_new ();
  for (int i = 0; i < n_missing; i++)
    g_ptr_array_add (moved, next_page->visible_children->pdata[i]);

  for (guint i = 0; i < moved->len; i++)
    {
      remove_item_data (self, moved->pdata[i]);
      add_item_to_page (self, moved->pdata[i], page_index, -1);
    }
}

static void
remove_item_data (ShellIconGridLayout *self,
                  ClutterActor        *item)
{
  ItemData *data = g_hash_table_lookup (self->items, item);
  int page_index = data->page_index;
  Page *page = get_page (self, page_index);

  unlink_item (self, item);
  g_ptr_array_remove (page->children, item);
  update_visible_children_for_page (self, page_index);

  /* Delete the page if this is the last icon in it */
  if (page->visible_children->len == 0)
    remove_page (self, page_index);

  if (!self->allow_incomplete_pages && page_index < (int) self->pages->len)
    fill_item_vacancies (self, page_index);
}

static void
relocate_surplus_items (ShellIconGridLayout *self,
                        int                  page_index)
{
  Page *page = get_page (self, page_index);
  int items_per_page = self->columns_per_page * self->rows_per_page;
  int n_extra;
  g_autoptr (GPtrArray) overflow = NULL;

  /* No overflow needed */
  if ((int) page->visible_children->len <= items_per_page)
    return;

  n_extra = page->visible_children->len - items_per_page;
  overflow = g_ptr_array_new ();
  for (int i = 0; i < n_extra; i++)
    g_ptr_array_add (overflow, page->visible_children->pdata[page->visible_children->len - i - 1]);

  for (guint i = 0; i < overflow->len; i++)
    {
      remove_item_data (self, overflow->pdata[i]);
      add_item_to_page (self, overflow->pdata[i], page_index + 1, 0);
    }
}

static void
update_pages (ShellIconGridLayout *self)
{
  for (guint i = 0; i < self->pages->len; i++)
    relocate_surplus_items (self, i);
}

static void
append_page (ShellIconGridLayout *self)
{
  Page *page = g_new0 (Page, 1);

  page->children = g_ptr_array_new ();
  page->visible_children = g_ptr_array_new ();
  g_ptr_array_add (self->pages, page);
  g_signal_emit (self, layout_signals[LAYOUT_PAGES_CHANGED], 0);
}

static void
on_item_destroy (ClutterActor        *item,
                 ShellIconGridLayout *self)
{
  remove_item_data (self, item);
}

static void
on_item_visible (ClutterActor        *item,
                 GParamSpec          *pspec,
                 ShellIconGridLayout *self)
{
  ItemData *data = g_hash_table_lookup (self->items, item);
  int page_index = data->page_index;

  update_visible_children_for_page (self, page_index);

  if (clutter_actor_is_visible (item))
    relocate_surplus_items (self, page_index);
  else if (!self->allow_incomplete_pages)
    fill_item_vacancies (self, page_index);
}

static void
on_item_queue_relayout (ClutterActor        *item,
                        ShellIconGridLayout *self)
{
  self->children_max_size = -1;
}

static void
add_item_to_page (ShellIconGridLayout *self,
                  ClutterActor        *item,
                  int                  page_index,
                  int                  index)
{
  ItemData *data;
  Page *page;

  /* Ensure we have at least one page */
  if (self->pages->len == 0)
    append_page (self);

  /* Append a new page if necessary */
  if (page_index == (int) self->pages->len)
    append_page (self);

  if (page_index == -1)
    page_index = self->pages->len - 1;

  page = get_page (self, page_index);
  if (index == -1 || index > (int) page->children->len)
    index = page->children->len;

  data = g_new0 (ItemData, 1);
  data->page_index = page_index;
  data->destroy_id = g_signal_connect (item, "destroy", G_CALLBACK (on_item_destroy), self);
  data->visible_id = g_signal_connect (item, "notify::visible", G_CALLBACK (on_item_visible), self);
  data->queue_relayout_id = g_signal_connect (item, "queue-relayout",
                                              G_CALLBACK (on_item_queue_relayout), self);
  g_hash_table_insert (self->items, item, data);

  set_item_icon_size (item, self->icon_size);

  g_ptr_array_insert (page->children, index, item);
  update_visible_children_for_page (self, page_index);
  relocate_surplus_items (self, page_index);
}

static void
calculate_spacing (ShellIconGridLayout *self,
                   float                child_size,
                   float               *left_empty_space,
                   float               *top_empty_space,
                   float               *h_spacing,
                   float               *v_spacing)
{
  int n_columns = self->columns_per_page;
  int n_rows = self->rows_per_page;
  float used_width = child_size * n_columns;
  float used_height = child_size * n_rows;
  float column_spacing_per_page = self->column_spacing * (n_columns - 1);
  float row_spacing_per_page = self->row_spacing * (n_rows - 1);
  float empty_h, empty_v;

  empty_h = self->page_width - used_width - column_spacing_per_page -
            self->page_padding.left - self->page_padding.right;
  empty_v = self->page_height - used_height - row_spacing_per_page -
            self->page_padding.top - self->page_padding.bottom;

  *left_empty_space = self->page_padding.left;
  *top_empty_space = self->page_padding.top;

  switch (self->page_halign)
    {
    case CLUTTER_ACTOR_ALIGN_START:
      *h_spacing = self->column_spacing;
      break;
    case CLUTTER_ACTOR_ALIGN_CENTER:
      *left_empty_space += floorf (empty_h / 2);
      *h_spacing = self->column_spacing;
      break;
    case CLUTTER_ACTOR_ALIGN_END:
      *left_empty_space += empty_h;
      *h_spacing = self->column_spacing;
      break;
    case CLUTTER_ACTOR_ALIGN_FILL:
    default:
      *h_spacing = self->column_spacing + (n_columns > 1 ? empty_h / (n_columns - 1) : 0);

      /* Maybe constraint horizontal spacing */
      if (self->max_column_spacing != -1 && *h_spacing > self->max_column_spacing)
        {
          float extra = (self->max_column_spacing - self->column_spacing) * (n_columns - 1);

          *h_spacing = self->max_column_spacing;
          *left_empty_space += MAX ((empty_h - extra) / 2, 0);
        }
      break;
    }

  switch (self->page_valign)
    {
    case CLUTTER_ACTOR_ALIGN_START:
      *v_spacing = self->row_spacing;
      break;
    case CLUTTER_ACTOR_ALIGN_CENTER:
      *top_empty_space += floorf (empty_v / 2);
      *v_spacing = self->row_spacing;
      break;
    case CLUTTER_ACTOR_ALIGN_END:
      *top_empty_space += empty_v;
      *v_spacing = self->row_spacing;
      break;
    case CLUTTER_ACTOR_ALIGN_FILL:
    default:
      *v_spacing = self->row_spacing + (n_rows > 1 ? empty_v / (n_rows - 1) : 0);

      /* Maybe constraint vertical spacing */
      if (self->max_row_spacing != -1 && *v_spacing > self->max_row_spacing)
        {
          float extra = (self->max_row_spacing - self->row_spacing) * (n_rows - 1);

          *v_spacing = self->max_row_spacing;
          *top_empty_space += MAX ((empty_v - extra) / 2, 0);
        }
      break;
    }
}

static float
get_row_padding (ShellIconGridLayout *self,
                 ClutterActorAlign    align,
                 int                  n_items,
                 int                  item_index,
                 float                child_size,
                 float                spacing)
{
  int n_rows, row, row_start, row_end, items_in_row, n_empty;
  float available_width, row_align = 0;
  gboolean rtl = shell_util_is_rtl (NULL);

  if (align == CLUTTER_ACTOR_ALIGN_START || align == CLUTTER_ACTOR_ALIGN_FILL)
    return 0;

  n_rows = (n_items + self->columns_per_page - 1) / self->columns_per_page;
  row = item_index / self->columns_per_page;

  /* Only apply to the last row */
  if (row < n_rows - 1)
    return 0;

  row_start = row * self->columns_per_page;
  row_end = MIN ((row + 1) * self->columns_per_page - 1, n_items - 1);
  items_in_row = row_end - row_start + 1;
  n_empty = self->columns_per_page - items_in_row;
  available_width = n_empty * (spacing + child_size);

  if (align == CLUTTER_ACTOR_ALIGN_CENTER)
    row_align = available_width / 2;
  else if (align == CLUTTER_ACTOR_ALIGN_END)
    row_align = available_width;

  return rtl ? -row_align : row_align;
}

static gboolean
animate_icon_position (ClutterActor    *icon,
                       ClutterActorBox *box,
                       int              n_changed_icons)
{
  ClutterActorBox allocation;

  clutter_actor_get_allocation_box (icon, &allocation);
  if (!clutter_actor_has_allocation (icon) ||
      clutter_actor_box_equal (&allocation, box) ||
      clutter_actor_get_opacity (icon) == 0)
    {
      clutter_actor_allocate (icon, box);
      return FALSE;
    }

  clutter_actor_save_easing_state (icon);
  clutter_actor_set_easing_mode (icon, CLUTTER_EASE_OUT_QUAD);
  clutter_actor_set_easing_delay (icon, n_changed_icons * ICON_POSITION_DELAY);
  clutter_actor_allocate (icon, box);
  clutter_actor_restore_easing_state (icon);

  return TRUE;
}

static void
shell_icon_grid_layout_get_preferred_width (ClutterLayoutManager *manager,
                                            ClutterActor         *container,
                                            float                 for_height,
                                            float                *min_width,
                                            float                *nat_width)
{
  ShellIconGridLayout *self = SHELL_ICON_GRID_LAYOUT (manager);
  float min = -1, nat = -1;

  if (self->orientation == CLUTTER_ORIENTATION_VERTICAL)
    {
      min = ICON_SIZE_TINY;
      nat = self->page_width;
    }
  else
    {
      min = nat = self->page_width * self->pages->len;
    }

  if (min_width)
    *min_width = min;
  if (nat_width)
    *nat_width = nat;
}

static void
shell_icon_grid_layout_get_preferred_height (ClutterLayoutManager *manager,
                                             ClutterActor         *container,
                                             float                 for_width,
                                             float                *min_height,
                                             float                *nat_height)
{
  ShellIconGridLayout *self = SHELL_ICON_GRID_LAYOUT (manager);
  float min, nat;

  if (self->orientation == CLUTTER_ORIENTATION_VERTICAL)
    {
      min = nat = self->page_height * self->pages->len;
    }
  else
    {
      min = ICON_SIZE_TINY;
      nat = self->page_height;
    }

  if (min_height)
    *min_height = min;
  if (nat_height)
    *nat_height = nat;
}

static void
shell_icon_grid_layout_allocate (ClutterLayoutManager  *manager,
                                 ClutterActor          *container,
                                 const ClutterActorBox *box)
{
  ShellIconGridLayout *self = SHELL_ICON_GRID_LAYOUT (manager);
  gboolean rtl = shell_util_is_rtl (NULL);
  float child_size, left_empty_space, top_empty_space, h_spacing, v_spacing;
  int n_changed_icons = 0;

  if (self->page_width == 0 || self->page_height == 0)
    {
      g_warning ("Icon grid: IconGridLayout.adaptToSize wasn't called before allocation");
      return;
    }

  child_size = get_children_max_size (self);
  calculate_spacing (self, child_size, &left_empty_space, &top_empty_space,
                     &h_spacing, &v_spacing);

  for (guint p = 0; p < self->pages->len; p++)
    {
      Page *page = get_page (self, p);
      int page_index = p;

      if (rtl && self->orientation == CLUTTER_ORIENTATION_HORIZONTAL)
        page_index = self->pages->len - p - 1;

      for (guint i = 0; i < page->visible_children->len; i++)
        {
          ClutterActor *item = page->visible_children->pdata[i];
          int row = i / self->columns_per_page;
          int column = i % self->columns_per_page;
          float row_padding, x, y, nat_w, nat_h;
          ClutterActorBox child_box;

          if (rtl)
            column = self->columns_per_page - column - 1;

          row_padding = get_row_padding (self, self->last_row_align,
                                         page->visible_children->len, i,
                                         child_size, h_spacing);

          /* Icon position */
          x = left_empty_space + row_padding + column * (child_size + h_spacing);
          y = top_empty_space + row * (child_size + v_spacing);

          /* Page start */
          if (self->orientation == CLUTTER_ORIENTATION_HORIZONTAL)
            x += page_index * self->page_width;
          else
            y += page_index * self->page_height;

          clutter_actor_get_preferred_size (item, NULL, NULL, &nat_w, &nat_h);
          clutter_actor_box_init (&child_box, floorf (x), floorf (y),
                                  floorf (x) + MAX (child_size, nat_w),
                                  floorf (y) + MAX (child_size, nat_h));

          if (!self->should_ease_items || self->page_size_changed)
            clutter_actor_allocate (item, &child_box);
          else if (animate_icon_position (item, &child_box, n_changed_icons))
            n_changed_icons++;
        }
    }

  self->page_size_changed = FALSE;
  self->should_ease_items = FALSE;
}

static void
shell_icon_grid_layout_set_container (ClutterLayoutManager *manager,
                                      ClutterActor         *container)
{
  ShellIconGridLayout *self = SHELL_ICON_GRID_LAYOUT (manager);

  g_set_weak_pointer (&self->container, container);

  CLUTTER_LAYOUT_MANAGER_CLASS (shell_icon_grid_layout_parent_class)->set_container (manager, container);
}

static void
shell_icon_grid_layout_dispose (GObject *object)
{
  ShellIconGridLayout *self = SHELL_ICON_GRID_LAYOUT (object);

  if (self->update_icon_sizes_later_id)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->update_icon_sizes_later_id);
      self->update_icon_sizes_later_id = 0;
    }

  if (self->items)
    {
      GHashTableIter iter;
      ClutterActor *item;
      ItemData *data;

      g_hash_table_iter_init (&iter, self->items);
      while (g_hash_table_iter_next (&iter, (gpointer *) &item, (gpointer *) &data))
        {
          g_clear_signal_handler (&data->destroy_id, item);
          g_clear_signal_handler (&data->visible_id, item);
          g_clear_signal_handler (&data->queue_relayout_id, item);
        }
      g_hash_table_remove_all (self->items);
    }

  g_clear_weak_pointer (&self->container);

  G_OBJECT_CLASS (shell_icon_grid_layout_parent_class)->dispose (object);
}

static void
shell_icon_grid_layout_finalize (GObject *object)
{
  ShellIconGridLayout *self = SHELL_ICON_GRID_LAYOUT (object);

  g_clear_pointer (&self->pages, g_ptr_array_unref);
  g_clear_pointer (&self->items, g_hash_table_unref);

  G_OBJECT_CLASS (shell_icon_grid_layout_parent_class)->finalize (object);
}

static void
shell_icon_grid_layout_class_init (ShellIconGridLayoutClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  object_class->dispose = shell_icon_grid_layout_dispose;
  object_class->finalize = shell_icon_grid_layout_finalize;

  layout_class->get_preferred_width = shell_icon_grid_layout_get_preferred_width;
  layout_class->get_preferred_height = shell_icon_grid_layout_get_preferred_height;
  layout_class->allocate = shell_icon_grid_layout_allocate;
  layout_class->set_container = shell_icon_grid_layout_set_container;

  layout_signals[LAYOUT_PAGES_CHANGED] =
    g_signal_new ("pages-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_icon_grid_layout_init (ShellIconGridLayout *self)
{
  self->pages = g_ptr_array_new_with_free_func (page_free);
  self->items = g_hash_table_new_full (NULL, NULL, NULL, g_free);
  self->columns_per_page = 6;
  self->rows_per_page = 4;
  self->fixed_icon_size = -1;
  self->max_column_spacing = -1;
  self->max_row_spacing = -1;
  self->orientation = CLUTTER_ORIENTATION_HORIZONTAL;
  self->page_halign = CLUTTER_ACTOR_ALIGN_FILL;
  self->page_valign = CLUTTER_ACTOR_ALIGN_FILL;
  self->last_row_align = CLUTTER_ACTOR_ALIGN_START;
  self->icon_size = ICON_SIZE_LARGE;
  self->children_max_size = -1;
}

static int
find_best_page_to_append (ShellIconGridLayout *self,
                          int                  start_page)
{
  int items_per_page = self->columns_per_page * self->rows_per_page;

  for (guint i = start_page; i < self->pages->len; i++)
    {
      if ((int) get_page (self, i)->visible_children->len < items_per_page)
        return i;
    }

  return self->pages->len;
}

static void
layout_changed (ShellIconGridLayout *self)
{
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static gboolean
update_icon_sizes (gpointer data)
{
  ShellIconGridLayout *self = data;
  int icon_size = find_best_icon_size (self);

  self->update_icon_sizes_later_id = 0;

  if (self->icon_size != icon_size && self->container)
    {
      ClutterActor *child;

      self->icon_size = icon_size;
      for (child = clutter_actor_get_first_child (self->container);
           child;
           child = clutter_actor_get_next_sibling (child))
        set_item_icon_size (child, icon_size);
    }

  return G_SOURCE_REMOVE;
}

static void
adapt_to_size (ShellIconGridLayout *self,
               float                page_width,
               float                page_height)
{
  if (self->page_width == page_width && self->page_height == page_height)
    return;

  self->page_width = page_width;
  self->page_height = page_height;
  self->page_size_changed = TRUE;

  if (self->update_icon_sizes_later_id == 0)
    self->update_icon_sizes_later_id =
      meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                       update_icon_sizes, self, NULL);
}

/* ShellIconGrid */

struct _ShellIconGrid
{
  StViewport parent_instance;

  ShellIconGridLayout *layout;
  ShellIconGridMode *grid_modes;
  int n_grid_modes;
  int current_page;
  int current_mode;

  float indicators_left;
  float indicators_right;

  guint go_to_page_later_id;
  double go_to_page_value;
  /* Pages that change during the grid's own allocation (a new grid mode
   * moving items) are announced after it: the page indicators and views
   * that listen would otherwise relayout actors the stage already laid out */
  gboolean allocating;
  guint pages_changed_later_id;
  guint layout_changed_later_id;
  gboolean go_to_page_animate;
};

enum
{
  PAGES_CHANGED,
  N_SIGNALS,
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellIconGrid, shell_icon_grid, ST_TYPE_VIEWPORT)

static void
on_item_key_focus_in (ClutterActor  *item,
                      ShellIconGrid *self)
{
  /* Make the item visible */
  shell_icon_grid_go_to_page (self, shell_icon_grid_get_item_page (self, item), TRUE);
}

static void
shell_icon_grid_child_added (ClutterActor *actor,
                             ClutterActor *child)
{
  g_signal_connect_object (child, "key-focus-in", G_CALLBACK (on_item_key_focus_in),
                           actor, 0);
}

static void
shell_icon_grid_child_removed (ClutterActor *actor,
                               ClutterActor *child)
{
  g_signal_handlers_disconnect_by_func (child, on_item_key_focus_in, actor);
}

static void
set_grid_mode (ShellIconGrid *self,
               int            mode_index)
{
  if (self->current_mode == mode_index)
    return;

  self->current_mode = mode_index;

  if (mode_index != -1)
    {
      self->layout->rows_per_page = self->grid_modes[mode_index].rows;
      self->layout->columns_per_page = self->grid_modes[mode_index].columns;
      /* Pages that got smaller pass their surplus on */
      update_pages (self->layout);
      /* No layout_changed (): this runs in the grid's allocation, whose
       * layout pass follows with the new mode, and a relayout queued now
       * would leave the ancestors the stage already laid out unallocated */
    }
}

static void
find_best_mode_for_size (ShellIconGrid *self,
                         float          width,
                         float          height)
{
  double size_ratio, closest_ratio = INFINITY;
  int best_mode = -1;

  width -= self->layout->page_padding.left + self->layout->page_padding.right;
  height -= self->layout->page_padding.top + self->layout->page_padding.bottom;
  size_ratio = width / height;

  for (int i = 0; i < self->n_grid_modes; i++)
    {
      double mode_ratio = (double) self->grid_modes[i].columns / self->grid_modes[i].rows;

      if (fabs (size_ratio - mode_ratio) < fabs (size_ratio - closest_ratio))
        {
          closest_ratio = mode_ratio;
          best_mode = i;
        }
    }

  set_grid_mode (self, best_mode);
}

static void
shell_icon_grid_allocate (ClutterActor          *actor,
                          const ClutterActorBox *box)
{
  ShellIconGrid *self = SHELL_ICON_GRID (actor);
  float width = clutter_actor_box_get_width (box);
  float height = clutter_actor_box_get_height (box);

  self->allocating = TRUE;
  find_best_mode_for_size (self, width, height);
  adapt_to_size (self->layout, width, height);

  CLUTTER_ACTOR_CLASS (shell_icon_grid_parent_class)->allocate (actor, box);
  self->allocating = FALSE;
}

static gboolean
layout_changed_later (gpointer data)
{
  ShellIconGrid *self = data;

  self->layout_changed_later_id = 0;
  layout_changed (self->layout);
  return G_SOURCE_REMOVE;
}

static void
update_padding (ShellIconGrid *self)
{
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (self));

  self->layout->page_padding.top = st_theme_node_get_length (node, "page-padding-top");
  self->layout->page_padding.right =
    st_theme_node_get_length (node, "page-padding-right") + self->indicators_right;
  self->layout->page_padding.bottom = st_theme_node_get_length (node, "page-padding-bottom");
  self->layout->page_padding.left =
    st_theme_node_get_length (node, "page-padding-left") + self->indicators_left;
}

static void
shell_icon_grid_style_changed (StWidget *widget)
{
  ShellIconGrid *self = SHELL_ICON_GRID (widget);
  StThemeNode *node;
  double value;

  ST_WIDGET_CLASS (shell_icon_grid_parent_class)->style_changed (widget);

  node = st_widget_get_theme_node (widget);
  self->layout->column_spacing = st_theme_node_get_length (node, "column-spacing");
  self->layout->row_spacing = st_theme_node_get_length (node, "row-spacing");
  self->layout->max_column_spacing =
    st_theme_node_lookup_length (node, "max-column-spacing", FALSE, &value) ? (int) value : -1;
  self->layout->max_row_spacing =
    st_theme_node_lookup_length (node, "max-row-spacing", FALSE, &value) ? (int) value : -1;

  update_padding (self);
  layout_changed (self->layout);
}

static gboolean
emit_pages_changed (gpointer data)
{
  ShellIconGrid *self = data;

  self->pages_changed_later_id = 0;
  g_signal_emit (self, signals[PAGES_CHANGED], 0);
  return G_SOURCE_REMOVE;
}

static void
on_layout_pages_changed (ShellIconGrid *self)
{
  if (!self->allocating)
    g_signal_emit (self, signals[PAGES_CHANGED], 0);
  else if (self->pages_changed_later_id == 0)
    self->pages_changed_later_id =
      meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                       emit_pages_changed, self, NULL);
}

static void
shell_icon_grid_dispose (GObject *object)
{
  ShellIconGrid *self = SHELL_ICON_GRID (object);

  if (self->go_to_page_later_id)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->go_to_page_later_id);
      self->go_to_page_later_id = 0;
    }
  if (self->pages_changed_later_id)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->pages_changed_later_id);
      self->pages_changed_later_id = 0;
    }
  if (self->layout_changed_later_id)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->layout_changed_later_id);
      self->layout_changed_later_id = 0;
    }
  if (self->layout)
    g_signal_handlers_disconnect_by_func (self->layout, on_layout_pages_changed, self);
  self->layout = NULL;

  G_OBJECT_CLASS (shell_icon_grid_parent_class)->dispose (object);
}

static void
shell_icon_grid_finalize (GObject *object)
{
  ShellIconGrid *self = SHELL_ICON_GRID (object);

  g_free (self->grid_modes);

  G_OBJECT_CLASS (shell_icon_grid_parent_class)->finalize (object);
}

static void
shell_icon_grid_class_init (ShellIconGridClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  StWidgetClass *widget_class = ST_WIDGET_CLASS (klass);

  object_class->dispose = shell_icon_grid_dispose;
  object_class->finalize = shell_icon_grid_finalize;

  actor_class->allocate = shell_icon_grid_allocate;
  actor_class->child_added = shell_icon_grid_child_added;
  actor_class->child_removed = shell_icon_grid_child_removed;

  widget_class->style_changed = shell_icon_grid_style_changed;

  signals[PAGES_CHANGED] =
    g_signal_new ("pages-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_icon_grid_init (ShellIconGrid *self)
{
  self->current_mode = -1;
  shell_icon_grid_set_grid_modes (self, NULL, 0);
}

/**
 * shell_icon_grid_new:
 *
 * Returns: a new app grid
 */
ShellIconGrid *
shell_icon_grid_new (gboolean          allow_incomplete_pages,
                     int               columns_per_page,
                     int               rows_per_page,
                     ClutterActorAlign page_halign,
                     ClutterActorAlign page_valign)
{
  ShellIconGridLayout *layout = g_object_new (SHELL_TYPE_ICON_GRID_LAYOUT, NULL);
  ShellIconGrid *self;

  layout->allow_incomplete_pages = allow_incomplete_pages;
  layout->columns_per_page = columns_per_page;
  layout->rows_per_page = rows_per_page;
  layout->page_halign = page_halign;
  layout->page_valign = page_valign;

  self = g_object_new (SHELL_TYPE_ICON_GRID,
                       "style-class", "icon-grid",
                       "layout-manager", layout,
                       "x-expand", TRUE,
                       "y-expand", TRUE,
                       "accessible-name", _("App grid"),
                       "accessible-role", ATK_ROLE_GROUPING,
                       NULL);
  self->layout = layout;
  g_signal_connect_swapped (layout, "pages-changed", G_CALLBACK (on_layout_pages_changed), self);

  return self;
}

void
shell_icon_grid_set_grid_modes (ShellIconGrid           *self,
                                const ShellIconGridMode *modes,
                                int                      n_modes)
{
  if (!modes)
    {
      modes = default_grid_modes;
      n_modes = G_N_ELEMENTS (default_grid_modes);
    }

  g_free (self->grid_modes);
  self->grid_modes = g_memdup2 (modes, sizeof (ShellIconGridMode) * n_modes);
  self->n_grid_modes = n_modes;
  self->current_mode = -1;
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

/**
 * shell_icon_grid_add_item:
 * @self: the grid
 * @item: the item, not yet in the grid
 * @page: the page, -1 for the last one; the page after the last makes a new one
 * @index: the position in the page, -1 for the end; past the page's end
 *   the item goes to the next page
 */
void
shell_icon_grid_add_item (ShellIconGrid *self,
                          ClutterActor  *item,
                          int            page,
                          int            index)
{
  ShellIconGridLayout *layout = self->layout;

  g_return_if_fail (SHELL_IS_APP_VIEW_ITEM (item));
  g_return_if_fail (!g_hash_table_contains (layout->items, item));
  g_return_if_fail (page <= (int) layout->pages->len);

  if (page != -1 && index == -1)
    page = find_best_page_to_append (layout, page);

  layout->should_ease_items = TRUE;

  clutter_actor_add_child (CLUTTER_ACTOR (self), item);
  add_item_to_page (layout, item, page, index);
}

void
shell_icon_grid_move_item (ShellIconGrid *self,
                           ClutterActor  *item,
                           int            new_page,
                           int            new_position)
{
  ShellIconGridLayout *layout = self->layout;

  g_return_if_fail (g_hash_table_contains (layout->items, item));

  layout->should_ease_items = TRUE;
  remove_item_data (layout, item);

  if (new_page != -1 && new_position == -1)
    new_page = find_best_page_to_append (layout, new_page);

  add_item_to_page (layout, item, new_page, new_position);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

void
shell_icon_grid_remove_item (ShellIconGrid *self,
                             ClutterActor  *item)
{
  ShellIconGridLayout *layout = self->layout;
  g_autoptr (ClutterActor) ref = NULL;

  g_return_if_fail (g_hash_table_contains (layout->items, item));

  layout->should_ease_items = TRUE;
  ref = g_object_ref (item);
  clutter_actor_remove_child (CLUTTER_ACTOR (self), item);
  remove_item_data (layout, item);
}

static gboolean
go_to_page_later (gpointer data)
{
  ShellIconGrid *self = data;
  StAdjustment *adjustment;

  self->go_to_page_later_id = 0;

  if (self->layout->orientation == CLUTTER_ORIENTATION_VERTICAL)
    st_scrollable_get_adjustments (ST_SCROLLABLE (self), NULL, &adjustment);
  else
    st_scrollable_get_adjustments (ST_SCROLLABLE (self), &adjustment, NULL);

  shell_ease_adjustment (adjustment, self->go_to_page_value,
                         self->go_to_page_animate ? PAGE_SWITCH_TIME : 0,
                         CLUTTER_EASE_OUT_CUBIC);
  return G_SOURCE_REMOVE;
}

void
shell_icon_grid_go_to_page (ShellIconGrid *self,
                            int            page,
                            gboolean       animate)
{
  if (page < 0 || page >= (int) self->layout->pages->len)
    return;

  if (self->layout->orientation == CLUTTER_ORIENTATION_VERTICAL)
    self->go_to_page_value = page * self->layout->page_height;
  else
    self->go_to_page_value = page * self->layout->page_width;

  self->current_page = page;
  self->go_to_page_animate = animate && clutter_actor_is_mapped (CLUTTER_ACTOR (self));

  if (self->go_to_page_later_id == 0)
    self->go_to_page_later_id =
      meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                       go_to_page_later, self, NULL);
}

int
shell_icon_grid_get_current_page (ShellIconGrid *self)
{
  return self->current_page;
}

int
shell_icon_grid_get_n_pages (ShellIconGrid *self)
{
  return self->layout->pages->len;
}

int
shell_icon_grid_get_item_page (ShellIconGrid *self,
                               ClutterActor  *item)
{
  ItemData *data = g_hash_table_lookup (self->layout->items, item);

  return data ? data->page_index : -1;
}

void
shell_icon_grid_get_item_position (ShellIconGrid *self,
                                   ClutterActor  *item,
                                   int           *page,
                                   int           *position)
{
  ItemData *data = g_hash_table_lookup (self->layout->items, item);
  guint index;

  *page = -1;
  *position = -1;
  if (!data)
    return;

  *page = data->page_index;
  if (g_ptr_array_find (get_page (self->layout, data->page_index)->visible_children, item, &index))
    *position = index;
}

ClutterActor *
shell_icon_grid_get_item_at (ShellIconGrid *self,
                             int            page,
                             int            position)
{
  Page *p;

  if (page < 0 || page >= (int) self->layout->pages->len)
    return NULL;

  p = get_page (self->layout, page);
  if (position < 0 || position >= (int) p->visible_children->len)
    return NULL;

  return p->visible_children->pdata[position];
}

/**
 * shell_icon_grid_get_items_at_page:
 *
 * Returns: (transfer container): the items of @page
 */
GPtrArray *
shell_icon_grid_get_items_at_page (ShellIconGrid *self,
                                   int            page,
                                   gboolean       visible_only)
{
  Page *p;

  if (page < 0 || page >= (int) self->layout->pages->len)
    return g_ptr_array_new ();

  p = get_page (self->layout, page);
  return g_ptr_array_copy (visible_only ? p->visible_children : p->children, NULL, NULL);
}

/**
 * shell_icon_grid_get_drop_target:
 * @self: the grid
 * @x: horizontal position, relative to the grid
 * @y: vertical position, relative to the grid
 * @page: (out): the page under the position
 * @position: (out): the item index, or -1 over empty space
 * @location: (out): where on the item the position is
 */
void
shell_icon_grid_get_drop_target (ShellIconGrid     *self,
                                 float              x,
                                 float              y,
                                 int               *page,
                                 int               *position,
                                 ShellDragLocation *location)
{
  ShellIconGridLayout *layout = self->layout;
  gboolean rtl = shell_util_is_rtl (NULL);
  float child_size, left_empty_space, top_empty_space, h_spacing, v_spacing;
  float adj_x = x, adj_y = y, grid_width, grid_height;
  gboolean in_top, in_left, in_right, in_bottom;
  Page *p;
  int page_index;

  *page = 0;
  *position = 0;
  *location = SHELL_DRAG_LOCATION_INVALID;

  if (layout->page_width == 0 || layout->page_height == 0)
    return;

  child_size = get_children_max_size (layout);
  calculate_spacing (layout, child_size, &left_empty_space, &top_empty_space,
                     &h_spacing, &v_spacing);

  page_index = layout->orientation == CLUTTER_ORIENTATION_VERTICAL
               ? (int) floorf (y / layout->page_height)
               : (int) floorf (x / layout->page_width);

  /* Out of bounds */
  if (page_index < 0 || page_index >= (int) layout->pages->len)
    return;

  if (rtl && layout->orientation == CLUTTER_ORIENTATION_HORIZONTAL)
    page_index = layout->pages->len - page_index - 1;

  /* Get page-relative coordinates */
  if (layout->orientation == CLUTTER_ORIENTATION_HORIZONTAL)
    adj_x = fmodf (adj_x, layout->page_width);
  else
    adj_y = fmodf (adj_y, layout->page_height);

  grid_width = child_size * layout->columns_per_page + h_spacing * (layout->columns_per_page - 1);
  grid_height = child_size * layout->rows_per_page + v_spacing * (layout->rows_per_page - 1);

  in_top = adj_y < top_empty_space;
  in_left = adj_x < left_empty_space;
  in_right = adj_x > left_empty_space + grid_width;
  in_bottom = adj_y > top_empty_space + grid_height;

  if (in_top || in_bottom)
    return;

  p = get_page (layout, page_index);
  for (guint i = 0; i < p->visible_children->len; i++)
    {
      ClutterActor *item = p->visible_children->pdata[i];
      gboolean first_in_row = i % layout->columns_per_page == 0;
      gboolean last_in_row = (int) (i % layout->columns_per_page) == layout->columns_per_page - 1;
      ClutterActorBox child_box;
      ShellDragLocation drag_location;

      clutter_actor_get_allocation_box (item, &child_box);

      /* Check icon boundaries */
      if ((in_left && first_in_row) || (in_right && last_in_row))
        {
          if (y < child_box.y1 - v_spacing / 2 || y > child_box.y2 + v_spacing / 2)
            continue;
        }
      else if (x < child_box.x1 - h_spacing / 2 || x > child_box.x2 + h_spacing / 2 ||
               y < child_box.y1 - v_spacing / 2 || y > child_box.y2 + v_spacing / 2)
        {
          continue;
        }

      if (x < child_box.x1 + SHELL_ICON_GRID_LEFT_DIVIDER_LEEWAY)
        drag_location = SHELL_DRAG_LOCATION_START_EDGE;
      else if (x > child_box.x2 - SHELL_ICON_GRID_RIGHT_DIVIDER_LEEWAY)
        drag_location = SHELL_DRAG_LOCATION_END_EDGE;
      else
        drag_location = SHELL_DRAG_LOCATION_ON_ICON;

      if (rtl)
        {
          if (drag_location == SHELL_DRAG_LOCATION_START_EDGE)
            drag_location = SHELL_DRAG_LOCATION_END_EDGE;
          else if (drag_location == SHELL_DRAG_LOCATION_END_EDGE)
            drag_location = SHELL_DRAG_LOCATION_START_EDGE;
        }

      *page = page_index;
      *position = i;
      *location = drag_location;
      return;
    }

  *page = page_index;
  *position = -1;
  *location = SHELL_DRAG_LOCATION_EMPTY_SPACE;
}

int
shell_icon_grid_get_items_per_page (ShellIconGrid *self)
{
  return self->layout->rows_per_page * self->layout->columns_per_page;
}

int
shell_icon_grid_get_columns_per_page (ShellIconGrid *self)
{
  return self->layout->columns_per_page;
}

int
shell_icon_grid_get_column_spacing (ShellIconGrid *self)
{
  return self->layout->column_spacing;
}

gboolean
shell_icon_grid_get_allow_incomplete_pages (ShellIconGrid *self)
{
  return self->layout->allow_incomplete_pages;
}

void
shell_icon_grid_get_indicators_padding (ShellIconGrid *self,
                                        float         *left,
                                        float         *right)
{
  *left = self->indicators_left;
  *right = self->indicators_right;
}

void
shell_icon_grid_set_indicators_padding (ShellIconGrid *self,
                                        float          left,
                                        float          right)
{
  if (self->indicators_left == left && self->indicators_right == right)
    return;

  self->indicators_left = left;
  self->indicators_right = right;
  update_padding (self);
  /* The app view's layout sets the padding while it allocates, so the grid
   * relays out with it on the next frame, not inside this layout pass */
  if (self->layout_changed_later_id == 0)
    self->layout_changed_later_id =
      meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                       layout_changed_later, self, NULL);
}
