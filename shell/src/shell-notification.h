/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gio/gio.h>

#include "shell-app.h"

G_BEGIN_DECLS

/**
 * ShellNotificationDestroyedReason:
 * @SHELL_NOTIFICATION_DESTROYED_REASON_EXPIRED: dismissed by the shell
 *   without user interaction
 * @SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED: destroyed as a result of
 *   a user action
 * @SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED: closed by the source
 *   that posted it
 * @SHELL_NOTIFICATION_DESTROYED_REASON_REPLACED: replaced by a newer version
 */
typedef enum
{
  SHELL_NOTIFICATION_DESTROYED_REASON_EXPIRED = 1,
  SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED = 2,
  SHELL_NOTIFICATION_DESTROYED_REASON_SOURCE_CLOSED = 3,
  SHELL_NOTIFICATION_DESTROYED_REASON_REPLACED = 4,
} ShellNotificationDestroyedReason;

/**
 * ShellNotificationUrgency:
 * @SHELL_NOTIFICATION_URGENCY_LOW: never shown as a banner
 * @SHELL_NOTIFICATION_URGENCY_NORMAL: normal urgency
 * @SHELL_NOTIFICATION_URGENCY_HIGH: high urgency
 * @SHELL_NOTIFICATION_URGENCY_CRITICAL: shown even when banners are off
 */
typedef enum
{
  SHELL_NOTIFICATION_URGENCY_LOW,
  SHELL_NOTIFICATION_URGENCY_NORMAL,
  SHELL_NOTIFICATION_URGENCY_HIGH,
  SHELL_NOTIFICATION_URGENCY_CRITICAL,
} ShellNotificationUrgency;

/**
 * ShellNotificationPrivacyScope:
 * @SHELL_NOTIFICATION_PRIVACY_SCOPE_USER: details are private to the user
 * @SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM: details are about the system and
 *   may be shown on the lock screen
 */
typedef enum
{
  SHELL_NOTIFICATION_PRIVACY_SCOPE_USER,
  SHELL_NOTIFICATION_PRIVACY_SCOPE_SYSTEM,
} ShellNotificationPrivacyScope;

#define SHELL_TYPE_MESSAGE_SOURCE (shell_message_source_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellMessageSource, shell_message_source,
                          SHELL, MESSAGE_SOURCE, GObject)

struct _ShellMessageSourceClass
{
  GObjectClass parent_class;
};

ShellMessageSource *shell_message_source_new       (void);
const char         *shell_message_source_get_title (ShellMessageSource *source);
void                shell_message_source_set_title (ShellMessageSource *source,
                                                    const char         *title);
GIcon              *shell_message_source_get_icon  (ShellMessageSource *source);
void                shell_message_source_set_icon  (ShellMessageSource *source,
                                                    GIcon              *icon);
const char         *shell_message_source_get_icon_name (ShellMessageSource *source);
void                shell_message_source_set_icon_name (ShellMessageSource *source,
                                                        const char         *icon_name);

#define SHELL_TYPE_NOTIFICATION_POLICY (shell_notification_policy_get_type ())
G_DECLARE_FINAL_TYPE (ShellNotificationPolicy, shell_notification_policy,
                      SHELL, NOTIFICATION_POLICY, GObject)

ShellNotificationPolicy *shell_notification_policy_new_generic         (void);
ShellNotificationPolicy *shell_notification_policy_new_for_application (const char *id);
ShellNotificationPolicy *shell_notification_policy_new_for_app         (ShellApp   *app);

const char *shell_notification_policy_get_id                     (ShellNotificationPolicy *policy);
gboolean    shell_notification_policy_get_enable                 (ShellNotificationPolicy *policy);
gboolean    shell_notification_policy_get_enable_sound           (ShellNotificationPolicy *policy);
gboolean    shell_notification_policy_get_show_banners           (ShellNotificationPolicy *policy);
gboolean    shell_notification_policy_get_force_expanded         (ShellNotificationPolicy *policy);
gboolean    shell_notification_policy_get_show_in_lock_screen    (ShellNotificationPolicy *policy);
gboolean    shell_notification_policy_get_details_in_lock_screen (ShellNotificationPolicy *policy);
void        shell_notification_policy_store                      (ShellNotificationPolicy *policy);
void        shell_notification_policy_destroy                    (ShellNotificationPolicy *policy);

#define SHELL_TYPE_NOTIFICATION_SOUND (shell_notification_sound_get_type ())
G_DECLARE_FINAL_TYPE (ShellNotificationSound, shell_notification_sound,
                      SHELL, NOTIFICATION_SOUND, GObject)

ShellNotificationSound *shell_notification_sound_new  (GFile      *file,
                                                       const char *theme_name);
void                    shell_notification_sound_play (ShellNotificationSound *sound);

typedef struct _ShellNotification ShellNotification;
typedef struct _ShellNotificationSource ShellNotificationSource;

#define SHELL_TYPE_NOTIFICATION_ACTION (shell_notification_action_get_type ())
G_DECLARE_FINAL_TYPE (ShellNotificationAction, shell_notification_action,
                      SHELL, NOTIFICATION_ACTION, GObject)

/**
 * ShellNotificationActionFunc:
 * @user_data: data passed to shell_notification_add_action()
 *
 * Called when a notification action is activated.
 */
typedef void (*ShellNotificationActionFunc) (gpointer user_data);

const char *shell_notification_action_get_label (ShellNotificationAction *action);
void        shell_notification_action_activate  (ShellNotificationAction *action);

#define SHELL_TYPE_NOTIFICATION (shell_notification_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNotification, shell_notification,
                          SHELL, NOTIFICATION, GObject)

struct _ShellNotificationClass
{
  GObjectClass parent_class;

  void (*activate) (ShellNotification *notification);
};

ShellNotification *shell_notification_new (ShellNotificationSource *source);

ShellNotificationSource *shell_notification_get_source (ShellNotification *notification);

const char *shell_notification_get_title     (ShellNotification *notification);
void        shell_notification_set_title     (ShellNotification *notification,
                                              const char        *title);
const char *shell_notification_get_body      (ShellNotification *notification);
void        shell_notification_set_body      (ShellNotification *notification,
                                              const char        *body);
GIcon      *shell_notification_get_gicon     (ShellNotification *notification);
void        shell_notification_set_gicon     (ShellNotification *notification,
                                              GIcon             *gicon);
void        shell_notification_set_icon_name (ShellNotification *notification,
                                              const char        *icon_name);

ShellNotificationUrgency shell_notification_get_urgency (ShellNotification *notification);
void        shell_notification_set_urgency   (ShellNotification        *notification,
                                              ShellNotificationUrgency  urgency);
ShellNotificationPrivacyScope shell_notification_get_privacy_scope (ShellNotification *notification);
void        shell_notification_set_privacy_scope (ShellNotification             *notification,
                                                  ShellNotificationPrivacyScope  scope);
gboolean    shell_notification_get_acknowledged (ShellNotification *notification);
void        shell_notification_set_acknowledged (ShellNotification *notification,
                                                 gboolean           acknowledged);
gboolean    shell_notification_get_resident  (ShellNotification *notification);
void        shell_notification_set_resident  (ShellNotification *notification,
                                              gboolean           resident);
void        shell_notification_set_is_transient (ShellNotification *notification,
                                                 gboolean           is_transient);

ShellNotificationAction *shell_notification_add_action (ShellNotification           *notification,
                                                        const char                  *label,
                                                        ShellNotificationActionFunc  callback,
                                                        gpointer                     user_data,
                                                        GDestroyNotify               notify);
void   shell_notification_remove_action (ShellNotification       *notification,
                                         ShellNotificationAction *action);
void   shell_notification_clear_actions (ShellNotification *notification);
GList *shell_notification_get_actions   (ShellNotification *notification);

void   shell_notification_play_sound (ShellNotification *notification);
void   shell_notification_activate   (ShellNotification *notification);
void   shell_notification_destroy    (ShellNotification                *notification,
                                      ShellNotificationDestroyedReason  reason);

#define SHELL_TYPE_NOTIFICATION_SOURCE (shell_notification_source_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellNotificationSource, shell_notification_source,
                          SHELL, NOTIFICATION_SOURCE, ShellMessageSource)

struct _ShellNotificationSourceClass
{
  ShellMessageSourceClass parent_class;

  void (*open)             (ShellNotificationSource *source);
  void (*add_notification) (ShellNotificationSource *source,
                            ShellNotification       *notification);
};

ShellNotificationSource *shell_notification_source_new (const char *title,
                                                        const char *icon_name);

ShellNotificationPolicy *shell_notification_source_get_policy (ShellNotificationSource *source);
void   shell_notification_source_set_policy (ShellNotificationSource *source,
                                             ShellNotificationPolicy *policy);
int    shell_notification_source_get_count        (ShellNotificationSource *source);
int    shell_notification_source_get_unseen_count (ShellNotificationSource *source);
ShellNotificationPrivacyScope shell_notification_source_get_narrowest_privacy_scope (ShellNotificationSource *source);
GList *shell_notification_source_get_notifications (ShellNotificationSource *source);

void   shell_notification_source_add_notification (ShellNotificationSource *source,
                                                   ShellNotification       *notification);
void   shell_notification_source_open             (ShellNotificationSource *source);
void   shell_notification_source_destroy          (ShellNotificationSource          *source,
                                                   ShellNotificationDestroyedReason  reason);
void   shell_notification_source_destroy_non_resident_notifications (ShellNotificationSource *source);

#define SHELL_TYPE_NOTIFICATION_MANAGER (shell_notification_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellNotificationManager, shell_notification_manager,
                      SHELL, NOTIFICATION_MANAGER, GObject)

ShellNotificationManager *shell_notification_manager_get_default (void);

void     shell_notification_manager_add         (ShellNotificationManager *manager,
                                                 ShellNotificationSource  *source);
gboolean shell_notification_manager_contains    (ShellNotificationManager *manager,
                                                 ShellNotificationSource  *source);
GList   *shell_notification_manager_get_sources (ShellNotificationManager *manager);
ShellNotificationSource *shell_notification_manager_get_system_source (ShellNotificationManager *manager);

G_END_DECLS
