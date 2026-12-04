/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The verifier's side shared with its families of PAM services
 * (shell-auth-services-legacy.c, shell-auth-services-sssd.c): the family
 * vtable, the common state, and what a family may call back. Private to
 * the user verifier.
 */

#pragma once

#include <json-glib/json-glib.h>

#include "shell-auth-devices.h"
#include "shell-user-verifier.h"

G_BEGIN_DECLS

/* Give the user 48ms to read each character of a PAM message, or 2s,
 * whichever is longer */
#define USER_READ_TIME 48
#define USER_READ_TIME_MIN 2000

#define ALLOWED_FAILURES_KEY "allowed-failures"
#define PASSWORD_AUTHENTICATION_KEY "enable-password-authentication"
#define FINGERPRINT_AUTHENTICATION_KEY "enable-fingerprint-authentication"
#define SMARTCARD_AUTHENTICATION_KEY "enable-smartcard-authentication"
#define SWITCHABLE_AUTHENTICATION_KEY "enable-switchable-authentication"

#define ROLE_PASSWORD "password"
#define ROLE_SMARTCARD "smartcard"
#define ROLE_FINGERPRINT "fingerprint"
#define ROLE_PASSKEY "passkey"
#define ROLE_WEB_LOGIN "eidp"

#define SERVICE_UNAVAILABLE_ERROR "org.gnome.DisplayManager.SessionWorker.Error.ServiceUnavailable"

/* Auth services: the common half */

typedef struct _AuthServices AuthServices;

typedef struct
{
  gsize instance_size;
  const char *name;
  const char * const *supported_roles;
  const char *(*role_to_service) (const char *role);
  gboolean (*is_enabled) (GSettings *settings);

  void        (*init)                (AuthServices *self);
  void        (*finalize)            (AuthServices *self);
  /* Returns whether the failure to start @service was dealt with */
  gboolean    (*begin_failed)        (AuthServices *self, const char *service);
  const char * const *(*get_supported_roles) (AuthServices *self);
  void        (*begin_verification)  (AuthServices *self);
  void        (*select_mechanism)    (AuthServices *self);
  gboolean    (*needs_username)      (AuthServices *self);
  void        (*reset)               (AuthServices *self);
  void        (*cancel)              (AuthServices *self);
  gboolean    (*cancel_requested)    (AuthServices *self);
  void        (*clear)               (AuthServices *self);
  void        (*update_enabled_roles) (AuthServices *self);
  void        (*update_enabled_mechanisms) (AuthServices *self);
  void        (*on_info)             (AuthServices *self, const char *service, const char *info);
  void        (*on_problem)          (AuthServices *self, const char *service, const char *problem);
  void        (*on_info_query)       (AuthServices *self, const char *service, const char *question);
  void        (*on_secret_info_query) (AuthServices *self, const char *service, const char *question);
  void        (*on_conversation_started) (AuthServices *self, const char *service);
  void        (*on_conversation_stopped) (AuthServices *self, const char *service);
  void        (*on_service_unavailable) (AuthServices *self, const char *service, const char *message);
  void        (*on_verification_complete) (AuthServices *self, const char *service);
  void        (*on_choice_list_query) (AuthServices *self, const char *service,
                                       const char *prompt, GVariant *list);
  void        (*on_custom_json_request) (AuthServices *self, const char *service,
                                         const char *protocol, guint version, const char *json);
  void        (*verification_failed) (AuthServices *self, const char *service);
  GPtrArray * (*credential_manager_services) (AuthServices *self);
  gboolean    (*can_start_service)   (AuthServices *self, const char *service);

  /* Answers to what the service asked */
  void        (*answer)              (AuthServices *self, const char *service, const char *answer);
  void        (*select_choice)       (AuthServices *self, const char *service, const char *key);
  void        (*press_button)        (AuthServices *self, const char *service);
  void        (*web_login_done)      (AuthServices *self);
} AuthServicesClass;

struct _AuthServices
{
  const AuthServicesClass *klass;
  ShellUserVerifier *verifier;

  GdmClient *client;
  int allowed_failures;
  gboolean reauth_only;
  GSettings *settings;

  GPtrArray *enabled_roles;          /* const char * */
  int fail_counter;
  GHashTable *active_services;
  GHashTable *unavailable_services;
  GCancellable *cancellable;
  char *user_name;

  GdmUserVerifier *user_verifier;
  GdmUserVerifierChoiceList *choice_list;
  GdmUserVerifierCustomJSON *custom_json;
  GDBusConnection *connection;

  JsonObject *selected_mechanism;
  GPtrArray *enabled_mechanisms;     /* JsonObject *, or NULL */
  guint pending_timeout_id;
};

/* Runs beside the selected service, with or without a selection */
#define AUTH_SERVICES_FINGERPRINT_SERVICE "gdm-fingerprint"

#define EMIT_RESET(s, soft, reuse) auth_services_verifier_reset ((s)->verifier, (soft), (reuse))

/* Helpers the families share */
gint64 auth_services_mechanism_get_int (JsonObject *mechanism,
                                        const char *member);
gboolean auth_services_mechanism_has_role (JsonObject *m,
                                           const char *role);
JsonObject *auth_services_role_properties (const char *role);
void auth_services_mechanism_copy_member (JsonObject *object,
                                          const char *member,
                                          JsonNode   *node,
                                          gpointer    data);
gboolean auth_services_strv_has (const char * const *strv,
                                 const char         *str);
gboolean auth_services_role_enabled (AuthServices *self,
                                     const char   *role);
gboolean auth_services_mechanism_is_enabled (AuthServices *self,
                                             const char   *service);
JsonObject *auth_services_find_enabled_mechanism (AuthServices *self,
                                                  const char   *role);
const char *auth_services_selected_service (AuthServices *self);
void auth_services_set_selected_mechanism (AuthServices *self,
                                           JsonObject   *mechanism);
void auth_services_update_enabled_mechanisms (AuthServices *self);
gboolean auth_services_select_mechanism (AuthServices *self,
                                         JsonObject   *mechanism);
gboolean auth_services_start_more_services (AuthServices *self);
gboolean auth_services_verifier_channel_fresh (ShellUserVerifier *self);
gboolean auth_services_can_retry (AuthServices *self);
void auth_services_verification_failed (AuthServices *self,
                                        const char   *service,
                                        gboolean      should_retry);
void auth_services_on_answer_done (GObject      *source,
                                   GAsyncResult *res,
                                   gpointer      data);
void auth_services_answer_query (AuthServices *self,
                                 const char   *service,
                                 const char   *answer);
void auth_services_verifier_queue_message (ShellUserVerifier    *self,
                                           const char           *service,
                                           const char           *message,
                                           ShellAuthMessageType  type,
                                           gboolean              wiggle);
void auth_services_verifier_queue_priority_message (ShellUserVerifier    *self,
                                                    const char           *service,
                                                    const char           *message,
                                                    ShellAuthMessageType  type,
                                                    gboolean              wiggle);
void auth_services_verifier_ask_question (ShellUserVerifier *self,
                                          AuthServices      *owner,
                                          const char        *service,
                                          const char        *question,
                                          gboolean           secret);
void auth_services_verifier_show_choice_list (ShellUserVerifier *self,
                                              AuthServices      *owner,
                                              const char        *service,
                                              const char        *prompt,
                                              JsonObject        *choices);
void auth_services_verifier_show_button (ShellUserVerifier *self,
                                         AuthServices      *owner,
                                         const char        *service,
                                         const char        *label);
void auth_services_verifier_web_login (ShellUserVerifier *self,
                                       AuthServices      *owner,
                                       const char        *service,
                                       const char        *message,
                                       const char        *url,
                                       const char        *code);
void auth_services_verifier_reset (ShellUserVerifier *self,
                                   gboolean           soft_reset,
                                   gboolean           reuse_entry_text);
void auth_services_verifier_mechanisms_changed (ShellUserVerifier *self);

extern const AuthServicesClass auth_services_legacy_class;
extern const AuthServicesClass auth_services_sssd_class;

G_END_DECLS
