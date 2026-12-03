/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_FOCUS_CARET_TRACKER (shell_focus_caret_tracker_get_type ())
G_DECLARE_FINAL_TYPE (ShellFocusCaretTracker, shell_focus_caret_tracker, SHELL, FOCUS_CARET_TRACKER, GObject)

ShellFocusCaretTracker *shell_focus_caret_tracker_new                (void);
void                    shell_focus_caret_tracker_register_focus     (ShellFocusCaretTracker *self);
void                    shell_focus_caret_tracker_deregister_focus   (ShellFocusCaretTracker *self);
void                    shell_focus_caret_tracker_register_caret     (ShellFocusCaretTracker *self);
void                    shell_focus_caret_tracker_deregister_caret   (ShellFocusCaretTracker *self);

G_END_DECLS
