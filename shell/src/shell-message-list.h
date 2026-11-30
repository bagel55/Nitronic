/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_MESSAGE_VIEW (shell_message_view_get_type ())
G_DECLARE_FINAL_TYPE (ShellMessageView, shell_message_view, SHELL, MESSAGE_VIEW, StViewport)

ShellMessageView *shell_message_view_new                (void);
gboolean          shell_message_view_get_empty          (ShellMessageView *self);
gboolean          shell_message_view_get_can_clear      (ShellMessageView *self);
ClutterActor     *shell_message_view_get_expanded_group (ShellMessageView *self);
void              shell_message_view_clear              (ShellMessageView *self);
void              shell_message_view_collapse           (ShellMessageView *self);

#define SHELL_TYPE_CALENDAR_MESSAGE_LIST (shell_calendar_message_list_get_type ())
G_DECLARE_FINAL_TYPE (ShellCalendarMessageList, shell_calendar_message_list,
                      SHELL, CALENDAR_MESSAGE_LIST, StWidget)

ShellCalendarMessageList *shell_calendar_message_list_new                   (void);
void                      shell_calendar_message_list_set_capture_container (ShellCalendarMessageList *self,
                                                                             ClutterActor             *container);

G_END_DECLS
