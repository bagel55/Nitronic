/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-popup-menu.h"

G_BEGIN_DECLS

#define SHELL_TYPE_PANEL_BUTTON_BOX (shell_panel_button_box_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPanelButtonBox, shell_panel_button_box,
                          SHELL, PANEL_BUTTON_BOX, StWidget)

struct _ShellPanelButtonBoxClass
{
  StWidgetClass parent_class;
};

StBin *shell_panel_button_box_get_container (ShellPanelButtonBox *self);

#define SHELL_TYPE_PANEL_BUTTON (shell_panel_button_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellPanelButton, shell_panel_button,
                          SHELL, PANEL_BUTTON, ShellPanelButtonBox)

struct _ShellPanelButtonClass
{
  ShellPanelButtonBoxClass parent_class;
};

ShellPanelButton   *shell_panel_button_new           (float               menu_alignment,
                                                      const char         *name_text,
                                                      gboolean            dont_create_menu);
ShellPopupMenuBase *shell_panel_button_get_menu      (ShellPanelButton   *self);
void                shell_panel_button_set_menu      (ShellPanelButton   *self,
                                                      ShellPopupMenuBase *menu);
void                shell_panel_button_set_sensitive (ShellPanelButton   *self,
                                                      gboolean            sensitive);

G_END_DECLS
