/*
 * Keyring unlock and password prompts (gcr system prompter): password and
 * confirmation entries, warnings with a wiggle, the "remember" choice and
 * the prompt's own button labels. While disabled (lock screen) prompts are
 * cancelled. Replaces js/ui/components/keyring.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <clutter/clutter-pango.h>

#include "shell-entry-menu.h"
#include "shell-check-box.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-keyring-dialog.h"
#include "shell-user-widgets.h"

struct _ShellKeyringDialog
{
  ShellModalDialog parent_instance;

  ShellKeyringPrompt *prompt;
  StEntry *password_entry, *confirm_entry;
  ShellCapsLockWarning *caps;
  StLabel *warning;
  StButton *cancel_button, *continue_button;
};

G_DEFINE_FINAL_TYPE (ShellKeyringDialog, shell_keyring_dialog, SHELL_TYPE_MODAL_DIALOG)

static void
update_sensitivity (ShellKeyringDialog *self, gboolean sensitive)
{
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->password_entry), sensitive);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->confirm_entry), sensitive);
  st_widget_set_can_focus (ST_WIDGET (self->continue_button), sensitive);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->continue_button), sensitive);
}

static gboolean
ensure_open (ShellKeyringDialog *self)
{
  if (shell_modal_dialog_open (SHELL_MODAL_DIALOG (self)))
    return TRUE;
  /* e.g. no input grab */
  g_message ("keyringPrompt: Failed to show modal dialog. Dismissing prompt request");
  shell_keyring_prompt_cancel (self->prompt);
  return FALSE;
}

static void
on_continue (gpointer data)
{
  ShellKeyringDialog *self = data;

  update_sensitivity (self, FALSE);
  if (shell_keyring_prompt_complete (self->prompt))
    return;
  /* Passwords don't match: let the user fix it */
  update_sensitivity (self, TRUE);
  if (shell_keyring_prompt_get_password_visible (self->prompt))
    clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->password_entry));
}

static void
on_cancel (gpointer data)
{
  shell_keyring_prompt_cancel (SHELL_KEYRING_DIALOG (data)->prompt);
}

static void
on_show_password (ShellKeyringPrompt *prompt, ShellKeyringDialog *self)
{
  ensure_open (self);
  update_sensitivity (self, TRUE);
  st_entry_set_text (self->password_entry, "");
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->password_entry));
}

static void
on_show_confirm (ShellKeyringPrompt *prompt, ShellKeyringDialog *self)
{
  ensure_open (self);
  update_sensitivity (self, TRUE);
  st_entry_set_text (self->confirm_entry, "");
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->continue_button));
}

static void
on_prompt_close (ShellKeyringPrompt *prompt, ShellKeyringDialog *self)
{
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static void
on_password_activate (ClutterText *text, ShellKeyringDialog *self)
{
  if (shell_keyring_prompt_get_confirm_visible (self->prompt))
    clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->confirm_entry));
  else
    on_continue (self);
}

static void
on_confirm_activate (ClutterText *text, ShellKeyringDialog *self)
{
  on_continue (self);
}

static void
sync_caps (ShellKeyringDialog *self)
{
  shell_actor_set_visible (CLUTTER_ACTOR (self->caps),
                             shell_keyring_prompt_get_password_visible (self->prompt) ||
                             shell_keyring_prompt_get_confirm_visible (self->prompt));
}

static void
on_warning_visible (ShellKeyringDialog *self)
{
  clutter_actor_set_opacity (CLUTTER_ACTOR (self->warning),
                             shell_keyring_prompt_get_warning_visible (self->prompt) ? 255 : 0);
}

static void
on_warning (ShellKeyringDialog *self)
{
  g_autofree char *warning = NULL;

  g_object_get (self->prompt, "warning", &warning, NULL);
  if (warning && *warning)
    shell_ease_wiggle (CLUTTER_ACTOR (self->password_entry));
}

static StEntry *
password_entry (void)
{
  return g_object_new (ST_TYPE_PASSWORD_ENTRY, "style-class", "prompt-dialog-password-entry",
                       "can-focus", TRUE, "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
}

static void
shell_keyring_dialog_constructed (GObject *object)
{
  ShellKeyringDialog *self = SHELL_KEYRING_DIALOG (object);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (object);
  ClutterActor *content, *password_box, *warning_box;
  ShellCheckBox *choice;
  ClutterText *wt;

  G_OBJECT_CLASS (shell_keyring_dialog_parent_class)->constructed (object);

  self->prompt = shell_keyring_prompt_new ();
  g_signal_connect (self->prompt, "show-password", G_CALLBACK (on_show_password), self);
  g_signal_connect (self->prompt, "show-confirm", G_CALLBACK (on_show_confirm), self);
  g_signal_connect (self->prompt, "prompt-close", G_CALLBACK (on_prompt_close), self);

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, NULL);
  g_object_bind_property (self->prompt, "message", content, "title", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->prompt, "description", content, "description", G_BINDING_SYNC_CREATE);

  password_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "prompt-dialog-password-layout",
                               "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);

  self->password_entry = password_entry ();
  g_signal_connect (st_entry_get_clutter_text (self->password_entry), "activate",
                    G_CALLBACK (on_password_activate), self);
  g_object_bind_property (self->prompt, "password-visible", self->password_entry, "visible", G_BINDING_SYNC_CREATE);
  clutter_actor_add_child (password_box, CLUTTER_ACTOR (self->password_entry));
  shell_entry_add_context_menu (ST_ENTRY (self->password_entry), SHELL_ACTION_MODE_POPUP);

  self->confirm_entry = password_entry ();
  g_signal_connect (st_entry_get_clutter_text (self->confirm_entry), "activate",
                    G_CALLBACK (on_confirm_activate), self);
  g_object_bind_property (self->prompt, "confirm-visible", self->confirm_entry, "visible", G_BINDING_SYNC_CREATE);
  clutter_actor_add_child (password_box, CLUTTER_ACTOR (self->confirm_entry));
  shell_entry_add_context_menu (ST_ENTRY (self->confirm_entry), SHELL_ACTION_MODE_POPUP);

  shell_keyring_prompt_set_password_actor (self->prompt, CLUTTER_TEXT (st_entry_get_clutter_text (self->password_entry)));
  shell_keyring_prompt_set_confirm_actor (self->prompt, CLUTTER_TEXT (st_entry_get_clutter_text (self->confirm_entry)));

  warning_box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  self->caps = shell_caps_lock_warning_new ();
  g_signal_connect_swapped (self->prompt, "notify::password-visible", G_CALLBACK (sync_caps), self);
  g_signal_connect_swapped (self->prompt, "notify::confirm-visible", G_CALLBACK (sync_caps), self);
  sync_caps (self);
  clutter_actor_add_child (warning_box, CLUTTER_ACTOR (self->caps));

  self->warning = g_object_new (ST_TYPE_LABEL, "style-class", "prompt-dialog-error-label", NULL);
  wt = CLUTTER_TEXT (st_label_get_clutter_text (self->warning));
  clutter_text_set_ellipsize (wt, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (wt, TRUE);
  g_object_bind_property (self->prompt, "warning", self->warning, "text", G_BINDING_SYNC_CREATE);
  g_signal_connect_swapped (self->prompt, "notify::warning-visible", G_CALLBACK (on_warning_visible), self);
  g_signal_connect_swapped (self->prompt, "notify::warning", G_CALLBACK (on_warning), self);
  clutter_actor_add_child (warning_box, CLUTTER_ACTOR (self->warning));

  clutter_actor_add_child (password_box, warning_box);
  clutter_actor_add_child (content, password_box);

  choice = shell_check_box_new (NULL);
  g_object_bind_property (self->prompt, "choice-label", st_widget_get_label_actor (ST_WIDGET (choice)), "text",
                          G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->prompt, "choice-chosen", choice, "checked",
                          G_BINDING_SYNC_CREATE | G_BINDING_BIDIRECTIONAL);
  g_object_bind_property (self->prompt, "choice-visible", choice, "visible", G_BINDING_SYNC_CREATE);
  clutter_actor_add_child (content, CLUTTER_ACTOR (choice));

  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), content);

  self->cancel_button = shell_modal_dialog_add_button (dialog, "", on_cancel, self, NULL, CLUTTER_KEY_Escape, FALSE);
  self->continue_button = shell_modal_dialog_add_button (dialog, "", on_continue, self, NULL, 0, TRUE);
  g_object_bind_property (self->prompt, "cancel-label", self->cancel_button, "label", G_BINDING_SYNC_CREATE);
  g_object_bind_property (self->prompt, "continue-label", self->continue_button, "label", G_BINDING_SYNC_CREATE);
}

static void
shell_keyring_dialog_dispose (GObject *object)
{
  ShellKeyringDialog *self = SHELL_KEYRING_DIALOG (object);

  if (self->prompt)
    {
      g_signal_handlers_disconnect_by_data (self->prompt, self);
      g_clear_object (&self->prompt);
    }
  G_OBJECT_CLASS (shell_keyring_dialog_parent_class)->dispose (object);
}

static void
shell_keyring_dialog_class_init (ShellKeyringDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_keyring_dialog_constructed;
  object_class->dispose = shell_keyring_dialog_dispose;
}

static void
shell_keyring_dialog_init (ShellKeyringDialog *self)
{
}

/**
 * shell_keyring_dialog_new:
 *
 * Returns: (transfer none): a new keyring dialog with its own prompt
 */
ShellKeyringDialog *
shell_keyring_dialog_new (void)
{
  return g_object_new (SHELL_TYPE_KEYRING_DIALOG, "dialog-style-class", "prompt-dialog", NULL);
}

/**
 * shell_keyring_dialog_get_prompt:
 * @self: a #ShellKeyringDialog
 *
 * Returns: (transfer none): the dialog's prompt
 */
ShellKeyringPrompt *
shell_keyring_dialog_get_prompt (ShellKeyringDialog *self)
{
  return self->prompt;
}

/* Prompter */

struct _ShellKeyringPrompter
{
  GcrSystemPrompter parent_instance;
  gboolean registered;
  gboolean enabled;
  guint owner_id;
  GcrPrompt *current;   /* weak */
};

G_DEFINE_FINAL_TYPE (ShellKeyringPrompter, shell_keyring_prompter, GCR_TYPE_SYSTEM_PROMPTER)

static void
cancel_prompt (ShellKeyringPrompt *prompt, gpointer data)
{
  shell_keyring_prompt_cancel (prompt);
}

static GcrPrompt *
shell_keyring_prompter_new_prompt (GcrSystemPrompter *prompter)
{
  ShellKeyringPrompter *self = SHELL_KEYRING_PROMPTER (prompter);
  GcrPrompt *prompt;

  if (self->enabled)
    {
      ShellKeyringDialog *dialog = shell_keyring_dialog_new ();
      prompt = g_object_ref (GCR_PROMPT (dialog->prompt));
    }
  else
    {
      /* Locked: refuse every prompt */
      prompt = GCR_PROMPT (shell_keyring_prompt_new ());
      g_signal_connect (prompt, "show-password", G_CALLBACK (cancel_prompt), NULL);
      g_signal_connect (prompt, "show-confirm", G_CALLBACK (cancel_prompt), NULL);
    }
  g_set_weak_pointer (&self->current, prompt);
  return prompt;
}

/**
 * shell_keyring_prompter_enable:
 * @self: a #ShellKeyringPrompter
 *
 * Registers as org.gnome.keyring.SystemPrompter (once) and shows prompts.
 */
void
shell_keyring_prompter_enable (ShellKeyringPrompter *self)
{
  if (!self->registered)
    {
      g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
      if (bus)
        {
          gcr_system_prompter_register (GCR_SYSTEM_PROMPTER (self), bus);
          self->owner_id = g_bus_own_name_on_connection (bus, "org.gnome.keyring.SystemPrompter",
                                                         G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT,
                                                         NULL, NULL, NULL, NULL);
          self->registered = TRUE;
        }
    }
  self->enabled = TRUE;
}

/**
 * shell_keyring_prompter_disable:
 * @self: a #ShellKeyringPrompter
 *
 * Cancels the current prompt and refuses new ones.
 */
void
shell_keyring_prompter_disable (ShellKeyringPrompter *self)
{
  self->enabled = FALSE;
  if (gcr_system_prompter_get_prompting (GCR_SYSTEM_PROMPTER (self)) && self->current)
    shell_keyring_prompt_cancel (SHELL_KEYRING_PROMPT (self->current));
  g_clear_weak_pointer (&self->current);
}

static void
shell_keyring_prompter_dispose (GObject *object)
{
  ShellKeyringPrompter *self = SHELL_KEYRING_PROMPTER (object);

  /* GcrSystemPrompter must be unregistered before it's finalized */
  if (self->registered)
    {
      gcr_system_prompter_unregister (GCR_SYSTEM_PROMPTER (self), FALSE);
      g_clear_handle_id (&self->owner_id, g_bus_unown_name);
      self->registered = FALSE;
    }
  g_clear_weak_pointer (&self->current);

  G_OBJECT_CLASS (shell_keyring_prompter_parent_class)->dispose (object);
}

static void
shell_keyring_prompter_class_init (ShellKeyringPrompterClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_keyring_prompter_dispose;
  GCR_SYSTEM_PROMPTER_CLASS (klass)->new_prompt = shell_keyring_prompter_new_prompt;
}

static void
shell_keyring_prompter_init (ShellKeyringPrompter *self)
{
}

/**
 * shell_keyring_prompter_new:
 *
 * Returns: (transfer full): the keyring prompter component
 */
ShellKeyringPrompter *
shell_keyring_prompter_new (void)
{
  return g_object_new (SHELL_TYPE_KEYRING_PROMPTER, NULL);
}
