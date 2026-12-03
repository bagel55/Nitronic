/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The polkit authentication agent component: shows a ShellPolkitDialog
 * for each request, deferred while the screen is locked.
 * Replaces js/ui/components/polkitAgent.js.
 */

#include "config.h"

#include "shell-ease.h"
#include "shell-polkit-agent.h"
#include "shell-polkit-authentication-agent.h"
#include "shell-polkit-dialog.h"
#include "shell-session-mode.h"

#define EXTEND_SESSION_ACTION "org.freedesktop.Malcontent.SessionLimits.Extend"

typedef struct
{
  char *action_id;
  char *message;
  char *icon_name;
  char *cookie;
  GStrv user_names;
} PendingRequest;

struct _ShellPolkitAgent
{
  GObject parent_instance;

  ShellPolkitAuthenticationAgent *native;
  ShellPolkitDialog *current_dialog;
  PendingRequest *pending;
  gulong session_updated_id;
};

G_DEFINE_FINAL_TYPE (ShellPolkitAgent, shell_polkit_agent, G_TYPE_OBJECT)

static void
pending_request_free (PendingRequest *request)
{
  g_free (request->action_id);
  g_free (request->message);
  g_free (request->icon_name);
  g_free (request->cookie);
  g_strfreev (request->user_names);
  g_free (request);
}

static void
disconnect_session (ShellPolkitAgent *self)
{
  g_clear_signal_handler (&self->session_updated_id, shell_session_mode_get_default ());
}

static void
complete_request (ShellPolkitAgent *self,
                  gboolean          dismissed)
{
  g_autoptr (ShellPolkitDialog) dialog = g_steal_pointer (&self->current_dialog);

  if (dialog)
    {
      g_signal_handlers_disconnect_by_data (dialog, self);
      shell_polkit_dialog_dismiss (dialog);
    }

  disconnect_session (self);
  g_clear_pointer (&self->pending, pending_request_free);

  shell_polkit_authentication_agent_complete (self->native, dismissed);
}

static void
on_dialog_done (ShellPolkitDialog *dialog,
                gboolean           dismissed,
                ShellPolkitAgent  *self)
{
  complete_request (self, dismissed);
}

static void
sync_dialog_visibility (ShellPolkitAgent *self)
{
  if (self->current_dialog)
    shell_actor_set_visible (CLUTTER_ACTOR (self->current_dialog),
                               !shell_session_mode_get_is_locked (shell_session_mode_get_default ()));
}

static void show_request (ShellPolkitAgent *self);

static void
on_session_updated_while_locked (ShellPolkitAgent *self)
{
  disconnect_session (self);
  show_request (self);
}

static void
show_request (ShellPolkitAgent *self)
{
  ShellSessionMode *mode = shell_session_mode_get_default ();
  PendingRequest *request = self->pending;

  /* No dialog while locked, unless the user asked for it from the lock
   * screen, as when extending session limits */
  if (shell_session_mode_get_is_locked (mode) &&
      g_strcmp0 (request->action_id, EXTEND_SESSION_ACTION) != 0)
    {
      self->session_updated_id =
        g_signal_connect_swapped (mode, "updated",
                                  G_CALLBACK (on_session_updated_while_locked), self);
      return;
    }

  self->current_dialog = g_object_ref_sink (shell_polkit_dialog_new (request->action_id,
                                                                request->message,
                                                                request->cookie,
                                                                (const char * const *) request->user_names));
  self->session_updated_id =
    g_signal_connect_swapped (mode, "updated", G_CALLBACK (sync_dialog_visibility), self);
  g_signal_connect (self->current_dialog, "done", G_CALLBACK (on_dialog_done), self);
}

static void
on_initiate (ShellPolkitAuthenticationAgent *native,
             const char                     *action_id,
             const char                     *message,
             const char                     *icon_name,
             const char                     *cookie,
             GStrv                           user_names,
             ShellPolkitAgent               *self)
{
  PendingRequest *request = g_new0 (PendingRequest, 1);

  request->action_id = g_strdup (action_id);
  request->message = g_strdup (message);
  request->icon_name = g_strdup (icon_name);
  request->cookie = g_strdup (cookie);
  request->user_names = g_strdupv (user_names);

  g_clear_pointer (&self->pending, pending_request_free);
  self->pending = request;
  show_request (self);
}

static void
on_cancel (ShellPolkitAuthenticationAgent *native,
           ShellPolkitAgent               *self)
{
  complete_request (self, FALSE);
}

/**
 * shell_polkit_agent_enable:
 * @self: a #ShellPolkitAgent
 *
 * Registers the agent with polkit.
 */
void
shell_polkit_agent_enable (ShellPolkitAgent *self)
{
  g_autoptr (GError) error = NULL;

  shell_polkit_authentication_agent_register (self->native, &error);
  if (error)
    g_message ("Polkit agent: failed to register AuthenticationAgent");
}

/**
 * shell_polkit_agent_disable:
 * @self: a #ShellPolkitAgent
 *
 * Unregisters the agent.
 */
void
shell_polkit_agent_disable (ShellPolkitAgent *self)
{
  shell_polkit_authentication_agent_unregister (self->native);
}

static void
shell_polkit_agent_dispose (GObject *object)
{
  ShellPolkitAgent *self = SHELL_POLKIT_AGENT (object);

  disconnect_session (self);
  if (self->current_dialog)
    g_signal_handlers_disconnect_by_data (self->current_dialog, self);
  g_clear_object (&self->current_dialog);
  g_clear_pointer (&self->pending, pending_request_free);
  if (self->native)
    g_signal_handlers_disconnect_by_data (self->native, self);
  g_clear_object (&self->native);

  G_OBJECT_CLASS (shell_polkit_agent_parent_class)->dispose (object);
}

static void
shell_polkit_agent_class_init (ShellPolkitAgentClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_polkit_agent_dispose;
}

static void
shell_polkit_agent_init (ShellPolkitAgent *self)
{
  self->native = shell_polkit_authentication_agent_new ();
  g_signal_connect (self->native, "initiate", G_CALLBACK (on_initiate), self);
  g_signal_connect (self->native, "cancel", G_CALLBACK (on_cancel), self);
}

/**
 * shell_polkit_agent_new:
 *
 * Returns: (transfer full): the polkit agent component
 */
ShellPolkitAgent *
shell_polkit_agent_new (void)
{
  return g_object_new (SHELL_TYPE_POLKIT_AGENT, NULL);
}
