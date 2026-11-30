/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-mpris.h"
#include "shell-notification.h"

G_BEGIN_DECLS

#define SHELL_TYPE_SCALE_LAYOUT (shell_scale_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellScaleLayout, shell_scale_layout, SHELL, SCALE_LAYOUT, ClutterBinLayout)

ShellScaleLayout *shell_scale_layout_new                 (void);
gboolean          shell_scale_layout_get_scaling_enabled (ShellScaleLayout *self);
void              shell_scale_layout_set_scaling_enabled (ShellScaleLayout *self,
                                                          gboolean          enabled);

#define SHELL_TYPE_MESSAGE (shell_message_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellMessage, shell_message, SHELL, MESSAGE, StButton)

/**
 * ShellMessageClass:
 * @close: class handler of #ShellMessage::close
 * @can_close: whether the user may close the message
 */
struct _ShellMessageClass
{
  StButtonClass parent_class;

  void     (* close)     (ShellMessage *self);
  gboolean (* can_close) (ShellMessage *self);
};

void      shell_message_close              (ShellMessage *self);
gboolean  shell_message_can_close          (ShellMessage *self);
void      shell_message_expand             (ShellMessage *self,
                                            gboolean      animate);
void      shell_message_unexpand           (ShellMessage *self,
                                            gboolean      animate);
gboolean  shell_message_get_expanded       (ShellMessage *self);
void      shell_message_set_action_area    (ShellMessage *self,
                                            ClutterActor *actor);
StButton *shell_message_get_expand_button  (ShellMessage *self);
void      shell_message_set_title          (ShellMessage *self,
                                            const char   *title);
void      shell_message_set_body           (ShellMessage *self,
                                            const char   *body);
void      shell_message_set_icon           (ShellMessage *self,
                                            GIcon        *icon);

#define SHELL_TYPE_NOTIFICATION_MESSAGE (shell_notification_message_get_type ())
G_DECLARE_FINAL_TYPE (ShellNotificationMessage, shell_notification_message,
                      SHELL, NOTIFICATION_MESSAGE, ShellMessage)

ShellNotificationMessage *shell_notification_message_new              (ShellNotification        *notification);
ShellNotification        *shell_notification_message_get_notification (ShellNotificationMessage *self);

#define SHELL_TYPE_MEDIA_MESSAGE (shell_media_message_get_type ())
G_DECLARE_FINAL_TYPE (ShellMediaMessage, shell_media_message, SHELL, MEDIA_MESSAGE, ShellMessage)

ShellMediaMessage *shell_media_message_new (ShellMprisPlayer *player);

/* Text helpers shared with other message displays */
char *shell_util_fix_markup (const char *text,
                             gboolean    allow_markup);

G_END_DECLS
