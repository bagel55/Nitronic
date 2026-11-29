/*
 * ShellPolkitDialog: "Authentication Required" for polkit (pkexec, admin
 * actions). Runs a PolkitAgentSession for the chosen identity, shows PAM
 * prompts, errors and info, retries on failure with a wiggle, and asks
 * for confirmation only when the user has no password. Emits "done"
 * (dismissed?) once. Replaces AuthenticationDialog in
 * js/ui/components/polkitAgent.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#define POLKIT_AGENT_I_KNOW_API_IS_SUBJECT_TO_CHANGE
#include <polkitagent/polkitagent.h>
#include <act/act.h>
#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>

#include "shell-entry-menu.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-polkit-dialog.h"
#include "shell-user-widgets.h"

#define DIALOG_ICON_SIZE 96
#define DELAYED_RESET_TIMEOUT 200

typedef enum { MODE_NONE = -1, MODE_AUTH, MODE_CONFIRM } DialogMode;

struct _ShellPolkitDialog
{
  ShellModalDialog parent_instance;

  char *action_id;
  char *cookie;
  char *user_name;
  ActUser *user;
  gulong user_loaded_id, user_changed_id;
  PolkitIdentity *identity;
  PolkitAgentSession *session;
  gboolean completed;
  gboolean responded;   /* the user answered this session */
  guint retry_id;
  gboolean done_emitted;
  DialogMode mode;
  guint reset_id;

  ShellAvatar *avatar;
  StLabel *user_label;
  StEntry *password_entry;
  StLabel *error_label, *info_label, *null_label;
  StButton *cancel_button, *ok_button;
};

G_DEFINE_FINAL_TYPE (ShellPolkitDialog, shell_polkit_dialog, SHELL_TYPE_MODAL_DIALOG)

enum { DONE, N_SIGNALS };
static guint signals[N_SIGNALS];

static void initiate_session (ShellPolkitDialog *self);

static StLabel *
wrapping_label (const char *style_class)
{
  StLabel *label = g_object_new (ST_TYPE_LABEL, "style-class", style_class, NULL);
  ClutterText *t = CLUTTER_TEXT (st_label_get_clutter_text (label));
  clutter_text_set_ellipsize (t, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (t, TRUE);
  return label;
}

static void
show_only (ShellPolkitDialog *self, StLabel *visible)
{
  StLabel *labels[] = { self->error_label, self->info_label, self->null_label };

  for (guint i = 0; i < G_N_ELEMENTS (labels); i++)
    shell_actor_set_visible (CLUTTER_ACTOR (labels[i]), labels[i] == visible);
}

static void
emit_done (ShellPolkitDialog *self, gboolean dismissed)
{
  if (self->done_emitted)
    return;
  self->done_emitted = TRUE;
  g_signal_emit (self, signals[DONE], 0, dismissed);
}

static void
ensure_open (ShellPolkitDialog *self)
{
  /* Fails e.g. without an input grab (a popup menu open) */
  if (!shell_modal_dialog_open (SHELL_MODAL_DIALOG (self)))
    {
      g_message ("polkitAuthenticationAgent: Failed to show modal dialog. Dismissing "
                 "authentication request for action-id %s cookie %s", self->action_id, self->cookie);
      emit_done (self, TRUE);
    }
}

static gboolean
reset_dialog (gpointer data)
{
  ShellPolkitDialog *self = data;

  self->reset_id = 0;
  if (shell_modal_dialog_get_state (SHELL_MODAL_DIALOG (self)) != SHELL_MODAL_DIALOG_STATE_OPENED)
    return G_SOURCE_REMOVE;
  clutter_actor_hide (CLUTTER_ACTOR (self->password_entry));
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->cancel_button));
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->ok_button), FALSE);
  return G_SOURCE_REMOVE;
}

static void
destroy_session (ShellPolkitDialog *self, guint delay)
{
  if (self->session)
    {
      g_signal_handlers_disconnect_by_data (self->session, self);
      if (!self->completed)
        polkit_agent_session_cancel (self->session);
      g_clear_object (&self->session);
    }
  self->completed = FALSE;
  g_clear_handle_id (&self->reset_id, g_source_remove);

  if (delay)
    self->reset_id = g_timeout_add (delay, reset_dialog, self);
  else
    reset_dialog (self);
}

static void
retry_session (gpointer data)
{
  ShellPolkitDialog *self = data;
  self->retry_id = 0;
  initiate_session (self);
}

static void
fail_session (gpointer data)
{
  ShellPolkitDialog *self = data;
  self->retry_id = 0;
  emit_done (self, TRUE);
}

static void
on_session_completed (PolkitAgentSession *session, gboolean gained, ShellPolkitDialog *self)
{
  if (self->completed || self->done_emitted)
    return;
  self->completed = TRUE;

  if (gained)
    {
      emit_done (self, FALSE);
      return;
    }

  /* Failing before any answer means the session itself failed (e.g. the
   * helper could not start): give up instead of retrying forever. */
  if (!self->responded && self->mode == MODE_AUTH)
    {
      g_warning ("polkitAuthenticationAgent: authentication session for %s failed", self->action_id);
      /* Possibly still inside the constructor: report from the main loop */
      if (!self->retry_id)
        self->retry_id = g_idle_add_once (fail_session, self);
      return;
    }

  /* Keep a PAM module's own error; otherwise say it didn't work */
  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self->error_label)))
    {
      /* Translators: "that didn't work" refers to the fact that the
       * requested authentication was not gained; this can happen
       * because of an authentication error (like invalid password),
       * for instance. */
      st_label_set_text (self->error_label, _("Sorry, that didn’t work. Please try again."));
      show_only (self, self->error_label);
      shell_ease_wiggle (CLUTTER_ACTOR (self->password_entry));
    }
  /* Retry from the main loop, not inside the session's own signal */
  if (!self->retry_id)
    self->retry_id = g_idle_add_once (retry_session, self);
}

static void
on_session_request (PolkitAgentSession *session, const char *request, gboolean echo_on, ShellPolkitDialog *self)
{
  g_clear_handle_id (&self->reset_id, g_source_remove);

  /* The prompt comes straight from PAM: translate "Password:", tidy others */
  if (g_str_equal (request, "Password:") || g_str_equal (request, "Password: "))
    {
      st_entry_set_hint_text (self->password_entry, _("Password"));
    }
  else
    {
      g_autofree char *hint = g_strstrip (g_strdup (request));
      gsize len = strlen (hint);
      while (len > 0 && (hint[len - 1] == ':' || hint[len - 1] == ' '))
        hint[--len] = '\0';
      st_entry_set_hint_text (self->password_entry, g_strstrip (hint));
    }

  st_password_entry_set_password_visible (ST_PASSWORD_ENTRY (self->password_entry), echo_on);
  clutter_actor_show (CLUTTER_ACTOR (self->password_entry));
  st_entry_set_text (self->password_entry, "");
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->password_entry), TRUE);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->ok_button), FALSE);

  ensure_open (self);
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->password_entry));
}

static void
on_session_show_error (PolkitAgentSession *session, const char *text, ShellPolkitDialog *self)
{
  st_entry_set_text (self->password_entry, "");
  st_label_set_text (self->error_label, text);
  show_only (self, self->error_label);
  ensure_open (self);
}

static void
on_session_show_info (PolkitAgentSession *session, const char *text, ShellPolkitDialog *self)
{
  st_entry_set_text (self->password_entry, "");
  st_label_set_text (self->info_label, text);
  show_only (self, self->info_label);
  ensure_open (self);
}

static void
initiate_session (ShellPolkitDialog *self)
{
  destroy_session (self, DELAYED_RESET_TIMEOUT);

  self->responded = FALSE;
  self->session = polkit_agent_session_new (self->identity, self->cookie);
  g_signal_connect (self->session, "completed", G_CALLBACK (on_session_completed), self);
  g_signal_connect (self->session, "request", G_CALLBACK (on_session_request), self);
  g_signal_connect (self->session, "show-error", G_CALLBACK (on_session_show_error), self);
  g_signal_connect (self->session, "show-info", G_CALLBACK (on_session_show_info), self);
  polkit_agent_session_initiate (self->session);
}

static void
on_entry_activate (ClutterText *text, ShellPolkitDialog *self)
{
  const char *response = st_entry_get_text (self->password_entry);

  if (!response || !*response || !self->session)
    return;

  clutter_actor_set_reactive (CLUTTER_ACTOR (self->password_entry), FALSE);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->ok_button), FALSE);
  self->responded = TRUE;
  polkit_agent_session_response (self->session, response);
  /* Answered: drop old info and errors */
  show_only (self, self->null_label);
}

static void
on_ok (gpointer data)
{
  ShellPolkitDialog *self = data;

  if (self->mode == MODE_CONFIRM)
    initiate_session (self);
  else
    on_entry_activate (NULL, self);
}

static void
on_cancel (gpointer data)
{
  emit_done (SHELL_POLKIT_DIALOG (data), TRUE);
}

static void
on_text_changed (ClutterText *text, ShellPolkitDialog *self)
{
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->ok_button), *clutter_text_get_text (text) != '\0');
}

static void
on_user_changed (ShellPolkitDialog *self)
{
  if (!act_user_is_loaded (self->user))
    return;

  if (!g_str_equal (self->user_name, "root"))
    {
      const char *real_name = act_user_get_real_name (self->user);
      st_label_set_text (self->user_label, real_name ? real_name : self->user_name);
    }
  shell_avatar_update (self->avatar);

  if (act_user_get_password_mode (self->user) == ACT_USER_PASSWORD_MODE_NONE)
    {
      if (self->mode == MODE_CONFIRM)
        return;
      self->mode = MODE_CONFIRM;
      destroy_session (self, 0);
      clutter_actor_set_reactive (CLUTTER_ACTOR (self->ok_button), TRUE);
      /* Starting a session would authenticate right away: ask first */
      ensure_open (self);
    }
  else
    {
      if (self->mode == MODE_AUTH)
        return;
      self->mode = MODE_AUTH;
      initiate_session (self);
    }
}

static void
cleanup (ShellPolkitDialog *self)
{
  g_clear_handle_id (&self->reset_id, g_source_remove);
  g_clear_handle_id (&self->retry_id, g_source_remove);
  if (self->user)
    {
      g_clear_signal_handler (&self->user_loaded_id, self->user);
      g_clear_signal_handler (&self->user_changed_id, self->user);
      g_clear_object (&self->user);
    }
  if (self->session)
    {
      g_signal_handlers_disconnect_by_data (self->session, self);
      if (!self->completed)
        polkit_agent_session_cancel (self->session);
      g_clear_object (&self->session);
    }
}

static void
on_closed (ShellPolkitDialog *self)
{
  cleanup (self);
}

/**
 * shell_polkit_dialog_dismiss:
 * @self: a #ShellPolkitDialog
 *
 * Ends the request: cancels the session and closes the dialog, also when
 * it was never shown.
 */
void
shell_polkit_dialog_dismiss (ShellPolkitDialog *self)
{
  if (shell_modal_dialog_get_state (SHELL_MODAL_DIALOG (self)) == SHELL_MODAL_DIALOG_STATE_CLOSED)
    {
      cleanup (self);
      clutter_actor_destroy (CLUTTER_ACTOR (self));
      return;
    }
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

/**
 * shell_polkit_dialog_get_password_entry:
 * @self: a #ShellPolkitDialog
 *
 * Returns: (transfer none): the password entry
 */
StEntry *
shell_polkit_dialog_get_password_entry (ShellPolkitDialog *self)
{
  return self->password_entry;
}

static void
shell_polkit_dialog_dispose (GObject *object)
{
  cleanup (SHELL_POLKIT_DIALOG (object));
  G_OBJECT_CLASS (shell_polkit_dialog_parent_class)->dispose (object);
}

static void
shell_polkit_dialog_finalize (GObject *object)
{
  ShellPolkitDialog *self = SHELL_POLKIT_DIALOG (object);

  g_free (self->action_id);
  g_free (self->cookie);
  g_free (self->user_name);
  g_clear_object (&self->identity);
  G_OBJECT_CLASS (shell_polkit_dialog_parent_class)->finalize (object);
}

static void
shell_polkit_dialog_class_init (ShellPolkitDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_polkit_dialog_dispose;
  object_class->finalize = shell_polkit_dialog_finalize;

  /**
   * ShellPolkitDialog::done:
   * @dismissed: %TRUE if cancelled or failed to show, %FALSE if authorized
   */
  signals[DONE] = g_signal_new ("done", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_polkit_dialog_init (ShellPolkitDialog *self)
{
  self->mode = MODE_NONE;
}

/**
 * shell_polkit_dialog_new:
 * @action_id: the polkit action
 * @message: why authentication is needed
 * @cookie: the polkit cookie
 * @user_names: (array zero-terminated=1): identities allowed to authenticate
 *
 * Returns: (transfer none): a new dialog; it opens itself when a prompt
 *   arrives (or to confirm, for users without a password)
 */
ShellPolkitDialog *
shell_polkit_dialog_new (const char         *action_id,
                         const char         *message,
                         const char         *cookie,
                         const char * const *user_names)
{
  ShellPolkitDialog *self = g_object_new (SHELL_TYPE_POLKIT_DIALOG, "dialog-style-class", "prompt-dialog", NULL);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  ClutterActor *header, *body, *user_box, *password_box, *warning_box;
  const char *user_name;
  gboolean is_root;

  self->action_id = g_strdup (action_id);
  self->cookie = g_strdup (cookie);

  g_signal_connect (self, "closed", G_CALLBACK (on_closed), NULL);

  header = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                         "title", _("Authentication Required"), "description", message, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), header);

  body = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, NULL);

  if (user_names && g_strv_length ((char **) user_names) > 1)
    g_message ("polkitAuthenticationAgent: Received %u identities that can be used for "
               "authentication. Only considering one.", g_strv_length ((char **) user_names));

  /* Prefer ourselves, then root, then the first one offered */
  user_name = g_get_user_name ();
  if (!user_names || !g_strv_contains (user_names, user_name))
    user_name = "root";
  if (user_names && user_names[0] && !g_strv_contains (user_names, user_name))
    user_name = user_names[0];
  self->user_name = g_strdup (user_name);
  is_root = g_str_equal (user_name, "root");

  self->user = g_object_ref (act_user_manager_get_user (act_user_manager_get_default (), user_name));

  user_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "polkit-dialog-user-layout",
                           "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  clutter_actor_add_child (body, user_box);

  self->avatar = shell_avatar_new (G_OBJECT (self->user), DIALOG_ICON_SIZE);
  clutter_actor_set_x_align (CLUTTER_ACTOR (self->avatar), CLUTTER_ACTOR_ALIGN_CENTER);
  clutter_actor_add_child (user_box, CLUTTER_ACTOR (self->avatar));

  self->user_label = g_object_new (ST_TYPE_LABEL, "style-class",
                                   is_root ? "polkit-dialog-user-root-label" : "polkit-dialog-user-label", NULL);
  if (is_root)
    st_label_set_text (self->user_label, _("Administrator"));
  clutter_actor_add_child (user_box, CLUTTER_ACTOR (self->user_label));

  password_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "prompt-dialog-password-layout",
                               "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);

  self->password_entry = g_object_new (ST_TYPE_PASSWORD_ENTRY,
                                       "style-class", "prompt-dialog-password-entry",
                                       "text", "",
                                       "can-focus", TRUE,
                                       "visible", FALSE,
                                       "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                       NULL);
  g_signal_connect (st_entry_get_clutter_text (self->password_entry), "activate",
                    G_CALLBACK (on_entry_activate), self);
  g_object_bind_property (self->password_entry, "reactive",
                          st_entry_get_clutter_text (self->password_entry), "editable",
                          G_BINDING_SYNC_CREATE);
  clutter_actor_add_child (password_box, CLUTTER_ACTOR (self->password_entry));
  shell_entry_add_context_menu (ST_ENTRY (self->password_entry), SHELL_ACTION_MODE_POPUP);

  warning_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  {
    ShellCapsLockWarning *caps = shell_caps_lock_warning_new ();
    g_object_bind_property (self->password_entry, "visible", caps, "visible", G_BINDING_SYNC_CREATE);
    clutter_actor_add_child (warning_box, CLUTTER_ACTOR (caps));
  }
  self->error_label = wrapping_label ("prompt-dialog-error-label");
  self->info_label = wrapping_label ("prompt-dialog-info-label");
  /* Non-blank so it keeps the same height; the theme makes it transparent */
  self->null_label = wrapping_label ("prompt-dialog-null-label");
  clutter_actor_hide (CLUTTER_ACTOR (self->error_label));
  clutter_actor_hide (CLUTTER_ACTOR (self->info_label));
  clutter_actor_add_child (warning_box, CLUTTER_ACTOR (self->error_label));
  clutter_actor_add_child (warning_box, CLUTTER_ACTOR (self->info_label));
  clutter_actor_add_child (warning_box, CLUTTER_ACTOR (self->null_label));
  clutter_actor_add_child (password_box, warning_box);
  clutter_actor_add_child (body, password_box);

  self->cancel_button = shell_modal_dialog_add_button (dialog, _("Cancel"), on_cancel, self, NULL,
                                                       CLUTTER_KEY_Escape, FALSE);
  self->ok_button = shell_modal_dialog_add_button (dialog, _("Authenticate"), on_ok, self, NULL, 0, FALSE);
  g_object_bind_property (self->ok_button, "reactive", self->ok_button, "can-focus", G_BINDING_SYNC_CREATE);
  g_signal_connect (st_entry_get_clutter_text (self->password_entry), "text-changed",
                    G_CALLBACK (on_text_changed), self);

  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), body);

  self->identity = polkit_unix_user_new_for_name (user_name, NULL);

  self->user_loaded_id = g_signal_connect_swapped (self->user, "notify::is-loaded",
                                                   G_CALLBACK (on_user_changed), self);
  self->user_changed_id = g_signal_connect_swapped (self->user, "changed",
                                                    G_CALLBACK (on_user_changed), self);
  on_user_changed (self);
  return self;
}
