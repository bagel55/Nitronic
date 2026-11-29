/*
 * Run a Command (Alt+F2): command history (Up/Down, saved in settings),
 * Tab completion from PATH and home or file paths, Ctrl+Enter runs in the
 * terminal, unknown commands that name a file open it, errors stay in the
 * dialog. Internal commands (debug tools) need development-tools and no
 * parental controls. Replaces js/ui/runDialog.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <meta/meta-context.h>

#define GNOME_DESKTOP_USE_UNSTABLE_API
#include <libgnome-desktop/gnome-systemd.h>

#include "shell-entry-menu.h"
#include "shell-global.h"
#include "shell-run-dialog.h"
#include "shell-util.h"

#define HISTORY_KEY "command-history"
#define HISTORY_LIMIT 512

struct _ShellRunDialog
{
  ShellModalDialog parent_instance;

  StEntry *entry;
  ClutterText *text;
  StLabel *description;
  gboolean command_error;
  gboolean parental_controls;

  GSettings *lockdown;
  GSettings *terminal;
  GFilenameCompleter *completer;

  GPtrArray *history;   /* char*, oldest first */
  guint history_index;
};

G_DEFINE_FINAL_TYPE (ShellRunDialog, shell_run_dialog, SHELL_TYPE_MODAL_DIALOG)

enum { PROP_0, PROP_PARENTAL_CONTROLS_ENABLED, PROP_ENTRY, N_PROPS };
static GParamSpec *props[N_PROPS];

enum { INTERNAL_COMMAND, N_SIGNALS };
static guint signals[N_SIGNALS];

static GSettings *
shell_settings (void)
{
  return shell_global_get_settings (shell_global_get ());
}

/* History */

static void
load_history (ShellRunDialog *self)
{
  g_auto (GStrv) items = g_settings_get_strv (shell_settings (), HISTORY_KEY);

  g_ptr_array_set_size (self->history, 0);
  for (guint i = 0; items[i]; i++)
    g_ptr_array_add (self->history, g_strdup (items[i]));
  self->history_index = self->history->len;
}

static void
on_history_changed (GSettings *settings, const char *key, ShellRunDialog *self)
{
  load_history (self);
}

static void
history_index_changed (ShellRunDialog *self)
{
  const char *current = self->history_index < self->history->len
    ? g_ptr_array_index (self->history, self->history_index) : "";
  clutter_text_set_text (self->text, current);
}

static void
history_remember_current (ShellRunDialog *self)
{
  g_autofree char *text = g_strstrip (g_strdup (clutter_text_get_text (self->text)));

  if (!*text)
    return;
  if (self->history_index < self->history->len)
    {
      g_free (self->history->pdata[self->history_index]);
      self->history->pdata[self->history_index] = g_steal_pointer (&text);
    }
  else
    {
      g_ptr_array_add (self->history, g_steal_pointer (&text));
    }
}

static void
history_save (ShellRunDialog *self)
{
  g_autoptr (GPtrArray) strv = g_ptr_array_new ();

  if (self->history->len > HISTORY_LIMIT)
    g_ptr_array_remove_range (self->history, 0, self->history->len - HISTORY_LIMIT);
  for (guint i = 0; i < self->history->len; i++)
    g_ptr_array_add (strv, self->history->pdata[i]);
  g_ptr_array_add (strv, NULL);

  g_signal_handlers_block_by_func (shell_settings (), on_history_changed, self);
  g_settings_set_strv (shell_settings (), HISTORY_KEY, (const char * const *) strv->pdata);
  g_signal_handlers_unblock_by_func (shell_settings (), on_history_changed, self);
}

/* Returns the trimmed input */
static char *
history_add (ShellRunDialog *self, const char *input)
{
  char *trimmed = g_strstrip (g_strdup (input));

  /* Drop anything typed over while browsing that wasn't saved */
  load_history (self);
  if (*trimmed && (self->history->len == 0 ||
                   g_strcmp0 (g_ptr_array_index (self->history, self->history->len - 1), trimmed) != 0))
    {
      for (guint i = self->history->len; i > 0; i--)
        if (g_str_equal (g_ptr_array_index (self->history, i - 1), trimmed))
          g_ptr_array_remove_index (self->history, i - 1);
      g_ptr_array_add (self->history, g_strdup (trimmed));
      history_save (self);
    }
  self->history_index = self->history->len;
  return trimmed;
}

/* Completion */

static char *
command_completion (const char *text)
{
  g_auto (GStrv) paths = g_strsplit (g_getenv ("PATH") ? g_getenv ("PATH") : "", ":", -1);
  g_autofree char *common = NULL;
  gsize text_len = strlen (text);
  gboolean any = FALSE;
  guint n = g_strv_length (paths);

  for (guint i = 0; i <= n; i++)
    {
      const char *dir_path = i < n ? paths[i] : g_get_home_dir ();
      g_autoptr (GDir) dir = g_dir_open (dir_path, 0, NULL);
      const char *name;

      if (!dir)
        continue;
      while ((name = g_dir_read_name (dir)))
        {
          if (strncmp (name, text, text_len) != 0)
            continue;
          if (!any)
            {
              common = g_strdup (name);
              any = TRUE;
            }
          else
            {
              gsize k = 0;
              while (common[k] && name[k] && common[k] == name[k])
                k++;
              common[k] = '\0';
            }
        }
    }

  if (!any)
    return NULL;
  return g_strdup (common + MIN (text_len, strlen (common)));
}

static char *
get_completion (ShellRunDialog *self, const char *text)
{
  if (strchr (text, '/'))
    return g_filename_completer_get_completion_suffix (self->completer, text);
  return command_completion (text);
}

/* Running */

static void
show_error (ShellRunDialog *self, const char *message)
{
  self->command_error = TRUE;
  st_label_set_text (self->description, message);
}

static gboolean
internal_commands_enabled (ShellRunDialog *self)
{
  return !self->parental_controls && g_settings_get_boolean (shell_settings (), "development-tools");
}

static gboolean
run_internal (ShellRunDialog *self, const char *input)
{
  gboolean handled = FALSE;

  if (!internal_commands_enabled (self))
    return FALSE;

  if (g_str_equal (input, "debugexit"))
    {
      meta_context_terminate (shell_global_get_context (shell_global_get ()));
      return TRUE;
    }
  if (g_str_equal (input, "check_cloexec_fds"))
    {
      shell_util_check_cloexec_fds ();
      return TRUE;
    }
  g_signal_emit (self, signals[INTERNAL_COMMAND], 0, input, &handled);
  return handled;
}

static void
child_watch (GPid pid, int status, gpointer data)
{
  /* Not double-forking keeps the parent-child relation polkit relies on */
  g_spawn_close_pid (pid);
}

static gboolean
try_spawn (const char *command_line, GError **error)
{
  g_auto (GStrv) argv = NULL;
  g_autoptr (GAppLaunchContext) ctx = NULL;
  g_auto (GStrv) envp = NULL;
  g_autoptr (GError) local = NULL;
  GPid pid;

  if (!g_shell_parse_argv (command_line, NULL, &argv, error))
    return FALSE;

  ctx = G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));
  envp = g_app_launch_context_get_environment (ctx);
  pid = shell_util_spawn_async (NULL, (const char * const *) argv, (const char * const *) envp,
                                G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, &local);
  if (local)
    {
      if (g_error_matches (local, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT))
        g_set_error_literal (error, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT, _("Command not found"));
      else
        g_propagate_error (error, g_steal_pointer (&local));
      return FALSE;
    }

  gnome_start_systemd_scope (argv[0], pid, NULL, NULL, NULL, NULL, NULL);
  g_child_watch_add (pid, child_watch, NULL);
  return TRUE;
}

static void
run (ShellRunDialog *self, const char *raw_input, gboolean in_terminal)
{
  g_autofree char *input = history_add (self, raw_input);
  g_autofree char *command = NULL;
  g_autoptr (GError) error = NULL;

  self->command_error = FALSE;

  if (run_internal (self, input))
    return;

  if (in_terminal)
    {
      g_autofree char *exec = g_settings_get_string (self->terminal, "exec");
      g_autofree char *exec_arg = g_settings_get_string (self->terminal, "exec-arg");
      command = g_strdup_printf ("%s %s %s", exec, exec_arg, input);
    }
  else
    {
      command = g_strdup (input);
    }

  if (!try_spawn (command, &error))
    {
      /* Maybe the input names a file: open it */
      g_autofree char *path = NULL;

      if (input[0] == '/')
        path = g_strdup (input);
      else if (input[0])
        path = g_build_filename (g_get_home_dir (), input[0] == '~' ? input + 1 : input, NULL);

      if (path && g_file_test (path, G_FILE_TEST_EXISTS))
        {
          g_autoptr (GFile) file = g_file_new_for_path (path);
          g_autofree char *uri = g_file_get_uri (file);
          g_autoptr (GAppLaunchContext) ctx =
            G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));
          g_autoptr (GError) launch_error = NULL;

          if (!g_app_info_launch_default_for_uri (uri, ctx, &launch_error))
            show_error (self, launch_error->message);
        }
      else
        {
          show_error (self, error->message);
        }
    }
}

/* Keys */

static gboolean
on_entry_key_press (ClutterKeyController *controller, ShellRunDialog *self)
{
  uint32_t symbol = 0;
  ClutterModifierType pressed = 0, latched = 0, locked = 0;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  clutter_key_controller_get_state (controller, &pressed, &latched, &locked);

  if (symbol == CLUTTER_KEY_Tab)
    {
      const char *text = clutter_text_get_text (self->text);
      const char *space = strrchr (text, ' ');
      g_autofree char *postfix = get_completion (self, space ? space + 1 : text);

      if (postfix && *postfix)
        {
          int len = g_utf8_strlen (text, -1);
          clutter_text_insert_text (self->text, postfix, -1);
          clutter_text_set_cursor_position (self->text, len + g_utf8_strlen (postfix, -1));
        }
      return CLUTTER_EVENT_STOP;
    }

  if (symbol == CLUTTER_KEY_Return || symbol == CLUTTER_KEY_KP_Enter || symbol == CLUTTER_KEY_ISO_Enter)
    {
      g_autofree char *text = g_strdup (clutter_text_get_text (self->text));

      shell_modal_dialog_pop_modal (SHELL_MODAL_DIALOG (self));
      run (self, text, ((pressed | latched | locked) & CLUTTER_CONTROL_MASK) != 0);
      if (!self->command_error || !shell_modal_dialog_push_modal (SHELL_MODAL_DIALOG (self)))
        shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
      return CLUTTER_EVENT_STOP;
    }

  if (symbol == CLUTTER_KEY_Up)
    {
      if (self->history_index == 0)
        return CLUTTER_EVENT_PROPAGATE;
      history_remember_current (self);
      self->history_index--;
      history_index_changed (self);
      return CLUTTER_EVENT_STOP;
    }

  if (symbol == CLUTTER_KEY_Down)
    {
      if (self->history_index >= self->history->len)
        return CLUTTER_EVENT_PROPAGATE;
      history_remember_current (self);
      self->history_index++;
      history_index_changed (self);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static gboolean
on_dialog_key_release (ClutterKeyController *controller, ShellRunDialog *self)
{
  uint32_t symbol = 0;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  if (symbol != CLUTTER_KEY_Escape)
    return CLUTTER_EVENT_PROPAGATE;
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
  return CLUTTER_EVENT_STOP;
}

static void
on_text_changed (ClutterText *text, ShellRunDialog *self)
{
  st_label_set_text (self->description, _("Press ESC to close"));
}

/**
 * shell_run_dialog_present:
 * @self: a #ShellRunDialog
 *
 * Opens the dialog empty, unless the command line is locked down.
 *
 * Returns: whether it opened
 */
gboolean
shell_run_dialog_present (ShellRunDialog *self)
{
  self->history_index = self->history->len;
  clutter_text_set_text (self->text, "");
  self->command_error = FALSE;

  if (g_settings_get_boolean (self->lockdown, "disable-command-line"))
    return FALSE;
  return shell_modal_dialog_open (SHELL_MODAL_DIALOG (self));
}

/**
 * shell_run_dialog_get_entry:
 * @self: a #ShellRunDialog
 *
 * Returns: (transfer none): the command entry
 */
StEntry *
shell_run_dialog_get_entry (ShellRunDialog *self)
{
  return self->entry;
}

static void
shell_run_dialog_constructed (GObject *object)
{
  ShellRunDialog *self = SHELL_RUN_DIALOG (object);
  ClutterActor *content;
  ClutterAction *keys;

  G_OBJECT_CLASS (shell_run_dialog_parent_class)->constructed (object);

  self->history = g_ptr_array_new_with_free_func (g_free);
  load_history (self);
  g_signal_connect_object (shell_settings (), "changed::" HISTORY_KEY,
                           G_CALLBACK (on_history_changed), self, 0);

  self->lockdown = g_settings_new ("org.gnome.desktop.lockdown");
  self->terminal = g_settings_new ("org.gnome.desktop.default-applications.terminal");
  self->completer = g_filename_completer_new ();

  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, "title", _("Run a Command"), NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (SHELL_MODAL_DIALOG (self))),
                           content);

  self->entry = g_object_new (ST_TYPE_ENTRY,
                              "style-class", "run-dialog-entry",
                              "input-purpose", CLUTTER_INPUT_CONTENT_PURPOSE_TERMINAL,
                              "label-actor", clutter_actor_get_child_at_index (content, 0),
                              "can-focus", TRUE,
                              NULL);
  self->text = CLUTTER_TEXT (st_entry_get_clutter_text (self->entry));
  clutter_text_set_activatable (self->text, FALSE);
  clutter_actor_add_child (content, CLUTTER_ACTOR (self->entry));
  shell_entry_add_context_menu (ST_ENTRY (self->entry), SHELL_ACTION_MODE_POPUP);
  shell_modal_dialog_set_initial_key_focus (SHELL_MODAL_DIALOG (self), CLUTTER_ACTOR (self->text));

  self->description = g_object_new (ST_TYPE_LABEL, "style-class", "run-dialog-description",
                                    "text", _("Press ESC to close"), NULL);
  clutter_actor_add_child (content, CLUTTER_ACTOR (self->description));

  keys = clutter_key_controller_new (NULL);
  g_signal_connect (keys, "key-press", G_CALLBACK (on_entry_key_press), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self->text), keys);

  keys = clutter_key_controller_new (NULL);
  g_signal_connect (keys, "key-release", G_CALLBACK (on_dialog_key_release), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), keys);

  g_signal_connect (self->text, "text-changed", G_CALLBACK (on_text_changed), self);
}

static void
shell_run_dialog_dispose (GObject *object)
{
  ShellRunDialog *self = SHELL_RUN_DIALOG (object);

  g_clear_object (&self->lockdown);
  g_clear_object (&self->terminal);
  g_clear_object (&self->completer);
  g_clear_pointer (&self->history, g_ptr_array_unref);
  G_OBJECT_CLASS (shell_run_dialog_parent_class)->dispose (object);
}

static void
shell_run_dialog_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  if (prop_id == PROP_PARENTAL_CONTROLS_ENABLED)
    SHELL_RUN_DIALOG (object)->parental_controls = g_value_get_boolean (value);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_run_dialog_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellRunDialog *self = SHELL_RUN_DIALOG (object);

  if (prop_id == PROP_PARENTAL_CONTROLS_ENABLED)
    g_value_set_boolean (value, self->parental_controls);
  else if (prop_id == PROP_ENTRY)
    g_value_set_object (value, self->entry);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_run_dialog_class_init (ShellRunDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_run_dialog_constructed;
  object_class->dispose = shell_run_dialog_dispose;
  object_class->set_property = shell_run_dialog_set_property;
  object_class->get_property = shell_run_dialog_get_property;

  /**
   * ShellRunDialog:parental-controls-enabled:
   *
   * Parental controls are on: internal commands are off.
   */
  props[PROP_PARENTAL_CONTROLS_ENABLED] = g_param_spec_boolean ("parental-controls-enabled", NULL, NULL, FALSE,
                                                                G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  props[PROP_ENTRY] = g_param_spec_object ("entry", NULL, NULL, ST_TYPE_ENTRY,
                                           G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellRunDialog::internal-command:
   * @command: the typed command
   *
   * Lets the rest of the shell handle internal commands (e.g. reload theme).
   *
   * Returns: %TRUE if handled
   */
  signals[INTERNAL_COMMAND] = g_signal_new ("internal-command", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                            0, g_signal_accumulator_true_handled, NULL, NULL,
                                            G_TYPE_BOOLEAN, 1, G_TYPE_STRING);
}

static void
shell_run_dialog_init (ShellRunDialog *self)
{
}

/**
 * shell_run_dialog_new:
 *
 * Returns: (transfer none): the Run a Command dialog, kept after closing
 */
ShellRunDialog *
shell_run_dialog_new (void)
{
  return g_object_new (SHELL_TYPE_RUN_DIALOG,
                       "dialog-style-class", "run-dialog",
                       "destroy-on-close", FALSE,
                       NULL);
}
