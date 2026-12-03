/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

#include "shell-action-modes.h"
#include "shell-popup-menu.h"

G_BEGIN_DECLS

void            shell_entry_add_context_menu (StEntry         *entry,
                                              ShellActionMode  action_mode);
ShellPopupMenu *shell_entry_get_context_menu (StEntry         *entry);

G_END_DECLS
