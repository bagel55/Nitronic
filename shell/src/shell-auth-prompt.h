/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>
#include <gdm/gdm-client.h>
#include <json-glib/json-glib.h>

#include "shell-batch.h"
#include "shell-modal-dialog.h"
#include "shell-user-verifier.h"

G_BEGIN_DECLS

/* A list of choices (certificates, PAM choice lists) */
#define SHELL_TYPE_AUTH_LIST (shell_auth_list_get_type ())
G_DECLARE_FINAL_TYPE (ShellAuthList, shell_auth_list, SHELL, AUTH_LIST, StBoxLayout)

ShellAuthList *shell_auth_list_new       (void);
void           shell_auth_list_add_item  (ShellAuthList *self,
                                          const char    *key,
                                          JsonObject    *content);
void           shell_auth_list_clear     (ShellAuthList *self);
guint          shell_auth_list_get_n_items (ShellAuthList *self);

/* A QR code of some text */
#define SHELL_TYPE_QR_CODE (shell_qr_code_get_type ())
G_DECLARE_FINAL_TYPE (ShellQrCode, shell_qr_code, SHELL, QR_CODE, StBin)

ShellQrCode *shell_qr_code_new      (int          size);
void         shell_qr_code_set_text (ShellQrCode *self,
                                     const char  *text);

/* Web login: QR code, URL and code, with Cancel and Done */
#define SHELL_TYPE_WEB_LOGIN_DIALOG (shell_web_login_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellWebLoginDialog, shell_web_login_dialog,
                      SHELL, WEB_LOGIN_DIALOG, StWidget)

ShellWebLoginDialog *shell_web_login_dialog_new          (void);
void                 shell_web_login_dialog_update       (ShellWebLoginDialog *self,
                                                          const char          *message,
                                                          const char          *url,
                                                          const char          *code,
                                                          gboolean             with_done);
gboolean             shell_web_login_dialog_get_loading  (ShellWebLoginDialog *self);
void                 shell_web_login_dialog_stop_loading (ShellWebLoginDialog *self);

/* The login options menu button; items are JSON objects with "name" and
 * optionally "iconName", "description", "sectionName". Only one item per
 * section is active. Criteria match items whose members all equal theirs. */
#define SHELL_TYPE_AUTH_MENU_BUTTON (shell_auth_menu_button_get_type ())
G_DECLARE_FINAL_TYPE (ShellAuthMenuButton, shell_auth_menu_button,
                      SHELL, AUTH_MENU_BUTTON, StButton)

ShellAuthMenuButton *shell_auth_menu_button_new          (const char * const *section_order,
                                                          gboolean            animate_visibility);
ShellAuthMenuButton *shell_auth_menu_button_new_indicator (gboolean           animate_visibility);
void                 shell_auth_menu_button_add_item     (ShellAuthMenuButton *self,
                                                          JsonObject          *item);
void                 shell_auth_menu_button_clear_items  (ShellAuthMenuButton *self,
                                                          JsonObject          *criteria);
void                 shell_auth_menu_button_set_active_item (ShellAuthMenuButton *self,
                                                             JsonObject          *criteria);
JsonObject          *shell_auth_menu_button_get_active_item (ShellAuthMenuButton *self,
                                                             JsonObject          *criteria);
void                 shell_auth_menu_button_update_visibility (ShellAuthMenuButton *self,
                                                               gboolean             visible);
void                 shell_auth_menu_button_update_description_label (ShellAuthMenuButton *self);
void                 shell_auth_menu_button_close_menu   (ShellAuthMenuButton *self);

/* "Session Already Running" */
#define SHELL_TYPE_CONFLICTING_SESSION_DIALOG (shell_conflicting_session_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellConflictingSessionDialog, shell_conflicting_session_dialog,
                      SHELL, CONFLICTING_SESSION_DIALOG, ShellModalDialog)

ShellConflictingSessionDialog *shell_conflicting_session_dialog_new (GDBusProxy *conflicting_session,
                                                                     GDBusProxy *greeter_session);

/* The authentication prompt */
typedef enum
{
  SHELL_AUTH_PROMPT_UNLOCK_ONLY,
  SHELL_AUTH_PROMPT_UNLOCK_OR_LOG_IN,
} ShellAuthPromptMode;

typedef enum
{
  SHELL_AUTH_PROMPT_NOT_VERIFYING,
  SHELL_AUTH_PROMPT_VERIFYING,
  SHELL_AUTH_PROMPT_VERIFICATION_FAILED,
  SHELL_AUTH_PROMPT_VERIFICATION_SUCCEEDED,
  SHELL_AUTH_PROMPT_VERIFICATION_CANCELLED,
  SHELL_AUTH_PROMPT_VERIFICATION_IN_PROGRESS,
} ShellAuthPromptStatus;

typedef enum
{
  SHELL_AUTH_RESET_PROVIDE_USERNAME,
  SHELL_AUTH_RESET_DONT_PROVIDE_USERNAME,
  SHELL_AUTH_RESET_REUSE_USERNAME,
} ShellAuthResetType;

typedef void (*ShellAuthPromptDone) (gpointer user_data);

#define SHELL_TYPE_AUTH_PROMPT (shell_auth_prompt_get_type ())
G_DECLARE_FINAL_TYPE (ShellAuthPrompt, shell_auth_prompt, SHELL, AUTH_PROMPT, StBoxLayout)

ShellAuthPrompt      *shell_auth_prompt_new                  (GdmClient           *client,
                                                              ShellAuthPromptMode  mode);
ShellAuthPromptStatus shell_auth_prompt_get_verification_status (ShellAuthPrompt *self);
StWidget             *shell_auth_prompt_get_cancel_button    (ShellAuthPrompt *self);
ShellHold            *shell_auth_prompt_show_timed_login_indicator (ShellAuthPrompt *self,
                                                                    double           time);
void                  shell_auth_prompt_hide_timed_login_indicator (ShellAuthPrompt *self);
void                  shell_auth_prompt_update_entry         (ShellAuthPrompt *self,
                                                              gboolean         secret);
void                  shell_auth_prompt_set_question         (ShellAuthPrompt *self,
                                                              const char      *question);
void                  shell_auth_prompt_set_message          (ShellAuthPrompt      *self,
                                                              const char           *message,
                                                              ShellAuthMessageType  type);
void                  shell_auth_prompt_update_sensitivity   (ShellAuthPrompt *self,
                                                              gboolean         sensitive);
void                  shell_auth_prompt_set_user             (ShellAuthPrompt *self,
                                                              GObject         *user);
gboolean              shell_auth_prompt_select_mechanism     (ShellAuthPrompt *self,
                                                              JsonObject      *mechanism);
void                  shell_auth_prompt_reset                (ShellAuthPrompt *self,
                                                              gboolean         soft_reset,
                                                              gboolean         reuse_entry_text);
void                  shell_auth_prompt_clear                (ShellAuthPrompt *self,
                                                              gboolean         reuse_entry_text);
char                 *shell_auth_prompt_get_answer           (ShellAuthPrompt *self);
void                  shell_auth_prompt_begin                (ShellAuthPrompt *self,
                                                              const char      *user_name,
                                                              ShellHold       *hold);
void                  shell_auth_prompt_finish               (ShellAuthPrompt     *self,
                                                              ShellAuthPromptDone  done,
                                                              gpointer             user_data);
void                  shell_auth_prompt_cancel               (ShellAuthPrompt *self);
void                  shell_auth_prompt_start_preemptive_input (ShellAuthPrompt *self,
                                                                gunichar         unichar);
void                  shell_auth_prompt_set_auth_blocked     (ShellAuthPrompt *self,
                                                              gboolean         blocked);

G_END_DECLS
