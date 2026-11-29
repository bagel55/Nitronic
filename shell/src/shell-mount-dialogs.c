/*
 * Mount dialogs: a question with the operation's own choices, the password
 * prompt for encrypted volumes and network shares (with TrueCrypt/VeraCrypt
 * options), and the list of apps keeping a drive busy. Used by the shell's
 * own mounts (automount) and, through org.gtk.MountOperationHandler, by
 * GTK apps. Replaces the dialogs and D-Bus handler in
 * js/ui/shellMountOperation.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <glib/gi18n-lib.h>
#include <clutter/clutter-pango.h>

#include "shell-entry-menu.h"
#include "shell-app-system.h"
#include "shell-check-box.h"
#include "shell-dialog.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-mount-dialogs.h"
#include "shell-spinner.h"
#include "shell-user-widgets.h"
#include "shell-window-tracker.h"

#define LIST_ITEM_ICON_SIZE 48
#define WORK_SPINNER_ICON_SIZE 16
#define REMEMBER_MOUNT_PASSWORD_KEY "remember-mount-password"
#define DISKS_APP "org.gnome.DiskUtility.desktop"

/* Shared */

/* First line is the title, the rest the description */
static void
set_labels_for_message (ShellMessageDialogContent *content, const char *message)
{
  g_auto (GStrv) lines = g_strsplit (message ? message : "", "\n", 2);

  g_object_set (content,
                "title", lines[0],
                "description", lines[0] ? lines[1] : NULL,
                NULL);
}

typedef struct
{
  GObject *dialog;
  int choice;
} ChoiceButton;

static void
on_choice (gpointer data)
{
  ChoiceButton *b = data;

  g_signal_emit_by_name (b->dialog, "response", b->choice);
}

/* One button per choice, the first choice rightmost (the default end) */
static void
set_buttons_for_choices (ShellModalDialog *dialog, GStrv *old, const char * const *choices)
{
  guint n = choices ? g_strv_length ((GStrv) choices) : 0;

  if (*old && g_strv_equal ((const char * const *) *old, choices ? choices : (const char *[]) { NULL }))
    return;

  shell_modal_dialog_clear_buttons (dialog);
  for (int i = n - 1; i >= 0; i--)
    {
      ChoiceButton *b = g_new0 (ChoiceButton, 1);

      b->dialog = G_OBJECT (dialog);
      b->choice = i;
      shell_modal_dialog_add_button (dialog, choices[i], on_choice, b, g_free, 0, FALSE);
    }

  g_strfreev (*old);
  *old = g_strdupv ((GStrv) choices);
}

/* Escape answers -1 (cancel) */
static gboolean
escape_cancels (ClutterActor *actor, ClutterEvent *event)
{
  if (clutter_event_get_key_symbol (event) != CLUTTER_KEY_Escape)
    return CLUTTER_EVENT_PROPAGATE;

  g_signal_emit_by_name (actor, "response", -1);
  return CLUTTER_EVENT_STOP;
}

static guint
new_int_response_signal (GType type)
{
  return g_signal_new ("response", type, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                       G_TYPE_NONE, 1, G_TYPE_INT);
}

/* Question */

struct _ShellMountQuestionDialog
{
  ShellModalDialog parent_instance;

  ShellMessageDialogContent *content;
  GStrv choices;
};

G_DEFINE_FINAL_TYPE (ShellMountQuestionDialog, shell_mount_question_dialog, SHELL_TYPE_MODAL_DIALOG)

void
shell_mount_question_dialog_update (ShellMountQuestionDialog *self,
                                    const char               *message,
                                    const char * const       *choices)
{
  set_labels_for_message (self->content, message);
  set_buttons_for_choices (SHELL_MODAL_DIALOG (self), &self->choices, choices);
}

static void
shell_mount_question_dialog_finalize (GObject *object)
{
  g_strfreev (SHELL_MOUNT_QUESTION_DIALOG (object)->choices);

  G_OBJECT_CLASS (shell_mount_question_dialog_parent_class)->finalize (object);
}

static void
shell_mount_question_dialog_class_init (ShellMountQuestionDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_mount_question_dialog_finalize;
  CLUTTER_ACTOR_CLASS (klass)->key_release_event = escape_cancels;

  /**
   * ShellMountQuestionDialog::response:
   * @choice: the chosen index, or -1 if cancelled
   */
  new_int_response_signal (G_TYPE_FROM_CLASS (klass));
}

static void
shell_mount_question_dialog_init (ShellMountQuestionDialog *self)
{
}

/**
 * shell_mount_question_dialog_new:
 *
 * Returns: (transfer none): a new question dialog
 */
ShellMountQuestionDialog *
shell_mount_question_dialog_new (void)
{
  ShellMountQuestionDialog *self = g_object_new (SHELL_TYPE_MOUNT_QUESTION_DIALOG,
                                                 "dialog-style-class", "mount-question-dialog", NULL);

  self->content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (SHELL_MODAL_DIALOG (self))),
                           CLUTTER_ACTOR (self->content));
  return self;
}

/* Processes */

struct _ShellProcessesDialog
{
  ShellModalDialog parent_instance;

  ShellMessageDialogContent *content;
  ShellListSection *apps;
  GStrv choices;
};

G_DEFINE_FINAL_TYPE (ShellProcessesDialog, shell_processes_dialog, SHELL_TYPE_MODAL_DIALOG)

/**
 * shell_processes_dialog_update:
 * @message: title, a newline, then the description
 * @pids: (array length=n_pids): the processes keeping the drive busy
 * @n_pids: number of @pids
 * @choices: (array zero-terminated=1): the button labels
 */
void
shell_processes_dialog_update (ShellProcessesDialog *self,
                               const char           *message,
                               const int            *pids,
                               guint                 n_pids,
                               const char * const   *choices)
{
  ShellWindowTracker *tracker = shell_window_tracker_get_default ();
  ClutterActor *list = CLUTTER_ACTOR (shell_list_section_get_list (self->apps));

  clutter_actor_destroy_all_children (list);
  for (guint i = 0; i < n_pids; i++)
    {
      ShellApp *app = shell_window_tracker_get_app_from_pid (tracker, pids[i]);

      if (!app)
        continue;
      clutter_actor_add_child (list, g_object_new (SHELL_TYPE_LIST_SECTION_ITEM,
                                                   "icon-actor", shell_app_create_icon_texture (app, LIST_ITEM_ICON_SIZE),
                                                   "title", shell_app_get_name (app),
                                                   NULL));
    }
  shell_actor_set_visible (CLUTTER_ACTOR (self->apps), clutter_actor_get_n_children (list) > 0);

  set_labels_for_message (self->content, message);
  set_buttons_for_choices (SHELL_MODAL_DIALOG (self), &self->choices, choices);
}

static void
shell_processes_dialog_finalize (GObject *object)
{
  g_strfreev (SHELL_PROCESSES_DIALOG (object)->choices);

  G_OBJECT_CLASS (shell_processes_dialog_parent_class)->finalize (object);
}

static void
shell_processes_dialog_class_init (ShellProcessesDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_processes_dialog_finalize;
  CLUTTER_ACTOR_CLASS (klass)->key_release_event = escape_cancels;

  /**
   * ShellProcessesDialog::response:
   * @choice: the chosen index, or -1 if cancelled
   */
  new_int_response_signal (G_TYPE_FROM_CLASS (klass));
}

static void
shell_processes_dialog_init (ShellProcessesDialog *self)
{
}

/**
 * shell_processes_dialog_new:
 *
 * Returns: (transfer none): a new processes dialog
 */
ShellProcessesDialog *
shell_processes_dialog_new (void)
{
  ShellProcessesDialog *self = g_object_new (SHELL_TYPE_PROCESSES_DIALOG,
                                             "dialog-style-class", "processes-dialog", NULL);
  ClutterActor *layout = CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (SHELL_MODAL_DIALOG (self)));

  self->content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, NULL);
  clutter_actor_add_child (layout, CLUTTER_ACTOR (self->content));

  self->apps = g_object_new (SHELL_TYPE_LIST_SECTION, NULL);
  clutter_actor_hide (CLUTTER_ACTOR (self->apps));
  clutter_actor_add_child (layout, CLUTTER_ACTOR (self->apps));
  return self;
}

/* Password */

struct _ShellMountPasswordDialog
{
  ShellModalDialog parent_instance;

  StEntry *password_entry;
  StEntry *pim_entry;          /* TrueCrypt only */
  ShellCheckBox *hidden_volume, *system_volume, *keyfiles;
  StLabel *keyfiles_label;
  ShellCheckBox *remember;     /* when saving is supported */
  ShellSpinner *spinner;
  StLabel *error;
  ShellApp *disks;
};

G_DEFINE_FINAL_TYPE (ShellMountPasswordDialog, shell_mount_password_dialog, SHELL_TYPE_MODAL_DIALOG)

enum { PASSWORD_RESPONSE, N_PASSWORD_SIGNALS };
static guint password_signals[N_PASSWORD_SIGNALS];

static gboolean
checked (ShellCheckBox *box)
{
  return box && st_button_get_checked (ST_BUTTON (box));
}

static void
show_error (ShellMountPasswordDialog *self, const char *text)
{
  st_label_set_text (self->error, text);
  clutter_actor_set_opacity (CLUTTER_ACTOR (self->error), 255);
}

static void
on_cancel (gpointer data)
{
  g_signal_emit (data, password_signals[PASSWORD_RESPONSE], 0, -1, "", FALSE, FALSE, FALSE, 0u);
}

static void
on_unlock (gpointer data)
{
  ShellMountPasswordDialog *self = data;
  guint64 pim = 0;

  if (self->pim_entry)
    {
      const char *text = g_strstrip (g_strdup (st_entry_get_text (self->pim_entry)));
      gboolean ok = *text == '\0' ||
                    g_ascii_string_to_unsigned (text, 10, 0, G_MAXUINT, &pim, NULL);

      g_free ((char *) text);
      if (!ok)
        {
          st_entry_set_text (self->pim_entry, "");
          show_error (self, _("The PIM must be a number or empty"));
          return;
        }
      clutter_actor_set_opacity (CLUTTER_ACTOR (self->error), 0);
    }

  g_settings_set_boolean (shell_global_get_settings (shell_global_get ()),
                          REMEMBER_MOUNT_PASSWORD_KEY, checked (self->remember));

  shell_spinner_play (self->spinner);
  g_signal_emit (self, password_signals[PASSWORD_RESPONSE], 0, 1,
                 st_entry_get_text (self->password_entry),
                 checked (self->remember), checked (self->hidden_volume), checked (self->system_volume),
                 (guint) pim);
}

static void
on_entry_activate (ClutterText *text, ShellMountPasswordDialog *self)
{
  on_unlock (self);
}

static void
on_open_disks (gpointer data)
{
  ShellMountPasswordDialog *self = data;

  shell_app_activate (self->disks);
  on_cancel (self);
}

static void
set_default_buttons (ShellMountPasswordDialog *self, gboolean uses_keyfiles)
{
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);

  shell_modal_dialog_clear_buttons (dialog);
  shell_modal_dialog_add_button (dialog, _("Cancel"), on_cancel, self, NULL, CLUTTER_KEY_Escape, FALSE);

  if (!uses_keyfiles)
    {
      shell_modal_dialog_add_button (dialog, _("Unlock"), on_unlock, self, NULL, 0, TRUE);
    }
  else if (self->disks)
    {
      /* Translators: %s is the Disks application */
      g_autofree char *label = g_strdup_printf (_("Open %s"), shell_app_get_name (self->disks));
      shell_modal_dialog_add_button (dialog, label, on_open_disks, self, NULL, 0, TRUE);
    }
}

static void
set_usable (ClutterActor *actor, gboolean usable)
{
  if (!actor)
    return;
  clutter_actor_set_reactive (actor, usable);
  st_widget_set_can_focus (ST_WIDGET (actor), usable);
}

static void
on_keyfiles_clicked (ShellMountPasswordDialog *self)
{
  gboolean use = checked (self->keyfiles);

  set_usable (CLUTTER_ACTOR (self->password_entry), !use);
  set_usable (CLUTTER_ACTOR (self->pim_entry), !use);
  set_usable (self->remember ? CLUTTER_ACTOR (self->remember) : NULL, !use);
  shell_actor_set_visible (CLUTTER_ACTOR (self->keyfiles_label), use);
  set_default_buttons (self, use);
}

/**
 * shell_mount_password_dialog_reask_password:
 *
 * The password was wrong: clear it, say so and shake the entry.
 */
void
shell_mount_password_dialog_reask_password (ShellMountPasswordDialog *self)
{
  shell_spinner_stop (self->spinner);
  st_entry_set_text (self->password_entry, "");
  show_error (self, _("Sorry, that didn’t work. Please try again."));
  shell_ease_wiggle (CLUTTER_ACTOR (self->password_entry));
}

static StEntry *
new_password_entry (ShellMountPasswordDialog *self, const char *hint)
{
  StEntry *entry = g_object_new (ST_TYPE_PASSWORD_ENTRY,
                                 "style-class", "prompt-dialog-password-entry",
                                 "hint-text", hint,
                                 "can-focus", TRUE,
                                 "x-expand", TRUE,
                                 NULL);

  g_signal_connect (st_entry_get_clutter_text (entry), "activate", G_CALLBACK (on_entry_activate), self);
  shell_entry_add_context_menu (ST_ENTRY (entry), SHELL_ACTION_MODE_POPUP);
  return entry;
}

static ClutterActor *
wrapping_label (const char *style_class)
{
  StLabel *label = g_object_new (ST_TYPE_LABEL, "style-class", style_class, NULL);
  ClutterText *text = CLUTTER_TEXT (st_label_get_clutter_text (label));

  clutter_text_set_ellipsize (text, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (text, TRUE);
  return CLUTTER_ACTOR (label);
}

static void
shell_mount_password_dialog_dispose (GObject *object)
{
  g_clear_object (&SHELL_MOUNT_PASSWORD_DIALOG (object)->disks);

  G_OBJECT_CLASS (shell_mount_password_dialog_parent_class)->dispose (object);
}

static void
shell_mount_password_dialog_class_init (ShellMountPasswordDialogClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_mount_password_dialog_dispose;

  /**
   * ShellMountPasswordDialog::response:
   * @choice: 1 to unlock, -1 if cancelled
   * @password: the password
   * @remember: remember the password
   * @hidden_volume: TrueCrypt hidden volume
   * @system_volume: TrueCrypt Windows system volume
   * @pim: TrueCrypt PIM, 0 if none
   */
  password_signals[PASSWORD_RESPONSE] =
    g_signal_new ("response", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                  G_TYPE_NONE, 6, G_TYPE_INT, G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN,
                  G_TYPE_BOOLEAN, G_TYPE_UINT);
}

static void
shell_mount_password_dialog_init (ShellMountPasswordDialog *self)
{
}

/**
 * shell_mount_password_dialog_new:
 * @message: title, a newline, then the description
 * @flags: what the operation asks for
 *
 * Returns: (transfer none): a new password dialog
 */
ShellMountPasswordDialog *
shell_mount_password_dialog_new (const char *message, GAskPasswordFlags flags)
{
  ShellMountPasswordDialog *self = g_object_new (SHELL_TYPE_MOUNT_PASSWORD_DIALOG,
                                                 "dialog-style-class", "prompt-dialog", NULL);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  g_auto (GStrv) lines = g_strsplit (message ? message : "", "\n", 3);
  ShellMessageDialogContent *content;
  ClutterActor *grid, *row, *warnings;

  self->disks = shell_app_system_lookup_app (shell_app_system_get_default (), DISKS_APP);
  if (self->disks)
    g_object_ref (self->disks);

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT,
                          "title", lines[0] && *lines[0] ? lines[0] : NULL,
                          "description", lines[0] && lines[1] && *lines[1] ? lines[1] : NULL,
                          NULL);

  grid = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "prompt-dialog-password-grid",
                       "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);

  if (flags & G_ASK_PASSWORD_TCRYPT)
    {
      self->hidden_volume = shell_check_box_new (_("Hidden Volume"));
      clutter_actor_add_child (CLUTTER_ACTOR (content), CLUTTER_ACTOR (self->hidden_volume));
      self->system_volume = shell_check_box_new (_("Windows System Volume"));
      clutter_actor_add_child (CLUTTER_ACTOR (content), CLUTTER_ACTOR (self->system_volume));
      self->keyfiles = shell_check_box_new (_("Uses Keyfiles"));
      g_signal_connect_swapped (self->keyfiles, "clicked", G_CALLBACK (on_keyfiles_clicked), self);
      clutter_actor_add_child (CLUTTER_ACTOR (content), CLUTTER_ACTOR (self->keyfiles));

      self->keyfiles_label = ST_LABEL (wrapping_label (NULL));
      if (self->disks)
        {
          /* Translators: %s is the Disks application */
          g_autofree char *markup = g_markup_printf_escaped (_("To unlock a volume that uses keyfiles, use the <i>%s</i> utility instead"),
                                                             shell_app_get_name (self->disks));
          clutter_text_set_markup (CLUTTER_TEXT (st_label_get_clutter_text (self->keyfiles_label)), markup);
        }
      else
        {
          clutter_text_set_markup (CLUTTER_TEXT (st_label_get_clutter_text (self->keyfiles_label)),
                                   _("You need an external utility like <i>Disks</i> to unlock a volume that uses keyfiles"));
        }
      clutter_actor_hide (CLUTTER_ACTOR (self->keyfiles_label));
      clutter_actor_add_child (CLUTTER_ACTOR (content), CLUTTER_ACTOR (self->keyfiles_label));

      self->pim_entry = new_password_entry (self, _("PIM Number"));
      clutter_actor_add_child (grid, CLUTTER_ACTOR (self->pim_entry));
    }

  /* The password, with a spinner beside it while unlocking (mirrored in RTL by the box) */
  row = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "prompt-dialog-password-layout", NULL);
  self->password_entry = new_password_entry (self, _("Password"));
  clutter_actor_add_child (row, CLUTTER_ACTOR (self->password_entry));
  self->spinner = shell_spinner_new (WORK_SPINNER_ICON_SIZE, TRUE, FALSE);
  clutter_actor_set_y_align (CLUTTER_ACTOR (self->spinner), CLUTTER_ACTOR_ALIGN_CENTER);
  clutter_actor_add_child (row, CLUTTER_ACTOR (self->spinner));
  clutter_actor_add_child (grid, row);
  shell_modal_dialog_set_initial_key_focus (dialog, CLUTTER_ACTOR (self->password_entry));

  warnings = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  clutter_actor_add_child (warnings, CLUTTER_ACTOR (shell_caps_lock_warning_new ()));
  self->error = ST_LABEL (wrapping_label ("prompt-dialog-error-label"));
  clutter_actor_set_opacity (CLUTTER_ACTOR (self->error), 0);
  clutter_actor_add_child (warnings, CLUTTER_ACTOR (self->error));
  clutter_actor_add_child (grid, warnings);

  clutter_actor_add_child (CLUTTER_ACTOR (content), grid);

  if (flags & G_ASK_PASSWORD_SAVING_SUPPORTED)
    {
      self->remember = shell_check_box_new (_("Remember Password"));
      st_button_set_checked (ST_BUTTON (self->remember),
                             g_settings_get_boolean (shell_global_get_settings (shell_global_get ()),
                                                     REMEMBER_MOUNT_PASSWORD_KEY));
      clutter_actor_add_child (CLUTTER_ACTOR (content), CLUTTER_ACTOR (self->remember));
    }

  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), CLUTTER_ACTOR (content));
  set_default_buttons (self, FALSE);
  return self;
}

/* org.gtk.MountOperationHandler: mount dialogs for GTK apps */

static const char handler_xml[] =
  "<node>"
  "  <interface name='org.Gtk.MountOperationHandler'>"
  "    <method name='AskPassword'>"
  "      <arg type='s' direction='in' name='object_id'/>"
  "      <arg type='s' direction='in' name='message'/>"
  "      <arg type='s' direction='in' name='icon_name'/>"
  "      <arg type='s' direction='in' name='default_user'/>"
  "      <arg type='s' direction='in' name='default_domain'/>"
  "      <arg type='u' direction='in' name='flags'/>"
  "      <arg type='u' direction='out' name='response'/>"
  "      <arg type='a{sv}' direction='out' name='response_details'/>"
  "    </method>"
  "    <method name='AskQuestion'>"
  "      <arg type='s' direction='in' name='object_id'/>"
  "      <arg type='s' direction='in' name='message'/>"
  "      <arg type='s' direction='in' name='icon_name'/>"
  "      <arg type='as' direction='in' name='choices'/>"
  "      <arg type='u' direction='out' name='response'/>"
  "      <arg type='a{sv}' direction='out' name='response_details'/>"
  "    </method>"
  "    <method name='ShowProcesses'>"
  "      <arg type='s' direction='in' name='object_id'/>"
  "      <arg type='s' direction='in' name='message'/>"
  "      <arg type='s' direction='in' name='icon_name'/>"
  "      <arg type='ai' direction='in' name='application_pids'/>"
  "      <arg type='as' direction='in' name='choices'/>"
  "      <arg type='u' direction='out' name='response'/>"
  "      <arg type='a{sv}' direction='out' name='response_details'/>"
  "    </method>"
  "    <method name='Close'/>"
  "  </interface>"
  "</node>";

typedef enum
{
  REQUEST_NONE,
  REQUEST_ASK_PASSWORD,
  REQUEST_ASK_QUESTION,
  REQUEST_SHOW_PROCESSES,
} RequestType;

struct _ShellMountOperationHandler
{
  GObject parent_instance;

  GDBusNodeInfo *info;
  GDBusConnection *bus;
  guint object_id, owner_id;

  ShellModalDialog *dialog;   /* the dialog on screen, if any */
  char *dialog_id;            /* the request it was opened for: "object_id@sender" */
  RequestType dialog_type;
  GDBusMethodInvocation *invocation;   /* the call waiting for an answer */
};

G_DEFINE_FINAL_TYPE (ShellMountOperationHandler, shell_mount_operation_handler, G_TYPE_OBJECT)

/* Answers the pending call, if any, and forgets it */
static void
clear_request (ShellMountOperationHandler *self, GMountOperationResult response, GVariant *details)
{
  g_autoptr (GVariant) owned = details ? g_variant_ref_sink (details) : NULL;

  if (self->invocation)
    {
      if (!owned)
        owned = g_variant_ref_sink (g_variant_new ("a{sv}", NULL));
      g_dbus_method_invocation_return_value (self->invocation,
                                             g_variant_new ("(u@a{sv})", response, owned));
    }

  self->invocation = NULL;
}

/* Returns TRUE if the request is for the dialog on screen, also after it
 * was answered: asking again for the same password means it was wrong */
static gboolean
set_request (ShellMountOperationHandler *self, GDBusMethodInvocation *invocation,
             const char *id, RequestType type)
{
  g_autofree char *request_id = g_strdup_printf ("%s@%s", id, g_dbus_method_invocation_get_sender (invocation));
  gboolean same = self->dialog && g_strcmp0 (self->dialog_id, request_id) == 0 && self->dialog_type == type;

  clear_request (self, G_MOUNT_OPERATION_UNHANDLED, NULL);

  self->invocation = invocation;
  if (!same)
    {
      g_free (self->dialog_id);
      self->dialog_id = g_steal_pointer (&request_id);
      self->dialog_type = type;
    }
  return same;
}

static void
close_dialog (ShellMountOperationHandler *self)
{
  ShellModalDialog *dialog = g_steal_pointer (&self->dialog);

  if (!dialog)
    return;
  g_signal_handlers_disconnect_by_data (dialog, self);
  shell_modal_dialog_close (dialog);
}

static void
on_choice_response (ShellModalDialog *dialog, int choice, ShellMountOperationHandler *self)
{
  GVariantBuilder details;

  g_variant_builder_init (&details, G_VARIANT_TYPE ("a{sv}"));
  if (choice == -1)
    {
      clear_request (self, G_MOUNT_OPERATION_ABORTED, g_variant_builder_end (&details));
      return;
    }
  g_variant_builder_add (&details, "{sv}", "choice", g_variant_new_int32 (choice));
  clear_request (self, G_MOUNT_OPERATION_HANDLED, g_variant_builder_end (&details));
}

static void
on_password_response (ShellModalDialog *dialog, int choice, const char *password, gboolean remember,
                      gboolean hidden_volume, gboolean system_volume, guint pim,
                      ShellMountOperationHandler *self)
{
  GVariantBuilder details;

  g_variant_builder_init (&details, G_VARIANT_TYPE ("a{sv}"));
  if (choice == -1)
    {
      clear_request (self, G_MOUNT_OPERATION_ABORTED, g_variant_builder_end (&details));
      return;
    }
  g_variant_builder_add (&details, "{sv}", "password_save",
                         g_variant_new_uint32 (remember ? G_PASSWORD_SAVE_PERMANENTLY : G_PASSWORD_SAVE_NEVER));
  g_variant_builder_add (&details, "{sv}", "password", g_variant_new_string (password));
  g_variant_builder_add (&details, "{sv}", "hidden_volume", g_variant_new_boolean (hidden_volume));
  g_variant_builder_add (&details, "{sv}", "system_volume", g_variant_new_boolean (system_volume));
  g_variant_builder_add (&details, "{sv}", "pim", g_variant_new_uint32 (pim));
  clear_request (self, G_MOUNT_OPERATION_HANDLED, g_variant_builder_end (&details));
}

static void
show_dialog (ShellMountOperationHandler *self, ShellModalDialog *dialog, GCallback response)
{
  self->dialog = dialog;
  g_signal_connect (dialog, "response", response, self);
  shell_modal_dialog_open (dialog);
}

static void
handle_method (GDBusConnection       *connection,
               const char            *sender,
               const char            *path,
               const char            *interface,
               const char            *method,
               GVariant              *params,
               GDBusMethodInvocation *invocation,
               gpointer               data)
{
  ShellMountOperationHandler *self = data;

  if (g_str_equal (method, "AskPassword"))
    {
      const char *id, *message, *icon, *user, *domain;
      guint flags;

      g_variant_get (params, "(&s&s&s&s&su)", &id, &message, &icon, &user, &domain, &flags);
      if (set_request (self, invocation, id, REQUEST_ASK_PASSWORD))
        {
          shell_mount_password_dialog_reask_password (SHELL_MOUNT_PASSWORD_DIALOG (self->dialog));
          return;
        }
      close_dialog (self);
      show_dialog (self, SHELL_MODAL_DIALOG (shell_mount_password_dialog_new (message, flags)),
                   G_CALLBACK (on_password_response));
    }
  else if (g_str_equal (method, "AskQuestion"))
    {
      const char *id, *message, *icon;
      g_autofree const char **choices = NULL;

      g_variant_get (params, "(&s&s&s^a&s)", &id, &message, &icon, &choices);
      if (set_request (self, invocation, id, REQUEST_ASK_QUESTION))
        {
          shell_mount_question_dialog_update (SHELL_MOUNT_QUESTION_DIALOG (self->dialog), message, choices);
          return;
        }
      close_dialog (self);
      self->dialog = SHELL_MODAL_DIALOG (shell_mount_question_dialog_new ());
      shell_mount_question_dialog_update (SHELL_MOUNT_QUESTION_DIALOG (self->dialog), message, choices);
      show_dialog (self, self->dialog, G_CALLBACK (on_choice_response));
    }
  else if (g_str_equal (method, "ShowProcesses"))
    {
      const char *id, *message, *icon;
      g_autoptr (GVariant) pids = NULL;
      g_autofree const char **choices = NULL;
      const int *pid_data;
      gsize n_pids;

      g_variant_get (params, "(&s&s&s@ai^a&s)", &id, &message, &icon, &pids, &choices);
      pid_data = g_variant_get_fixed_array (pids, &n_pids, sizeof (gint32));

      if (set_request (self, invocation, id, REQUEST_SHOW_PROCESSES))
        {
          shell_processes_dialog_update (SHELL_PROCESSES_DIALOG (self->dialog), message,
                                         pid_data, n_pids, choices);
          return;
        }
      close_dialog (self);
      self->dialog = SHELL_MODAL_DIALOG (shell_processes_dialog_new ());
      shell_processes_dialog_update (SHELL_PROCESSES_DIALOG (self->dialog), message, pid_data, n_pids, choices);
      show_dialog (self, self->dialog, G_CALLBACK (on_choice_response));
    }
  else if (g_str_equal (method, "Close"))
    {
      clear_request (self, G_MOUNT_OPERATION_UNHANDLED, NULL);
      close_dialog (self);
      g_clear_pointer (&self->dialog_id, g_free);
      self->dialog_type = REQUEST_NONE;
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
}

static const GDBusInterfaceVTable handler_vtable = { handle_method, NULL, NULL };

static void
shell_mount_operation_handler_dispose (GObject *object)
{
  ShellMountOperationHandler *self = SHELL_MOUNT_OPERATION_HANDLER (object);

  clear_request (self, G_MOUNT_OPERATION_UNHANDLED, NULL);
  close_dialog (self);
  g_clear_pointer (&self->dialog_id, g_free);
  if (self->bus && self->object_id)
    g_dbus_connection_unregister_object (self->bus, self->object_id);
  self->object_id = 0;
  g_clear_handle_id (&self->owner_id, g_bus_unown_name);
  g_clear_object (&self->bus);
  g_clear_pointer (&self->info, g_dbus_node_info_unref);

  G_OBJECT_CLASS (shell_mount_operation_handler_parent_class)->dispose (object);
}

static void
shell_mount_operation_handler_class_init (ShellMountOperationHandlerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_mount_operation_handler_dispose;
}

static void
shell_mount_operation_handler_init (ShellMountOperationHandler *self)
{
}

/**
 * shell_mount_operation_handler_new:
 *
 * Exports /org/gtk/MountOperationHandler and owns org.gtk.MountOperationHandler
 * on the session bus. A dialog stays up until the caller calls Close() or
 * another request replaces it; asking again for the same object updates it.
 *
 * Returns: (transfer full): the handler
 */
ShellMountOperationHandler *
shell_mount_operation_handler_new (void)
{
  ShellMountOperationHandler *self = g_object_new (SHELL_TYPE_MOUNT_OPERATION_HANDLER, NULL);
  g_autoptr (GError) error = NULL;

  self->info = g_dbus_node_info_new_for_xml (handler_xml, NULL);
  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->bus)
    {
      g_warning ("Mount operation handler: no session bus: %s", error->message);
      return self;
    }

  self->object_id = g_dbus_connection_register_object (self->bus, "/org/gtk/MountOperationHandler",
                                                       self->info->interfaces[0], &handler_vtable,
                                                       self, NULL, &error);
  if (!self->object_id)
    {
      g_warning ("Mount operation handler: %s", error->message);
      return self;
    }
  self->owner_id = g_bus_own_name_on_connection (self->bus, "org.gtk.MountOperationHandler",
                                                 G_BUS_NAME_OWNER_FLAGS_REPLACE, NULL, NULL, NULL, NULL);
  return self;
}
