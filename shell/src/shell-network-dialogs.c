/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Network secrets: the dialog asking for a Wi-Fi password or key, 802.1X
 * credentials, DSL, mobile broadband PIN and password, or what a VPN plugin
 * asks for; and the VPN request, which runs the VPN plugin's auth helper
 * (old style: it shows its own UI and prints the secrets; external UI
 * mode: it describes what to ask and the shell's dialog asks it).
 * Replaces NetworkSecretDialog and VPNRequestHandler in
 * js/ui/components/networkAgent.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <clutter/clutter-pango.h>
#include <gio/gunixinputstream.h>

#include "shell-entry-menu.h"
#include "shell-dialog.h"
#include "shell-global.h"
#include "shell-network-dialogs.h"
#include "shell-user-widgets.h"

#define VPN_UI_GROUP "VPN Plugin UI"

/* What to ask */

typedef enum
{
  VALIDATE_NOT_EMPTY,
  VALIDATE_WPA_PSK,
  VALIDATE_STATIC_WEP,
} Validate;

typedef struct
{
  char *label;
  char *key;          /* NULL: shown, not editable, not sent */
  char *value;
  gboolean password;
  Validate validate;
  NMWepKeyType wep_key_type;
  gboolean valid;
  StEntry *entry;
} Secret;

static void
secret_free (Secret *secret)
{
  g_free (secret->label);
  g_free (secret->key);
  g_free (secret->value);
  g_free (secret);
}

static void
add_secret (GPtrArray *secrets, const char *label, const char *key, const char *value, gboolean password)
{
  Secret *secret = g_new0 (Secret, 1);

  secret->label = g_strdup (label);
  secret->key = g_strdup (key);
  secret->value = g_strdup (value ? value : "");
  secret->password = password;
  g_ptr_array_add (secrets, secret);
}

static gboolean
all_hex (const char *s)
{
  for (; *s; s++)
    if (!g_ascii_isxdigit (*s))
      return FALSE;
  return TRUE;
}

static gboolean
all_alpha (const char *s)
{
  for (; *s; s++)
    if (!g_ascii_isalpha (*s))
      return FALSE;
  return TRUE;
}

static gboolean
validate (Secret *secret)
{
  const char *value = secret->value;
  gsize len = strlen (value);

  switch (secret->validate)
    {
    case VALIDATE_WPA_PSK:
      if (len == 64)
        return all_hex (value);
      return len >= 8 && len <= 63;

    case VALIDATE_STATIC_WEP:
      if (secret->wep_key_type == NM_WEP_KEY_TYPE_KEY)
        {
          if (len == 10 || len == 26)
            return all_hex (value);
          if (len == 5 || len == 13)
            return all_alpha (value);
          return FALSE;
        }
      if (secret->wep_key_type == NM_WEP_KEY_TYPE_PASSPHRASE)
        return len <= 64;
      return TRUE;

    case VALIDATE_NOT_EMPTY:
    default:
      return len > 0;
    }
}

typedef struct
{
  char *title;
  char *message;
  GPtrArray *secrets;
} Content;

static Content *
content_new (void)
{
  Content *content = g_new0 (Content, 1);

  content->secrets = g_ptr_array_new_with_free_func ((GDestroyNotify) secret_free);
  return content;
}

static void
content_free (Content *content)
{
  g_free (content->title);
  g_free (content->message);
  g_ptr_array_unref (content->secrets);
  g_free (content);
}

static void
get_8021x_secrets (NMConnection *connection, const char *setting_name, const char * const *hints,
                   GPtrArray *secrets)
{
  NMSetting8021x *s = nm_connection_get_setting_802_1x (connection);
  const char *method;

  if (!s)
    return;

  /* With hints we know exactly what to ask */
  if (g_strcmp0 (setting_name, "802-1x") == 0 && hints && hints[0])
    {
      if (g_strv_contains (hints, "identity"))
        add_secret (secrets, _("Username"), "identity", nm_setting_802_1x_get_identity (s), FALSE);
      if (g_strv_contains (hints, "password"))
        add_secret (secrets, _("Password"), "password", nm_setting_802_1x_get_password (s), TRUE);
      if (g_strv_contains (hints, "private-key-password"))
        add_secret (secrets, _("Private key password"), "private-key-password",
                    nm_setting_802_1x_get_private_key_password (s), TRUE);
      return;
    }

  method = nm_setting_802_1x_get_num_eap_methods (s) > 0 ? nm_setting_802_1x_get_eap_method (s, 0) : NULL;
  if (g_strcmp0 (method, "md5") == 0 || g_strcmp0 (method, "leap") == 0 ||
      g_strcmp0 (method, "ttls") == 0 || g_strcmp0 (method, "peap") == 0 ||
      g_strcmp0 (method, "fast") == 0)
    {
      /* For TTLS and PEAP only phase 2 matters here */
      add_secret (secrets, _("Username"), NULL, nm_setting_802_1x_get_identity (s), FALSE);
      add_secret (secrets, _("Password"), "password", nm_setting_802_1x_get_password (s), TRUE);
    }
  else if (g_strcmp0 (method, "tls") == 0)
    {
      add_secret (secrets, _("Identity"), NULL, nm_setting_802_1x_get_identity (s), FALSE);
      add_secret (secrets, _("Private key password"), "private-key-password",
                  nm_setting_802_1x_get_private_key_password (s), TRUE);
    }
  else
    {
      g_message ("Network dialogs: invalid EAP/IEEE802.1x method: %s", method ? method : "(none)");
    }
}

static void
get_wireless_secrets (NMConnection *connection, const char *setting_name, const char * const *hints,
                      GPtrArray *secrets)
{
  NMSettingWirelessSecurity *s = nm_connection_get_setting_wireless_security (connection);
  const char *key_mgmt;

  if (g_strcmp0 (setting_name, "802-1x") == 0)
    {
      get_8021x_secrets (connection, setting_name, hints, secrets);
      return;
    }
  if (!s)
    return;

  key_mgmt = nm_setting_wireless_security_get_key_mgmt (s);
  if (g_strcmp0 (key_mgmt, "wpa-none") == 0 || g_strcmp0 (key_mgmt, "wpa-psk") == 0 ||
      g_strcmp0 (key_mgmt, "sae") == 0)
    {
      add_secret (secrets, _("Password"), "psk", nm_setting_wireless_security_get_psk (s), TRUE);
      ((Secret *) g_ptr_array_index (secrets, secrets->len - 1))->validate = VALIDATE_WPA_PSK;
    }
  else if (g_strcmp0 (key_mgmt, "none") == 0)   /* static WEP */
    {
      guint idx = nm_setting_wireless_security_get_wep_tx_keyidx (s);
      g_autofree char *key = g_strdup_printf ("wep-key%u", idx);
      Secret *secret;

      add_secret (secrets, _("Key"), key, nm_setting_wireless_security_get_wep_key (s, idx), TRUE);
      secret = g_ptr_array_index (secrets, secrets->len - 1);
      secret->validate = VALIDATE_STATIC_WEP;
      secret->wep_key_type = nm_setting_wireless_security_get_wep_key_type (s);
    }
  else if (g_strcmp0 (key_mgmt, "ieee8021x") == 0)
    {
      if (g_strcmp0 (nm_setting_wireless_security_get_auth_alg (s), "leap") == 0)   /* Cisco LEAP */
        add_secret (secrets, _("Password"), "leap-password", nm_setting_wireless_security_get_leap_password (s), TRUE);
      else   /* dynamic WEP */
        get_8021x_secrets (connection, setting_name, hints, secrets);
    }
  else if (g_strcmp0 (key_mgmt, "wpa-eap") == 0)
    {
      get_8021x_secrets (connection, setting_name, hints, secrets);
    }
  else
    {
      g_message ("Network dialogs: invalid wireless key management: %s", key_mgmt ? key_mgmt : "(none)");
    }
}

static void
get_mobile_secrets (NMConnection *connection, const char *type, GPtrArray *secrets)
{
  NMSettingGsm *gsm = nm_connection_get_setting_gsm (connection);
  NMSettingCdma *cdma = nm_connection_get_setting_cdma (connection);
  const char *password = NULL;

  if (g_str_equal (type, "gsm") && gsm)
    password = nm_setting_gsm_get_password (gsm);
  else if (g_str_equal (type, "cdma") && cdma)
    password = nm_setting_cdma_get_password (cdma);
  else if (g_str_equal (type, "bluetooth"))
    password = cdma ? nm_setting_cdma_get_password (cdma) : gsm ? nm_setting_gsm_get_password (gsm) : NULL;

  add_secret (secrets, _("Password"), "password", password, TRUE);
}

static Content *
get_content (NMConnection *connection, const char *setting_name, const char * const *hints)
{
  NMSettingConnection *s_con = nm_connection_get_setting_connection (connection);
  const char *type = nm_setting_connection_get_connection_type (s_con);
  Content *content = content_new ();

  if (g_strcmp0 (type, NM_SETTING_WIRELESS_SETTING_NAME) == 0)
    {
      NMSettingWireless *s_wifi = nm_connection_get_setting_wireless (connection);
      GBytes *ssid_bytes = s_wifi ? nm_setting_wireless_get_ssid (s_wifi) : NULL;
      g_autofree char *ssid = NULL;

      if (ssid_bytes)
        ssid = nm_utils_ssid_to_utf8 (g_bytes_get_data (ssid_bytes, NULL), g_bytes_get_size (ssid_bytes));
      content->title = g_strdup (_("Authentication required"));
      content->message = g_strdup_printf (_("Passwords or encryption keys are required to access the wireless network “%s”"),
                                          ssid ? ssid : "");
      get_wireless_secrets (connection, setting_name, hints, content->secrets);
    }
  else if (g_strcmp0 (type, NM_SETTING_WIRED_SETTING_NAME) == 0)
    {
      content->title = g_strdup (_("Wired 802.1X authentication"));
      add_secret (content->secrets, _("Network name"), NULL, nm_setting_connection_get_id (s_con), FALSE);
      get_8021x_secrets (connection, setting_name, hints, content->secrets);
    }
  else if (g_strcmp0 (type, NM_SETTING_PPPOE_SETTING_NAME) == 0)
    {
      NMSettingPppoe *s = nm_connection_get_setting_pppoe (connection);

      content->title = g_strdup (_("DSL authentication"));
      add_secret (content->secrets, _("Username"), "username", s ? nm_setting_pppoe_get_username (s) : NULL, FALSE);
      add_secret (content->secrets, _("Service"), "service", s ? nm_setting_pppoe_get_service (s) : NULL, FALSE);
      add_secret (content->secrets, _("Password"), "password", s ? nm_setting_pppoe_get_password (s) : NULL, TRUE);
    }
  else if (g_strcmp0 (type, NM_SETTING_GSM_SETTING_NAME) == 0 && hints && g_strv_contains (hints, "pin"))
    {
      NMSettingGsm *s = nm_connection_get_setting_gsm (connection);

      content->title = g_strdup (_("PIN code required"));
      content->message = g_strdup (_("PIN code is needed for the mobile broadband device"));
      add_secret (content->secrets, _("PIN"), "pin", s ? nm_setting_gsm_get_pin (s) : NULL, TRUE);
    }
  else if (g_strcmp0 (type, NM_SETTING_GSM_SETTING_NAME) == 0 ||
           g_strcmp0 (type, NM_SETTING_CDMA_SETTING_NAME) == 0 ||
           g_strcmp0 (type, NM_SETTING_BLUETOOTH_SETTING_NAME) == 0)
    {
      content->title = g_strdup (_("Authentication required"));
      content->message = g_strdup_printf (_("A password is required to connect to “%s”"),
                                          nm_setting_connection_get_id (s_con));
      get_mobile_secrets (connection, type, content->secrets);
    }
  else
    {
      g_message ("Network dialogs: invalid connection type: %s", type ? type : "(none)");
    }

  return content;
}

/* The dialog */

struct _ShellNetworkSecretDialog
{
  ShellModalDialog parent_instance;

  ShellNetworkAgent *agent;
  char *request_id;
  char *setting_name;
  Content *content;
  StButton *ok_button;
};

G_DEFINE_FINAL_TYPE (ShellNetworkSecretDialog, shell_network_secret_dialog, SHELL_TYPE_MODAL_DIALOG)

static void
update_ok_button (ShellNetworkSecretDialog *self)
{
  gboolean valid = TRUE;

  for (guint i = 0; i < self->content->secrets->len; i++)
    valid = valid && ((Secret *) g_ptr_array_index (self->content->secrets, i))->valid;

  clutter_actor_set_reactive (CLUTTER_ACTOR (self->ok_button), valid);
  st_widget_set_can_focus (ST_WIDGET (self->ok_button), valid);
}

static void
on_ok (gpointer data)
{
  ShellNetworkSecretDialog *self = data;
  gboolean valid = TRUE;

  for (guint i = 0; i < self->content->secrets->len; i++)
    {
      Secret *secret = g_ptr_array_index (self->content->secrets, i);

      valid = valid && secret->valid;
      if (!secret->key)
        continue;
      if (g_strcmp0 (self->setting_name, "vpn") == 0)
        shell_network_agent_add_vpn_secret (self->agent, self->request_id, secret->key, secret->value);
      else
        shell_network_agent_set_password (self->agent, self->request_id, secret->key, secret->value);
    }

  if (!valid)
    return;

  shell_network_agent_respond (self->agent, self->request_id, SHELL_NETWORK_AGENT_CONFIRMED);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

/**
 * shell_network_secret_dialog_cancel:
 *
 * Tells NetworkManager the user cancelled, and closes.
 */
void
shell_network_secret_dialog_cancel (ShellNetworkSecretDialog *self)
{
  shell_network_agent_respond (self->agent, self->request_id, SHELL_NETWORK_AGENT_USER_CANCELED);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static void
on_cancel (gpointer data)
{
  shell_network_secret_dialog_cancel (data);
}

static void
on_entry_activate (ClutterText *text, ShellNetworkSecretDialog *self)
{
  on_ok (self);
}

static void
on_text_changed (ClutterText *text, ShellNetworkSecretDialog *self)
{
  for (guint i = 0; i < self->content->secrets->len; i++)
    {
      Secret *secret = g_ptr_array_index (self->content->secrets, i);

      if ((gpointer) st_entry_get_clutter_text (secret->entry) != (gpointer) text)
        continue;
      g_free (secret->value);
      secret->value = g_strdup (st_entry_get_text (secret->entry));
      secret->valid = validate (secret);
    }
  update_ok_button (self);
}

static void
shell_network_secret_dialog_finalize (GObject *object)
{
  ShellNetworkSecretDialog *self = SHELL_NETWORK_SECRET_DIALOG (object);

  g_clear_object (&self->agent);
  g_free (self->request_id);
  g_free (self->setting_name);
  g_clear_pointer (&self->content, content_free);

  G_OBJECT_CLASS (shell_network_secret_dialog_parent_class)->finalize (object);
}

static void
shell_network_secret_dialog_class_init (ShellNetworkSecretDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_network_secret_dialog_finalize;
}

static void
shell_network_secret_dialog_init (ShellNetworkSecretDialog *self)
{
}

/* Builds the dialog for content (taking it) */
static ShellNetworkSecretDialog *
dialog_new_for_content (ShellNetworkAgent *agent, const char *request_id, const char *setting_name,
                        int flags, Content *content)
{
  ShellNetworkSecretDialog *self = g_object_new (SHELL_TYPE_NETWORK_SECRET_DIALOG,
                                                 "dialog-style-class", "prompt-dialog", NULL);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  ShellMessageDialogContent *box;
  gboolean focus_set = FALSE, any_password = FALSE;

  self->agent = g_object_ref (agent);
  self->request_id = g_strdup (request_id);
  self->setting_name = g_strdup (setting_name);
  self->content = content;

  box = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                      "title", content->title,
                      "description", content->message,
                      NULL);

  for (guint i = 0; i < content->secrets->len; i++)
    {
      Secret *secret = g_ptr_array_index (content->secrets, i);
      gboolean reactive = secret->key != NULL;

      secret->entry = g_object_new (secret->password ? ST_TYPE_PASSWORD_ENTRY : ST_TYPE_ENTRY,
                                    "style-class", "prompt-dialog-password-entry",
                                    "hint-text", secret->label,
                                    "text", secret->value,
                                    "can-focus", reactive,
                                    "reactive", reactive,
                                    "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                    NULL);
      shell_entry_add_context_menu (ST_ENTRY (secret->entry), SHELL_ACTION_MODE_POPUP);
      clutter_actor_add_child (CLUTTER_ACTOR (box), CLUTTER_ACTOR (secret->entry));
      any_password = any_password || secret->password;

      if (!reactive)
        {
          secret->valid = TRUE;
          continue;
        }

      secret->valid = validate (secret);
      if (!focus_set)
        {
          shell_modal_dialog_set_initial_key_focus (dialog, CLUTTER_ACTOR (secret->entry));
          focus_set = TRUE;
        }
      g_signal_connect (st_entry_get_clutter_text (secret->entry), "activate", G_CALLBACK (on_entry_activate), self);
      g_signal_connect (st_entry_get_clutter_text (secret->entry), "text-changed", G_CALLBACK (on_text_changed), self);
    }

  if (any_password)
    clutter_actor_add_child (CLUTTER_ACTOR (box), CLUTTER_ACTOR (shell_caps_lock_warning_new ()));

  if (flags & NM_SECRET_AGENT_GET_SECRETS_FLAG_WPS_PBC_ACTIVE)
    {
      StLabel *label = g_object_new (ST_TYPE_LABEL,
                                     "text", _("Alternatively you can connect by pushing the “WPS” button on your router"),
                                     "style-class", "message-dialog-description",
                                     NULL);
      ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (label));

      clutter_text_set_line_wrap (text, TRUE);
      clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
      clutter_actor_add_child (CLUTTER_ACTOR (box), CLUTTER_ACTOR (label));
    }

  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), CLUTTER_ACTOR (box));

  shell_modal_dialog_add_button (dialog, _("Cancel"), on_cancel, self, NULL, CLUTTER_KEY_Escape, FALSE);
  self->ok_button = shell_modal_dialog_add_button (dialog, _("Connect"), on_ok, self, NULL, 0, TRUE);
  update_ok_button (self);
  return self;
}

/**
 * shell_network_secret_dialog_new:
 * @agent: the agent the request came from
 * @request_id: the request
 * @connection: the connection that needs secrets
 * @setting_name: the setting the secrets are for
 * @hints: (array zero-terminated=1) (nullable): which secrets are wanted
 * @flags: #NMSecretAgentGetSecretsFlags
 *
 * Returns: (transfer none): the dialog, not yet open
 */
ShellNetworkSecretDialog *
shell_network_secret_dialog_new (ShellNetworkAgent  *agent,
                                 const char         *request_id,
                                 NMConnection       *connection,
                                 const char         *setting_name,
                                 const char * const *hints,
                                 int                 flags)
{
  return dialog_new_for_content (agent, request_id, setting_name, flags,
                                 get_content (connection, setting_name, hints));
}

/* VPN */

struct _ShellVpnRequest
{
  GObject parent_instance;

  ShellNetworkAgent *agent;
  char *request_id;
  NMConnection *connection;
  GStrv hints;
  int flags;

  GCancellable *cancellable;
  GSubprocess *helper;
  GOutputStream *stdin_pipe;
  GDataInputStream *stdout_data;
  gboolean external_ui;
  GByteArray *output;          /* external UI mode: everything the helper printed */
  char *previous_line;         /* old style: the key waiting for its value */
  ShellNetworkSecretDialog *dialog;
  gboolean done;
};

G_DEFINE_FINAL_TYPE (ShellVpnRequest, shell_vpn_request, G_TYPE_OBJECT)

enum { VPN_DONE, N_VPN_SIGNALS };
static guint vpn_signals[N_VPN_SIGNALS];

static void
vpn_respond (ShellVpnRequest *self, ShellNetworkAgentResponse response)
{
  shell_network_agent_respond (self->agent, self->request_id, response);
}

/* The request is over: emits done once */
static void
vpn_finish (ShellVpnRequest *self)
{
  if (self->done)
    return;
  self->done = TRUE;

  g_cancellable_cancel (self->cancellable);
  if (self->stdin_pipe)
    g_output_stream_close (self->stdin_pipe, NULL, NULL);

  g_signal_emit (self, vpn_signals[VPN_DONE], 0);
}

static void
write_to_helper (ShellVpnRequest *self, const char *text, GError **error)
{
  g_output_stream_write_all (self->stdin_pipe, text, strlen (text), NULL, NULL, error);
}

static void
quit_helper (ShellVpnRequest *self)
{
  /* broken pipe errors don't matter */
  write_to_helper (self, "QUIT\n\n", NULL);
}

/**
 * shell_vpn_request_cancel:
 * @respond: tell NetworkManager the user cancelled
 */
void
shell_vpn_request_cancel (ShellVpnRequest *self, gboolean respond)
{
  if (self->done)
    return;
  if (respond)
    vpn_respond (self, SHELL_NETWORK_AGENT_USER_CANCELED);

  if (self->external_ui && self->dialog)
    {
      g_signal_handlers_disconnect_by_data (self->dialog, self);
      shell_modal_dialog_close (SHELL_MODAL_DIALOG (self->dialog));
      self->dialog = NULL;
    }
  else if (self->stdin_pipe)
    {
      quit_helper (self);
    }

  vpn_finish (self);
}

static void
on_helper_exited (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (ShellVpnRequest) self = data;

  if (!g_subprocess_wait_finish (G_SUBPROCESS (source), result, NULL) || self->done)
    return;

  /* External UI mode: the reading does the work */
  if (self->external_ui)
    return;

  if (g_subprocess_get_if_exited (self->helper))
    vpn_respond (self, g_subprocess_get_exit_status (self->helper) == 0
                       ? SHELL_NETWORK_AGENT_CONFIRMED : SHELL_NETWORK_AGENT_USER_CANCELED);
  else
    vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
  vpn_finish (self);
}

/* Old style: key and value lines; two empty lines mean the helper is done */
static void
process_line (ShellVpnRequest *self, const char *line)
{
  if (!self->previous_line)
    {
      self->previous_line = g_strdup (line);
      return;
    }

  if (*line == '\0' && *self->previous_line == '\0')
    quit_helper (self);
  else
    shell_network_agent_add_vpn_secret (self->agent, self->request_id, self->previous_line, (char *) line);
  g_clear_pointer (&self->previous_line, g_free);
}

static void read_lines (ShellVpnRequest *self);

static void
on_line_read (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (ShellVpnRequest) self = data;
  g_autofree char *line = g_data_input_stream_read_line_finish_utf8 (G_DATA_INPUT_STREAM (source), result, NULL, NULL);

  if (!line)   /* end of file, or cancelled */
    return;

  process_line (self, line);
  read_lines (self);
}

static void
read_lines (ShellVpnRequest *self)
{
  g_data_input_stream_read_line_async (self->stdout_data, G_PRIORITY_DEFAULT, self->cancellable,
                                       on_line_read, g_object_ref (self));
}

static void
on_dialog_destroy (ShellNetworkSecretDialog *dialog, ShellVpnRequest *self)
{
  self->dialog = NULL;
  vpn_finish (self);
}

/* External UI mode: the helper printed a keyfile of what to ask */
static void
show_external_ui (ShellVpnRequest *self)
{
  g_autoptr (GKeyFile) keyfile = g_key_file_new ();
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) groups = NULL;
  Content *content;

  if (self->output->len == 0)
    {
      /* No output: every secret is stored already */
      vpn_respond (self, SHELL_NETWORK_AGENT_CONFIRMED);
      vpn_finish (self);
      return;
    }

  if (!g_key_file_load_from_data (keyfile, (const char *) self->output->data, self->output->len,
                                  G_KEY_FILE_NONE, &error) ||
      g_key_file_get_integer (keyfile, VPN_UI_GROUP, "Version", NULL) != 2)
    {
      g_warning ("Network dialogs: error while reading VPN plugin output keyfile: %s",
                 error ? error->message : "invalid version");
      vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      vpn_finish (self);
      return;
    }

  content = content_new ();
  content->title = g_key_file_get_string (keyfile, VPN_UI_GROUP, "Title", NULL);
  content->message = g_key_file_get_string (keyfile, VPN_UI_GROUP, "Description", NULL);

  groups = g_key_file_get_groups (keyfile, NULL);
  for (int i = 0; groups[i]; i++)
    {
      g_autofree char *value = NULL;

      if (g_str_equal (groups[i], VPN_UI_GROUP))
        continue;

      value = g_key_file_get_string (keyfile, groups[i], "Value", NULL);
      if (g_key_file_get_boolean (keyfile, groups[i], "ShouldAsk", NULL))
        {
          g_autofree char *label = g_key_file_get_string (keyfile, groups[i], "Label", NULL);

          add_secret (content->secrets, label, groups[i], value,
                      g_key_file_get_boolean (keyfile, groups[i], "IsSecret", NULL));
        }
      else if (value && *value)
        {
          shell_network_agent_add_vpn_secret (self->agent, self->request_id, groups[i], value);
        }
    }

  if (content->secrets->len == 0)
    {
      content_free (content);
      vpn_respond (self, SHELL_NETWORK_AGENT_CONFIRMED);
      vpn_finish (self);
      return;
    }

  /* Only ask if there is something to ask */
  self->dialog = dialog_new_for_content (self->agent, self->request_id, "vpn", self->flags, content);
  g_signal_connect (self->dialog, "destroy", G_CALLBACK (on_dialog_destroy), self);
  shell_modal_dialog_open (SHELL_MODAL_DIALOG (self->dialog));
}

static void read_all (ShellVpnRequest *self);

static void
on_bytes_read (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (ShellVpnRequest) self = data;
  g_autoptr (GBytes) bytes = g_input_stream_read_bytes_finish (G_INPUT_STREAM (source), result, NULL);

  if (!bytes || self->done)
    return;

  if (g_bytes_get_size (bytes) == 0)
    {
      show_external_ui (self);
      return;
    }

  g_byte_array_append (self->output, g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes));
  read_all (self);
}

static void
read_all (ShellVpnRequest *self)
{
  g_input_stream_read_bytes_async (G_INPUT_STREAM (self->stdout_data), 4096, G_PRIORITY_DEFAULT,
                                   self->cancellable, on_bytes_read, g_object_ref (self));
}

typedef struct
{
  ShellVpnRequest *self;
  GError **error;
} WriteData;

static void
write_item (const char *key, const char *value, gpointer data, const char *key_prefix, const char *val_prefix)
{
  WriteData *w = data;
  g_autofree char *text = NULL;

  if (*w->error)
    return;
  text = g_strdup_printf ("%s=%s\n%s=%s\n\n", key_prefix, key, val_prefix, value ? value : "");
  write_to_helper (w->self, text, w->error);
}

static void
write_data_item (const char *key, const char *value, gpointer data)
{
  write_item (key, value, data, "DATA_KEY", "DATA_VAL");
}

static void
write_secret (const char *key, const char *value, gpointer data)
{
  write_item (key, value, data, "SECRET_KEY", "SECRET_VAL");
}

static void
start_helper (ShellVpnRequest *self, NMVpnPluginInfo *plugin)
{
  NMSettingConnection *s_con = nm_connection_get_setting_connection (self->connection);
  NMSettingVpn *s_vpn = nm_connection_get_setting_vpn (self->connection);
  const char *helper = nm_vpn_plugin_info_get_auth_dialog (plugin);
  const char *prop = nm_vpn_plugin_info_lookup_property (plugin, "GNOME", "supports-external-ui-mode");
  g_autoptr (GPtrArray) argv = g_ptr_array_new ();
  g_autoptr (GSubprocessLauncher) launcher = NULL;
  g_autoptr (GAppLaunchContext) context = NULL;
  g_auto (GStrv) env = NULL;
  g_autoptr (GError) error = NULL;
  g_autofree char *trimmed = g_strdup (prop ? prop : "");
  WriteData w = { self, &error };

  if (!helper || !g_file_test (helper, G_FILE_TEST_IS_EXECUTABLE))
    {
      g_message ("Network dialogs: VPN plugin at %s is not executable", helper ? helper : "(none)");
      vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      vpn_finish (self);
      return;
    }

  g_strstrip (trimmed);
  self->external_ui = g_ascii_strcasecmp (trimmed, "true") == 0 ||
                      g_ascii_strcasecmp (trimmed, "yes") == 0 ||
                      g_ascii_strcasecmp (trimmed, "on") == 0 || g_str_equal (trimmed, "1");

  g_ptr_array_add (argv, (char *) helper);
  g_ptr_array_add (argv, "-u");
  g_ptr_array_add (argv, (char *) nm_setting_connection_get_uuid (s_con));
  g_ptr_array_add (argv, "-n");
  g_ptr_array_add (argv, (char *) nm_setting_connection_get_id (s_con));
  g_ptr_array_add (argv, "-s");
  g_ptr_array_add (argv, (char *) nm_setting_vpn_get_service_type (s_vpn));
  if (self->external_ui)
    g_ptr_array_add (argv, "--external-ui-mode");
  if (self->flags & NM_SECRET_AGENT_GET_SECRETS_FLAG_ALLOW_INTERACTION)
    g_ptr_array_add (argv, "-i");
  if (self->flags & NM_SECRET_AGENT_GET_SECRETS_FLAG_REQUEST_NEW)
    g_ptr_array_add (argv, "-r");
  if (nm_vpn_plugin_info_supports_hints (plugin) && self->hints)
    for (int i = 0; self->hints[i]; i++)
      {
        g_ptr_array_add (argv, "-t");
        g_ptr_array_add (argv, self->hints[i]);
      }
  g_ptr_array_add (argv, NULL);

  launcher = g_subprocess_launcher_new (G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                        G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  context = G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));
  env = g_app_launch_context_get_environment (context);
  g_subprocess_launcher_set_environ (launcher, env);

  self->helper = g_subprocess_launcher_spawnv (launcher, (const char * const *) argv->pdata, &error);
  if (!self->helper)
    {
      g_warning ("Network dialogs: error while spawning VPN auth helper: %s", error->message);
      vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      vpn_finish (self);
      return;
    }

  self->stdin_pipe = g_object_ref (g_subprocess_get_stdin_pipe (self->helper));
  self->stdout_data = g_data_input_stream_new (g_subprocess_get_stdout_pipe (self->helper));
  g_subprocess_wait_async (self->helper, NULL, on_helper_exited, g_object_ref (self));

  if (self->external_ui)
    read_all (self);
  else
    read_lines (self);

  /* The connection, then DONE */
  nm_setting_vpn_foreach_data_item (s_vpn, write_data_item, &w);
  nm_setting_vpn_foreach_secret (s_vpn, write_secret, &w);
  if (!error)
    write_to_helper (self, "DONE\n\n", &error);
  if (error)
    {
      g_warning ("Network dialogs: internal error while writing connection to helper: %s", error->message);
      vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      vpn_finish (self);
    }
}

static void
on_plugin_found (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (ShellVpnRequest) self = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (NMVpnPluginInfo) plugin =
    shell_network_agent_search_vpn_plugin_finish (SHELL_NETWORK_AGENT (source), result, &error);

  if (self->done)
    return;

  if (!plugin)
    {
      g_message ("Network dialogs: invalid VPN service type (cannot find authentication binary): %s",
                 error ? error->message : "");
      vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      vpn_finish (self);
      return;
    }

  start_helper (self, plugin);
}

static void
shell_vpn_request_dispose (GObject *object)
{
  ShellVpnRequest *self = SHELL_VPN_REQUEST (object);

  if (self->dialog)
    g_signal_handlers_disconnect_by_data (self->dialog, self);
  self->dialog = NULL;
  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->stdin_pipe);
  g_clear_object (&self->stdout_data);
  g_clear_object (&self->helper);

  G_OBJECT_CLASS (shell_vpn_request_parent_class)->dispose (object);
}

static void
shell_vpn_request_finalize (GObject *object)
{
  ShellVpnRequest *self = SHELL_VPN_REQUEST (object);

  g_clear_object (&self->agent);
  g_clear_object (&self->connection);
  g_clear_object (&self->cancellable);
  g_free (self->request_id);
  g_strfreev (self->hints);
  g_free (self->previous_line);
  g_byte_array_unref (self->output);

  G_OBJECT_CLASS (shell_vpn_request_parent_class)->finalize (object);
}

static void
shell_vpn_request_class_init (ShellVpnRequestClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_vpn_request_dispose;
  object_class->finalize = shell_vpn_request_finalize;

  /**
   * ShellVpnRequest::done:
   *
   * The request is over (answered, cancelled or failed).
   */
  vpn_signals[VPN_DONE] = g_signal_new ("done", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                        0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_vpn_request_init (ShellVpnRequest *self)
{
  self->cancellable = g_cancellable_new ();
  self->output = g_byte_array_new ();
}

/**
 * shell_vpn_request_new:
 * @agent: the agent the request came from
 * @request_id: the request
 * @connection: the VPN connection
 * @hints: (array zero-terminated=1) (nullable): which secrets are wanted
 * @flags: #NMSecretAgentGetSecretsFlags
 *
 * Finds the VPN plugin's auth helper and runs it.
 *
 * Returns: (transfer full): the request; #ShellVpnRequest::done tells when it is over
 */
ShellVpnRequest *
shell_vpn_request_new (ShellNetworkAgent  *agent,
                       const char         *request_id,
                       NMConnection       *connection,
                       const char * const *hints,
                       int                 flags)
{
  ShellVpnRequest *self = g_object_new (SHELL_TYPE_VPN_REQUEST, NULL);
  NMSettingVpn *s_vpn = nm_connection_get_setting_vpn (connection);

  self->agent = g_object_ref (agent);
  self->request_id = g_strdup (request_id);
  self->connection = g_object_ref (connection);
  self->hints = g_strdupv ((GStrv) hints);
  self->flags = flags;

  if (!s_vpn)
    {
      vpn_respond (self, SHELL_NETWORK_AGENT_INTERNAL_ERROR);
      self->done = TRUE;
      return self;
    }

  shell_network_agent_search_vpn_plugin (agent, nm_setting_vpn_get_service_type (s_vpn),
                                         on_plugin_found, g_object_ref (self));
  return self;
}
