/*
 * ShellUserVerifier: one authentication conversation with the display
 * manager, spread across the PAM services that are enabled.
 *
 * Two families of services take part, in priority order:
 *  - SSSD's switchable service (password, smartcard, passkey and web
 *    login, negotiated as JSON), when enabled;
 *  - the legacy services (gdm-password, gdm-smartcard, gdm-fingerprint,
 *    plus pre-authenticated oVirt/VMware credentials).
 * Each family claims the roles it supports; a role claimed by an earlier
 * family is disabled in the later ones.
 *
 * Messages from PAM are queued and shown long enough to be read.
 *
 * Replaces js/gdm/userVerifier.js, authServices.js, authServicesLegacy.js
 * and authServicesSSSDSwitchable.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <math.h>
#include <glib/gi18n.h>

#include "shell-auth-devices.h"
#include "shell-user-verifier.h"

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

/* Mechanism helpers */

const char *
shell_auth_mechanism_get_string (JsonObject *mechanism,
                                 const char *member)
{
  JsonNode *node;

  if (!mechanism)
    return NULL;
  node = json_object_get_member (mechanism, member);
  if (!node || JSON_NODE_TYPE (node) != JSON_NODE_VALUE ||
      json_node_get_value_type (node) != G_TYPE_STRING)
    return NULL;
  return json_node_get_string (node);
}

gboolean
shell_auth_mechanism_get_boolean (JsonObject *mechanism,
                                  const char *member)
{
  JsonNode *node;

  if (!mechanism)
    return FALSE;
  node = json_object_get_member (mechanism, member);
  if (!node || JSON_NODE_TYPE (node) != JSON_NODE_VALUE)
    return FALSE;
  if (json_node_get_value_type (node) == G_TYPE_BOOLEAN)
    return json_node_get_boolean (node);
  if (json_node_get_value_type (node) == G_TYPE_INT64)
    return json_node_get_int (node) != 0;
  if (json_node_get_value_type (node) == G_TYPE_STRING)
    return *json_node_get_string (node) != '\0';
  return FALSE;
}

static gint64
mechanism_get_int (JsonObject *mechanism,
                   const char *member)
{
  JsonNode *node = mechanism ? json_object_get_member (mechanism, member) : NULL;

  if (!node || JSON_NODE_TYPE (node) != JSON_NODE_VALUE)
    return 0;
  if (json_node_get_value_type (node) == G_TYPE_INT64)
    return json_node_get_int (node);
  if (json_node_get_value_type (node) == G_TYPE_DOUBLE)
    return (gint64) json_node_get_double (node);
  return 0;
}

static gboolean
mechanism_equals (JsonObject *a,
                  JsonObject *b)
{
  return g_strcmp0 (shell_auth_mechanism_get_string (a, "serviceName"),
                    shell_auth_mechanism_get_string (b, "serviceName")) == 0 &&
         g_strcmp0 (shell_auth_mechanism_get_string (a, "role"),
                    shell_auth_mechanism_get_string (b, "role")) == 0;
}

static gboolean
mechanism_has_role (JsonObject *m,
                    const char *role)
{
  return g_strcmp0 (shell_auth_mechanism_get_string (m, "role"), role) == 0;
}

/* Display properties every family attaches to a role */
static JsonObject *
role_properties (const char *role)
{
  JsonObject *props = json_object_new ();

  if (g_strcmp0 (role, ROLE_PASSWORD) == 0)
    {
      json_object_set_boolean_member (props, "selectable", TRUE);
      json_object_set_boolean_member (props, "preemptiveInput", TRUE);
    }
  else if (g_strcmp0 (role, ROLE_SMARTCARD) == 0)
    {
      json_object_set_boolean_member (props, "selectable", TRUE);
      json_object_set_string_member (props, "hint", _("Insert smartcard"));
    }
  else if (g_strcmp0 (role, ROLE_PASSKEY) == 0)
    {
      json_object_set_boolean_member (props, "selectable", TRUE);
      json_object_set_string_member (props, "hint", _("Insert security key"));
    }
  else if (g_strcmp0 (role, ROLE_WEB_LOGIN) == 0)
    {
      json_object_set_boolean_member (props, "selectable", TRUE);
    }
  else if (g_strcmp0 (role, ROLE_FINGERPRINT) == 0)
    {
      json_object_set_string_member (props, "iconName", "fingerprint-auth-symbolic");
      json_object_set_string_member (props, "description", _("Unlock with fingerprint"));
    }
  return props;
}

static void
copy_member (JsonObject  *object,
             const char  *member,
             JsonNode    *node,
             gpointer     data)
{
  json_object_set_member (data, member, json_node_copy (node));
}

/* {...m, ...RoleProperties[m.role]} */
static JsonObject *
mechanism_with_role_properties (JsonObject *m)
{
  JsonObject *merged = json_object_new ();
  g_autoptr (JsonObject) props = role_properties (shell_auth_mechanism_get_string (m, "role"));

  json_object_foreach_member (m, copy_member, merged);
  json_object_foreach_member (props, copy_member, merged);
  return merged;
}

static gboolean
strv_has (const char * const *strv,
          const char         *str)
{
  return strv && str && g_strv_contains (strv, str);
}

/* Auth services: the common half */

typedef struct _AuthServices AuthServices;

typedef struct
{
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

/* What the verifier does for its services */
static void verifier_ask_question        (ShellUserVerifier *self, AuthServices *owner,
                                          const char *service, const char *question,
                                          gboolean secret);
static void verifier_show_choice_list    (ShellUserVerifier *self, AuthServices *owner,
                                          const char *service, const char *prompt,
                                          JsonObject *choices);
static void verifier_show_button         (ShellUserVerifier *self, AuthServices *owner,
                                          const char *service, const char *label);
static void verifier_web_login           (ShellUserVerifier *self, AuthServices *owner,
                                          const char *service, const char *message,
                                          const char *url, const char *code);
static void verifier_queue_message       (ShellUserVerifier *self, const char *service,
                                          const char *message, ShellAuthMessageType type,
                                          gboolean wiggle);
static void verifier_queue_priority_message (ShellUserVerifier *self, const char *service,
                                             const char *message, ShellAuthMessageType type,
                                             gboolean wiggle);
static void verifier_filter_messages     (ShellUserVerifier *self, const char *service,
                                          ShellAuthMessageType type);
static void verifier_verification_failed (ShellUserVerifier *self, const char *service,
                                          gboolean can_retry);
static void verifier_verification_complete (ShellUserVerifier *self);
static void verifier_reset               (ShellUserVerifier *self, gboolean soft_reset,
                                          gboolean reuse_entry_text);
static void verifier_mechanisms_changed  (ShellUserVerifier *self);

#define EMIT_RESET(s, soft, reuse) verifier_reset ((s)->verifier, (soft), (reuse))

static const char * const *
auth_services_supported_roles (AuthServices *self)
{
  if (self->klass->get_supported_roles)
    return self->klass->get_supported_roles (self);
  return self->klass->supported_roles;
}

static void
set_enabled_roles (AuthServices       *self,
                   const char * const *roles,
                   const char * const *disable)
{
  g_ptr_array_set_size (self->enabled_roles, 0);
  for (int i = 0; roles && roles[i]; i++)
    if (!strv_has (disable, roles[i]))
      g_ptr_array_add (self->enabled_roles, (gpointer) roles[i]);
}

static gboolean
role_enabled (AuthServices *self,
              const char   *role)
{
  for (guint i = 0; i < self->enabled_roles->len; i++)
    if (g_str_equal (self->enabled_roles->pdata[i], role))
      return TRUE;
  return FALSE;
}

static gboolean
mechanism_is_enabled (AuthServices *self,
                      const char   *service)
{
  if (!self->enabled_mechanisms)
    return FALSE;
  for (guint i = 0; i < self->enabled_mechanisms->len; i++)
    if (g_strcmp0 (shell_auth_mechanism_get_string (self->enabled_mechanisms->pdata[i],
                                                    "serviceName"), service) == 0)
      return TRUE;
  return FALSE;
}

static JsonObject *
find_enabled_mechanism_with_role (AuthServices *self,
                                  const char   *role)
{
  if (!self->enabled_mechanisms)
    return NULL;
  for (guint i = 0; i < self->enabled_mechanisms->len; i++)
    if (mechanism_has_role (self->enabled_mechanisms->pdata[i], role))
      return self->enabled_mechanisms->pdata[i];
  return NULL;
}

static const char *
selected_service (AuthServices *self)
{
  return shell_auth_mechanism_get_string (self->selected_mechanism, "serviceName");
}

static void
set_selected_mechanism (AuthServices *self,
                        JsonObject   *mechanism)
{
  if (mechanism)
    json_object_ref (mechanism);
  g_clear_pointer (&self->selected_mechanism, json_object_unref);
  self->selected_mechanism = mechanism;
}

static void
disconnect_user_verifier (AuthServices *self)
{
  if (self->connection)
    g_signal_handlers_disconnect_by_data (self->connection, self);
  if (self->user_verifier)
    g_signal_handlers_disconnect_by_data (self->user_verifier, self);
  if (self->choice_list)
    g_signal_handlers_disconnect_by_data (self->choice_list, self);
  if (self->custom_json)
    g_signal_handlers_disconnect_by_data (self->custom_json, self);
}

static void
clear_user_verifier (AuthServices *self)
{
  disconnect_user_verifier (self);
  g_clear_object (&self->connection);
  g_clear_object (&self->user_verifier);
  g_clear_object (&self->choice_list);
  g_clear_object (&self->custom_json);
}

static void
auth_services_update_enabled_mechanisms (AuthServices *self)
{
  GPtrArray *merged;

  set_selected_mechanism (self, NULL);
  g_clear_pointer (&self->enabled_mechanisms, g_ptr_array_unref);
  self->enabled_mechanisms = g_ptr_array_new_with_free_func ((GDestroyNotify) json_object_unref);

  self->klass->update_enabled_mechanisms (self);

  merged = g_ptr_array_new_with_free_func ((GDestroyNotify) json_object_unref);
  for (guint i = 0; i < self->enabled_mechanisms->len; i++)
    g_ptr_array_add (merged, mechanism_with_role_properties (self->enabled_mechanisms->pdata[i]));
  g_ptr_array_unref (self->enabled_mechanisms);
  self->enabled_mechanisms = merged;

  verifier_mechanisms_changed (self->verifier);
}

static gboolean
auth_services_select_mechanism (AuthServices *self,
                                JsonObject   *mechanism)
{
  JsonObject *found = NULL;

  if (self->selected_mechanism && mechanism &&
      mechanism_equals (self->selected_mechanism, mechanism))
    return FALSE;
  if (!self->selected_mechanism && !mechanism)
    return FALSE;

  for (guint i = 0; mechanism && self->enabled_mechanisms && i < self->enabled_mechanisms->len; i++)
    if (mechanism_equals (self->enabled_mechanisms->pdata[i], mechanism))
      {
        found = self->enabled_mechanisms->pdata[i];
        break;
      }
  set_selected_mechanism (self, found);

  self->klass->select_mechanism (self);

  return self->selected_mechanism != NULL;
}

static void
auth_services_update_enabled_roles (AuthServices       *self,
                                    const char * const *disable)
{
  const char * const *supported = auth_services_supported_roles (self);
  g_autoptr (GPtrArray) updated = g_ptr_array_new ();
  gboolean same;

  for (int i = 0; supported && supported[i]; i++)
    if (!strv_has (disable, supported[i]))
      g_ptr_array_add (updated, (gpointer) supported[i]);

  same = updated->len == self->enabled_roles->len;
  for (guint i = 0; same && i < updated->len; i++)
    same = role_enabled (self, updated->pdata[i]);
  if (same)
    return;

  g_ptr_array_set_size (self->enabled_roles, 0);
  g_ptr_array_extend (self->enabled_roles, updated, NULL, NULL);

  if (self->klass->update_enabled_roles)
    self->klass->update_enabled_roles (self);
}

static gboolean
auth_services_can_retry (AuthServices *self)
{
  return self->user_name &&
         (self->reauth_only || self->fail_counter < self->allowed_failures);
}

/* Waiting for the verifier's message queue, then resetting */

typedef struct
{
  AuthServices *self;
  GCancellable *cancellable;
  gboolean done_trying;
} WaitData;

static void
on_pending_messages_handled (GObject      *source,
                             GAsyncResult *res,
                             gpointer      user_data)
{
  WaitData *data = user_data;
  g_autoptr (GError) error = NULL;
  gboolean ok = shell_user_verifier_handle_pending_messages_finish (SHELL_USER_VERIFIER (source),
                                                                   res, &error);

  if (ok && g_cancellable_is_cancelled (data->cancellable))
    ok = FALSE;

  if (ok)
    {
      g_clear_handle_id (&data->self->pending_timeout_id, g_source_remove);
      EMIT_RESET (data->self, !data->done_trying, FALSE);
    }
  else if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_warning ("Failed waiting for messages: %s", error->message);
    }

  g_object_unref (data->cancellable);
  g_free (data);
}

static void
on_pending_timeout (gpointer user_data)
{
  AuthServices *self = user_data;

  self->pending_timeout_id = 0;
  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
}

static void
auth_services_verification_failed (AuthServices *self,
                                   const char   *service,
                                   gboolean      should_retry)
{
  gboolean done_trying;
  WaitData *data;

  if (self->klass->verification_failed)
    self->klass->verification_failed (self, service);

  done_trying = !should_retry || !auth_services_can_retry (self);

  verifier_verification_failed (self->verifier, service, !done_trying);

  if (!self->cancellable)
    return;

  g_clear_handle_id (&self->pending_timeout_id, g_source_remove);
  self->pending_timeout_id = g_timeout_add_seconds_once (10, on_pending_timeout, self);

  data = g_new0 (WaitData, 1);
  data->self = self;
  data->cancellable = g_object_ref (self->cancellable);
  data->done_trying = done_trying;
  shell_user_verifier_handle_pending_messages (self->verifier, on_pending_messages_handled, data);
}

/* GDM user verifier signals */

static void
on_info (GdmUserVerifier *uv, const char *service, const char *info, AuthServices *self)
{
  if (self->klass->on_info)
    self->klass->on_info (self, service, info);
}

static void
on_problem (GdmUserVerifier *uv, const char *service, const char *problem, AuthServices *self)
{
  if (self->klass->on_problem)
    self->klass->on_problem (self, service, problem);
}

static void
on_info_query (GdmUserVerifier *uv, const char *service, const char *question, AuthServices *self)
{
  if (self->klass->on_info_query)
    self->klass->on_info_query (self, service, question);
}

static void
on_secret_info_query (GdmUserVerifier *uv, const char *service, const char *question,
                      AuthServices *self)
{
  if (self->klass->on_secret_info_query)
    self->klass->on_secret_info_query (self, service, question);
}

static void
on_conversation_started (GdmUserVerifier *uv, const char *service, AuthServices *self)
{
  g_hash_table_add (self->active_services, g_strdup (service));
  if (self->klass->on_conversation_started)
    self->klass->on_conversation_started (self, service);
}

static void
on_conversation_stopped (GdmUserVerifier *uv, const char *service, AuthServices *self)
{
  g_hash_table_remove (self->active_services, service);
  verifier_filter_messages (self->verifier, service, SHELL_AUTH_MESSAGE_ERROR);
  if (self->klass->on_conversation_stopped)
    self->klass->on_conversation_stopped (self, service);
}

static void
on_service_unavailable (GdmUserVerifier *uv, const char *service, const char *message,
                        AuthServices *self)
{
  g_hash_table_add (self->unavailable_services, g_strdup (service));

  if (g_strcmp0 (selected_service (self), service) == 0 && message && *message)
    verifier_queue_message (self->verifier, service, message, SHELL_AUTH_MESSAGE_ERROR, FALSE);

  if (self->klass->on_service_unavailable)
    self->klass->on_service_unavailable (self, service, message);
}

static void
on_uv_reset (GdmUserVerifier *uv, AuthServices *self)
{
  EMIT_RESET (self, FALSE, FALSE);
}

static void
on_verification_complete (GdmUserVerifier *uv, const char *service, AuthServices *self)
{
  if (self->klass->on_verification_complete)
    self->klass->on_verification_complete (self, service);
  verifier_verification_complete (self->verifier);
}

static void
on_choice_query (GdmUserVerifierChoiceList *cl, const char *service, const char *prompt,
                 GVariant *list, AuthServices *self)
{
  if (self->klass->on_choice_list_query)
    self->klass->on_choice_list_query (self, service, prompt, list);
}

static void
on_custom_json_request (GdmUserVerifierCustomJSON *cj, const char *service,
                        const char *protocol, guint version, const char *json,
                        AuthServices *self)
{
  if (self->klass->on_custom_json_request)
    self->klass->on_custom_json_request (self, service, protocol, version, json);
}

static void
on_connection_closed (GDBusConnection *connection,
                      gboolean         remote_peer_vanished,
                      GError          *error,
                      AuthServices    *self)
{
  clear_user_verifier (self);
}

static void
auth_services_set_user_verifier (AuthServices              *self,
                                 GdmUserVerifier           *uv,
                                 GdmUserVerifierChoiceList *cl,
                                 GdmUserVerifierCustomJSON *cj)
{
  clear_user_verifier (self);

  self->user_verifier = g_object_ref (uv);
  self->choice_list = cl ? g_object_ref (cl) : NULL;
  self->custom_json = cj ? g_object_ref (cj) : NULL;
  self->connection = g_object_ref (g_dbus_proxy_get_connection (G_DBUS_PROXY (uv)));

  g_signal_connect (self->connection, "closed", G_CALLBACK (on_connection_closed), self);
  g_signal_connect (uv, "info", G_CALLBACK (on_info), self);
  g_signal_connect (uv, "problem", G_CALLBACK (on_problem), self);
  g_signal_connect (uv, "info-query", G_CALLBACK (on_info_query), self);
  g_signal_connect (uv, "secret-info-query", G_CALLBACK (on_secret_info_query), self);
  g_signal_connect (uv, "conversation-started", G_CALLBACK (on_conversation_started), self);
  g_signal_connect (uv, "conversation-stopped", G_CALLBACK (on_conversation_stopped), self);
  g_signal_connect (uv, "service-unavailable", G_CALLBACK (on_service_unavailable), self);
  g_signal_connect (uv, "reset", G_CALLBACK (on_uv_reset), self);
  g_signal_connect (uv, "verification-complete", G_CALLBACK (on_verification_complete), self);
  if (cl)
    g_signal_connect (cl, "choice-query", G_CALLBACK (on_choice_query), self);
  if (cj)
    g_signal_connect (cj, "request", G_CALLBACK (on_custom_json_request), self);
}

/* Starting services */

static GPtrArray *
auth_services_enabled_services (AuthServices *self)
{
  GPtrArray *services = g_ptr_array_new_with_free_func (g_free);
  g_autoptr (GPtrArray) cm = NULL;

  for (guint i = 0; i < self->enabled_roles->len; i++)
    {
      const char *s = self->klass->role_to_service (self->enabled_roles->pdata[i]);

      if (s && !g_ptr_array_find_with_equal_func (services, s, g_str_equal, NULL))
        g_ptr_array_add (services, g_strdup (s));
    }

  if (self->klass->credential_manager_services)
    cm = self->klass->credential_manager_services (self);
  for (guint i = 0; cm && i < cm->len; i++)
    if (!g_ptr_array_find_with_equal_func (services, cm->pdata[i], g_str_equal, NULL))
      g_ptr_array_add (services, g_strdup (cm->pdata[i]));

  return services;
}

static gboolean
auth_services_can_start (AuthServices *self,
                         const char   *service)
{
  return !g_hash_table_contains (self->active_services, service) &&
         !g_hash_table_contains (self->unavailable_services, service) &&
         self->klass->can_start_service (self, service);
}

typedef struct
{
  AuthServices *self;
  GPtrArray *services;
  guint index;
  GCancellable *cancellable;
  char *current;
  gboolean for_user;
} StartData;

static void start_next_service (GTask *task);

static void
on_service_started (GObject      *source,
                    GAsyncResult *res,
                    gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  StartData *data = g_task_get_task_data (task);
  GError *error = NULL;
  gboolean ok;

  /* data->self may be gone when the call was cancelled: read only data */
  if (data->for_user)
    ok = gdm_user_verifier_call_begin_verification_for_user_finish (GDM_USER_VERIFIER (source),
                                                                    res, &error);
  else
    ok = gdm_user_verifier_call_begin_verification_finish (GDM_USER_VERIFIER (source),
                                                           res, &error);
  if (!ok)
    {
      g_autofree char *remote = NULL;

      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          g_task_return_error (task, error);
          return;
        }

      g_hash_table_remove (data->self->active_services, data->current);
      remote = g_dbus_error_get_remote_error (error);
      if (g_strcmp0 (remote, SERVICE_UNAVAILABLE_ERROR) == 0)
        g_hash_table_add (data->self->unavailable_services, g_strdup (data->current));

      g_prefix_error (&error, data->for_user
                                ? "Failed to start %s verification for user: "
                                : "Failed to start %s verification: ",
                      data->current);
      g_task_return_error (task, error);
      return;
    }

  data->index++;
  start_next_service (g_steal_pointer (&task));
}

static void
start_next_service (GTask *task)
{
  StartData *data = g_task_get_task_data (task);
  AuthServices *self = data->self;

  while (data->index < data->services->len &&
         !auth_services_can_start (self, data->services->pdata[data->index]))
    data->index++;

  if (data->index >= data->services->len)
    {
      g_task_return_boolean (task, TRUE);
      g_object_unref (task);
      return;
    }

  g_free (data->current);
  data->current = g_strdup (data->services->pdata[data->index]);
  g_hash_table_add (self->active_services, g_strdup (data->current));

  data->for_user = self->user_name != NULL;
  if (data->for_user)
    gdm_user_verifier_call_begin_verification_for_user (self->user_verifier, data->current,
                                                        self->user_name, data->cancellable,
                                                        on_service_started, task);
  else
    gdm_user_verifier_call_begin_verification (self->user_verifier, data->current,
                                               data->cancellable, on_service_started, task);
}

static void
start_data_free (StartData *data)
{
  g_ptr_array_unref (data->services);
  g_clear_object (&data->cancellable);
  g_free (data->current);
  g_free (data);
}

/* Calls @callback with the name of the service that failed to start, or
 * NULL when all started; errors other than cancellation are logged */
typedef void (*BeginDone) (AuthServices *self, const char *failed_service,
                           GError *error, gpointer user_data);

typedef struct
{
  BeginDone done;
  gpointer user_data;
} BeginClosure;

static void
on_services_started (GObject      *source,
                     GAsyncResult *res,
                     gpointer      user_data)
{
  BeginClosure *closure = user_data;
  GTask *task = G_TASK (res);
  StartData *data = g_task_get_task_data (task);
  AuthServices *self = data->self;
  g_autoptr (GError) error = NULL;

  if (!g_task_propagate_boolean (task, &error))
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          closure->done (NULL, NULL, error, closure->user_data);
          g_free (closure);
          return;
        }

      self->fail_counter++;
      if (self->klass->begin_failed && self->klass->begin_failed (self, data->current))
        closure->done (self, NULL, NULL, closure->user_data);
      else
        closure->done (self, data->current, error, closure->user_data);
      g_free (closure);
      return;
    }

  if (self->klass->begin_verification)
    self->klass->begin_verification (self);

  closure->done (self, NULL, NULL, closure->user_data);
  g_free (closure);
}

static void
auth_services_begin_verification (AuthServices              *self,
                                  const char                *user_name,
                                  GdmUserVerifier           *uv,
                                  GdmUserVerifierChoiceList *cl,
                                  GdmUserVerifierCustomJSON *cj,
                                  BeginDone                  done,
                                  gpointer                   user_data)
{
  StartData *data;
  BeginClosure *closure;
  GTask *task;

  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();
  g_free (self->user_name);
  self->user_name = g_strdup (user_name);

  auth_services_set_user_verifier (self, uv, cl, cj);

  data = g_new0 (StartData, 1);
  data->self = self;
  data->services = auth_services_enabled_services (self);
  data->cancellable = g_object_ref (self->cancellable);

  closure = g_new0 (BeginClosure, 1);
  closure->done = done;
  closure->user_data = user_data;

  /* With the cancellable, a result still queued when the services are
   * freed (the verifier destroyed as GDM answers) arrives as cancelled */
  task = g_task_new (NULL, data->cancellable, on_services_started, closure);
  g_task_set_task_data (task, data, (GDestroyNotify) start_data_free);
  start_next_service (task);
}

static void
auth_services_reset (AuthServices *self)
{
  self->fail_counter = 0;
  if (self->klass->reset)
    self->klass->reset (self);
}

static void
auth_services_clear (AuthServices *self)
{
  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_handle_id (&self->pending_timeout_id, g_source_remove);

  g_hash_table_remove_all (self->unavailable_services);
  g_hash_table_remove_all (self->active_services);
  g_clear_pointer (&self->user_name, g_free);

  clear_user_verifier (self);

  if (self->klass->clear)
    self->klass->clear (self);
}

static AuthServices *
auth_services_new (const AuthServicesClass *klass,
                   gsize                    size,
                   ShellUserVerifier       *verifier,
                   GdmClient               *client,
                   int                      allowed_failures,
                   gboolean                 reauth_only,
                   GSettings               *settings)
{
  AuthServices *self = g_malloc0 (size);

  self->klass = klass;
  self->verifier = verifier;
  self->client = g_object_ref (client);
  self->allowed_failures = allowed_failures;
  self->reauth_only = reauth_only;
  self->settings = g_object_ref (settings);
  self->enabled_roles = g_ptr_array_new ();
  self->active_services = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  self->unavailable_services = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  set_enabled_roles (self, auth_services_supported_roles (self), NULL);
  klass->init (self);
  return self;
}

static void
auth_services_free (AuthServices *self)
{
  auth_services_reset (self);
  auth_services_clear (self);

  if (self->klass->finalize)
    self->klass->finalize (self);

  g_clear_pointer (&self->selected_mechanism, json_object_unref);
  g_clear_pointer (&self->enabled_mechanisms, g_ptr_array_unref);
  g_ptr_array_unref (self->enabled_roles);
  g_hash_table_unref (self->active_services);
  g_hash_table_unref (self->unavailable_services);
  g_object_unref (self->client);
  g_object_unref (self->settings);
  g_free (self);
}

/* The mechanisms to offer; fingerprint stays hidden until it is ready */
static GPtrArray *
auth_services_visible_mechanisms (AuthServices *self)
{
  GPtrArray *visible = g_ptr_array_new ();

  for (guint i = 0; self->enabled_mechanisms && i < self->enabled_mechanisms->len; i++)
    {
      JsonObject *m = self->enabled_mechanisms->pdata[i];

      if (json_object_has_member (m, "ready") && !shell_auth_mechanism_get_boolean (m, "ready"))
        continue;
      g_ptr_array_add (visible, m);
    }
  return visible;
}

static void
on_answer_done (GObject      *source,
                GAsyncResult *res,
                gpointer      data)
{
  g_autoptr (GError) error = NULL;

  if (GDM_IS_USER_VERIFIER (source))
    gdm_user_verifier_call_answer_query_finish (GDM_USER_VERIFIER (source), res, &error);
  else if (GDM_IS_USER_VERIFIER_CHOICE_LIST (source))
    gdm_user_verifier_choice_list_call_select_choice_finish (GDM_USER_VERIFIER_CHOICE_LIST (source),
                                                             res, &error);
  else
    gdm_user_verifier_custom_json_call_reply_finish (GDM_USER_VERIFIER_CUSTOM_JSON (source),
                                                     res, &error);

  if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("Authentication answer failed: %s", error->message);
}

static void
auth_services_answer_query (AuthServices *self,
                            const char   *service,
                            const char   *answer)
{
  if (!self->user_verifier)
    return;
  gdm_user_verifier_call_answer_query (self->user_verifier, service, answer,
                                       self->cancellable, on_answer_done, NULL);
}

/* Legacy services: gdm-password, gdm-smartcard, gdm-fingerprint */

#define FINGERPRINT_ERROR_TIMEOUT_WAIT 15
#define FINGERPRINT_READY_TIMEOUT_MS 500

#define PASSWORD_SERVICE_NAME "gdm-password"
#define SMARTCARD_SERVICE_NAME "gdm-smartcard"
#define FINGERPRINT_SERVICE_NAME "gdm-fingerprint"

typedef struct
{
  AuthServices parent;

  ShellSmartcardManager *smartcard_manager;
  ShellFingerprintManager *fingerprint_manager;
  GHashTable *credential_managers; /* service -> ShellCredentialManager */
  gboolean smartcard_in_progress;
  guint fingerprint_failed_id;
  guint fingerprint_ready_timeout_id;
} LegacyServices;

static const char * const legacy_roles[] = {
  ROLE_PASSWORD, ROLE_SMARTCARD, ROLE_FINGERPRINT, NULL
};

static const char *
legacy_role_to_service (const char *role)
{
  if (g_strcmp0 (role, ROLE_PASSWORD) == 0)
    return PASSWORD_SERVICE_NAME;
  if (g_strcmp0 (role, ROLE_SMARTCARD) == 0)
    return SMARTCARD_SERVICE_NAME;
  if (g_strcmp0 (role, ROLE_FINGERPRINT) == 0)
    return FINGERPRINT_SERVICE_NAME;
  return NULL;
}

static gboolean
legacy_is_enabled (GSettings *settings)
{
  return g_settings_get_boolean (settings, PASSWORD_AUTHENTICATION_KEY) ||
         g_settings_get_boolean (settings, FINGERPRINT_AUTHENTICATION_KEY) ||
         g_settings_get_boolean (settings, SMARTCARD_AUTHENTICATION_KEY);
}

static void
legacy_answer (AuthServices *base,
               const char   *service,
               const char   *answer)
{
  LegacyServices *self = (LegacyServices *) base;

  if (g_strcmp0 (service, selected_service (base)) != 0)
    return;

  if (mechanism_has_role (base->selected_mechanism, ROLE_SMARTCARD))
    self->smartcard_in_progress = TRUE;

  auth_services_answer_query (base, service, answer);
}

static void
legacy_begin_verification (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;

  if (self->fingerprint_manager)
    shell_fingerprint_manager_check_reader_type (self->fingerprint_manager, base->cancellable);

  verifier_mechanisms_changed (base->verifier);
}

static void
legacy_select_mechanism (AuthServices *base)
{
  if (base->selected_mechanism)
    EMIT_RESET (base, TRUE, FALSE);
}

static gboolean
legacy_needs_username (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;
  const char *sel = selected_service (base);

  /* Not needed when the only mechanism is a smartcard, or when the
   * selected mechanism is a credential manager */
  if (base->enabled_mechanisms && base->enabled_mechanisms->len == 1 &&
      mechanism_has_role (base->enabled_mechanisms->pdata[0], ROLE_SMARTCARD))
    return FALSE;
  if (sel && g_hash_table_contains (self->credential_managers, sel))
    return FALSE;
  return TRUE;
}

static void
legacy_reset (AuthServices *base)
{
  set_selected_mechanism (base, NULL);
}

static void
legacy_clear_fingerprint_handlers (LegacyServices *self)
{
  g_clear_handle_id (&self->fingerprint_failed_id, g_source_remove);
  g_clear_handle_id (&self->fingerprint_ready_timeout_id, g_source_remove);
}

static void
legacy_clear (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;

  self->smartcard_in_progress = FALSE;
  legacy_clear_fingerprint_handlers (self);
}

static void
legacy_set_fingerprint_ready (LegacyServices *self,
                              gboolean        ready)
{
  JsonObject *m = find_enabled_mechanism_with_role (&self->parent, ROLE_FINGERPRINT);

  if (!m)
    return;
  if (json_object_has_member (m, "ready") &&
      shell_auth_mechanism_get_boolean (m, "ready") == ready)
    return;

  json_object_set_boolean_member (m, "ready", ready);
  verifier_mechanisms_changed (self->parent.verifier);
}

static void
on_fingerprint_ready_timeout (gpointer data)
{
  LegacyServices *self = data;

  self->fingerprint_ready_timeout_id = 0;
  legacy_set_fingerprint_ready (self, TRUE);
}

static void
legacy_on_conversation_started (AuthServices *base,
                                const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;

  if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) != 0 ||
      self->fingerprint_ready_timeout_id != 0)
    return;

  self->fingerprint_ready_timeout_id =
    g_timeout_add_once (FINGERPRINT_READY_TIMEOUT_MS, on_fingerprint_ready_timeout, self);
}

static void
legacy_update_enabled_roles (AuthServices *base)
{
  set_selected_mechanism (base, NULL);
  auth_services_update_enabled_mechanisms (base);
}

static void
add_legacy_mechanism (AuthServices *base,
                      const char   *service,
                      const char   *role,
                      const char   *name,
                      const char   *setting)
{
  JsonObject *m;

  if (!role_enabled (base, role) || !g_settings_get_boolean (base->settings, setting))
    return;

  m = json_object_new ();
  json_object_set_string_member (m, "serviceName", service);
  json_object_set_string_member (m, "role", role);
  json_object_set_string_member (m, "name", name);
  json_object_set_string_member (m, "setting", setting);
  g_ptr_array_add (base->enabled_mechanisms, m);
}

static void
legacy_update_enabled_mechanisms (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;

  add_legacy_mechanism (base, PASSWORD_SERVICE_NAME, ROLE_PASSWORD, _("Password"),
                        PASSWORD_AUTHENTICATION_KEY);
  add_legacy_mechanism (base, SMARTCARD_SERVICE_NAME, ROLE_SMARTCARD, _("Smartcard"),
                        SMARTCARD_AUTHENTICATION_KEY);
  add_legacy_mechanism (base, FINGERPRINT_SERVICE_NAME, ROLE_FINGERPRINT, _("Fingerprint"),
                        FINGERPRINT_AUTHENTICATION_KEY);

  if (!self->fingerprint_manager ||
      !shell_fingerprint_manager_get_reader_found (self->fingerprint_manager))
    {
      for (guint i = 0; i < base->enabled_mechanisms->len; i++)
        if (mechanism_has_role (base->enabled_mechanisms->pdata[i], ROLE_FINGERPRINT))
          g_ptr_array_remove_index (base->enabled_mechanisms, i--);
    }
  else
    {
      /* Not ready until the service confirms it works for this user */
      legacy_set_fingerprint_ready (self, FALSE);
    }
}

static void
legacy_on_info (AuthServices *base,
                const char   *service,
                const char   *info)
{
  LegacyServices *self = (LegacyServices *) base;

  if (g_strcmp0 (service, selected_service (base)) == 0)
    {
      verifier_queue_message (base->verifier, service, info, SHELL_AUTH_MESSAGE_INFO, FALSE);
    }
  else if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
           mechanism_is_enabled (base, service))
    {
      /* Fingerprint isn't the main service, so its messages only cue our own */
      gboolean swipe = self->fingerprint_manager &&
        shell_fingerprint_manager_get_reader_type (self->fingerprint_manager) ==
          SHELL_FINGERPRINT_READER_SWIPE;

      verifier_queue_message (base->verifier, service,
                              swipe
                              /* Translators: this message is shown below the password entry field
                               * to indicate the user can swipe their finger on the fingerprint reader */
                              ? _("(or swipe finger across reader)")
                              /* Translators: this message is shown below the password entry field
                               * to indicate the user can place their finger on the fingerprint reader instead */
                              : _("(or place finger on reader)"),
                              SHELL_AUTH_MESSAGE_HINT, FALSE);
    }
}

static void
on_fingerprint_failed (gpointer data)
{
  LegacyServices *self = data;

  self->fingerprint_failed_id = 0;
  if (self->parent.cancellable && !g_cancellable_is_cancelled (self->parent.cancellable))
    auth_services_verification_failed (&self->parent, FINGERPRINT_SERVICE_NAME, FALSE);
}

static void
legacy_on_problem (AuthServices *base,
                   const char   *service,
                   const char   *problem)
{
  LegacyServices *self = (LegacyServices *) base;
  gboolean is_fingerprint = g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
                            mechanism_is_enabled (base, service);

  if (g_strcmp0 (service, selected_service (base)) == 0 || is_fingerprint)
    verifier_queue_priority_message (base->verifier, service, problem, SHELL_AUTH_MESSAGE_ERROR,
                                     g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0);

  if (!is_fingerprint)
    return;

  /* pam_fprintd lets the user retry many times before failing; count the
   * problems so the allowed-failures setting still holds, and fail the
   * conversation ourselves a bit later so its pending messages show */
  base->fail_counter++;
  if (auth_services_can_retry (base))
    return;

  g_clear_handle_id (&self->fingerprint_failed_id, g_source_remove);
  self->fingerprint_failed_id =
    g_timeout_add_once (FINGERPRINT_ERROR_TIMEOUT_WAIT, on_fingerprint_failed, self);
}

static void
legacy_on_info_query (AuthServices *base,
                      const char   *service,
                      const char   *question)
{
  if (g_strcmp0 (service, selected_service (base)) != 0)
    return;
  verifier_ask_question (base->verifier, base, service, question, FALSE);
}

static gboolean
legacy_try_credential_autofill (LegacyServices *self,
                                const char     *service)
{
  ShellCredentialManager *cm = g_hash_table_lookup (self->credential_managers, service);
  const char *token;

  if (!cm)
    return FALSE;
  token = shell_credential_manager_get_token (cm);
  if (!token)
    return FALSE;

  auth_services_answer_query (&self->parent, service, token);
  return TRUE;
}

static void
legacy_on_secret_info_query (AuthServices *base,
                             const char   *service,
                             const char   *question)
{
  LegacyServices *self = (LegacyServices *) base;

  if (legacy_try_credential_autofill (self, service))
    return;
  if (g_strcmp0 (service, selected_service (base)) != 0)
    return;
  verifier_ask_question (base->verifier, base, service, question, TRUE);
}

static void
legacy_on_conversation_stopped (AuthServices *base,
                                const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;
  ShellCredentialManager *cm;

  if (g_strcmp0 (service, selected_service (base)) != 0 &&
      g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) != 0)
    return;

  /* Logging in with the pre-authenticated credentials failed: drop them
   * and go back to the default mechanism */
  cm = g_hash_table_lookup (self->credential_managers, service);
  if (cm)
    {
      shell_credential_manager_set_token (cm, NULL);
      set_selected_mechanism (base, NULL);
      auth_services_verification_failed (base, service, FALSE);
      return;
    }

  if (g_str_equal (service, FINGERPRINT_SERVICE_NAME))
    {
      legacy_clear_fingerprint_handlers (self);
      if (g_hash_table_contains (base->unavailable_services, service))
        legacy_set_fingerprint_ready (self, FALSE);
    }

  if (g_hash_table_contains (base->unavailable_services, service))
    return;

  /* A failed password cancels everything; a failed fingerprint still
   * leaves the password a chance */
  if (g_strcmp0 (service, selected_service (base)) == 0)
    base->fail_counter++;

  auth_services_verification_failed (base, service, TRUE);
}

static void
legacy_on_service_unavailable (AuthServices *base,
                               const char   *service,
                               const char   *message)
{
  if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) != 0 ||
      !mechanism_is_enabled (base, service) || !message || !*message)
    return;

  verifier_queue_message (base->verifier, service, message, SHELL_AUTH_MESSAGE_ERROR, TRUE);
}

static void
legacy_verification_failed (AuthServices *base,
                            const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;

  if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
      mechanism_is_enabled (base, service))
    g_clear_handle_id (&self->fingerprint_failed_id, g_source_remove);
}

static void
legacy_on_verification_complete (AuthServices *base,
                                 const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;
  ShellCredentialManager *cm = g_hash_table_lookup (self->credential_managers, service);

  if (cm)
    shell_credential_manager_set_token (cm, NULL);
}

static void
legacy_on_choice_list_query (AuthServices *base,
                             const char   *service,
                             const char   *prompt,
                             GVariant     *list)
{
  g_autoptr (JsonObject) choices = NULL;
  GVariantIter iter;
  const char *key, *value;

  if (g_strcmp0 (service, selected_service (base)) != 0)
    return;

  choices = json_object_new ();
  g_variant_iter_init (&iter, list);
  while (g_variant_iter_next (&iter, "{&s&s}", &key, &value))
    {
      JsonObject *content = json_object_new ();

      json_object_set_string_member (content, "title", value);
      json_object_set_object_member (choices, key, content);
    }

  verifier_show_choice_list (base->verifier, base, service, prompt, choices);
}

static void
legacy_select_choice (AuthServices *base,
                      const char   *service,
                      const char   *key)
{
  if (g_strcmp0 (service, selected_service (base)) != 0 || !base->choice_list)
    return;
  gdm_user_verifier_choice_list_call_select_choice (base->choice_list, service, key,
                                                    base->cancellable, on_answer_done, NULL);
}

static GPtrArray *
legacy_credential_manager_services (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;
  GPtrArray *services = g_ptr_array_new ();
  GHashTableIter iter;
  gpointer key;

  g_hash_table_iter_init (&iter, self->credential_managers);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    g_ptr_array_add (services, key);
  return services;
}

static gboolean
legacy_has_any_token (LegacyServices *self)
{
  GHashTableIter iter;
  gpointer cm;

  g_hash_table_iter_init (&iter, self->credential_managers);
  while (g_hash_table_iter_next (&iter, NULL, &cm))
    if (shell_credential_manager_get_token (cm))
      return TRUE;
  return FALSE;
}

static gboolean
legacy_can_start_service (AuthServices *base,
                          const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;

  if (legacy_has_any_token (self))
    {
      ShellCredentialManager *cm = g_hash_table_lookup (self->credential_managers, service);

      /* A service with no credential manager counts as having a token, as in GNOME */
      return !cm || shell_credential_manager_get_token (cm) != NULL;
    }

  return g_strcmp0 (service, selected_service (base)) == 0 ||
         (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
          mechanism_is_enabled (base, service) && base->user_name);
}

static void
on_credential_authenticated (ShellCredentialManager *cm,
                             const char             *token,
                             LegacyServices         *self)
{
  g_autoptr (JsonObject) m = role_properties (ROLE_PASSWORD);

  json_object_set_string_member (m, "serviceName", shell_credential_manager_get_service (cm));
  json_object_set_string_member (m, "role", ROLE_PASSWORD);
  set_selected_mechanism (&self->parent, m);
  EMIT_RESET (&self->parent, TRUE, FALSE);
}

static void
legacy_add_credential_manager (LegacyServices         *self,
                               ShellCredentialManager *cm)
{
  const char *service = shell_credential_manager_get_service (cm);

  if (g_hash_table_contains (self->credential_managers, service))
    return;

  g_hash_table_insert (self->credential_managers, g_strdup (service), g_object_ref (cm));
  if (shell_credential_manager_get_token (cm))
    on_credential_authenticated (cm, shell_credential_manager_get_token (cm), self);

  g_signal_connect (cm, "user-authenticated", G_CALLBACK (on_credential_authenticated), self);
}

static void
legacy_on_smartcard_changed (ShellSmartcardManager *manager,
                             GDBusProxy            *token,
                             LegacyServices        *self)
{
  if (!mechanism_has_role (self->parent.selected_mechanism, ROLE_SMARTCARD) ||
      (self->smartcard_in_progress && shell_smartcard_manager_has_inserted_tokens (manager)))
    return;

  EMIT_RESET (&self->parent, TRUE, FALSE);
}

static void
legacy_on_fingerprint_changed (ShellFingerprintManager *manager,
                               LegacyServices          *self)
{
  if (!role_enabled (&self->parent, ROLE_FINGERPRINT))
    return;

  auth_services_update_enabled_mechanisms (&self->parent);
  EMIT_RESET (&self->parent, TRUE, TRUE);
}

static void
legacy_init (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;

  self->credential_managers = g_hash_table_new_full (g_str_hash, g_str_equal,
                                                     g_free, g_object_unref);

  self->smartcard_manager = g_object_ref (shell_smartcard_manager_get_default ());
  g_signal_connect (self->smartcard_manager, "smartcard-inserted",
                    G_CALLBACK (legacy_on_smartcard_changed), self);
  g_signal_connect (self->smartcard_manager, "smartcard-removed",
                    G_CALLBACK (legacy_on_smartcard_changed), self);

  if (base->reauth_only)
    {
      self->fingerprint_manager = g_object_ref (shell_fingerprint_manager_get_default ());
      g_signal_connect (self->fingerprint_manager, "reader-type-changed",
                        G_CALLBACK (legacy_on_fingerprint_changed), self);
    }

  auth_services_update_enabled_mechanisms (base);

  legacy_add_credential_manager (self, shell_credential_manager_get_ovirt ());
  legacy_add_credential_manager (self, shell_credential_manager_get_vmware ());
}

static void
legacy_finalize (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;
  GHashTableIter iter;
  gpointer cm;

  legacy_clear_fingerprint_handlers (self);

  g_hash_table_iter_init (&iter, self->credential_managers);
  while (g_hash_table_iter_next (&iter, NULL, &cm))
    g_signal_handlers_disconnect_by_data (cm, self);
  g_hash_table_unref (self->credential_managers);

  g_signal_handlers_disconnect_by_data (self->smartcard_manager, self);
  g_clear_object (&self->smartcard_manager);
  if (self->fingerprint_manager)
    g_signal_handlers_disconnect_by_data (self->fingerprint_manager, self);
  g_clear_object (&self->fingerprint_manager);
}

static const AuthServicesClass legacy_class = {
  .name = "legacy",
  .supported_roles = legacy_roles,
  .role_to_service = legacy_role_to_service,
  .is_enabled = legacy_is_enabled,
  .init = legacy_init,
  .finalize = legacy_finalize,
  .begin_verification = legacy_begin_verification,
  .select_mechanism = legacy_select_mechanism,
  .needs_username = legacy_needs_username,
  .reset = legacy_reset,
  .clear = legacy_clear,
  .update_enabled_roles = legacy_update_enabled_roles,
  .update_enabled_mechanisms = legacy_update_enabled_mechanisms,
  .on_info = legacy_on_info,
  .on_problem = legacy_on_problem,
  .on_info_query = legacy_on_info_query,
  .on_secret_info_query = legacy_on_secret_info_query,
  .on_conversation_started = legacy_on_conversation_started,
  .on_conversation_stopped = legacy_on_conversation_stopped,
  .on_service_unavailable = legacy_on_service_unavailable,
  .on_verification_complete = legacy_on_verification_complete,
  .on_choice_list_query = legacy_on_choice_list_query,
  .verification_failed = legacy_verification_failed,
  .credential_manager_services = legacy_credential_manager_services,
  .can_start_service = legacy_can_start_service,
  .answer = legacy_answer,
  .select_choice = legacy_select_choice,
};

/* SSSD's switchable service */

#define SWITCHABLE_AUTH_SERVICE_NAME "gdm-switchable-auth"

typedef enum
{
  MECHANISMS_WAITING,
  MECHANISMS_NOT_FOUND,
  MECHANISMS_FOUND,
} MechanismsStatus;

typedef enum
{
  PROMPT_NONE,
  PROMPT_PASSWORD,
  PROMPT_PASSWORD_WAITING,
  PROMPT_CERT_LIST,
  PROMPT_PIN,
  PROMPT_PIN_WAITING,
  PROMPT_INSERT_KEY,
  PROMPT_TOUCH,
  PROMPT_WEB_LOGIN_INTRO,
  PROMPT_WEB_LOGIN_DIALOG,
  PROMPT_WEB_LOGIN_DIALOG_WAITING,
} PromptStatus;

typedef struct
{
  AuthServices parent;

  ShellSmartcardManager *smartcard_manager;
  ShellFido2TokenManager *fido2_manager;
  MechanismsStatus mechanisms_status;
  PromptStatus prompt_status;

  JsonObject *mechanisms;    /* id -> mechanism, from SSSD */
  JsonArray *priority;
  JsonObject *saved_mechanism;
  JsonObject *selected_smartcard;
  gboolean resetting_password;
  guint web_login_timeout_id;
  JsonObject *web_login_mechanism;
} SssdServices;

static const char * const sssd_roles[] = {
  ROLE_PASSWORD, ROLE_SMARTCARD, ROLE_PASSKEY, ROLE_WEB_LOGIN, NULL
};

static const char *
sssd_role_to_service (const char *role)
{
  if (strv_has (sssd_roles, role))
    return SWITCHABLE_AUTH_SERVICE_NAME;
  return NULL;
}

static gboolean
sssd_is_enabled (GSettings *settings)
{
  return g_settings_get_boolean (settings, SWITCHABLE_AUTHENTICATION_KEY);
}

static const char * const *
sssd_get_supported_roles (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;
  static const char * const none[] = { NULL };

  /* Without mechanisms, claim no role so they cascade to the next family */
  if (self->mechanisms_status == MECHANISMS_NOT_FOUND)
    return none;
  return sssd_roles;
}

static gboolean
sssd_begin_failed (AuthServices *base,
                   const char   *service)
{
  SssdServices *self = (SssdServices *) base;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0)
    return FALSE;

  self->mechanisms_status = MECHANISMS_NOT_FOUND;
  verifier_mechanisms_changed (base->verifier);
  return TRUE;
}

static JsonObject *
sssd_format_response (SssdServices *self,
                      const char   *answer)
{
  JsonObject *m = self->parent.selected_mechanism;
  const char *role = shell_auth_mechanism_get_string (m, "role");
  const char *id = shell_auth_mechanism_get_string (m, "id");
  JsonObject *response = json_object_new ();
  JsonObject *selection = json_object_new ();
  JsonObject *root = json_object_new ();

  if (g_strcmp0 (role, ROLE_PASSWORD) == 0)
    {
      json_object_set_string_member (response, "password", answer);
    }
  else if (g_strcmp0 (role, ROLE_SMARTCARD) == 0)
    {
      JsonObject *card = self->selected_smartcard;

      json_object_set_string_member (response, "pin", answer);
      if (card)
        {
          const char *fields[] = { "tokenName", "moduleName", "keyId", "label" };

          for (guint i = 0; i < G_N_ELEMENTS (fields); i++)
            if (json_object_has_member (card, fields[i]))
              json_object_set_member (response, fields[i],
                                      json_node_copy (json_object_get_member (card, fields[i])));
        }
    }
  else if (g_strcmp0 (role, ROLE_PASSKEY) == 0)
    {
      json_object_set_string_member (response, "pin", answer);
      if (json_object_has_member (m, "kerberos"))
        json_object_set_member (response, "kerberos",
                                json_node_copy (json_object_get_member (m, "kerberos")));
      if (json_object_has_member (m, "cryptoChallenge"))
        json_object_set_member (response, "cryptoChallenge",
                                json_node_copy (json_object_get_member (m, "cryptoChallenge")));
    }

  json_object_set_string_member (selection, "status", "Ok");
  json_object_set_object_member (selection, id ? id : "", response);
  json_object_set_object_member (root, "authSelection", selection);
  return root;
}

static void
sssd_send_response (SssdServices *self,
                    JsonObject   *response)
{
  AuthServices *base = &self->parent;
  g_autoptr (JsonNode) node = json_node_init_object (json_node_alloc (), response);
  g_autofree char *json = json_to_string (node, FALSE);

  if (!base->custom_json)
    return;
  gdm_user_verifier_custom_json_call_reply (base->custom_json, selected_service (base), json,
                                            base->cancellable, on_answer_done, NULL);
}

static void
sssd_answer (AuthServices *base,
             const char   *service,
             const char   *answer)
{
  SssdServices *self = (SssdServices *) base;
  JsonObject *m = base->selected_mechanism;
  g_autoptr (JsonObject) response = NULL;

  if (g_strcmp0 (service, selected_service (base)) != 0)
    return;

  if (mechanism_has_role (m, ROLE_PASSWORD) && self->resetting_password)
    {
      auth_services_answer_query (base, service, answer);
      return;
    }

  if (mechanism_has_role (m, ROLE_PASSWORD))
    {
      response = sssd_format_response (self, answer);
      sssd_send_response (self, response);
      self->prompt_status = PROMPT_PASSWORD_WAITING;
    }
  else if (mechanism_has_role (m, ROLE_SMARTCARD))
    {
      response = sssd_format_response (self, answer);
      sssd_send_response (self, response);
      self->prompt_status = PROMPT_PIN_WAITING;
    }
  else if (mechanism_has_role (m, ROLE_PASSKEY))
    {
      response = sssd_format_response (self, answer);
      sssd_send_response (self, response);
      self->prompt_status = PROMPT_TOUCH;
      verifier_show_choice_list (base->verifier, base, service,
                                 shell_auth_mechanism_get_string (m, "touchInstruction"), NULL);
    }
}

static void
sssd_ask_secret (SssdServices *self,
                 const char   *question)
{
  verifier_ask_question (self->parent.verifier, &self->parent,
                         selected_service (&self->parent), question, TRUE);
}

static void
sssd_start_password_login (SssdServices *self)
{
  self->prompt_status = PROMPT_PASSWORD;
  sssd_ask_secret (self, shell_auth_mechanism_get_string (self->parent.selected_mechanism, "prompt"));
}

static JsonObject *
parse_cert_instruction (const char *instruction)
{
  JsonObject *content = json_object_new ();
  g_auto (GStrv) lines = g_strsplit (instruction ? instruction : "", "\n", 2);
  g_auto (GStrv) fields = NULL;
  const char *common_name = NULL, *organization = NULL;

  /* sssd can't split the certificate data any finer, so it is parsed here */
  if (lines[0] && lines[1])
    {
      fields = g_strsplit (lines[1], ",", -1);
      for (int i = 0; fields[i]; i++)
        {
          g_strstrip (fields[i]);
          if (!common_name && g_str_has_prefix (fields[i], "CN="))
            common_name = fields[i] + 3;
          if (!organization && g_str_has_prefix (fields[i], "O="))
            organization = fields[i] + 2;
        }
    }

  if (common_name)
    json_object_set_string_member (content, "title", common_name);
  if (lines[0])
    json_object_set_string_member (content, "subtitle", lines[0]);
  if (organization)
    {
      json_object_set_string_member (content, "iconName", "vcard-symbolic");
      json_object_set_string_member (content, "iconTitle", _("Organization"));
      json_object_set_string_member (content, "iconSubtitle", organization);
    }
  return content;
}

static JsonArray *
mechanism_certificates (JsonObject *m)
{
  JsonNode *node = m ? json_object_get_member (m, "certificates") : NULL;

  if (!node || JSON_NODE_TYPE (node) != JSON_NODE_ARRAY)
    return NULL;
  return json_node_get_array (node);
}

static void
sssd_set_selected_smartcard (SssdServices *self,
                             JsonObject   *card)
{
  if (card)
    json_object_ref (card);
  g_clear_pointer (&self->selected_smartcard, json_object_unref);
  self->selected_smartcard = card;
}

static void
sssd_start_smartcard_login (SssdServices *self)
{
  AuthServices *base = &self->parent;
  JsonArray *certificates = mechanism_certificates (base->selected_mechanism);
  guint n = certificates ? json_array_get_length (certificates) : 0;
  g_autoptr (JsonObject) choices = NULL;

  if (n == 1)
    {
      JsonObject *cert = json_array_get_object_element (certificates, 0);

      sssd_set_selected_smartcard (self, cert);
      self->prompt_status = PROMPT_PIN;
      sssd_ask_secret (self, shell_auth_mechanism_get_string (cert, "pinPrompt"));
      return;
    }

  choices = json_object_new ();
  for (guint i = 0; i < n; i++)
    {
      JsonObject *cert = json_array_get_object_element (certificates, i);
      const char *key = shell_auth_mechanism_get_string (cert, "keyId");

      json_object_set_object_member (choices, key ? key : "",
                                     parse_cert_instruction (shell_auth_mechanism_get_string (cert, "certInstruction")));
    }

  self->prompt_status = PROMPT_CERT_LIST;
  verifier_show_choice_list (base->verifier, base, selected_service (base),
                             n == 0 ? _("Insert Smartcard") : _("Select Identity"), choices);
}

static void
sssd_select_choice (AuthServices *base,
                    const char   *service,
                    const char   *key)
{
  SssdServices *self = (SssdServices *) base;
  JsonArray *certificates;

  if (g_strcmp0 (service, selected_service (base)) != 0 ||
      !mechanism_has_role (base->selected_mechanism, ROLE_SMARTCARD))
    return;

  certificates = mechanism_certificates (base->selected_mechanism);
  for (guint i = 0; certificates && i < json_array_get_length (certificates); i++)
    {
      JsonObject *cert = json_array_get_object_element (certificates, i);

      if (g_strcmp0 (shell_auth_mechanism_get_string (cert, "keyId"), key) != 0)
        continue;

      sssd_set_selected_smartcard (self, cert);
      self->prompt_status = PROMPT_PIN;
      sssd_ask_secret (self, shell_auth_mechanism_get_string (cert, "pinPrompt"));
      return;
    }
}

static void
sssd_start_fido2_login (SssdServices *self)
{
  AuthServices *base = &self->parent;
  JsonObject *m = base->selected_mechanism;
  gint64 attempts;

  if (!shell_auth_mechanism_get_boolean (m, "keyConnected"))
    {
      self->prompt_status = PROMPT_INSERT_KEY;
      verifier_show_choice_list (base->verifier, base, selected_service (base),
                                 shell_auth_mechanism_get_string (m, "initInstruction"), NULL);
      return;
    }

  self->prompt_status = PROMPT_PIN;
  sssd_ask_secret (self, shell_auth_mechanism_get_string (m, "pinPrompt"));

  attempts = mechanism_get_int (m, "pinAttempts");
  if (attempts <= 3 && attempts > 0)
    {
      g_autofree char *message =
        g_strdup_printf (_("You have %d attempts left. If the passkey gets locked, you may not able to access your account."),
                         (int) attempts);

      verifier_queue_message (base->verifier, selected_service (base), message,
                              SHELL_AUTH_MESSAGE_INFO, FALSE);
    }
}

static void
sssd_show_web_login (SssdServices *self)
{
  AuthServices *base = &self->parent;
  JsonObject *m = base->selected_mechanism;

  self->prompt_status = PROMPT_WEB_LOGIN_DIALOG;
  verifier_web_login (base->verifier, base, selected_service (base),
                      shell_auth_mechanism_get_string (m, "linkPrompt"),
                      shell_auth_mechanism_get_string (m, "uri"),
                      shell_auth_mechanism_get_string (m, "code"));
}

static void
sssd_start_web_login (SssdServices *self)
{
  AuthServices *base = &self->parent;
  JsonObject *m = base->selected_mechanism;
  const char *init_prompt = shell_auth_mechanism_get_string (m, "initPrompt");

  if (!shell_auth_mechanism_get_string (m, "linkPrompt") ||
      !shell_auth_mechanism_get_string (m, "uri"))
    return;

  if (shell_auth_mechanism_get_boolean (m, "needsRefresh"))
    {
      EMIT_RESET (base, TRUE, FALSE);
      return;
    }

  if (init_prompt)
    {
      self->prompt_status = PROMPT_WEB_LOGIN_INTRO;
      verifier_show_button (base->verifier, base, selected_service (base), init_prompt);
    }
  else
    {
      sssd_show_web_login (self);
    }
}

static void
sssd_press_button (AuthServices *base,
                   const char   *service)
{
  /* The only button is the web login introduction */
  sssd_show_web_login ((SssdServices *) base);
}

static void
sssd_clear_web_login_timeout (SssdServices *self)
{
  g_clear_handle_id (&self->web_login_timeout_id, g_source_remove);
  g_clear_pointer (&self->web_login_mechanism, json_object_unref);
}

static void
sssd_web_login_done (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;
  JsonObject *response;
  JsonObject *selection;
  JsonObject *root;

  if (!mechanism_has_role (base->selected_mechanism, ROLE_WEB_LOGIN))
    return;

  self->prompt_status = PROMPT_WEB_LOGIN_DIALOG_WAITING;

  response = json_object_new ();
  selection = json_object_new ();
  root = json_object_new ();
  json_object_set_string_member (selection, "status", "Ok");
  json_object_set_object_member (selection,
                                 shell_auth_mechanism_get_string (base->selected_mechanism, "id") ?: "",
                                 response);
  json_object_set_object_member (root, "authSelection", selection);
  sssd_send_response (self, root);
  json_object_unref (root);

  sssd_clear_web_login_timeout (self);
}

static void
sssd_select_mechanism (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;
  const char *role = shell_auth_mechanism_get_string (base->selected_mechanism, "role");

  self->prompt_status = PROMPT_NONE;

  if (g_strcmp0 (role, ROLE_PASSWORD) == 0)
    sssd_start_password_login (self);
  else if (g_strcmp0 (role, ROLE_SMARTCARD) == 0)
    sssd_start_smartcard_login (self);
  else if (g_strcmp0 (role, ROLE_PASSKEY) == 0)
    sssd_start_fido2_login (self);
  else if (g_strcmp0 (role, ROLE_WEB_LOGIN) == 0)
    sssd_start_web_login (self);
}

static void
sssd_reset (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;

  g_clear_pointer (&self->saved_mechanism, json_object_unref);
  self->mechanisms_status = MECHANISMS_WAITING;
}

static void
sssd_cancel (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;

  if (!base->selected_mechanism)
    return;

  g_clear_pointer (&self->saved_mechanism, json_object_unref);
  self->saved_mechanism = json_object_ref (base->selected_mechanism);
  self->mechanisms_status = MECHANISMS_WAITING;
}

static gboolean
sssd_cancel_requested (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;
  JsonObject *m = base->selected_mechanism;
  JsonArray *certs;

  if (!m)
    return FALSE;

  if (mechanism_has_role (m, ROLE_PASSWORD))
    {
      /* Waiting for the answer: soft reset; at the prompt: hard reset */
      if (self->prompt_status == PROMPT_PASSWORD_WAITING)
        {
          EMIT_RESET (base, TRUE, FALSE);
          return TRUE;
        }
      return FALSE;
    }

  if (mechanism_has_role (m, ROLE_SMARTCARD))
    {
      if (self->prompt_status == PROMPT_PIN_WAITING)
        {
          EMIT_RESET (base, TRUE, FALSE);
          return TRUE;
        }
      /* At the PIN after picking one of several certificates: back to the list */
      certs = mechanism_certificates (m);
      if (self->prompt_status == PROMPT_PIN && certs && json_array_get_length (certs) > 1)
        {
          sssd_set_selected_smartcard (self, NULL);
          sssd_start_smartcard_login (self);
          return TRUE;
        }
      return FALSE;
    }

  if (mechanism_has_role (m, ROLE_PASSKEY))
    {
      /* Touching the key after the PIN went out: back to the PIN */
      if (self->prompt_status == PROMPT_TOUCH)
        {
          EMIT_RESET (base, TRUE, FALSE);
          return TRUE;
        }
      return FALSE;
    }

  if (mechanism_has_role (m, ROLE_WEB_LOGIN))
    {
      if (self->prompt_status == PROMPT_WEB_LOGIN_DIALOG_WAITING)
        {
          EMIT_RESET (base, TRUE, FALSE);
          return TRUE;
        }
      if (self->prompt_status == PROMPT_WEB_LOGIN_DIALOG &&
          shell_auth_mechanism_get_string (m, "initPrompt"))
        {
          sssd_start_web_login (self);
          return TRUE;
        }
      return FALSE;
    }

  return FALSE;
}

static void
sssd_clear (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;

  g_clear_pointer (&self->mechanisms, json_object_unref);
  g_clear_pointer (&self->priority, json_array_unref);
  g_clear_pointer (&base->enabled_mechanisms, g_ptr_array_unref);
  set_selected_mechanism (base, NULL);
  sssd_set_selected_smartcard (self, NULL);

  self->resetting_password = FALSE;
  self->prompt_status = PROMPT_NONE;

  sssd_clear_web_login_timeout (self);
}

static void
on_web_login_timeout (gpointer data)
{
  SssdServices *self = data;
  g_autoptr (JsonObject) m = g_steal_pointer (&self->web_login_mechanism);

  self->web_login_timeout_id = 0;
  if (!mechanism_has_role (self->parent.selected_mechanism, ROLE_WEB_LOGIN))
    json_object_set_boolean_member (m, "needsRefresh", TRUE);
  else
    EMIT_RESET (&self->parent, TRUE, FALSE);
}

static void
sssd_track_web_login_timeout (SssdServices *self)
{
  JsonObject *m;
  gint64 timeout;

  sssd_clear_web_login_timeout (self);

  m = find_enabled_mechanism_with_role (&self->parent, ROLE_WEB_LOGIN);
  if (!m)
    return;

  timeout = mechanism_get_int (m, "timeout");
  if (timeout <= 0)
    return;

  self->web_login_mechanism = json_object_ref (m);
  self->web_login_timeout_id = g_timeout_add_seconds_once (timeout, on_web_login_timeout, self);
}

static void
sssd_update_enabled_mechanisms (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;
  JsonObject *selected = NULL;
  GList *ids;

  if (!self->mechanisms)
    return;

  ids = json_object_get_members (self->mechanisms);
  for (GList *l = ids; l; l = l->next)
    {
      JsonObject *src = json_object_get_object_member (self->mechanisms, l->data);
      JsonObject *m;

      if (!src)
        continue;

      m = json_object_new ();
      json_object_set_string_member (m, "serviceName", SWITCHABLE_AUTH_SERVICE_NAME);
      json_object_set_string_member (m, "id", l->data);
      json_object_foreach_member (src, copy_member, m);

      /* Leave out mechanisms whose role is not enabled */
      if (!role_enabled (base, shell_auth_mechanism_get_string (m, "role") ?: ""))
        {
          json_object_unref (m);
          continue;
        }
      g_ptr_array_add (base->enabled_mechanisms, m);
    }
  g_list_free (ids);

  sssd_track_web_login_timeout (self);

  for (guint i = 0; i < base->enabled_mechanisms->len && self->saved_mechanism; i++)
    if (g_strcmp0 (shell_auth_mechanism_get_string (base->enabled_mechanisms->pdata[i], "role"),
                   shell_auth_mechanism_get_string (self->saved_mechanism, "role")) == 0)
      {
        selected = base->enabled_mechanisms->pdata[i];
        break;
      }

  if (!selected && self->priority && json_array_get_length (self->priority) > 0)
    {
      const char *first = json_array_get_string_element (self->priority, 0);

      for (guint i = 0; i < base->enabled_mechanisms->len; i++)
        if (g_strcmp0 (shell_auth_mechanism_get_string (base->enabled_mechanisms->pdata[i], "id"),
                       first) == 0)
          {
            selected = base->enabled_mechanisms->pdata[i];
            break;
          }
    }
  else if (!selected && base->enabled_mechanisms->len > 0)
    {
      selected = base->enabled_mechanisms->pdata[0];
    }

  if (selected)
    json_object_ref (selected);
  auth_services_select_mechanism (base, selected);
  if (selected)
    json_object_unref (selected);

  g_clear_pointer (&self->saved_mechanism, json_object_unref);
}

static gboolean
sssd_event_expected (SssdServices *self)
{
  /* Legacy PAM messages before the JSON listing the mechanisms mean
   * pam_unix is in use and the user isn't handled by pam_sss over JSON:
   * fall back to the legacy services */
  if (self->mechanisms_status == MECHANISMS_WAITING)
    {
      self->mechanisms_status = MECHANISMS_NOT_FOUND;
      verifier_mechanisms_changed (self->parent.verifier);
      return FALSE;
    }
  return TRUE;
}

static void
sssd_on_custom_json_request (AuthServices *base,
                             const char   *service,
                             const char   *protocol,
                             guint         version,
                             const char   *json)
{
  SssdServices *self = (SssdServices *) base;
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GError) error = NULL;
  JsonNode *root;
  JsonObject *selection = NULL;
  JsonNode *node;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0)
    return;

  if (self->mechanisms_status != MECHANISMS_WAITING)
    g_message ("Received unexpected JSON message, something might be wrong");

  if (!json_parser_load_from_data (parser, json, -1, &error))
    {
      g_warning ("Invalid authentication request: %s", error->message);
      return;
    }

  root = json_parser_get_root (parser);
  if (root && JSON_NODE_HOLDS_OBJECT (root))
    {
      node = json_object_get_member (json_node_get_object (root), "authSelection");
      if (node && JSON_NODE_HOLDS_OBJECT (node))
        selection = json_node_get_object (node);
    }

  g_clear_pointer (&self->mechanisms, json_object_unref);
  g_clear_pointer (&self->priority, json_array_unref);

  node = selection ? json_object_get_member (selection, "mechanisms") : NULL;
  if (node && JSON_NODE_HOLDS_OBJECT (node))
    self->mechanisms = json_object_ref (json_node_get_object (node));
  node = selection ? json_object_get_member (selection, "priority") : NULL;
  if (node && JSON_NODE_HOLDS_ARRAY (node))
    self->priority = json_array_ref (json_node_get_array (node));

  self->mechanisms_status = self->mechanisms ? MECHANISMS_FOUND : MECHANISMS_NOT_FOUND;

  auth_services_update_enabled_mechanisms (base);
}

static void
sssd_on_info (AuthServices *base,
              const char   *service,
              const char   *info)
{
  SssdServices *self = (SssdServices *) base;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0 || !sssd_event_expected (self))
    return;

  /* sssd can't report an expired password in JSON, so it is spotted in
   * the message and handled with the plain flow */
  if (g_strcmp0 (service, selected_service (base)) == 0 &&
      mechanism_has_role (base->selected_mechanism, ROLE_PASSWORD) &&
      strstr (info, "Password expired. Change your password now"))
    self->resetting_password = TRUE;

  if (g_strcmp0 (service, selected_service (base)) == 0)
    verifier_queue_message (base->verifier, service, info, SHELL_AUTH_MESSAGE_INFO, FALSE);
}

static void
sssd_on_problem (AuthServices *base,
                 const char   *service,
                 const char   *problem)
{
  SssdServices *self = (SssdServices *) base;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0 || !sssd_event_expected (self))
    return;

  if (g_strcmp0 (service, selected_service (base)) == 0)
    verifier_queue_priority_message (base->verifier, service, problem,
                                     SHELL_AUTH_MESSAGE_ERROR, FALSE);
}

static void
sssd_on_info_query (AuthServices *base,
                    const char   *service,
                    const char   *question)
{
  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) == 0)
    sssd_event_expected ((SssdServices *) base);
}

static void
sssd_on_secret_info_query (AuthServices *base,
                           const char   *service,
                           const char   *question)
{
  SssdServices *self = (SssdServices *) base;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0 || !sssd_event_expected (self))
    return;

  if (g_strcmp0 (service, selected_service (base)) == 0 &&
      mechanism_has_role (base->selected_mechanism, ROLE_PASSWORD) &&
      self->resetting_password)
    verifier_ask_question (base->verifier, base, service, question, TRUE);
}

static void
sssd_on_conversation_stopped (AuthServices *base,
                              const char   *service)
{
  if (g_strcmp0 (service, selected_service (base)) != 0)
    return;
  if (g_hash_table_contains (base->unavailable_services, service))
    return;

  base->fail_counter++;
  auth_services_verification_failed (base, service, TRUE);
}

static void
sssd_on_service_unavailable (AuthServices *base,
                             const char   *service,
                             const char   *message)
{
  SssdServices *self = (SssdServices *) base;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0)
    return;

  self->mechanisms_status = MECHANISMS_NOT_FOUND;
  verifier_mechanisms_changed (base->verifier);
}

static gboolean
sssd_can_start_service (AuthServices *base,
                        const char   *service)
{
  return g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) == 0 &&
         ((SssdServices *) base)->mechanisms_status == MECHANISMS_WAITING;
}

static void
sssd_on_device_changed (SssdServices *self,
                        const char   *role)
{
  if (!self->parent.selected_mechanism || !find_enabled_mechanism_with_role (&self->parent, role))
    return;

  EMIT_RESET (&self->parent, TRUE, TRUE);
}

static void
sssd_on_smartcard_changed (ShellSmartcardManager *manager,
                           GDBusProxy            *token,
                           SssdServices          *self)
{
  sssd_on_device_changed (self, ROLE_SMARTCARD);
}

static void
sssd_on_fido2_changed (ShellFido2TokenManager *manager,
                       GObject                *device,
                       SssdServices           *self)
{
  sssd_on_device_changed (self, ROLE_PASSKEY);
}

static void
sssd_init (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;

  self->smartcard_manager = g_object_ref (shell_smartcard_manager_get_default ());
  g_signal_connect (self->smartcard_manager, "smartcard-inserted",
                    G_CALLBACK (sssd_on_smartcard_changed), self);
  g_signal_connect (self->smartcard_manager, "smartcard-removed",
                    G_CALLBACK (sssd_on_smartcard_changed), self);

  self->fido2_manager = g_object_ref (shell_fido2_token_manager_get_default ());
  g_signal_connect (self->fido2_manager, "fido2-token-inserted",
                    G_CALLBACK (sssd_on_fido2_changed), self);
  g_signal_connect (self->fido2_manager, "fido2-token-removed",
                    G_CALLBACK (sssd_on_fido2_changed), self);

  self->mechanisms_status = MECHANISMS_WAITING;
}

static void
sssd_finalize (AuthServices *base)
{
  SssdServices *self = (SssdServices *) base;

  sssd_clear_web_login_timeout (self);
  g_clear_pointer (&self->mechanisms, json_object_unref);
  g_clear_pointer (&self->priority, json_array_unref);
  g_clear_pointer (&self->saved_mechanism, json_object_unref);
  sssd_set_selected_smartcard (self, NULL);

  g_signal_handlers_disconnect_by_data (self->smartcard_manager, self);
  g_clear_object (&self->smartcard_manager);
  g_signal_handlers_disconnect_by_data (self->fido2_manager, self);
  g_clear_object (&self->fido2_manager);
}

static const AuthServicesClass sssd_class = {
  .name = "sssd-switchable",
  .supported_roles = sssd_roles,
  .role_to_service = sssd_role_to_service,
  .is_enabled = sssd_is_enabled,
  .init = sssd_init,
  .finalize = sssd_finalize,
  .begin_failed = sssd_begin_failed,
  .get_supported_roles = sssd_get_supported_roles,
  .select_mechanism = sssd_select_mechanism,
  .reset = sssd_reset,
  .cancel = sssd_cancel,
  .cancel_requested = sssd_cancel_requested,
  .clear = sssd_clear,
  .update_enabled_mechanisms = sssd_update_enabled_mechanisms,
  .on_info = sssd_on_info,
  .on_problem = sssd_on_problem,
  .on_info_query = sssd_on_info_query,
  .on_secret_info_query = sssd_on_secret_info_query,
  .on_conversation_stopped = sssd_on_conversation_stopped,
  .on_service_unavailable = sssd_on_service_unavailable,
  .on_custom_json_request = sssd_on_custom_json_request,
  .can_start_service = sssd_can_start_service,
  .answer = sssd_answer,
  .select_choice = sssd_select_choice,
  .press_button = sssd_press_button,
  .web_login_done = sssd_web_login_done,
};

/* Priority order: earlier families take precedence for shared roles */
static const AuthServicesClass * const auth_services_classes[] = {
  &sssd_class,
  &legacy_class,
};

static gsize
auth_services_size (const AuthServicesClass *klass)
{
  return klass == &sssd_class ? sizeof (SssdServices) : sizeof (LegacyServices);
}

/* The verifier */

typedef struct
{
  char *service;
  char *text;
  ShellAuthMessageType type;
  gboolean wiggle;
  guint interval;
} Message;

static void
message_free (Message *m)
{
  g_free (m->service);
  g_free (m->text);
  g_free (m);
}

struct _ShellUserVerifier
{
  GObject parent_instance;

  GdmClient *client;
  gboolean reauth_only;
  GSettings *settings;
  GCancellable *cancellable;

  GPtrArray *auth_services;           /* AuthServices * */
  const AuthServicesClass *enabled_classes[G_N_ELEMENTS (auth_services_classes)];
  guint n_enabled_classes;
  gboolean classes_known;

  GdmUserVerifier *user_verifier;
  GDBusConnection *connection;

  gboolean begin_running;
  gboolean mechanisms_changed_pending;
  gboolean redistributing_roles;
  gboolean creating_services;

  GPtrArray *messages;               /* Message * */
  guint message_timeout_id;
  gboolean awaiting_shown;
  guint show_serial;
  GList *message_waiters;           /* GTask * */

  AuthServices *prompt_owner;
};

G_DEFINE_FINAL_TYPE (ShellUserVerifier, shell_user_verifier, G_TYPE_OBJECT)

enum
{
  ASK_QUESTION,
  SHOW_MESSAGE,
  SHOW_CHOICE_LIST,
  SHOW_BUTTON,
  WEB_LOGIN,
  MECHANISMS_CHANGED,
  VERIFICATION_FAILED,
  VERIFICATION_COMPLETE,
  RESET,
  NO_MORE_MESSAGES,
  N_SIGNALS
};
static guint signals[N_SIGNALS];

static double
message_time_multiplier (void)
{
  const char *env = g_getenv ("GDM_MESSAGE_TIME_MULTIPLIER");
  double value = env ? g_ascii_strtod (env, NULL) : 1;

  return isfinite (value) && value > 0 ? value : 1;
}

static guint
interval_for_message (const char *message)
{
  if (!message)
    return 0;
  /* We probably could be smarter here */
  return MAX (g_utf8_strlen (message, -1) * USER_READ_TIME, USER_READ_TIME_MIN) *
         message_time_multiplier ();
}

gboolean
shell_user_verifier_has_pending_messages (ShellUserVerifier *self)
{
  return self->messages->len > 0;
}

int
shell_user_verifier_get_allowed_failures (ShellUserVerifier *self)
{
  return g_settings_get_int (self->settings, ALLOWED_FAILURES_KEY);
}

static void notify_no_more_messages (ShellUserVerifier *self);

static void
finish_message_queue (ShellUserVerifier *self)
{
  if (!shell_user_verifier_has_pending_messages (self))
    return;

  g_ptr_array_set_size (self->messages, 0);
  notify_no_more_messages (self);
}

static void show_next_message (ShellUserVerifier *self);

static void
on_message_timeout (gpointer data)
{
  ShellUserVerifier *self = data;

  self->message_timeout_id = 0;

  if (self->messages->len > 1)
    {
      g_ptr_array_remove_index (self->messages, 0);
      show_next_message (self);
    }
  else
    {
      finish_message_queue (self);
    }
}

static void
show_next_message (ShellUserVerifier *self)
{
  Message *m;

  if (self->message_timeout_id != 0 || self->awaiting_shown || self->messages->len == 0)
    return;

  m = self->messages->pdata[0];
  self->awaiting_shown = TRUE;
  self->show_serial++;
  g_signal_emit (self, signals[SHOW_MESSAGE], 0, m->text, m->type, m->wiggle, self->show_serial);
}

/**
 * shell_user_verifier_message_shown:
 * @self: the verifier
 * @serial: the serial of the #ShellUserVerifier::show-message emission
 *
 * Starts the reading time of the message on screen.
 */
void
shell_user_verifier_message_shown (ShellUserVerifier *self,
                                   guint              serial)
{
  Message *m;

  if (!self->awaiting_shown || serial != self->show_serial || self->messages->len == 0)
    return;

  self->awaiting_shown = FALSE;
  m = self->messages->pdata[0];
  self->message_timeout_id = g_timeout_add_once (m->interval, on_message_timeout, self);
  g_source_set_name_by_id (self->message_timeout_id, "[nitronic-shell] show message");
}

static void
verifier_queue_message (ShellUserVerifier    *self,
                        const char           *service,
                        const char           *message,
                        ShellAuthMessageType  type,
                        gboolean              wiggle)
{
  Message *m = g_new0 (Message, 1);

  m->service = g_strdup (service);
  m->text = g_strdup (message);
  m->type = type;
  m->wiggle = wiggle;
  m->interval = interval_for_message (message);
  g_ptr_array_add (self->messages, m);
  show_next_message (self);
}

static void
clear_message_queue (ShellUserVerifier *self)
{
  finish_message_queue (self);
  g_clear_handle_id (&self->message_timeout_id, g_source_remove);
  self->awaiting_shown = FALSE;

  self->show_serial++;
  g_signal_emit (self, signals[SHOW_MESSAGE], 0, NULL, SHELL_AUTH_MESSAGE_NONE, FALSE,
                 self->show_serial);
}

static void
notify_no_more_messages (ShellUserVerifier *self)
{
  GList *waiters;

  g_signal_emit (self, signals[NO_MORE_MESSAGES], 0);

  waiters = g_steal_pointer (&self->message_waiters);
  for (GList *l = waiters; l; l = l->next)
    {
      GTask *task = l->data;
      GCancellable *cancellable = g_task_get_task_data (task);

      if (cancellable && g_cancellable_is_cancelled (cancellable))
        g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                                 "Operation was cancelled");
      else
        g_task_return_boolean (task, TRUE);
      g_object_unref (task);
    }
  g_list_free (waiters);
}

static void
verifier_queue_priority_message (ShellUserVerifier    *self,
                                 const char           *service,
                                 const char           *message,
                                 ShellAuthMessageType  type,
                                 gboolean              wiggle)
{
  g_autoptr (GPtrArray) kept = g_ptr_array_new ();
  gboolean had_pending = self->messages->len > 0;
  Message *current = had_pending ? self->messages->pdata[0] : NULL;
  gboolean current_kept = FALSE;

  /* Drop this service's lower priority messages, and repeats of this one */
  while (self->messages->len)
    {
      Message *m = g_ptr_array_steal_index (self->messages, 0);
      gboolean keep = (g_strcmp0 (m->service, service) != 0 || m->type >= type)
                      ? g_strcmp0 (m->text, message) != 0 : FALSE;

      if (keep)
        {
          current_kept |= m == current;
          g_ptr_array_add (kept, m);
        }
      else
        {
          message_free (m);
        }
    }

  if (!current_kept)
    {
      /* What clearing the old queue does */
      if (had_pending)
        notify_no_more_messages (self);
      g_clear_handle_id (&self->message_timeout_id, g_source_remove);
      self->awaiting_shown = FALSE;
      self->show_serial++;
      g_signal_emit (self, signals[SHOW_MESSAGE], 0, NULL, SHELL_AUTH_MESSAGE_NONE, FALSE,
                     self->show_serial);
    }

  for (guint i = 0; i < kept->len; i++)
    g_ptr_array_add (self->messages, kept->pdata[i]);
  verifier_queue_message (self, service, message, type, wiggle);
}

static void
verifier_filter_messages (ShellUserVerifier    *self,
                          const char           *service,
                          ShellAuthMessageType  type)
{
  /* Replace this service's queued messages of lower priority than @type
   * with an empty one, so the prompt clears once they are gone */
  for (guint i = 0; i < self->messages->len; i++)
    {
      Message *m = self->messages->pdata[i];

      if (g_strcmp0 (m->service, service) == 0)
        {
          verifier_queue_priority_message (self, service, NULL, type, FALSE);
          return;
        }
    }
}

static void
verifier_ask_question (ShellUserVerifier *self,
                       AuthServices      *owner,
                       const char        *service,
                       const char        *question,
                       gboolean           secret)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[ASK_QUESTION], 0, service, question ? question : "", secret);
}

static void
verifier_show_choice_list (ShellUserVerifier *self,
                           AuthServices      *owner,
                           const char        *service,
                           const char        *prompt,
                           JsonObject        *choices)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[SHOW_CHOICE_LIST], 0, service, prompt, choices);
}

static void
verifier_show_button (ShellUserVerifier *self,
                      AuthServices      *owner,
                      const char        *service,
                      const char        *label)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[SHOW_BUTTON], 0, service, label);
}

static void
verifier_web_login (ShellUserVerifier *self,
                    AuthServices      *owner,
                    const char        *service,
                    const char        *message,
                    const char        *url,
                    const char        *code)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[WEB_LOGIN], 0, service, message, url, code);
}

static void
verifier_verification_failed (ShellUserVerifier *self,
                              const char        *service,
                              gboolean           can_retry)
{
  verifier_filter_messages (self, service, SHELL_AUTH_MESSAGE_ERROR);
  g_signal_emit (self, signals[VERIFICATION_FAILED], 0, service, can_retry);
}

static void
verifier_verification_complete (ShellUserVerifier *self)
{
  g_signal_emit (self, signals[VERIFICATION_COMPLETE], 0);
}

static void
verifier_reset (ShellUserVerifier *self,
                gboolean           soft_reset,
                gboolean           reuse_entry_text)
{
  g_signal_emit (self, signals[RESET], 0, soft_reset, reuse_entry_text);
}

/* Answers */

static gboolean
owner_alive (ShellUserVerifier *self)
{
  return self->prompt_owner &&
         g_ptr_array_find (self->auth_services, self->prompt_owner, NULL);
}

void
shell_user_verifier_answer (ShellUserVerifier *self,
                            const char        *service_name,
                            const char        *answer)
{
  if (owner_alive (self) && self->prompt_owner->klass->answer)
    self->prompt_owner->klass->answer (self->prompt_owner, service_name, answer);
}

void
shell_user_verifier_select_choice (ShellUserVerifier *self,
                                   const char        *service_name,
                                   const char        *key)
{
  if (owner_alive (self) && self->prompt_owner->klass->select_choice)
    self->prompt_owner->klass->select_choice (self->prompt_owner, service_name, key);
}

void
shell_user_verifier_press_button (ShellUserVerifier *self,
                                  const char        *service_name)
{
  if (owner_alive (self) && self->prompt_owner->klass->press_button)
    self->prompt_owner->klass->press_button (self->prompt_owner, service_name);
}

void
shell_user_verifier_web_login_done (ShellUserVerifier *self)
{
  if (owner_alive (self) && self->prompt_owner->klass->web_login_done)
    self->prompt_owner->klass->web_login_done (self->prompt_owner);
}

/* Mechanisms */

static void
redistribute_roles (ShellUserVerifier *self)
{
  if (self->auth_services->len < 2)
    return;

  self->redistributing_roles = TRUE;

  /* Each family disables the roles of the one before it */
  for (guint i = 1; i < self->auth_services->len; i++)
    {
      AuthServices *prev = self->auth_services->pdata[i - 1];
      AuthServices *current = self->auth_services->pdata[i];

      auth_services_update_enabled_roles (current, auth_services_supported_roles (prev));
    }

  self->redistributing_roles = FALSE;
}

JsonObject *
shell_user_verifier_get_selected_mechanism (ShellUserVerifier *self)
{
  for (guint i = 0; i < self->auth_services->len; i++)
    {
      AuthServices *s = self->auth_services->pdata[i];

      if (s->selected_mechanism)
        return s->selected_mechanism;
    }
  return NULL;
}

static void
emit_mechanisms_changed (ShellUserVerifier *self)
{
  g_autoptr (JsonArray) mechanisms = json_array_new ();
  g_autoptr (GHashTable) seen = g_hash_table_new (g_str_hash, g_str_equal);
  JsonObject *selected;
  g_autoptr (JsonObject) empty = NULL;

  redistribute_roles (self);

  /* In priority order, the first mechanism per role */
  for (guint i = 0; i < self->auth_services->len; i++)
    {
      AuthServices *s = self->auth_services->pdata[i];
      g_autoptr (GPtrArray) visible = auth_services_visible_mechanisms (s);
      g_autoptr (GPtrArray) roles = g_ptr_array_new ();

      for (guint j = 0; j < visible->len; j++)
        {
          JsonObject *m = visible->pdata[j];
          const char *role = shell_auth_mechanism_get_string (m, "role");

          if (role && !g_hash_table_contains (seen, role))
            json_array_add_object_element (mechanisms, json_object_ref (m));
          if (role)
            g_ptr_array_add (roles, (gpointer) role);
        }
      for (guint j = 0; j < roles->len; j++)
        g_hash_table_add (seen, roles->pdata[j]);
    }

  selected = shell_user_verifier_get_selected_mechanism (self);
  for (guint i = 0; !selected && i < json_array_get_length (mechanisms); i++)
    {
      JsonObject *m = json_array_get_object_element (mechanisms, i);

      if (shell_auth_mechanism_get_boolean (m, "selectable"))
        selected = m;
    }
  if (!selected)
    selected = empty = json_object_new ();

  g_signal_emit (self, signals[MECHANISMS_CHANGED], 0, mechanisms, selected);
}

static void
verifier_mechanisms_changed (ShellUserVerifier *self)
{
  /* Nobody listens to a family while it is being created */
  if (self->redistributing_roles || self->creating_services)
    return;

  /* Wait for a running begin() to finish */
  if (self->begin_running)
    {
      self->mechanisms_changed_pending = TRUE;
      return;
    }
  emit_mechanisms_changed (self);
}

gboolean
shell_user_verifier_select_mechanism (ShellUserVerifier *self,
                                      JsonObject        *mechanism)
{
  gboolean any = FALSE;

  /* Every family updates its selection */
  for (guint i = 0; i < self->auth_services->len; i++)
    any |= auth_services_select_mechanism (self->auth_services->pdata[i], mechanism);
  return any;
}

gboolean
shell_user_verifier_needs_username (ShellUserVerifier *self)
{
  for (guint i = 0; i < self->auth_services->len; i++)
    {
      AuthServices *s = self->auth_services->pdata[i];

      if (s->klass->needs_username && !s->klass->needs_username (s))
        return FALSE;
    }
  return TRUE;
}

gboolean
shell_user_verifier_cancel_requested (ShellUserVerifier *self)
{
  JsonObject *selected = shell_user_verifier_get_selected_mechanism (self);

  for (guint i = 0; i < self->auth_services->len; i++)
    {
      AuthServices *s = self->auth_services->pdata[i];

      if (s->selected_mechanism == selected)
        return s->klass->cancel_requested ? s->klass->cancel_requested (s) : FALSE;
    }
  return FALSE;
}

/* The GDM user verifier the conversation goes through */

static void
verifier_clear_user_verifier (ShellUserVerifier *self)
{
  if (self->connection)
    g_signal_handlers_disconnect_by_data (self->connection, self);
  g_clear_object (&self->connection);
  g_clear_object (&self->user_verifier);
}

static void
on_verifier_connection_closed (GDBusConnection   *connection,
                               gboolean           vanished,
                               GError            *error,
                               ShellUserVerifier *self)
{
  verifier_clear_user_verifier (self);
}

static void
set_user_verifier (ShellUserVerifier *self,
                   GdmUserVerifier   *uv)
{
  verifier_clear_user_verifier (self);
  self->user_verifier = g_object_ref (uv);
  self->connection = g_object_ref (g_dbus_proxy_get_connection (G_DBUS_PROXY (uv)));
  g_signal_connect (self->connection, "closed",
                    G_CALLBACK (on_verifier_connection_closed), self);
}

void
shell_user_verifier_clear (ShellUserVerifier *self)
{
  for (guint i = 0; i < self->auth_services->len; i++)
    auth_services_clear (self->auth_services->pdata[i]);
  redistribute_roles (self);

  clear_message_queue (self);

  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);

  verifier_clear_user_verifier (self);
}

void
shell_user_verifier_reset (ShellUserVerifier *self)
{
  for (guint i = 0; i < self->auth_services->len; i++)
    auth_services_reset (self->auth_services->pdata[i]);

  if (self->user_verifier)
    gdm_user_verifier_call_cancel_sync (self->user_verifier, NULL, NULL);

  shell_user_verifier_clear (self);
}

void
shell_user_verifier_cancel (ShellUserVerifier *self)
{
  for (guint i = 0; i < self->auth_services->len; i++)
    {
      AuthServices *s = self->auth_services->pdata[i];

      if (s->klass->cancel)
        s->klass->cancel (s);
    }

  if (self->user_verifier)
    gdm_user_verifier_call_cancel_sync (self->user_verifier, NULL, NULL);

  shell_user_verifier_clear (self);
}

/* Auth service families */

static void
create_auth_services (ShellUserVerifier *self)
{
  int allowed = shell_user_verifier_get_allowed_failures (self);

  g_ptr_array_set_size (self->auth_services, 0);
  self->prompt_owner = NULL;

  self->creating_services = TRUE;
  for (guint i = 0; i < self->n_enabled_classes; i++)
    {
      const AuthServicesClass *klass = self->enabled_classes[i];

      g_ptr_array_add (self->auth_services,
                       auth_services_new (klass, auth_services_size (klass), self,
                                          self->client, allowed, self->reauth_only,
                                          self->settings));
    }
  self->creating_services = FALSE;

  redistribute_roles (self);
}

static void
update_auth_services (ShellUserVerifier *self)
{
  const AuthServicesClass *enabled[G_N_ELEMENTS (auth_services_classes)];
  guint n = 0;
  gboolean same;

  for (guint i = 0; i < G_N_ELEMENTS (auth_services_classes); i++)
    if (auth_services_classes[i]->is_enabled (self->settings))
      enabled[n++] = auth_services_classes[i];

  same = self->classes_known && n == self->n_enabled_classes;
  for (guint i = 0; same && i < n; i++)
    same = enabled[i] == self->enabled_classes[i];
  if (same)
    return;

  memcpy (self->enabled_classes, enabled, n * sizeof (enabled[0]));
  self->n_enabled_classes = n;
  self->classes_known = TRUE;
  create_auth_services (self);
}

static void
on_settings_changed (GSettings         *settings,
                     const char        *key,
                     ShellUserVerifier *self)
{
  update_auth_services (self);
}

/* begin() */

typedef struct
{
  ShellUserVerifier *self;
  char *user_name;
  gboolean reauth; /* asking GDM for the user's existing session */
  ShellHold *hold;
  GCancellable *cancellable;
  GdmUserVerifier *uv;
  GdmUserVerifierChoiceList *cl;
  GdmUserVerifierCustomJSON *cj;
  guint index;
} BeginData;

static void
begin_data_free (BeginData *data)
{
  g_object_unref (data->self);
  g_free (data->user_name);
  g_clear_object (&data->hold);
  g_clear_object (&data->cancellable);
  g_clear_object (&data->uv);
  g_clear_object (&data->cl);
  g_clear_object (&data->cj);
  g_free (data);
}

static void
begin_finish (BeginData *data)
{
  ShellUserVerifier *self = data->self;

  if (data->cancellable == self->cancellable)
    {
      self->begin_running = FALSE;
      if (self->mechanisms_changed_pending)
        {
          self->mechanisms_changed_pending = FALSE;
          emit_mechanisms_changed (self);
        }
    }

  if (data->hold)
    shell_hold_release (data->hold);
  begin_data_free (data);
}

static void
report_init_error (ShellUserVerifier *self,
                   GError            *error,
                   const char        *service)
{
  g_warning ("User verifier: starting %s failed: %s", service, error->message);

  verifier_queue_message (self, service, _("Authentication error"), SHELL_AUTH_MESSAGE_ERROR, FALSE);
  verifier_verification_failed (self, service, FALSE);
}

static void begin_next_service (BeginData *data);

static void
on_auth_services_begun (AuthServices *svc,
                        const char   *failed_service,
                        GError       *error,
                        gpointer      user_data)
{
  BeginData *data = user_data;

  if (error && g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      begin_finish (data);
      return;
    }

  if (error)
    {
      report_init_error (data->self, error, failed_service);
      begin_finish (data);
      return;
    }

  data->index++;
  begin_next_service (data);
}

static void
begin_next_service (BeginData *data)
{
  ShellUserVerifier *self = data->self;
  AuthServices *svc;

  if (g_cancellable_is_cancelled (data->cancellable) || data->index >= self->auth_services->len)
    {
      begin_finish (data);
      return;
    }

  svc = self->auth_services->pdata[data->index];
  auth_services_begin_verification (svc, data->user_name, data->uv, data->cl, data->cj,
                                    on_auth_services_begun, data);
}

static void
got_proxies (BeginData *data)
{
  GdmUserVerifierChoiceList *cl = gdm_client_get_user_verifier_choice_list (data->self->client);
  GdmUserVerifierCustomJSON *cj = gdm_client_get_user_verifier_custom_json (data->self->client);

  data->cl = cl ? g_object_ref (cl) : NULL;
  data->cj = cj ? g_object_ref (cj) : NULL;

  set_user_verifier (data->self, data->uv);
  begin_next_service (data);
}

static void get_proxies (BeginData *data);

static void
on_user_verifier (GObject      *source,
                  GAsyncResult *res,
                  gpointer      user_data)
{
  BeginData *data = user_data;
  g_autoptr (GError) error = NULL;

  if (data->reauth)
    data->uv = gdm_client_open_reauthentication_channel_finish (GDM_CLIENT (source), res, &error);
  else
    data->uv = gdm_client_get_user_verifier_finish (GDM_CLIENT (source), res, &error);

  if (data->uv)
    {
      got_proxies (data);
      return;
    }

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      begin_finish (data);
      return;
    }

  if (data->reauth && g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED) &&
      !data->self->reauth_only)
    {
      /* There is no session to reauthenticate: verify from this login
       * session instead, still for the same user */
      data->reauth = FALSE;
      get_proxies (data);
      return;
    }

  g_prefix_error (&error, data->reauth ? "Failed to open reauthentication channel: "
                                          : "Failed to obtain user verifier: ");
  report_init_error (data->self, error, NULL);
  begin_finish (data);
}

static void
get_proxies (BeginData *data)
{
  if (data->reauth)
    gdm_client_open_reauthentication_channel (data->self->client, data->user_name,
                                              data->cancellable, on_user_verifier, data);
  else
    gdm_client_get_user_verifier (data->self->client, data->cancellable,
                                  on_user_verifier, data);
}

/**
 * shell_user_verifier_begin:
 * @self: the verifier
 * @user_name: (nullable): who is authenticating, or %NULL to ask
 * @hold: (nullable): released once the conversation started
 *
 * Starts a conversation.
 */
void
shell_user_verifier_begin (ShellUserVerifier *self,
                           const char        *user_name,
                           ShellHold         *hold)
{
  BeginData *data;

  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();
  self->begin_running = TRUE;

  data = g_new0 (BeginData, 1);
  data->self = g_object_ref (self);
  data->user_name = g_strdup (user_name);
  data->reauth = user_name != NULL;
  data->hold = hold ? g_object_ref (hold) : NULL;
  data->cancellable = g_object_ref (self->cancellable);

  get_proxies (data);
}

/* Waiting for messages */

void
shell_user_verifier_handle_pending_messages (ShellUserVerifier   *self,
                                             GAsyncReadyCallback  callback,
                                             gpointer             user_data)
{
  GTask *task = g_task_new (self, NULL, callback, user_data);

  if (!shell_user_verifier_has_pending_messages (self))
    {
      g_task_return_boolean (task, TRUE);
      g_object_unref (task);
      return;
    }

  if (self->cancellable)
    g_task_set_task_data (task, g_object_ref (self->cancellable), g_object_unref);
  self->message_waiters = g_list_append (self->message_waiters, task);
}

gboolean
shell_user_verifier_handle_pending_messages_finish (ShellUserVerifier  *self,
                                                    GAsyncResult       *result,
                                                    GError            **error)
{
  return g_task_propagate_boolean (G_TASK (result), error);
}

/* Lifetime */

/* Waiters hold the verifier as their source object: answer them, or the
 * verifier (and each prompt waiting on it) is never freed */
static void
cancel_message_waiters (ShellUserVerifier *self)
{
  GList *waiters = g_steal_pointer (&self->message_waiters);

  for (GList *l = waiters; l; l = l->next)
    {
      g_task_return_new_error (l->data, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Operation was cancelled");
      g_object_unref (l->data);
    }
  g_list_free (waiters);
}

void
shell_user_verifier_destroy (ShellUserVerifier *self)
{
  g_ptr_array_set_size (self->auth_services, 0);
  self->prompt_owner = NULL;
  shell_user_verifier_cancel (self);
  cancel_message_waiters (self);

  if (self->settings)
    g_signal_handlers_disconnect_by_data (self->settings, self);
}

static void
shell_user_verifier_dispose (GObject *object)
{
  ShellUserVerifier *self = SHELL_USER_VERIFIER (object);

  if (self->auth_services)
    g_ptr_array_set_size (self->auth_services, 0);
  g_clear_handle_id (&self->message_timeout_id, g_source_remove);
  verifier_clear_user_verifier (self);
  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (self->settings)
    g_signal_handlers_disconnect_by_data (self->settings, self);
  g_clear_object (&self->settings);
  g_clear_object (&self->client);

  cancel_message_waiters (self);

  G_OBJECT_CLASS (shell_user_verifier_parent_class)->dispose (object);
}

static void
shell_user_verifier_finalize (GObject *object)
{
  ShellUserVerifier *self = SHELL_USER_VERIFIER (object);

  g_ptr_array_unref (self->auth_services);
  g_ptr_array_unref (self->messages);
  g_list_free_full (self->message_waiters, g_object_unref);

  G_OBJECT_CLASS (shell_user_verifier_parent_class)->finalize (object);
}

static void
shell_user_verifier_class_init (ShellUserVerifierClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->dispose = shell_user_verifier_dispose;
  object_class->finalize = shell_user_verifier_finalize;

  signals[ASK_QUESTION] =
    g_signal_new ("ask-question", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);
  signals[SHOW_MESSAGE] =
    g_signal_new ("show-message", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 4, G_TYPE_STRING, G_TYPE_INT, G_TYPE_BOOLEAN, G_TYPE_UINT);
  signals[SHOW_CHOICE_LIST] =
    g_signal_new ("show-choice-list", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_STRING, JSON_TYPE_OBJECT);
  signals[SHOW_BUTTON] =
    g_signal_new ("show-button", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
  signals[WEB_LOGIN] =
    g_signal_new ("web-login", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
  signals[MECHANISMS_CHANGED] =
    g_signal_new ("mechanisms-changed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, JSON_TYPE_ARRAY, JSON_TYPE_OBJECT);
  signals[VERIFICATION_FAILED] =
    g_signal_new ("verification-failed", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_BOOLEAN);
  signals[VERIFICATION_COMPLETE] =
    g_signal_new ("verification-complete", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
  signals[RESET] =
    g_signal_new ("reset", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 2, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
  signals[NO_MORE_MESSAGES] =
    g_signal_new ("no-more-messages", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
}

static void
shell_user_verifier_init (ShellUserVerifier *self)
{
  self->auth_services = g_ptr_array_new_with_free_func ((GDestroyNotify) auth_services_free);
  self->messages = g_ptr_array_new_with_free_func ((GDestroyNotify) message_free);
}

/**
 * shell_user_verifier_new:
 * @client: the display manager client
 * @reauthentication_only: whether only an existing session may be unlocked
 *
 * Returns: (transfer full): a verifier
 */
ShellUserVerifier *
shell_user_verifier_new (GdmClient *client,
                         gboolean   reauthentication_only)
{
  ShellUserVerifier *self = g_object_new (SHELL_TYPE_USER_VERIFIER, NULL);

  self->client = g_object_ref (client);
  self->reauth_only = reauthentication_only;
  self->settings = g_settings_new (SHELL_LOGIN_SCREEN_SCHEMA);
  g_signal_connect (self->settings, "changed", G_CALLBACK (on_settings_changed), self);
  update_auth_services (self);

  return self;
}
