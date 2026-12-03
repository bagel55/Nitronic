/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib.h>
#include <graphene.h>

G_BEGIN_DECLS

/* The window thumbnail layout of the overview: windows go into rows, the
 * number of rows chosen for the best scale and use of space. */

typedef struct
{
  graphene_rect_t bounding_box;   /* the window's frame, in stage coordinates */
  gpointer data;
} ShellLayoutWindow;

typedef struct
{
  float x, y, width, height;
  gpointer data;
} ShellLayoutSlot;

typedef struct _ShellWindowLayout ShellWindowLayout;

ShellWindowLayout *shell_window_layout_new_best   (const ShellLayoutWindow *windows,
                                                   guint                    n_windows,
                                                   float                    monitor_height,
                                                   float                    row_spacing,
                                                   float                    column_spacing,
                                                   const graphene_rect_t   *area);
GArray            *shell_window_layout_get_slots  (ShellWindowLayout       *layout,
                                                   const graphene_rect_t   *area);
void               shell_window_layout_free       (ShellWindowLayout       *layout);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (ShellWindowLayout, shell_window_layout_free)

G_END_DECLS
