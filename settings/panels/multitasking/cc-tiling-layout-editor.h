/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* A tile: fractions of the work area */
typedef struct {
    double x, y, width, height;
} CcTile;

#define CC_TYPE_TILING_LAYOUT_EDITOR (cc_tiling_layout_editor_get_type ())
G_DECLARE_FINAL_TYPE (CcTilingLayoutEditor, cc_tiling_layout_editor, CC, TILING_LAYOUT_EDITOR, GtkWidget)

GtkWidget *cc_tiling_layout_editor_new        (gboolean              editable);
void       cc_tiling_layout_editor_set_tiles  (CcTilingLayoutEditor *self,
                                               GArray               *tiles);
GArray    *cc_tiling_layout_editor_get_tiles  (CcTilingLayoutEditor *self);

G_END_DECLS
