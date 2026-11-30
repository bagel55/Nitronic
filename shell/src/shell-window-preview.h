/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <meta/window.h>
#include <st/st.h>

#include "shell-dnd.h"
#include "shell-overview.h"

G_BEGIN_DECLS

#define SHELL_WINDOW_DND_SIZE 256
#define SHELL_DRAGGING_WINDOW_OPACITY 100

/* A window (and its attached dialogs) in the window picker */
#define SHELL_TYPE_WINDOW_PREVIEW (shell_window_preview_get_type ())
G_DECLARE_FINAL_TYPE (ShellWindowPreview, shell_window_preview,
                      SHELL, WINDOW_PREVIEW, StWidget)

ShellWindowPreview *shell_window_preview_new (MetaWindow              *window,
                                              ShellDropTarget         *workspace,
                                              ShellOverviewAdjustment *overview_adjustment);

ClutterActor *shell_window_preview_get_window_container (ShellWindowPreview *preview);
MetaWindow   *shell_window_preview_get_meta_window      (ShellWindowPreview *preview);
gboolean      shell_window_preview_get_in_drag          (ShellWindowPreview *preview);
gboolean      shell_window_preview_get_overlay_enabled  (ShellWindowPreview *preview);
void          shell_window_preview_set_overlay_enabled  (ShellWindowPreview *preview,
                                                         gboolean            enabled);
void          shell_window_preview_get_bounding_box     (ShellWindowPreview *preview,
                                                         graphene_rect_t    *box);
void          shell_window_preview_overlap_heights      (ShellWindowPreview *preview,
                                                         float              *top,
                                                         float              *bottom);
void          shell_window_preview_chrome_heights       (ShellWindowPreview *preview,
                                                         float              *top,
                                                         float              *bottom);
void          shell_window_preview_chrome_widths        (ShellWindowPreview *preview,
                                                         float              *left,
                                                         float              *right);
void          shell_window_preview_show_overlay         (ShellWindowPreview *preview,
                                                         gboolean            animate);
void          shell_window_preview_hide_overlay         (ShellWindowPreview *preview,
                                                         gboolean            animate);
void          shell_window_preview_add_dialog           (ShellWindowPreview *preview,
                                                         MetaWindow         *dialog);
void          shell_window_preview_set_stack_above      (ShellWindowPreview *preview,
                                                         ShellWindowPreview *above);

G_END_DECLS
