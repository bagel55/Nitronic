/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_PANEL_AUTOHIDE (shell_panel_autohide_get_type ())
G_DECLARE_FINAL_TYPE (ShellPanelAutohide, shell_panel_autohide, SHELL, PANEL_AUTOHIDE, GObject)

ShellPanelAutohide *shell_panel_autohide_new           (ClutterActor       *panel_box,
                                                        StWidget           *panel);
gboolean            shell_panel_autohide_get_active    (ShellPanelAutohide *self);
void                shell_panel_autohide_hold          (ShellPanelAutohide *self,
                                                        gboolean            hold);
void                shell_panel_autohide_set_menu_open (ShellPanelAutohide *self,
                                                        gboolean            open);

G_END_DECLS
