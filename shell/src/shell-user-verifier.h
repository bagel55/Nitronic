/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gdm/gdm-client.h>
#include <json-glib/json-glib.h>

#include "shell-batch.h"

G_BEGIN_DECLS

/* Messages, in priority order */
typedef enum
{
  SHELL_AUTH_MESSAGE_NONE,
  SHELL_AUTH_MESSAGE_HINT,
  SHELL_AUTH_MESSAGE_INFO,
  SHELL_AUTH_MESSAGE_ERROR,
} ShellAuthMessageType;

#define SHELL_LOGIN_SCREEN_SCHEMA "io.github.bagel55.Nitronic.Greeter"

/*
 * Drives one authentication conversation with the display manager across
 * the PAM services that are enabled (password, smartcard, fingerprint,
 * SSSD's switchable services, ...).
 *
 * An authentication mechanism is a JSON object with at least "serviceName"
 * and "role", plus display hints ("name", "selectable", "hint",
 * "iconName", "description", ...).
 *
 * Signals:
 *   ask-question (service, question, secret): answer with
 *     shell_user_verifier_answer()
 *   show-choice-list (service, prompt, choices or NULL): each choice maps a
 *     key to {title, subtitle, iconName, iconTitle, iconSubtitle}; answer
 *     with shell_user_verifier_select_choice()
 *   show-button (service, label): answer with shell_user_verifier_press_button()
 *   web-login (service, message, url, code or NULL): the "Done" button
 *     calls shell_user_verifier_web_login_done()
 *   show-message (message or NULL, type, wiggle, serial): call
 *     shell_user_verifier_message_shown() with the serial once it is on screen
 *   mechanisms-changed (JsonArray mechanisms, JsonObject selected)
 *   verification-failed (service, can_retry)
 *   verification-complete ()
 *   reset (soft_reset, reuse_entry_text)
 *   no-more-messages ()
 */
#define SHELL_TYPE_USER_VERIFIER (shell_user_verifier_get_type ())
G_DECLARE_FINAL_TYPE (ShellUserVerifier, shell_user_verifier,
                      SHELL, USER_VERIFIER, GObject)

ShellUserVerifier *shell_user_verifier_new (GdmClient *client,
                                            gboolean   reauthentication_only);

void        shell_user_verifier_begin                (ShellUserVerifier *self,
                                                      const char        *user_name,
                                                      ShellHold         *hold);
gboolean    shell_user_verifier_select_mechanism     (ShellUserVerifier *self,
                                                      JsonObject        *mechanism);
JsonObject *shell_user_verifier_get_selected_mechanism (ShellUserVerifier *self);
gboolean    shell_user_verifier_needs_username       (ShellUserVerifier *self);
void        shell_user_verifier_reset                (ShellUserVerifier *self);
void        shell_user_verifier_cancel               (ShellUserVerifier *self);
gboolean    shell_user_verifier_cancel_requested     (ShellUserVerifier *self);
void        shell_user_verifier_clear                (ShellUserVerifier *self);
void        shell_user_verifier_destroy              (ShellUserVerifier *self);
gboolean    shell_user_verifier_has_pending_messages (ShellUserVerifier *self);
int         shell_user_verifier_get_allowed_failures (ShellUserVerifier *self);

void        shell_user_verifier_answer               (ShellUserVerifier *self,
                                                      const char        *service_name,
                                                      const char        *answer);
void        shell_user_verifier_select_choice        (ShellUserVerifier *self,
                                                      const char        *service_name,
                                                      const char        *key);
void        shell_user_verifier_press_button         (ShellUserVerifier *self,
                                                      const char        *service_name);
void        shell_user_verifier_web_login_done       (ShellUserVerifier *self);
void        shell_user_verifier_message_shown        (ShellUserVerifier *self,
                                                      guint              serial);

/* Calls @callback once the queued messages were shown; with an error if
 * the conversation was cancelled meanwhile */
void        shell_user_verifier_handle_pending_messages        (ShellUserVerifier   *self,
                                                                GAsyncReadyCallback  callback,
                                                                gpointer             user_data);
gboolean    shell_user_verifier_handle_pending_messages_finish (ShellUserVerifier  *self,
                                                                GAsyncResult       *result,
                                                                GError            **error);

/* Mechanism helpers */
const char *shell_auth_mechanism_get_string  (JsonObject *mechanism,
                                              const char *member);
gboolean    shell_auth_mechanism_get_boolean (JsonObject *mechanism,
                                              const char *member);

G_END_DECLS
