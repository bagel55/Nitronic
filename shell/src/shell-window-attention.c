/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Notifications for windows that demand attention or are marked urgent;
 * they go away once the window is focused or stops asking.
 * Replaces js/ui/windowAttentionHandler.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-global.h"
#include "shell-notification.h"
#include "shell-window-attention.h"
#include "shell-window-tracker.h"

/* WindowAttentionSource */

#define SHELL_TYPE_WINDOW_ATTENTION_SOURCE (shell_window_attention_source_get_type ())
G_DECLARE_FINAL_TYPE (ShellWindowAttentionSource, shell_window_attention_source,
                      SHELL, WINDOW_ATTENTION_SOURCE, ShellNotificationSource)

struct _ShellWindowAttentionSource
{
  ShellNotificationSource parent_instance;

  MetaWindow *window;
  ShellApp *app;
  ShellNotification *notification; /* weak */
};

G_DEFINE_FINAL_TYPE (ShellWindowAttentionSource, shell_window_attention_source,
                     SHELL_TYPE_NOTIFICATION_SOURCE)

static void
update_notification (ShellNotification *notification,
                     ShellApp          *app,
                     MetaWindow        *window)
{
  const char *window_title = meta_window_get_title (window);
  g_autofree char *body = g_strdup_printf (_("“%s” is ready"), window_title ? window_title : "");

  g_object_set (notification,
                "title", app ? shell_app_get_name (app) : NULL,
                "body", body,
                NULL);
}

static void
activate_window (MetaWindow *window)
{
  ShellGlobal *global = shell_global_get ();
  MetaWorkspaceManager *workspace_manager = shell_global_get_workspace_manager (global);
  MetaWorkspace *workspace = meta_window_get_workspace (window);
  guint32 time = shell_global_get_current_time (global);

  if (workspace && workspace != meta_workspace_manager_get_active_workspace (workspace_manager))
    meta_workspace_activate_with_focus (workspace, window, time);
  else
    meta_window_activate (window, time);

  shell_global_launching_from_menu (global);
}

static void
shell_window_attention_source_open (ShellNotificationSource *source)
{
  ShellWindowAttentionSource *self = SHELL_WINDOW_ATTENTION_SOURCE (source);

  if (self->window)
    activate_window (self->window);
}

static void
close_source (ShellWindowAttentionSource *self)
{
  shell_notification_source_destroy (SHELL_NOTIFICATION_SOURCE (self),
                                     SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static void
on_attention_changed (ShellWindowAttentionSource *self)
{
  gboolean demands_attention = FALSE, urgent = FALSE;

  g_object_get (self->window, "demands-attention", &demands_attention, "urgent", &urgent, NULL);
  if (demands_attention || urgent)
    return;

  close_source (self);
}

static void
on_window_title (ShellWindowAttentionSource *self)
{
  if (self->notification)
    update_notification (self->notification, self->app, self->window);
}

static void
disconnect_window (ShellWindowAttentionSource *self)
{
  if (self->window)
    g_signal_handlers_disconnect_by_data (self->window, self);
  g_clear_weak_pointer (&self->window);
}

static void
shell_window_attention_source_dispose (GObject *object)
{
  ShellWindowAttentionSource *self = SHELL_WINDOW_ATTENTION_SOURCE (object);

  disconnect_window (self);
  g_clear_weak_pointer (&self->notification);
  g_clear_object (&self->app);

  G_OBJECT_CLASS (shell_window_attention_source_parent_class)->dispose (object);
}

static void
shell_window_attention_source_class_init (ShellWindowAttentionSourceClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_window_attention_source_dispose;
  SHELL_NOTIFICATION_SOURCE_CLASS (klass)->open = shell_window_attention_source_open;
}

static void
shell_window_attention_source_init (ShellWindowAttentionSource *self)
{
}

static ShellWindowAttentionSource *
shell_window_attention_source_new (ShellApp   *app,
                                   MetaWindow *window)
{
  g_autoptr (ShellNotificationPolicy) policy = shell_notification_policy_new_for_app (app);
  ShellWindowAttentionSource *self =
    g_object_new (SHELL_TYPE_WINDOW_ATTENTION_SOURCE,
                  "title", app ? shell_app_get_name (app) : NULL,
                  "icon", app ? shell_app_get_icon (app) : NULL,
                  "policy", policy,
                  NULL);

  g_set_weak_pointer (&self->window, window);
  g_set_object (&self->app, app);
  g_signal_connect_swapped (window, "notify::title", G_CALLBACK (on_window_title), self);
  g_signal_connect_swapped (window, "notify::demands-attention",
                            G_CALLBACK (on_attention_changed), self);
  g_signal_connect_swapped (window, "notify::urgent", G_CALLBACK (on_attention_changed), self);
  g_signal_connect_swapped (window, "focus", G_CALLBACK (close_source), self);
  g_signal_connect_swapped (window, "unmanaged", G_CALLBACK (close_source), self);
  g_signal_connect_swapped (self, "destroy", G_CALLBACK (disconnect_window), self);

  return self;
}

/* ShellWindowAttentionHandler */

struct _ShellWindowAttentionHandler
{
  GObject parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellWindowAttentionHandler, shell_window_attention_handler, G_TYPE_OBJECT)

static void
on_notification_activated (ShellNotification *notification)
{
  shell_notification_source_open (shell_notification_get_source (notification));
}

static void
on_window_demands_attention (MetaDisplay                 *display,
                             MetaWindow                  *window,
                             ShellWindowAttentionHandler *self)
{
  ShellWindowAttentionSource *source;
  ShellNotification *notification;
  ShellApp *app;

  /* Nothing to say about a focused window. Some apps (like GIMP) set the
   * urgency hint on toolbar windows while focused; skip-taskbar windows
   * are ignored, as metacity and the panel did. */
  if (!window || meta_window_has_focus (window) || meta_window_is_skip_taskbar (window))
    return;

  app = shell_window_tracker_get_window_app (shell_window_tracker_get_default (), window);
  source = shell_window_attention_source_new (app, window);
  shell_notification_manager_add (shell_notification_manager_get_default (),
                                  SHELL_NOTIFICATION_SOURCE (source));

  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "for-feedback", TRUE,
                               NULL);
  update_notification (notification, app, window);
  g_signal_connect (notification, "activated", G_CALLBACK (on_notification_activated), NULL);

  shell_notification_source_add_notification (SHELL_NOTIFICATION_SOURCE (source), notification);
  g_set_weak_pointer (&source->notification, notification);

  g_object_unref (notification);
  g_object_unref (source);
  g_clear_object (&app);
}

static void
shell_window_attention_handler_class_init (ShellWindowAttentionHandlerClass *klass)
{
}

static void
shell_window_attention_handler_init (ShellWindowAttentionHandler *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  g_signal_connect_object (display, "window-demands-attention",
                           G_CALLBACK (on_window_demands_attention), self, 0);
  g_signal_connect_object (display, "window-marked-urgent",
                           G_CALLBACK (on_window_demands_attention), self, 0);
}

/**
 * shell_window_attention_handler_new:
 *
 * Returns: (transfer full): a handler showing notifications for windows
 *   demanding attention
 */
ShellWindowAttentionHandler *
shell_window_attention_handler_new (void)
{
  return g_object_new (SHELL_TYPE_WINDOW_ATTENTION_HANDLER, NULL);
}
