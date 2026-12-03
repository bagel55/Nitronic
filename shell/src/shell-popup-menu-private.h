/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-popup-menu.h"

G_BEGIN_DECLS

ShellPopupSubMenu *_shell_popup_sub_menu_new (ClutterActor *source_actor,
                                              ClutterActor *arrow);

void _shell_popup_menu_base_set_opened_sub_menu (ShellPopupMenuBase *self,
                                                 ShellPopupMenuBase *submenu);

G_END_DECLS
