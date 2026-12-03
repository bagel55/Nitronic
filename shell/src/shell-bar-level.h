/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_BAR_LEVEL (shell_bar_level_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellBarLevel, shell_bar_level, SHELL, BAR_LEVEL, StDrawingArea)

struct _ShellBarLevelClass
{
  StDrawingAreaClass parent_class;
};

ShellBarLevel *shell_bar_level_new                 (void);

double         shell_bar_level_get_value           (ShellBarLevel *self);
void           shell_bar_level_set_value           (ShellBarLevel *self,
                                                    double         value);
double         shell_bar_level_get_maximum_value   (ShellBarLevel *self);
void           shell_bar_level_set_maximum_value   (ShellBarLevel *self,
                                                    double         value);
double         shell_bar_level_get_overdrive_start (ShellBarLevel *self);
void           shell_bar_level_set_overdrive_start (ShellBarLevel *self,
                                                    double         value);

G_END_DECLS
