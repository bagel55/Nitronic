/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The legacy family of PAM services for the user verifier: gdm-password,
 * gdm-smartcard and gdm-fingerprint, with pre-authenticated oVirt/VMware
 * credentials. Replaces js/gdm/authServicesLegacy.js.
 */

#include "config.h"

#include <glib/gi18n.h>

#include "shell-auth-services.h"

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

  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0)
    return;

  if (auth_services_mechanism_has_role (base->selected_mechanism, ROLE_SMARTCARD))
    self->smartcard_in_progress = TRUE;

  auth_services_answer_query (base, service, answer);
}

static void
legacy_begin_verification (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;

  if (self->fingerprint_manager)
    shell_fingerprint_manager_check_reader_type (self->fingerprint_manager, base->cancellable);

  auth_services_verifier_mechanisms_changed (base->verifier);
}

/* Whether nothing runs but fingerprint, which starts with no selection */
static gboolean
legacy_only_unselected_running (AuthServices *base)
{
  GHashTableIter iter;
  const char *service;

  g_hash_table_iter_init (&iter, base->active_services);
  while (g_hash_table_iter_next (&iter, (gpointer *) &service, NULL))
    if (!g_str_equal (service, FINGERPRINT_SERVICE_NAME))
      return FALSE;
  return TRUE;
}

static void
legacy_select_mechanism (AuthServices *base)
{
  if (!base->selected_mechanism)
    return;

  /* begin() starts only the selected service, and the first selection comes
   * after it, from the mechanisms it reports: start that service on the
   * open channel. GNOME resets here, cancelling the channel and opening
   * another, which doubles the PAM work and the wait for the prompt on
   * every unlock. A service chosen in place of a running one still resets,
   * which stops the old conversation. */
  if (legacy_only_unselected_running (base) && auth_services_start_more_services (base))
    return;

  EMIT_RESET (base, TRUE, FALSE);
}

static gboolean
legacy_needs_username (AuthServices *base)
{
  LegacyServices *self = (LegacyServices *) base;
  const char *sel = auth_services_selected_service (base);

  /* Not needed when the only mechanism is a smartcard, or when the
   * selected mechanism is a credential manager */
  if (base->enabled_mechanisms && base->enabled_mechanisms->len == 1 &&
      auth_services_mechanism_has_role (base->enabled_mechanisms->pdata[0], ROLE_SMARTCARD))
    return FALSE;
  if (sel && g_hash_table_contains (self->credential_managers, sel))
    return FALSE;
  return TRUE;
}

static void
legacy_reset (AuthServices *base)
{
  auth_services_set_selected_mechanism (base, NULL);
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
  JsonObject *m = auth_services_find_enabled_mechanism (&self->parent, ROLE_FINGERPRINT);

  if (!m)
    return;
  if (json_object_has_member (m, "ready") &&
      shell_auth_mechanism_get_boolean (m, "ready") == ready)
    return;

  json_object_set_boolean_member (m, "ready", ready);
  auth_services_verifier_mechanisms_changed (self->parent.verifier);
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
  g_source_set_name_by_id (self->fingerprint_ready_timeout_id, "[nitronic-shell] fingerprint ready");
}

static void
legacy_update_enabled_roles (AuthServices *base)
{
  auth_services_set_selected_mechanism (base, NULL);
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

  if (!auth_services_role_enabled (base, role) || !g_settings_get_boolean (base->settings, setting))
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
        if (auth_services_mechanism_has_role (base->enabled_mechanisms->pdata[i], ROLE_FINGERPRINT))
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

  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0)
    {
      auth_services_verifier_queue_message (base->verifier, service, info, SHELL_AUTH_MESSAGE_INFO, FALSE);
    }
  else if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
           auth_services_mechanism_is_enabled (base, service))
    {
      /* Fingerprint isn't the main service, so its messages only cue our own */
      gboolean swipe = self->fingerprint_manager &&
        shell_fingerprint_manager_get_reader_type (self->fingerprint_manager) ==
          SHELL_FINGERPRINT_READER_SWIPE;

      auth_services_verifier_queue_message (base->verifier, service,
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
                            auth_services_mechanism_is_enabled (base, service);

  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0 || is_fingerprint)
    auth_services_verifier_queue_priority_message (base->verifier, service, problem, SHELL_AUTH_MESSAGE_ERROR,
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
  g_source_set_name_by_id (self->fingerprint_failed_id, "[nitronic-shell] fingerprint failed");
}

static void
legacy_on_info_query (AuthServices *base,
                      const char   *service,
                      const char   *question)
{
  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0)
    return;
  auth_services_verifier_ask_question (base->verifier, base, service, question, FALSE);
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
  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0)
    return;
  auth_services_verifier_ask_question (base->verifier, base, service, question, TRUE);
}

static void
legacy_on_conversation_stopped (AuthServices *base,
                                const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;
  ShellCredentialManager *cm;

  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0 &&
      g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) != 0)
    return;

  /* Logging in with the pre-authenticated credentials failed: drop them
   * and go back to the default mechanism */
  cm = g_hash_table_lookup (self->credential_managers, service);
  if (cm)
    {
      shell_credential_manager_set_token (cm, NULL);
      auth_services_set_selected_mechanism (base, NULL);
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
  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0)
    base->fail_counter++;

  auth_services_verification_failed (base, service, TRUE);
}

static void
legacy_on_service_unavailable (AuthServices *base,
                               const char   *service,
                               const char   *message)
{
  if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) != 0 ||
      !auth_services_mechanism_is_enabled (base, service) || !message || !*message)
    return;

  auth_services_verifier_queue_message (base->verifier, service, message, SHELL_AUTH_MESSAGE_ERROR, TRUE);
}

static void
legacy_verification_failed (AuthServices *base,
                            const char   *service)
{
  LegacyServices *self = (LegacyServices *) base;

  if (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
      auth_services_mechanism_is_enabled (base, service))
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

  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0)
    return;

  choices = json_object_new ();
  g_variant_iter_init (&iter, list);
  while (g_variant_iter_next (&iter, "{&s&s}", &key, &value))
    {
      JsonObject *content = json_object_new ();

      json_object_set_string_member (content, "title", value);
      json_object_set_object_member (choices, key, content);
    }

  auth_services_verifier_show_choice_list (base->verifier, base, service, prompt, choices);
}

static void
legacy_select_choice (AuthServices *base,
                      const char   *service,
                      const char   *key)
{
  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0 || !base->choice_list)
    return;
  gdm_user_verifier_choice_list_call_select_choice (base->choice_list, service, key,
                                                    base->cancellable, auth_services_on_answer_done, NULL);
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

  return g_strcmp0 (service, auth_services_selected_service (base)) == 0 ||
         (g_strcmp0 (service, FINGERPRINT_SERVICE_NAME) == 0 &&
          auth_services_mechanism_is_enabled (base, service) && base->user_name);
}

static void
on_credential_authenticated (ShellCredentialManager *cm,
                             const char             *token,
                             LegacyServices         *self)
{
  g_autoptr (JsonObject) m = auth_services_role_properties (ROLE_PASSWORD);

  json_object_set_string_member (m, "serviceName", shell_credential_manager_get_service (cm));
  json_object_set_string_member (m, "role", ROLE_PASSWORD);
  auth_services_set_selected_mechanism (&self->parent, m);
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
  if (!auth_services_mechanism_has_role (self->parent.selected_mechanism, ROLE_SMARTCARD) ||
      (self->smartcard_in_progress && shell_smartcard_manager_has_inserted_tokens (manager)))
    return;

  EMIT_RESET (&self->parent, TRUE, FALSE);
}

static void
legacy_on_fingerprint_changed (ShellFingerprintManager *manager,
                               LegacyServices          *self)
{
  if (!auth_services_role_enabled (&self->parent, ROLE_FINGERPRINT))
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

const AuthServicesClass auth_services_legacy_class = {
  .instance_size = sizeof (LegacyServices),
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
