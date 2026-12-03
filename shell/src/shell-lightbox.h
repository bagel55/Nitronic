/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_LIGHTBOX (shell_lightbox_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellLightbox, shell_lightbox, SHELL, LIGHTBOX, StBin)

struct _ShellLightboxClass
{
  StBinClass parent_class;
};

#define SHELL_LIGHTBOX_DEFAULT_FADE_FACTOR 0.4f

ShellLightbox *shell_lightbox_new       (ClutterActor *container,
                                         gboolean      inhibit_events,
                                         float         fade_factor,
                                         gboolean      radial_effect);
gboolean       shell_lightbox_get_active (ShellLightbox *self);
void           shell_lightbox_light_on   (ShellLightbox *self,
                                          guint          fade_in_time);
void           shell_lightbox_light_off  (ShellLightbox *self,
                                          guint          fade_out_time);
void           shell_lightbox_highlight  (ShellLightbox *self,
                                          ClutterActor  *actor);

G_END_DECLS
