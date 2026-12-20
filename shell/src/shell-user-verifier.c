/* SPDX-License-Identifier: GPL-2.0-or-later */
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
 * The families live in shell-auth-services-legacy.c and
 * shell-auth-services-sssd.c, sharing shell-auth-services.h.
 *
 * Replaces js/gdm/userVerifier.js and authServices.js.
 */

#include "config.h"

#include <math.h>
#include <glib/gi18n.h>

#include "shell-auth-services.h"

static void verifier_filter_messages (ShellUserVerifier    *self,
                                      const char           *service,
                                      ShellAuthMessageType  type);
static void verifier_verification_failed (ShellUserVerifier *self,
                                          const char        *service,
                                          gboolean           can_retry);
static void verifier_verification_complete (ShellUserVerifier *self);
static void verifier_note_started (ShellUserVerifier *self,
                                   const char        *service);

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

gint64
auth_services_mechanism_get_int (JsonObject *mechanism,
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

gboolean
auth_services_mechanism_has_role (JsonObject *m,
                    const char *role)
{
  return g_strcmp0 (shell_auth_mechanism_get_string (m, "role"), role) == 0;
}

/* Display properties every family attaches to a role */
JsonObject *
auth_services_role_properties (const char *role)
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

void
auth_services_mechanism_copy_member (JsonObject  *object,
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
  g_autoptr (JsonObject) props = auth_services_role_properties (shell_auth_mechanism_get_string (m, "role"));

  json_object_foreach_member (m, auth_services_mechanism_copy_member, merged);
  json_object_foreach_member (props, auth_services_mechanism_copy_member, merged);
  return merged;
}

gboolean
auth_services_strv_has (const char * const *strv,
          const char         *str)
{
  return strv && str && g_strv_contains (strv, str);
}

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
    if (!auth_services_strv_has (disable, roles[i]))
      g_ptr_array_add (self->enabled_roles, (gpointer) roles[i]);
}

gboolean
auth_services_role_enabled (AuthServices *self,
              const char   *role)
{
  for (guint i = 0; i < self->enabled_roles->len; i++)
    if (g_str_equal (self->enabled_roles->pdata[i], role))
      return TRUE;
  return FALSE;
}

gboolean
auth_services_mechanism_is_enabled (AuthServices *self,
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

JsonObject *
auth_services_find_enabled_mechanism (AuthServices *self,
                                  const char   *role)
{
  if (!self->enabled_mechanisms)
    return NULL;
  for (guint i = 0; i < self->enabled_mechanisms->len; i++)
    if (auth_services_mechanism_has_role (self->enabled_mechanisms->pdata[i], role))
      return self->enabled_mechanisms->pdata[i];
  return NULL;
}

const char *
auth_services_selected_service (AuthServices *self)
{
  return shell_auth_mechanism_get_string (self->selected_mechanism, "serviceName");
}

void
auth_services_set_selected_mechanism (AuthServices *self,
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

void
auth_services_update_enabled_mechanisms (AuthServices *self)
{
  GPtrArray *merged;

  auth_services_set_selected_mechanism (self, NULL);
  g_clear_pointer (&self->enabled_mechanisms, g_ptr_array_unref);
  self->enabled_mechanisms = g_ptr_array_new_with_free_func ((GDestroyNotify) json_object_unref);

  self->klass->update_enabled_mechanisms (self);

  merged = g_ptr_array_new_with_free_func ((GDestroyNotify) json_object_unref);
  for (guint i = 0; i < self->enabled_mechanisms->len; i++)
    g_ptr_array_add (merged, mechanism_with_role_properties (self->enabled_mechanisms->pdata[i]));
  g_ptr_array_unref (self->enabled_mechanisms);
  self->enabled_mechanisms = merged;

  auth_services_verifier_mechanisms_changed (self->verifier);
}

gboolean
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
  auth_services_set_selected_mechanism (self, found);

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
    if (!auth_services_strv_has (disable, supported[i]))
      g_ptr_array_add (updated, (gpointer) supported[i]);

  same = updated->len == self->enabled_roles->len;
  for (guint i = 0; same && i < updated->len; i++)
    same = auth_services_role_enabled (self, updated->pdata[i]);
  if (same)
    return;

  g_ptr_array_set_size (self->enabled_roles, 0);
  g_ptr_array_extend (self->enabled_roles, updated, NULL, NULL);

  if (self->klass->update_enabled_roles)
    self->klass->update_enabled_roles (self);
}

gboolean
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
      g_warning ("User verifier: failed waiting for messages: %s", error->message);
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

void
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
  g_source_set_name_by_id (self->pending_timeout_id, "[nitronic-shell] user verifier pending messages");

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

  if (g_strcmp0 (auth_services_selected_service (self), service) == 0 && message && *message)
    auth_services_verifier_queue_message (self->verifier, service, message, SHELL_AUTH_MESSAGE_ERROR, FALSE);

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
  gboolean begin; /* begin_verification () once started */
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
  verifier_note_started (self->verifier, data->current);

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

  if (data->begin && self->klass->begin_verification)
    self->klass->begin_verification (self);

  closure->done (self, NULL, NULL, closure->user_data);
  g_free (closure);
}

/* Starts, one after another, every service that can start now on the open
 * channel */
static void
start_services (AuthServices *self,
                gboolean      begin,
                BeginDone     done,
                gpointer      user_data)
{
  StartData *data;
  BeginClosure *closure;
  GTask *task;

  data = g_new0 (StartData, 1);
  data->self = self;
  data->services = auth_services_enabled_services (self);
  data->cancellable = g_object_ref (self->cancellable);
  data->begin = begin;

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
auth_services_begin_verification (AuthServices              *self,
                                  const char                *user_name,
                                  GdmUserVerifier           *uv,
                                  GdmUserVerifierChoiceList *cl,
                                  GdmUserVerifierCustomJSON *cj,
                                  BeginDone                  done,
                                  gpointer                   user_data)
{
  if (self->cancellable)
    g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();
  g_free (self->user_name);
  self->user_name = g_strdup (user_name);

  auth_services_set_user_verifier (self, uv, cl, cj);

  start_services (self, TRUE, done, user_data);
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

void
auth_services_on_answer_done (GObject      *source,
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
    g_warning ("User verifier: authentication answer failed: %s", error->message);
}

void
auth_services_answer_query (AuthServices *self,
                            const char   *service,
                            const char   *answer)
{
  if (!self->user_verifier)
    return;
  gdm_user_verifier_call_answer_query (self->user_verifier, service, answer,
                                       self->cancellable, auth_services_on_answer_done, NULL);
}
/* Priority order: earlier families take precedence for shared roles */
static const AuthServicesClass * const auth_services_classes[] = {
  &auth_services_sssd_class,
  &auth_services_legacy_class,
};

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
  /* A service other than fingerprint was started on this channel */
  gboolean channel_used;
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

void
auth_services_verifier_queue_message (ShellUserVerifier    *self,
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

static gboolean
return_message_waiters (gpointer data)
{
  GList *waiters = data;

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
  return G_SOURCE_REMOVE;
}

/* The queue ends inside calls (clear, reset, a priority message) whose
 * callers go on using the verifier, its auth services and the prompt. What
 * the end of the queue sets off can tear all of those down (the unlock
 * dialog finishing destroys the prompt, which owns this verifier), so it
 * never runs in here: waiters are answered from an idle, and the
 * "no-more-messages" handler in shell_auth_prompt_finish () defers its
 * done callback the same way. Each waiter's task holds the verifier. */
static void
notify_no_more_messages (ShellUserVerifier *self)
{
  GList *waiters;

  g_signal_emit (self, signals[NO_MORE_MESSAGES], 0);

  waiters = g_steal_pointer (&self->message_waiters);
  /* At default priority, so the answers stay ahead of the GTask
   * completions that follow (a waiter's reset must not land after a newer
   * answer has reached GDM) */
  if (waiters)
    g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, return_message_waiters,
                                              waiters, NULL),
                             "[nitronic-shell] user verifier messages handled");
}

void
auth_services_verifier_queue_priority_message (ShellUserVerifier    *self,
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
  auth_services_verifier_queue_message (self, service, message, type, wiggle);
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
          auth_services_verifier_queue_priority_message (self, service, NULL, type, FALSE);
          return;
        }
    }
}

void
auth_services_verifier_ask_question (ShellUserVerifier *self,
                                     AuthServices      *owner,
                                     const char        *service,
                                     const char        *question,
                                     gboolean           secret)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[ASK_QUESTION], 0, service, question ? question : "", secret);
}

void
auth_services_verifier_show_choice_list (ShellUserVerifier *self,
                                         AuthServices      *owner,
                                         const char        *service,
                                         const char        *prompt,
                                         JsonObject        *choices)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[SHOW_CHOICE_LIST], 0, service, prompt, choices);
}

void
auth_services_verifier_show_button (ShellUserVerifier *self,
                                    AuthServices      *owner,
                                    const char        *service,
                                    const char        *label)
{
  self->prompt_owner = owner;
  g_signal_emit (self, signals[SHOW_BUTTON], 0, service, label);
}

void
auth_services_verifier_web_login (ShellUserVerifier *self,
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

void
auth_services_verifier_reset (ShellUserVerifier *self,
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

void
auth_services_verifier_mechanisms_changed (ShellUserVerifier *self)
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
verifier_note_started (ShellUserVerifier *self,
                       const char        *service)
{
  if (!g_str_equal (service, AUTH_SERVICES_FINGERPRINT_SERVICE))
    self->channel_used = TRUE;
}

/**
 * auth_services_verifier_channel_fresh:
 * @self: the verifier
 *
 * Returns: whether the open channel has run nothing but fingerprint, in any
 * family, so a newly selected service can start on it
 */
gboolean
auth_services_verifier_channel_fresh (ShellUserVerifier *self)
{
  return self->user_verifier && !self->channel_used;
}

static void
verifier_clear_user_verifier (ShellUserVerifier *self)
{
  self->channel_used = FALSE;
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
                       auth_services_new (klass, klass->instance_size, self,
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

  auth_services_verifier_queue_message (self, service, _("Authentication error"), SHELL_AUTH_MESSAGE_ERROR, FALSE);
  verifier_verification_failed (self, service, FALSE);
}

static void
on_more_services_started (AuthServices *svc,
                          const char   *failed_service,
                          GError       *error,
                          gpointer      user_data)
{
  if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    report_init_error (svc->verifier, error, failed_service);
}

/**
 * auth_services_start_more_services:
 * @self: a family
 *
 * Starts the services that can start now, on the channel begin() opened,
 * for a mechanism chosen after begin() found none to start.
 *
 * Returns: %FALSE when no channel is open, so only a reset can start them
 */
gboolean
auth_services_start_more_services (AuthServices *self)
{
  if (!self->user_verifier || !self->cancellable)
    return FALSE;

  start_services (self, FALSE, on_more_services_started, NULL);
  return TRUE;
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
