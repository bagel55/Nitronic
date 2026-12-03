/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * SSSD's switchable PAM service for the user verifier: password,
 * smartcard, passkey and web login, negotiated as JSON. Replaces
 * js/gdm/authServicesSSSDSwitchable.js.
 */

#include "config.h"

#include <glib/gi18n.h>

#include "shell-auth-services.h"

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
  if (auth_services_strv_has (sssd_roles, role))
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
  auth_services_verifier_mechanisms_changed (base->verifier);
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
  gdm_user_verifier_custom_json_call_reply (base->custom_json, auth_services_selected_service (base), json,
                                            base->cancellable, auth_services_on_answer_done, NULL);
}

static void
sssd_answer (AuthServices *base,
             const char   *service,
             const char   *answer)
{
  SssdServices *self = (SssdServices *) base;
  JsonObject *m = base->selected_mechanism;
  g_autoptr (JsonObject) response = NULL;

  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0)
    return;

  if (auth_services_mechanism_has_role (m, ROLE_PASSWORD) && self->resetting_password)
    {
      auth_services_answer_query (base, service, answer);
      return;
    }

  if (auth_services_mechanism_has_role (m, ROLE_PASSWORD))
    {
      response = sssd_format_response (self, answer);
      sssd_send_response (self, response);
      self->prompt_status = PROMPT_PASSWORD_WAITING;
    }
  else if (auth_services_mechanism_has_role (m, ROLE_SMARTCARD))
    {
      response = sssd_format_response (self, answer);
      sssd_send_response (self, response);
      self->prompt_status = PROMPT_PIN_WAITING;
    }
  else if (auth_services_mechanism_has_role (m, ROLE_PASSKEY))
    {
      response = sssd_format_response (self, answer);
      sssd_send_response (self, response);
      self->prompt_status = PROMPT_TOUCH;
      auth_services_verifier_show_choice_list (base->verifier, base, service,
                                               shell_auth_mechanism_get_string (m, "touchInstruction"), NULL);
    }
}

static void
sssd_ask_secret (SssdServices *self,
                 const char   *question)
{
  auth_services_verifier_ask_question (self->parent.verifier, &self->parent,
                                       auth_services_selected_service (&self->parent), question, TRUE);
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
  auth_services_verifier_show_choice_list (base->verifier, base, auth_services_selected_service (base),
                                           n == 0 ? _("Insert Smartcard") : _("Select Identity"), choices);
}

static void
sssd_select_choice (AuthServices *base,
                    const char   *service,
                    const char   *key)
{
  SssdServices *self = (SssdServices *) base;
  JsonArray *certificates;

  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0 ||
      !auth_services_mechanism_has_role (base->selected_mechanism, ROLE_SMARTCARD))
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
      auth_services_verifier_show_choice_list (base->verifier, base, auth_services_selected_service (base),
                                               shell_auth_mechanism_get_string (m, "initInstruction"), NULL);
      return;
    }

  self->prompt_status = PROMPT_PIN;
  sssd_ask_secret (self, shell_auth_mechanism_get_string (m, "pinPrompt"));

  attempts = auth_services_mechanism_get_int (m, "pinAttempts");
  if (attempts <= 3 && attempts > 0)
    {
      g_autofree char *message =
        g_strdup_printf (_("You have %d attempts left. If the passkey gets locked, you may not able to access your account."),
                         (int) attempts);

      auth_services_verifier_queue_message (base->verifier, auth_services_selected_service (base), message,
                                            SHELL_AUTH_MESSAGE_INFO, FALSE);
    }
}

static void
sssd_show_web_login (SssdServices *self)
{
  AuthServices *base = &self->parent;
  JsonObject *m = base->selected_mechanism;

  self->prompt_status = PROMPT_WEB_LOGIN_DIALOG;
  auth_services_verifier_web_login (base->verifier, base, auth_services_selected_service (base),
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
      auth_services_verifier_show_button (base->verifier, base, auth_services_selected_service (base), init_prompt);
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

  if (!auth_services_mechanism_has_role (base->selected_mechanism, ROLE_WEB_LOGIN))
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

  if (auth_services_mechanism_has_role (m, ROLE_PASSWORD))
    {
      /* Waiting for the answer: soft reset; at the prompt: hard reset */
      if (self->prompt_status == PROMPT_PASSWORD_WAITING)
        {
          EMIT_RESET (base, TRUE, FALSE);
          return TRUE;
        }
      return FALSE;
    }

  if (auth_services_mechanism_has_role (m, ROLE_SMARTCARD))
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

  if (auth_services_mechanism_has_role (m, ROLE_PASSKEY))
    {
      /* Touching the key after the PIN went out: back to the PIN */
      if (self->prompt_status == PROMPT_TOUCH)
        {
          EMIT_RESET (base, TRUE, FALSE);
          return TRUE;
        }
      return FALSE;
    }

  if (auth_services_mechanism_has_role (m, ROLE_WEB_LOGIN))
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
  auth_services_set_selected_mechanism (base, NULL);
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
  if (!auth_services_mechanism_has_role (self->parent.selected_mechanism, ROLE_WEB_LOGIN))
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

  m = auth_services_find_enabled_mechanism (&self->parent, ROLE_WEB_LOGIN);
  if (!m)
    return;

  timeout = auth_services_mechanism_get_int (m, "timeout");
  if (timeout <= 0)
    return;

  self->web_login_mechanism = json_object_ref (m);
  self->web_login_timeout_id = g_timeout_add_seconds_once (timeout, on_web_login_timeout, self);
  g_source_set_name_by_id (self->web_login_timeout_id, "[nitronic-shell] web login timeout");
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
      json_object_foreach_member (src, auth_services_mechanism_copy_member, m);

      /* Leave out mechanisms whose role is not enabled */
      if (!auth_services_role_enabled (base, shell_auth_mechanism_get_string (m, "role") ?: ""))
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
      auth_services_verifier_mechanisms_changed (self->parent.verifier);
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
    g_message ("SSSD login: received unexpected JSON message, something might be wrong");

  if (!json_parser_load_from_data (parser, json, -1, &error))
    {
      g_warning ("SSSD login: invalid authentication request: %s", error->message);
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
  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0 &&
      auth_services_mechanism_has_role (base->selected_mechanism, ROLE_PASSWORD) &&
      strstr (info, "Password expired. Change your password now"))
    self->resetting_password = TRUE;

  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0)
    auth_services_verifier_queue_message (base->verifier, service, info, SHELL_AUTH_MESSAGE_INFO, FALSE);
}

static void
sssd_on_problem (AuthServices *base,
                 const char   *service,
                 const char   *problem)
{
  SssdServices *self = (SssdServices *) base;

  if (g_strcmp0 (service, SWITCHABLE_AUTH_SERVICE_NAME) != 0 || !sssd_event_expected (self))
    return;

  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0)
    auth_services_verifier_queue_priority_message (base->verifier, service, problem,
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

  if (g_strcmp0 (service, auth_services_selected_service (base)) == 0 &&
      auth_services_mechanism_has_role (base->selected_mechanism, ROLE_PASSWORD) &&
      self->resetting_password)
    auth_services_verifier_ask_question (base->verifier, base, service, question, TRUE);
}

static void
sssd_on_conversation_stopped (AuthServices *base,
                              const char   *service)
{
  if (g_strcmp0 (service, auth_services_selected_service (base)) != 0)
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
  auth_services_verifier_mechanisms_changed (base->verifier);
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
  if (!self->parent.selected_mechanism || !auth_services_find_enabled_mechanism (&self->parent, role))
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

const AuthServicesClass auth_services_sssd_class = {
  .instance_size = sizeof (SssdServices),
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
