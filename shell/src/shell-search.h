/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/* The overview's search entry: Ctrl+Return opens a new instance */
#define SHELL_TYPE_SEARCH_ENTRY (shell_search_entry_get_type ())
G_DECLARE_FINAL_TYPE (ShellSearchEntry, shell_search_entry, SHELL, SEARCH_ENTRY, StEntry)

ShellSearchEntry *shell_search_entry_new (void);

/* Searching as you type in the overview, and the results */
#define SHELL_TYPE_SEARCH_CONTROLLER (shell_search_controller_get_type ())
G_DECLARE_FINAL_TYPE (ShellSearchController, shell_search_controller,
                      SHELL, SEARCH_CONTROLLER, StWidget)

ShellSearchController *shell_search_controller_new (ShellSearchEntry *entry,
                                                    StButton         *show_apps_button);
gboolean shell_search_controller_get_search_active      (ShellSearchController *self);
void     shell_search_controller_prepare_to_enter_overview (ShellSearchController *self);
void     shell_search_controller_prepare_to_leave_overview (ShellSearchController *self);
void     shell_search_controller_reset                   (ShellSearchController *self);

G_END_DECLS
