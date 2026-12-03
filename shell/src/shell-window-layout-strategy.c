/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Window Thumbnail Layout Algorithm
 * =================================
 *
 * Computes layouts with some number of rows, rates each by the scale of
 * its thumbnails and the share of the area it uses, and stops at the first
 * one worse than the previous. Windows are added to a row until it holds
 * too many, then a new row starts.
 *
 * Each thumbnail's scale is the window scale (which only enlarges small
 * windows, so it is stable) times the layout scale (which fits the whole
 * unscaled layout into the area). Row and column spacing are constant, so
 * they are taken out of the area before fitting and added back after.
 * No thumbnail may be larger than WINDOW_PREVIEW_MAXIMUM_SCALE: larger ones
 * keep their cell but are shrunk inside it, centered horizontally and
 * aligned to the bottom.
 * Replaces UnalignedLayoutStrategy in js/ui/workspace.js.
 */

#include "config.h"

#include <math.h>

#include "shell-window-layout-strategy.h"

#define WINDOW_PREVIEW_MAXIMUM_SCALE 0.95f

/* When a new layout's weighted scale and space are worse than the previous
 * layout's, stop looking. */
#define LAYOUT_SCALE_WEIGHT 1.f
#define LAYOUT_SPACE_WEIGHT 0.1f

typedef struct
{
  float x, y;
  float width, height;           /* scaled; width includes the spacing */
  float full_width, full_height; /* unscaled, without spacing */
  float additional_scale;
  GPtrArray *windows;            /* const ShellLayoutWindow * */
} Row;

struct _ShellWindowLayout
{
  float monitor_height;
  float row_spacing;
  float column_spacing;

  ShellLayoutWindow *windows;   /* owned copy; rows point into it */
  int num_rows;
  Row *rows;
  int max_columns;
  float grid_width;
  float grid_height;
  float scale;
};

static float
compute_window_scale (ShellWindowLayout       *layout,
                      const ShellLayoutWindow *window)
{
  /* Thumbnail height matters more than width, so two windows of equal
   * height but different widths line up. Small windows (a calculator) are
   * enlarged a bit: map the share of the monitor from [0, 1] to [1.5, 1]. */
  float ratio = layout->monitor_height > 0
                ? window->bounding_box.size.height / layout->monitor_height : 0;

  return 1.5f + (1.f - 1.5f) * ratio;
}

static float
window_center_x (const ShellLayoutWindow *window)
{
  return window->bounding_box.origin.x + window->bounding_box.size.width / 2;
}

static float
window_center_y (const ShellLayoutWindow *window)
{
  return window->bounding_box.origin.y + window->bounding_box.size.height / 2;
}

static int
compare_center_x (gconstpointer a,
                  gconstpointer b)
{
  float ax = window_center_x (*(const ShellLayoutWindow **) a);
  float bx = window_center_x (*(const ShellLayoutWindow **) b);

  return (ax > bx) - (ax < bx);
}

static int
compare_center_y (gconstpointer a,
                  gconstpointer b)
{
  float ay = window_center_y (*(const ShellLayoutWindow **) a);
  float by = window_center_y (*(const ShellLayoutWindow **) b);

  return (ay > by) - (ay < by);
}

static gboolean
keep_same_row (Row   *row,
               float  width,
               float  ideal_row_width)
{
  float old_ratio, new_ratio;

  if (row->full_width + width <= ideal_row_width)
    return TRUE;

  old_ratio = row->full_width / ideal_row_width;
  new_ratio = (row->full_width + width) / ideal_row_width;

  return fabsf (1 - new_ratio) < fabsf (1 - old_ratio);
}

static ShellWindowLayout *
compute_layout (const ShellLayoutWindow *windows,
                guint                    n_windows,
                float                    monitor_height,
                float                    row_spacing,
                float                    column_spacing,
                int                      num_rows)
{
  ShellWindowLayout *layout = g_new0 (ShellWindowLayout, 1);
  g_autoptr (GPtrArray) sorted = g_ptr_array_new ();
  float total_width = 0, ideal_row_width;
  Row *max_row = NULL;
  guint window_idx = 0;

  layout->monitor_height = monitor_height;
  layout->row_spacing = row_spacing;
  layout->column_spacing = column_spacing;
  layout->num_rows = num_rows;
  layout->rows = g_new0 (Row, num_rows);
  layout->windows = g_memdup2 (windows, n_windows * sizeof (ShellLayoutWindow));

  for (guint i = 0; i < n_windows; i++)
    {
      total_width += layout->windows[i].bounding_box.size.width *
                     compute_window_scale (layout, &layout->windows[i]);
      g_ptr_array_add (sorted, &layout->windows[i]);
    }

  ideal_row_width = total_width / num_rows;

  /* Sort windows vertically to minimize travel distance.
   * This affects what rows the windows get placed in. */
  g_ptr_array_sort (sorted, compare_center_y);

  for (int i = 0; i < num_rows; i++)
    {
      Row *row = &layout->rows[i];

      row->windows = g_ptr_array_new ();

      for (; window_idx < sorted->len; window_idx++)
        {
          const ShellLayoutWindow *window = g_ptr_array_index (sorted, window_idx);
          float s = compute_window_scale (layout, window);
          float width = window->bounding_box.size.width * s;
          float height = window->bounding_box.size.height * s;

          row->full_height = MAX (row->full_height, height);

          /* either new width is < idealWidth or new width is nearer from
           * idealWidth then oldWidth */
          if (keep_same_row (row, width, ideal_row_width) || i == num_rows - 1)
            {
              g_ptr_array_add (row->windows, (gpointer) window);
              row->full_width += width;
            }
          else
            {
              break;
            }
        }
    }

  for (int i = 0; i < num_rows; i++)
    {
      Row *row = &layout->rows[i];

      /* Sort windows horizontally to minimize travel distance. */
      g_ptr_array_sort (row->windows, compare_center_x);

      if (!max_row || row->full_width > max_row->full_width)
        max_row = row;
      layout->grid_height += row->full_height;
    }

  layout->max_columns = max_row->windows->len;
  layout->grid_width = max_row->full_width;

  return layout;
}

/* @num / @den, without the infinities and NaNs a zero-sized window or an area
 * smaller than its spacing would give: those reached clutter_actor_allocate()
 * as NaN slots. A ratio with nothing to scale imposes no limit. */
static float
fit_ratio (float num, float den)
{
  return den > 0 ? MAX (num, 0) / den : G_MAXFLOAT;
}

static void
compute_scale_and_space (ShellWindowLayout     *layout,
                         const graphene_rect_t *area,
                         float                 *out_scale,
                         float                 *out_space)
{
  float hspacing = (layout->max_columns - 1) * layout->column_spacing;
  float vspacing = (layout->num_rows - 1) * layout->row_spacing;
  float spaced_width = area->size.width - hspacing;
  float spaced_height = area->size.height - vspacing;
  float horizontal_scale = fit_ratio (spaced_width, layout->grid_width);
  float vertical_scale = fit_ratio (spaced_height, layout->grid_height);
  float scale, scaled_width, scaled_height;

  scale = MIN (MIN (horizontal_scale, vertical_scale), WINDOW_PREVIEW_MAXIMUM_SCALE);

  scaled_width = layout->grid_width * scale + hspacing;
  scaled_height = layout->grid_height * scale + vspacing;

  layout->scale = scale;
  *out_scale = scale;
  *out_space = fit_ratio (scaled_width * scaled_height, area->size.width * area->size.height);
  if (*out_space == G_MAXFLOAT)
    *out_space = 0;
}

static gboolean
is_better_scale_and_space (float old_scale,
                           float old_space,
                           float scale,
                           float space)
{
  float space_power = (space - old_space) * LAYOUT_SPACE_WEIGHT;
  float scale_power = (scale - old_scale) * LAYOUT_SCALE_WEIGHT;

  if (scale > old_scale && space > old_space)
    return TRUE;   /* better scale and better space */
  else if (scale > old_scale && space <= old_space)
    return scale_power > space_power;
  else if (scale <= old_scale && space > old_space)
    return space_power > scale_power;
  else
    return FALSE;
}

/**
 * shell_window_layout_new_best: (skip)
 *
 * Returns: the layout with the best scale and use of @area, or %NULL with
 * no windows
 */
ShellWindowLayout *
shell_window_layout_new_best (const ShellLayoutWindow *windows,
                              guint                    n_windows,
                              float                    monitor_height,
                              float                    row_spacing,
                              float                    column_spacing,
                              const graphene_rect_t   *area)
{
  ShellWindowLayout *last_layout = NULL;
  int last_num_columns = -1;
  float last_scale = 0, last_space = 0;

  if (n_windows == 0)
    return NULL;

  for (int num_rows = 1; ; num_rows++)
    {
      int num_columns = (n_windows + num_rows - 1) / num_rows;
      ShellWindowLayout *layout;
      float scale, space;

      /* If adding a new row does not change column count just stop
       * (9 windows with 3 rows -> 3 columns, 4 rows -> 3 columns as well
       * => just use 3 rows then) */
      if (num_columns == last_num_columns)
        break;

      layout = compute_layout (windows, n_windows, monitor_height,
                               row_spacing, column_spacing, num_rows);
      compute_scale_and_space (layout, area, &scale, &space);

      if (last_layout && !is_better_scale_and_space (last_scale, last_space, scale, space))
        {
          shell_window_layout_free (layout);
          break;
        }

      g_clear_pointer (&last_layout, shell_window_layout_free);
      last_layout = layout;
      last_num_columns = num_columns;
      last_scale = scale;
      last_space = space;
    }

  /* The final layout's scale must be the one it was rated with. */
  compute_scale_and_space (last_layout, area, &last_scale, &last_space);

  return last_layout;
}

/**
 * shell_window_layout_get_slots: (skip)
 *
 * Returns: (transfer full): a #ShellLayoutSlot for each window, inside @area
 */
GArray *
shell_window_layout_get_slots (ShellWindowLayout     *layout,
                               const graphene_rect_t *area)
{
  GArray *slots = g_array_new (FALSE, FALSE, sizeof (ShellLayoutSlot));
  float height_without_spacing = 0, vertical_spacing, additional_vertical_scale;
  float compensation = 0, y = 0;
  float scale = layout->scale;

  for (int i = 0; i < layout->num_rows; i++)
    {
      Row *row = &layout->rows[i];

      row->width = row->full_width * scale + (row->windows->len - 1) * layout->column_spacing;
      row->height = row->full_height * scale;
      height_without_spacing += row->height;
    }

  vertical_spacing = (layout->num_rows - 1) * layout->row_spacing;
  additional_vertical_scale =
    MIN (1, fit_ratio (area->size.height - vertical_spacing, height_without_spacing));

  for (int i = 0; i < layout->num_rows; i++)
    {
      Row *row = &layout->rows[i];
      float horizontal_spacing = (row->windows->len - 1) * layout->column_spacing;
      float width_without_spacing = row->width - horizontal_spacing;
      float additional_horizontal_scale =
        MIN (1, fit_ratio (area->size.width - horizontal_spacing, width_without_spacing));

      /* If this row doesn't fit, apply an additional scale to it. */
      if (additional_horizontal_scale < additional_vertical_scale)
        {
          row->additional_scale = additional_horizontal_scale;
          /* Only the scaling in addition to the vertical one is centered. */
          compensation += (additional_vertical_scale - additional_horizontal_scale) * row->height;
        }
      else
        {
          row->additional_scale = additional_vertical_scale;
        }

      row->x = area->origin.x +
               MAX (area->size.width -
                    (width_without_spacing * row->additional_scale + horizontal_spacing), 0) / 2;
      row->y = area->origin.y +
               MAX (area->size.height - (height_without_spacing + vertical_spacing), 0) / 2 + y;
      y += row->height * row->additional_scale + layout->row_spacing;
    }

  compensation /= 2;

  for (int i = 0; i < layout->num_rows; i++)
    {
      Row *row = &layout->rows[i];
      float row_y = row->y + compensation;
      float row_height = row->height * row->additional_scale;
      float x = row->x;

      for (guint j = 0; j < row->windows->len; j++)
        {
          const ShellLayoutWindow *window = g_ptr_array_index (row->windows, j);
          float s = scale * compute_window_scale (layout, window) * row->additional_scale;
          float cell_width = window->bounding_box.size.width * s;
          float cell_height = window->bounding_box.size.height * s;
          ShellLayoutSlot slot;
          float clone_x, clone_y;

          s = MIN (s, WINDOW_PREVIEW_MAXIMUM_SCALE);
          slot.width = window->bounding_box.size.width * s;
          slot.height = window->bounding_box.size.height * s;

          clone_x = x + (cell_width - slot.width) / 2;

          /* One row: center vertically. More: align to the row's bottom. */
          if (layout->num_rows == 1)
            clone_y = row_y + (row_height - slot.height) / 2;
          else
            clone_y = row_y + row_height - cell_height;

          /* Align with the pixel grid to prevent blurry windows at scale = 1 */
          slot.x = floorf (clone_x);
          slot.y = floorf (clone_y);
          slot.data = window->data;
          g_array_append_val (slots, slot);

          x += cell_width + layout->column_spacing;
        }
    }

  return slots;
}

void
shell_window_layout_free (ShellWindowLayout *layout)
{
  if (!layout)
    return;

  for (int i = 0; i < layout->num_rows; i++)
    g_clear_pointer (&layout->rows[i].windows, g_ptr_array_unref);
  g_free (layout->rows);
  g_free (layout->windows);
  g_free (layout);
}
