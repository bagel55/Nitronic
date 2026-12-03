/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/* The maximum size of a thumbnail: 5% of the screen width and height */
#define SHELL_MAX_THUMBNAIL_SCALE 0.05

/* The strip of workspace thumbnails in the overview */
#define SHELL_TYPE_THUMBNAILS_BOX (shell_thumbnails_box_get_type ())
G_DECLARE_FINAL_TYPE (ShellThumbnailsBox, shell_thumbnails_box, SHELL, THUMBNAILS_BOX, StWidget)

ShellThumbnailsBox *shell_thumbnails_box_new (StAdjustment *scroll_adjustment,
                                              int           monitor_index);

void     shell_thumbnails_box_set_monitor_index      (ShellThumbnailsBox *self,
                                                      int                 monitor_index);
double   shell_thumbnails_box_get_max_thumbnail_scale (ShellThumbnailsBox *self);
gboolean shell_thumbnails_box_get_should_show        (ShellThumbnailsBox *self);
double   shell_thumbnails_box_get_expand_fraction    (ShellThumbnailsBox *self);
void     shell_thumbnails_box_set_expand_fraction    (ShellThumbnailsBox *self,
                                                      double              fraction);

G_END_DECLS
