/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-notification.h"

G_BEGIN_DECLS

/**
 * ShellMessageTrayState:
 * @SHELL_MESSAGE_TRAY_STATE_HIDDEN: hidden
 * @SHELL_MESSAGE_TRAY_STATE_SHOWING: animating in
 * @SHELL_MESSAGE_TRAY_STATE_SHOWN: shown
 * @SHELL_MESSAGE_TRAY_STATE_HIDING: animating out
 *
 * Where a banner (or the lock screen, which uses the same states) is in its
 * show/hide cycle.
 */
typedef enum
{
  SHELL_MESSAGE_TRAY_STATE_HIDDEN,
  SHELL_MESSAGE_TRAY_STATE_SHOWING,
  SHELL_MESSAGE_TRAY_STATE_SHOWN,
  SHELL_MESSAGE_TRAY_STATE_HIDING,
} ShellMessageTrayState;

#define SHELL_TYPE_MESSAGE_TRAY (shell_message_tray_get_type ())
G_DECLARE_FINAL_TYPE (ShellMessageTray, shell_message_tray, SHELL, MESSAGE_TRAY, StWidget)

ShellMessageTray *shell_message_tray_new                  (ClutterActor     *panel_box);
ClutterActor     *shell_message_tray_get_banner_bin       (ShellMessageTray *self);

void              shell_message_tray_add                  (ShellMessageTray        *self,
                                                           ShellNotificationSource *source);
gboolean          shell_message_tray_contains             (ShellMessageTray        *self,
                                                           ShellNotificationSource *source);
GList            *shell_message_tray_get_sources          (ShellMessageTray        *self);

int               shell_message_tray_get_queue_count      (ShellMessageTray *self);
GList            *shell_message_tray_peek_queue           (ShellMessageTray *self);

ClutterActorAlign shell_message_tray_get_banner_alignment (ShellMessageTray *self);
void              shell_message_tray_set_banner_alignment (ShellMessageTray *self,
                                                           ClutterActorAlign align);
gboolean          shell_message_tray_get_banner_blocked   (ShellMessageTray *self);
void              shell_message_tray_set_banner_blocked   (ShellMessageTray *self,
                                                           gboolean          blocked);

void              shell_message_tray_set_drag_active      (ShellMessageTray *self,
                                                           gboolean          active);

G_END_DECLS
