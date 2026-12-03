/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellSenderChecker: lets a D-Bus method through only when its sender owns
 * one of a list of well-known names (or the shell runs in unsafe mode).
 * Replaces DBusSenderChecker in js/misc/util.js for C services.
 */

#include "config.h"

#include <meta/meta-context.h>

#include "shell-global.h"
#include "shell-sender-checker.h"

struct _ShellSenderChecker
{
  GObject parent_instance;

  GHashTable *owners;     /* well-known name → unique owner */
  GArray *watch_ids;
  guint n_pending;        /* names whose first owner report hasn't come */
  GList *waiting;         /* GTask, until all names reported once */
};

G_DEFINE_FINAL_TYPE (ShellSenderChecker, shell_sender_checker, G_TYPE_OBJECT)

static gboolean
sender_allowed (ShellSenderChecker *self, const char *sender)
{
  GHashTableIter iter;
  gpointer owner;
  gboolean unsafe = FALSE;

  g_object_get (shell_global_get_context (shell_global_get ()), "unsafe-mode", &unsafe, NULL);
  if (unsafe)
    return TRUE;

  g_hash_table_iter_init (&iter, self->owners);
  while (g_hash_table_iter_next (&iter, NULL, &owner))
    if (g_strcmp0 (owner, sender) == 0)
      return TRUE;
  return FALSE;
}

static void
finish_task (ShellSenderChecker *self, GTask *task)
{
  GDBusMethodInvocation *invocation = g_task_get_task_data (task);

  if (sender_allowed (self, g_dbus_method_invocation_get_sender (invocation)))
    g_task_return_boolean (task, TRUE);
  else
    g_task_return_new_error (task, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                             "%s is not allowed", g_dbus_method_invocation_get_method_name (invocation));
  g_object_unref (task);
}

typedef struct
{
  ShellSenderChecker *self;
  char *name;
  gboolean reported;
} Watch;

static void
name_reported (Watch *w)
{
  ShellSenderChecker *self = w->self;

  if (w->reported)
    return;
  w->reported = TRUE;
  if (--self->n_pending > 0)
    return;

  while (self->waiting)
    {
      GTask *task = self->waiting->data;
      self->waiting = g_list_delete_link (self->waiting, self->waiting);
      finish_task (self, task);
    }
}

static void
on_name_appeared (GDBusConnection *c, const char *name, const char *owner, gpointer data)
{
  Watch *w = data;
  g_hash_table_insert (w->self->owners, g_strdup (name), g_strdup (owner));
  name_reported (w);
}

static void
on_name_vanished (GDBusConnection *c, const char *name, gpointer data)
{
  Watch *w = data;
  g_hash_table_remove (w->self->owners, name);
  name_reported (w);
}

static void
watch_free (gpointer data)
{
  Watch *w = data;
  g_free (w->name);
  g_free (w);
}

/**
 * shell_sender_checker_check:
 * @self: a #ShellSenderChecker
 * @invocation: the method call to check
 * @callback: called with the result
 * @user_data: data for @callback
 */
void
shell_sender_checker_check (ShellSenderChecker    *self,
                            GDBusMethodInvocation *invocation,
                            GAsyncReadyCallback    callback,
                            gpointer               user_data)
{
  GTask *task = g_task_new (self, NULL, callback, user_data);

  g_task_set_task_data (task, g_object_ref (invocation), g_object_unref);
  if (self->n_pending > 0)
    self->waiting = g_list_append (self->waiting, task);
  else
    finish_task (self, task);
}

/**
 * shell_sender_checker_check_finish:
 * @self: a #ShellSenderChecker
 * @result: the result
 * @error: return location for the denial
 *
 * Returns: whether the sender is allowed
 */
gboolean
shell_sender_checker_check_finish (ShellSenderChecker  *self,
                                   GAsyncResult        *result,
                                   GError             **error)
{
  return g_task_propagate_boolean (G_TASK (result), error);
}

static void
shell_sender_checker_dispose (GObject *object)
{
  ShellSenderChecker *self = SHELL_SENDER_CHECKER (object);

  if (self->watch_ids)
    {
      for (guint i = 0; i < self->watch_ids->len; i++)
        g_bus_unwatch_name (g_array_index (self->watch_ids, guint, i));
      g_clear_pointer (&self->watch_ids, g_array_unref);
    }
  g_clear_pointer (&self->owners, g_hash_table_unref);
  G_OBJECT_CLASS (shell_sender_checker_parent_class)->dispose (object);
}

static void
shell_sender_checker_class_init (ShellSenderCheckerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_sender_checker_dispose;
}

static void
shell_sender_checker_init (ShellSenderChecker *self)
{
  self->owners = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  self->watch_ids = g_array_new (FALSE, FALSE, sizeof (guint));
}

/**
 * shell_sender_checker_new:
 * @allowlist: (array zero-terminated=1): well-known bus names allowed to call
 *
 * Returns: (transfer full): a new #ShellSenderChecker
 */
ShellSenderChecker *
shell_sender_checker_new (const char * const *allowlist)
{
  ShellSenderChecker *self = g_object_new (SHELL_TYPE_SENDER_CHECKER, NULL);

  for (const char * const *n = allowlist; n && *n; n++)
    {
      Watch *w = g_new0 (Watch, 1);
      guint id;

      w->self = self;
      w->name = g_strdup (*n);
      self->n_pending++;
      id = g_bus_watch_name (G_BUS_TYPE_SESSION, *n, G_BUS_NAME_WATCHER_FLAGS_NONE,
                             on_name_appeared, on_name_vanished, w, watch_free);
      g_array_append_val (self->watch_ids, id);
    }
  return self;
}
