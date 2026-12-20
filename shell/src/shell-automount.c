/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Removable media: mounting volumes as they appear (asking for passwords
 * and answering questions through the mount dialogs), unmount progress
 * notifications, sounds when drives come and go, and offering apps for
 * the contents of a newly mounted volume.
 * Replaces js/ui/components/automountManager.js and
 * js/ui/components/autorunManager.js.
 */

#include "config.h"

#include <string.h>

#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/meta-sound-player.h>

#include "shell-automount.h"
#include "shell-global.h"
#include "shell-mime-sniffer.h"
#include "shell-mount-dialogs.h"
#include "shell-mount-operation.h"
#include "shell-notification.h"
#include "shell-util.h"

#define MEDIA_HANDLING_SCHEMA "org.gnome.desktop.media-handling"
#define SESSION_AUTOMOUNT_INHIBIT 16
#define AUTORUN_EXPIRE_TIMEOUT_SECS 10

#define ALLOW_AUTORUN_KEY "shell-allow-autorun"
#define ALLOW_AUTORUN_EXPIRE_KEY "shell-allow-autorun-expire"

/* Shared with the autorun manager: whether a volume was just mounted by
 * us, so its contents may be offered */

static void
volume_set_allow_autorun (GVolume  *volume,
                          gboolean  allow)
{
  g_object_set_data (G_OBJECT (volume), ALLOW_AUTORUN_KEY, GINT_TO_POINTER (allow));
}

static gboolean
volume_get_allow_autorun (GVolume *volume)
{
  return GPOINTER_TO_INT (g_object_get_data (G_OBJECT (volume), ALLOW_AUTORUN_KEY));
}

static void
on_allow_autorun_expired (gpointer data)
{
  GVolume *volume = data;

  volume_set_allow_autorun (volume, FALSE);
  g_object_steal_data (G_OBJECT (volume), ALLOW_AUTORUN_EXPIRE_KEY);
}

static void
remove_source (gpointer data)
{
  g_source_remove (GPOINTER_TO_UINT (data));
}

static void
volume_allow_autorun_expire (GVolume *volume)
{
  guint id = g_timeout_add_seconds_once (AUTORUN_EXPIRE_TIMEOUT_SECS,
                                         on_allow_autorun_expired, volume);

  g_source_set_name_by_id (id, "[nitronic-shell] volume allow autorun");
  g_object_set_data_full (G_OBJECT (volume), ALLOW_AUTORUN_EXPIRE_KEY,
                          GUINT_TO_POINTER (id), remove_source);
}

/* Session state from the session manager */

typedef struct
{
  GDBusProxy *proxy;
  gboolean inhibited;
} SessionState;

static gboolean
session_is_active (SessionState *session)
{
  if (!session->proxy)
    return FALSE;

  return shell_util_dbus_proxy_get_boolean (session->proxy, "SessionIsActive");
}

/* MountOp: dialogs and notifications for one mount operation */

typedef struct
{
  ShellMountOperation *mount_op;
  ShellModalDialog *dialog;
  ShellModalDialog *existing_dialog;
  ShellProcessesDialog *processes_dialog;
  ShellNotification *notification; /* weak */
  GDrive *drive;
} MountOp;

static void mount_op_close (MountOp *op);

static void
mount_op_close_existing_dialog (MountOp *op)
{
  g_autoptr (ShellModalDialog) dialog = g_steal_pointer (&op->existing_dialog);

  if (dialog)
    shell_modal_dialog_close (dialog);
}

static void
on_question_response (ShellModalDialog *dialog,
                      int               choice,
                      MountOp          *op)
{
  g_mount_operation_set_choice (G_MOUNT_OPERATION (op->mount_op), choice);
  g_mount_operation_reply (G_MOUNT_OPERATION (op->mount_op), G_MOUNT_OPERATION_HANDLED);

  mount_op_close (op);
}

static void
on_ask_question (GMountOperation  *mount_op,
                 const char       *message,
                 GStrv             choices,
                 MountOp          *op)
{
  mount_op_close_existing_dialog (op);

  if (op->dialog)
    g_signal_handlers_disconnect_by_data (op->dialog, op);
  g_clear_object (&op->dialog);

  op->dialog = g_object_ref_sink (SHELL_MODAL_DIALOG (shell_mount_question_dialog_new ()));
  g_signal_connect (op->dialog, "response", G_CALLBACK (on_question_response), op);

  shell_mount_question_dialog_update (SHELL_MOUNT_QUESTION_DIALOG (op->dialog), message,
                                      (const char * const *) choices);
  shell_modal_dialog_open (op->dialog);
}

static void
on_password_response (ShellModalDialog *dialog,
                      int               choice,
                      const char       *password,
                      gboolean          remember,
                      gboolean          hidden_volume,
                      gboolean          system_volume,
                      guint             pim,
                      MountOp          *op)
{
  GMountOperation *mount_op = G_MOUNT_OPERATION (op->mount_op);

  if (choice == -1)
    {
      g_mount_operation_reply (mount_op, G_MOUNT_OPERATION_ABORTED);
      return;
    }

  g_mount_operation_set_password_save (mount_op, remember ? G_PASSWORD_SAVE_PERMANENTLY
                                                          : G_PASSWORD_SAVE_NEVER);
  g_mount_operation_set_password (mount_op, password);
  g_mount_operation_set_is_tcrypt_hidden_volume (mount_op, hidden_volume);
  g_mount_operation_set_is_tcrypt_system_volume (mount_op, system_volume);
  g_mount_operation_set_pim (mount_op, pim);
  g_mount_operation_reply (mount_op, G_MOUNT_OPERATION_HANDLED);
}

static void
on_ask_password (GMountOperation   *mount_op,
                 const char        *message,
                 const char        *default_user,
                 const char        *default_domain,
                 GAskPasswordFlags  flags,
                 MountOp           *op)
{
  if (op->dialog)
    g_signal_handlers_disconnect_by_data (op->dialog, op);
  g_clear_object (&op->dialog);

  if (op->existing_dialog)
    {
      op->dialog = g_steal_pointer (&op->existing_dialog);
      shell_mount_password_dialog_reask_password (SHELL_MOUNT_PASSWORD_DIALOG (op->dialog));
    }
  else
    {
      op->dialog = g_object_ref_sink (SHELL_MODAL_DIALOG (shell_mount_password_dialog_new (message, flags)));
    }

  g_signal_connect (op->dialog, "response", G_CALLBACK (on_password_response), op);
  shell_modal_dialog_open (op->dialog);
}

static void
on_processes_response (ShellModalDialog *dialog,
                       int               choice,
                       MountOp          *op)
{
  GMountOperation *mount_op = G_MOUNT_OPERATION (op->mount_op);

  if (choice == -1)
    {
      g_mount_operation_reply (mount_op, G_MOUNT_OPERATION_ABORTED);
    }
  else
    {
      g_mount_operation_set_choice (mount_op, choice);
      g_mount_operation_reply (mount_op, G_MOUNT_OPERATION_HANDLED);
    }

  mount_op_close (op);
}

static void
on_show_processes (GMountOperation *mount_op,
                   const char      *message,
                   GArray          *pids,
                   GStrv            choices,
                   MountOp         *op)
{
  mount_op_close_existing_dialog (op);

  if (!op->processes_dialog)
    {
      if (op->dialog)
        g_signal_handlers_disconnect_by_data (op->dialog, op);
      g_clear_object (&op->dialog);

      op->processes_dialog = shell_processes_dialog_new ();
      op->dialog = g_object_ref_sink (SHELL_MODAL_DIALOG (op->processes_dialog));
      g_signal_connect (op->dialog, "response", G_CALLBACK (on_processes_response), op);
      shell_modal_dialog_open (op->dialog);
    }

  shell_processes_dialog_update (op->processes_dialog, message,
                                 pids ? (const int *) pids->data : NULL,
                                 pids ? pids->len : 0,
                                 (const char * const *) choices);
}

static void
mount_op_create_notification (MountOp    *op,
                              const char *title,
                              const char *body)
{
  ShellNotificationSource *source;
  ShellNotification *notification;

  if (op->notification)
    shell_notification_destroy (op->notification, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);

  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", title,
                               "body", body,
                               "is-transient", TRUE,
                               "icon-name", "media-removable-symbolic",
                               NULL);
  g_set_weak_pointer (&op->notification, notification);
  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);
}

static void
on_show_unmount_progress (GMountOperation *mount_op,
                          const char      *message,
                          gint64           time_left,
                          gint64           bytes_left,
                          MountOp         *op)
{
  if (bytes_left == 0)
    {
      if (message)
        mount_op_create_notification (op, message, NULL);
      return;
    }

  {
    g_auto (GStrv) lines = g_strsplit (message ? message : "", "\n", 2);
    const char *title = lines[0];
    const char *body = title ? lines[1] : NULL;

    if (!op->notification)
      mount_op_create_notification (op, title, body);
    else
      g_object_set (op->notification, "title", title, "body", body, NULL);
  }
}

static void
on_mount_op_aborted (GMountOperation *mount_op,
                     MountOp         *op)
{
  mount_op_close (op);
}

static void
on_drive_disconnected (GDrive  *drive,
                       MountOp *op)
{
  mount_op_close (op);
}

static void
mount_op_close (MountOp *op)
{
  g_autoptr (ShellModalDialog) dialog = g_steal_pointer (&op->dialog);

  mount_op_close_existing_dialog (op);
  op->processes_dialog = NULL;

  if (dialog)
    {
      g_signal_handlers_disconnect_by_data (dialog, op);
      shell_modal_dialog_close (dialog);
    }

  if (op->notification)
    shell_notification_destroy (op->notification, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
  g_clear_weak_pointer (&op->notification);

  if (op->drive)
    g_signal_handlers_disconnect_by_data (op->drive, op);
  g_clear_object (&op->drive);
}

/* Hands the current dialog to the next operation, to ask again */
static ShellModalDialog *
mount_op_borrow_dialog (MountOp *op)
{
  if (op->dialog)
    g_signal_handlers_disconnect_by_data (op->dialog, op);
  op->processes_dialog = NULL;
  return g_steal_pointer (&op->dialog);
}

static void
mount_op_free (MountOp *op)
{
  mount_op_close (op);
  g_signal_handlers_disconnect_by_data (op->mount_op, op);
  g_clear_object (&op->mount_op);
  g_free (op);
}

static MountOp *
mount_op_new (GVolume          *volume,
              ShellModalDialog *existing_dialog)
{
  MountOp *op = g_new0 (MountOp, 1);

  op->existing_dialog = existing_dialog;
  op->mount_op = SHELL_MOUNT_OPERATION (shell_mount_operation_new ());

  g_signal_connect (op->mount_op, "ask-question", G_CALLBACK (on_ask_question), op);
  g_signal_connect (op->mount_op, "ask-password", G_CALLBACK (on_ask_password), op);
  g_signal_connect (op->mount_op, "show-processes", G_CALLBACK (on_show_processes), op);
  g_signal_connect (op->mount_op, "aborted", G_CALLBACK (on_mount_op_aborted), op);
  g_signal_connect (op->mount_op, "show-unmount-progress",
                    G_CALLBACK (on_show_unmount_progress), op);

  op->drive = g_volume_get_drive (volume);
  if (op->drive)
    g_signal_connect (op->drive, "disconnected", G_CALLBACK (on_drive_disconnected), op);

  return op;
}

/* ShellAutomountManager */

struct _ShellAutomountManager
{
  GObject parent_instance;

  GSettings *settings;
  SessionState session;
  GVolumeMonitor *volume_monitor;
  GCancellable *cancellable;
  GCancellable *session_cancellable;
  GHashTable *active_operations; /* GVolume → MountOp */
  guint mount_all_id;
};

G_DEFINE_FINAL_TYPE (ShellAutomountManager, shell_automount_manager, G_TYPE_OBJECT)

static void
play_sound (const char *file_name,
            const char *description)
{
  ShellGlobal *global = shell_global_get ();
  MetaSoundPlayer *player = meta_display_get_sound_player (shell_global_get_display (global));
  g_autofree char *path = g_build_filename (shell_global_get_datadir (global), "sounds",
                                            file_name, NULL);
  g_autoptr (GFile) file = g_file_new_for_path (path);

  meta_sound_player_play_from_file (player, file, description, NULL);
}

static void
on_drive_connected (ShellAutomountManager *self)
{
  if (session_is_active (&self->session))
    play_sound ("device-added.oga", _("External drive connected"));
}

static void
on_drive_disconnected_sound (ShellAutomountManager *self)
{
  if (session_is_active (&self->session))
    play_sound ("device-removed.oga", _("External drive disconnected"));
}

static void
on_drive_stopped (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!g_drive_stop_finish (G_DRIVE (source), result, &error))
    g_message ("Automount: unable to stop the drive after drive-eject-button %s", error->message);
}

static void
on_drive_ejected (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GError) error = NULL;

  if (!g_drive_eject_with_operation_finish (G_DRIVE (source), result, &error))
    g_message ("Automount: unable to eject the drive after drive-eject-button %s", error->message);
}

static void
on_drive_eject_button (GVolumeMonitor        *monitor,
                       GDrive                *drive,
                       ShellAutomountManager *self)
{
  if (!session_is_active (&self->session))
    return;

  if (g_drive_can_stop (drive))
    g_drive_stop (drive, G_MOUNT_UNMOUNT_FORCE, NULL, NULL, on_drive_stopped, NULL);
  else if (g_drive_can_eject (drive))
    g_drive_eject_with_operation (drive, G_MOUNT_UNMOUNT_FORCE, NULL, NULL, on_drive_ejected, NULL);
}

static void
automount_close_operation (ShellAutomountManager *self,
                           GVolume               *volume)
{
  if (self->active_operations)   /* NULL once disposed */
    g_hash_table_remove (self->active_operations, volume);
}

static void mount_volume (ShellAutomountManager *self,
                          GVolume               *volume,
                          MountOp               *op,
                          gboolean               allow_autorun);

static gboolean
is_wrong_password_error (const char *message)
{
  return strstr (message, "No key available with this passphrase") || /* cryptsetup */
         strstr (message, "No key available to unlock device") ||     /* udisks, no password */
         strstr (message, "Failed to activate device: Incorrect passphrase") ||
         strstr (message, "Failed to load device's parameters: Invalid argument") ||
         strstr (message, "Failed to load device's parameters: Operation not permitted");
}

static void
on_volume_mounted (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  GVolume *volume = G_VOLUME (source);
  g_autoptr (ShellAutomountManager) self = user_data;
  g_autoptr (GError) error = NULL;

  if (!g_volume_mount_finish (volume, result, &error) &&
      g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      /* Locking disables automounting and cancels the mount: close its
       * password dialog too, or it stays over the lock screen */
      automount_close_operation (self, volume);
      return;
    }

  if (!self->active_operations)   /* disposed meanwhile */
    return;

  volume_allow_autorun_expire (volume);

  if (!error)
    {
      automount_close_operation (self, volume);
    }
  else if (is_wrong_password_error (error->message))
    {
      /* Ask again, in the same dialog */
      MountOp *prev = g_hash_table_lookup (self->active_operations, volume);
      ShellModalDialog *existing = prev ? mount_op_borrow_dialog (prev) : NULL;

      mount_volume (self, volume, mount_op_new (volume, existing), FALSE);
    }
  else
    {
      if (strstr (error->message,
                  "Compiled against a version of libcryptsetup that does not support the VeraCrypt PIM setting"))
        g_signal_emit_by_name (shell_global_get (), "notify-error",
                               _("Unable to unlock volume"),
                               _("The installed udisks version does not support the PIM setting"));

      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
        {
          g_autofree char *name = g_volume_get_name (volume);

          g_message ("Automount: unable to mount volume %s: %s", name, error->message);
        }

      automount_close_operation (self, volume);
    }
}

static void
mount_volume (ShellAutomountManager *self,
              GVolume               *volume,
              MountOp               *op,
              gboolean               allow_autorun)
{
  if (allow_autorun)
    volume_set_allow_autorun (volume, TRUE);

  if (op)
    g_hash_table_replace (self->active_operations, g_object_ref (volume), op);
  else
    g_hash_table_remove (self->active_operations, volume);

  g_volume_mount (volume, G_MOUNT_MOUNT_NONE, op ? G_MOUNT_OPERATION (op->mount_op) : NULL,
                  self->cancellable, on_volume_mounted, g_object_ref (self));
}

static void
check_and_mount_volume (ShellAutomountManager *self,
                        GVolume               *volume,
                        gboolean               check_session,
                        gboolean               use_mount_op,
                        gboolean               allow_autorun)
{
  g_autoptr (GMount) mount = NULL;

  if (check_session && !session_is_active (&self->session))
    return;

  if (self->session.inhibited)
    return;

  mount = g_volume_get_mount (volume);
  if (mount)
    return;

  if (!g_settings_get_boolean (self->settings, "automount") ||
      !g_volume_should_automount (volume) ||
      !g_volume_can_mount (volume))
    {
      volume_set_allow_autorun (volume, TRUE);
      volume_allow_autorun_expire (volume);
      return;
    }

  mount_volume (self, volume, use_mount_op ? mount_op_new (volume, NULL) : NULL, allow_autorun);
}

static void
on_volume_added (GVolumeMonitor        *monitor,
                 GVolume               *volume,
                 ShellAutomountManager *self)
{
  check_and_mount_volume (self, volume, TRUE, TRUE, TRUE);
}

static void
on_volume_removed (GVolumeMonitor        *monitor,
                   GVolume               *volume,
                   ShellAutomountManager *self)
{
  g_object_set_data (G_OBJECT (volume), ALLOW_AUTORUN_EXPIRE_KEY, NULL);
}

static void
startup_mount_all (gpointer data)
{
  ShellAutomountManager *self = data;
  GList *volumes = g_volume_monitor_get_volumes (self->volume_monitor), *l;

  self->mount_all_id = 0;

  for (l = volumes; l; l = l->next)
    check_and_mount_volume (self, l->data, FALSE, FALSE, FALSE);
  g_list_free_full (volumes, g_object_unref);
}

static void
on_is_inhibited (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (GVariant) ret = NULL;
  g_autoptr (GError) error = NULL;

  ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (!ret)
    return;

  g_variant_get (ret, "(b)", &SHELL_AUTOMOUNT_MANAGER (user_data)->session.inhibited);
}

static void
on_session_signal (GDBusProxy            *proxy,
                   const char            *sender_name,
                   const char            *signal_name,
                   GVariant              *parameters,
                   ShellAutomountManager *self)
{
  if (!g_str_equal (signal_name, "InhibitorAdded") && !g_str_equal (signal_name, "InhibitorRemoved"))
    return;

  g_dbus_proxy_call (proxy, "IsInhibited", g_variant_new ("(u)", SESSION_AUTOMOUNT_INHIBIT),
                     G_DBUS_CALL_FLAGS_NONE, -1, self->session_cancellable, on_is_inhibited, self);
}

static void
on_session_proxy (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  ShellAutomountManager *self;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_AUTOMOUNT_MANAGER (user_data);
  self->session.proxy = proxy;
  if (proxy)
    g_signal_connect_object (proxy, "g-signal", G_CALLBACK (on_session_signal), self, 0);
}

/**
 * shell_automount_manager_enable:
 * @self: a #ShellAutomountManager
 *
 * Starts mounting volumes as they appear, and the ones already there.
 */
void
shell_automount_manager_enable (ShellAutomountManager *self)
{
  self->cancellable = g_cancellable_new ();

  g_signal_connect (self->volume_monitor, "volume-added", G_CALLBACK (on_volume_added), self);
  g_signal_connect (self->volume_monitor, "volume-removed", G_CALLBACK (on_volume_removed), self);
  g_signal_connect_swapped (self->volume_monitor, "drive-connected",
                            G_CALLBACK (on_drive_connected), self);
  g_signal_connect_swapped (self->volume_monitor, "drive-disconnected",
                            G_CALLBACK (on_drive_disconnected_sound), self);
  g_signal_connect (self->volume_monitor, "drive-eject-button",
                    G_CALLBACK (on_drive_eject_button), self);

  self->mount_all_id = g_idle_add_once (startup_mount_all, self);
  g_source_set_name_by_id (self->mount_all_id, "[nitronic-shell] startup mount all");
}

/**
 * shell_automount_manager_disable:
 * @self: a #ShellAutomountManager
 */
void
shell_automount_manager_disable (ShellAutomountManager *self)
{
  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);

  g_signal_handlers_disconnect_by_data (self->volume_monitor, self);
  g_clear_handle_id (&self->mount_all_id, g_source_remove);
}

static void
shell_automount_manager_dispose (GObject *object)
{
  ShellAutomountManager *self = SHELL_AUTOMOUNT_MANAGER (object);

  if (self->volume_monitor)
    shell_automount_manager_disable (self);

  g_cancellable_cancel (self->session_cancellable);
  g_clear_object (&self->session_cancellable);
  if (self->session.proxy)
    g_signal_handlers_disconnect_by_data (self->session.proxy, self);
  g_clear_object (&self->session.proxy);
  g_clear_object (&self->settings);
  g_clear_object (&self->volume_monitor);
  g_clear_pointer (&self->active_operations, g_hash_table_unref);

  G_OBJECT_CLASS (shell_automount_manager_parent_class)->dispose (object);
}

static void
shell_automount_manager_class_init (ShellAutomountManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_automount_manager_dispose;
}

static void
shell_automount_manager_init (ShellAutomountManager *self)
{
  self->settings = g_settings_new (MEDIA_HANDLING_SCHEMA);
  self->volume_monitor = g_volume_monitor_get ();
  self->active_operations = g_hash_table_new_full (NULL, NULL, g_object_unref,
                                                   (GDestroyNotify) mount_op_free);
  self->session_cancellable = g_cancellable_new ();

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            "org.gnome.SessionManager", "/org/gnome/SessionManager",
                            "org.gnome.SessionManager", self->session_cancellable,
                            on_session_proxy, self);
}

/**
 * shell_automount_manager_new:
 *
 * Returns: (transfer full): the automount component
 */
ShellAutomountManager *
shell_automount_manager_new (void)
{
  return g_object_new (SHELL_TYPE_AUTOMOUNT_MANAGER, NULL);
}

/* ShellAutorunManager */

typedef enum
{
  AUTORUN_RUN,
  AUTORUN_IGNORE,
  AUTORUN_FILES,
  AUTORUN_ASK,
} AutorunSetting;

struct _ShellAutorunManager
{
  GObject parent_instance;

  GSettings *settings;
  SessionState session;
  GVolumeMonitor *volume_monitor;
  GCancellable *cancellable;
  GHashTable *notifications; /* GMount → ShellNotification */
  GPtrArray *requests; /* ContentTypeRequest, until each finishes */
};

G_DEFINE_FINAL_TYPE (ShellAutorunManager, shell_autorun_manager, G_TYPE_OBJECT)

static gboolean
mount_is_non_local (GMount *mount)
{
  g_autoptr (GVolume) volume = g_mount_get_volume (mount);
  g_autofree char *volume_class = NULL;

  if (!volume)
    return TRUE;

  volume_class = g_volume_get_identifier (volume, "class");
  return g_strcmp0 (volume_class, "network") == 0;
}

static gboolean
should_autorun_mount (GMount *mount)
{
  g_autoptr (GFile) root = g_mount_get_root (mount);
  g_autoptr (GVolume) volume = g_mount_get_volume (mount);

  if (!volume || !volume_get_allow_autorun (volume))
    return FALSE;

  if (g_file_is_native (root))
    {
      g_autofree char *path = g_file_get_path (root);

      /* hidden mount points */
      if (path && strstr (path, "/."))
        return FALSE;
    }

  return TRUE;
}

static gboolean
start_app_for_mount (GAppInfo *app,
                     GMount   *mount)
{
  g_autoptr (GFile) root = g_mount_get_root (mount);
  g_autoptr (GAppLaunchContext) context =
    G_APP_LAUNCH_CONTEXT (shell_global_create_app_launch_context (shell_global_get (), 0, -1));
  g_autoptr (GError) error = NULL;
  GList files = { root, NULL, NULL };

  if (!app)
    return FALSE;

  if (!g_app_info_launch (app, &files, context, &error))
    {
      g_message ("Automount: unable to launch the app %s: %s", g_app_info_get_name (app), error->message);
      return FALSE;
    }

  return TRUE;
}

static AutorunSetting
autorun_setting_for_type (ShellAutorunManager *self,
                          const char          *content_type)
{
  g_auto (GStrv) run_app = g_settings_get_strv (self->settings, "autorun-x-content-start-app");
  g_auto (GStrv) ignore = NULL;
  g_auto (GStrv) open_files = NULL;

  if (g_strv_contains ((const char * const *) run_app, content_type))
    return AUTORUN_RUN;

  ignore = g_settings_get_strv (self->settings, "autorun-x-content-ignore");
  if (g_strv_contains ((const char * const *) ignore, content_type))
    return AUTORUN_IGNORE;

  open_files = g_settings_get_strv (self->settings, "autorun-x-content-open-folder");
  if (g_strv_contains ((const char * const *) open_files, content_type))
    return AUTORUN_FILES;

  return AUTORUN_ASK;
}

typedef struct
{
  GAppInfo *app;
  GMount *mount;
} OpenWithData;

static void
open_with_data_free (gpointer data)
{
  OpenWithData *open_with = data;

  g_clear_object (&open_with->app);
  g_clear_object (&open_with->mount);
  g_free (open_with);
}

static void
on_open_with (gpointer data)
{
  OpenWithData *open_with = data;

  start_app_for_mount (open_with->app, open_with->mount);
}

static void
on_autorun_notification_activated (ShellNotification *notification,
                                   GMount            *mount)
{
  g_autoptr (GAppInfo) app = g_app_info_get_default_for_type ("inode/directory", FALSE);

  start_app_for_mount (app, mount);
}

static void
on_autorun_notification_destroy (ShellNotification   *notification,
                                 guint                reason,
                                 ShellAutorunManager *self)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, self->notifications);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (value == notification)
        {
          g_hash_table_iter_remove (&iter);
          break;
        }
    }
}

static void
autorun_add_notification (ShellAutorunManager *self,
                          GMount              *mount,
                          GPtrArray           *apps)
{
  ShellNotificationSource *source;
  ShellNotification *notification;
  g_autofree char *name = NULL;
  g_autofree char *title = NULL;
  guint i;

  if (g_hash_table_contains (self->notifications, mount))
    return;

  name = g_mount_get_name (mount);
  /* Translators: %s is the name of a partition on a external drive */
  title = g_strdup_printf (_("“%s” connected"), name);

  source = shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                               "source", source,
                               "title", title,
                               "body", _("Disk can now be used"),
                               NULL);
  g_signal_connect_data (notification, "activated",
                         G_CALLBACK (on_autorun_notification_activated),
                         g_object_ref (mount), (GClosureNotify) g_object_unref, 0);

  for (i = 0; i < apps->len; i++)
    {
      GAppInfo *app = apps->pdata[i];
      g_autofree char *label = g_strdup_printf (_("Open with %s"), g_app_info_get_name (app));
      OpenWithData *open_with = g_new0 (OpenWithData, 1);

      open_with->app = g_object_ref (app);
      open_with->mount = g_object_ref (mount);
      shell_notification_add_action (notification, label, on_open_with, open_with,
                                     open_with_data_free);
    }

  g_signal_connect (notification, "destroy", G_CALLBACK (on_autorun_notification_destroy), self);
  g_hash_table_insert (self->notifications, g_object_ref (mount), notification);
  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);
}

static void
autorun_add_mount (ShellAutorunManager *self,
                   GMount              *mount,
                   GPtrArray           *apps,
                   GStrv                content_types)
{
  g_autoptr (GAppInfo) app = NULL;
  AutorunSetting setting = AUTORUN_ASK;
  gboolean success = FALSE;

  if (g_settings_get_boolean (self->settings, "autorun-never"))
    return;

  if (!should_autorun_mount (mount))
    return;

  if (content_types && content_types[0])
    setting = autorun_setting_for_type (self, content_types[0]);

  if (setting == AUTORUN_IGNORE)
    return;

  if (setting == AUTORUN_RUN)
    app = g_app_info_get_default_for_type (content_types[0], FALSE);
  else if (setting == AUTORUN_FILES)
    app = g_app_info_get_default_for_type ("inode/directory", FALSE);

  if (app)
    success = start_app_for_mount (app, mount);

  if (!success)
    autorun_add_notification (self, mount, apps);
}

/* Working out the content types of a new mount, then dispatching */

/* Each request has its own cancellable, so unmounting or removing its
 * mount stops the look at the files: the shell then holds nothing open on
 * a drive being ejected, and posts nothing for a mount that is gone. */
typedef struct
{
  ShellAutorunManager *self;
  GMount *mount;
  GCancellable *cancellable;
} ContentTypeRequest;

static void
content_type_request_free (ContentTypeRequest *request)
{
  if (request->self->requests)
    g_ptr_array_remove_fast (request->self->requests, request);

  g_clear_object (&request->cancellable);
  g_clear_object (&request->mount);
  g_object_unref (request->self);
  g_free (request);
}

static void
cancel_requests_for_mount (ShellAutorunManager *self,
                           GMount              *mount)
{
  guint i;

  for (i = 0; self->requests && i < self->requests->len; i++)
    {
      ContentTypeRequest *request = g_ptr_array_index (self->requests, i);

      if (!mount || request->mount == mount)
        g_cancellable_cancel (request->cancellable);
    }
}

static void
content_types_found (ContentTypeRequest *request,
                     GStrv               content_types)
{
  if (g_cancellable_is_cancelled (request->cancellable))
    {
      content_type_request_free (request);
      return;
    }

  g_autoptr (GPtrArray) types = g_ptr_array_new ();
  g_autoptr (GPtrArray) apps = g_ptr_array_new_with_free_func (g_object_unref);
  guint i;

  for (i = 0; content_types && content_types[i]; i++)
    {
      GAppInfo *app;

      if (g_str_equal (content_types[i], "x-content/win32-software"))
        continue;

      g_ptr_array_add (types, content_types[i]);
      app = g_app_info_get_default_for_type (content_types[i], FALSE);
      if (app)
        g_ptr_array_add (apps, app);
    }
  g_ptr_array_add (types, NULL);

  if (apps->len == 0)
    {
      GAppInfo *app = g_app_info_get_default_for_type ("inode/directory", FALSE);

      if (app)
        g_ptr_array_add (apps, app);
    }

  autorun_add_mount (request->self, request->mount, apps, (GStrv) types->pdata);
  content_type_request_free (request);
}

static void
on_sniffed (GObject      *source,
            GAsyncResult *result,
            gpointer      user_data)
{
  ContentTypeRequest *request = user_data;
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) content_types = NULL;

  content_types = shell_mime_sniffer_sniff_finish (result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      content_type_request_free (request);
      return;
    }

  if (error)
    g_message ("Automount: unable to sniff the contents of the added mount: %s", error->message);

  content_types_found (request, content_types);
}

static void
on_content_type_guessed (GObject      *source,
                         GAsyncResult *result,
                         gpointer      user_data)
{
  ContentTypeRequest *request = user_data;
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) content_types = NULL;
  g_autoptr (GFile) root = NULL;

  content_types = g_mount_guess_content_type_finish (G_MOUNT (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      content_type_request_free (request);
      return;
    }

  if (error)
    {
      g_autofree char *name = g_mount_get_name (request->mount);

      g_message ("Automount: unable to guess content types on added mount %s: %s", name, error->message);
    }

  if (content_types && content_types[0])
    {
      content_types_found (request, content_types);
      return;
    }

  /* Nothing in the volume's layout said: look at its files */
  root = g_mount_get_root (request->mount);
  shell_mime_sniffer_sniff_async (root, request->cancellable, on_sniffed, request);
}

static void
on_mount_added (GVolumeMonitor      *monitor,
                GMount              *mount,
                ShellAutorunManager *self)
{
  ContentTypeRequest *request;

  if (!session_is_active (&self->session))
    return;

  request = g_new0 (ContentTypeRequest, 1);
  request->self = g_object_ref (self);
  request->mount = g_object_ref (mount);
  request->cancellable = g_cancellable_new ();
  g_ptr_array_add (self->requests, request);

  if (g_settings_get_boolean (self->settings, "autorun-never") || mount_is_non_local (mount))
    {
      content_types_found (request, NULL);
      return;
    }

  g_mount_guess_content_type (mount, FALSE, request->cancellable, on_content_type_guessed, request);
}

static void
on_mount_removed (GVolumeMonitor      *monitor,
                  GMount              *mount,
                  ShellAutorunManager *self)
{
  ShellNotification *notification = g_hash_table_lookup (self->notifications, mount);

  cancel_requests_for_mount (self, mount);

  if (notification)
    shell_notification_destroy (notification, SHELL_NOTIFICATION_DESTROYED_REASON_DISMISSED);
}

static void
on_mount_pre_unmount (GVolumeMonitor      *monitor,
                      GMount              *mount,
                      ShellAutorunManager *self)
{
  cancel_requests_for_mount (self, mount);
}

static void
on_autorun_session_proxy (GObject      *source,
                          GAsyncResult *result,
                          gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  SHELL_AUTORUN_MANAGER (user_data)->session.proxy = proxy;
}

/**
 * shell_autorun_manager_enable:
 * @self: a #ShellAutorunManager
 */
void
shell_autorun_manager_enable (ShellAutorunManager *self)
{
  g_signal_connect (self->volume_monitor, "mount-added", G_CALLBACK (on_mount_added), self);
  g_signal_connect (self->volume_monitor, "mount-removed", G_CALLBACK (on_mount_removed), self);
  g_signal_connect (self->volume_monitor, "mount-pre-unmount", G_CALLBACK (on_mount_pre_unmount), self);
}

/**
 * shell_autorun_manager_disable:
 * @self: a #ShellAutorunManager
 */
void
shell_autorun_manager_disable (ShellAutorunManager *self)
{
  g_signal_handlers_disconnect_by_data (self->volume_monitor, self);
}

static void
shell_autorun_manager_dispose (GObject *object)
{
  ShellAutorunManager *self = SHELL_AUTORUN_MANAGER (object);
  GHashTableIter iter;
  gpointer notification;

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);

  if (self->volume_monitor)
    g_signal_handlers_disconnect_by_data (self->volume_monitor, self);

  g_clear_pointer (&self->requests, g_ptr_array_unref);

  if (self->notifications)
    {
      g_hash_table_iter_init (&iter, self->notifications);
      while (g_hash_table_iter_next (&iter, NULL, &notification))
        g_signal_handlers_disconnect_by_data (notification, self);
    }

  g_clear_pointer (&self->notifications, g_hash_table_unref);
  g_clear_object (&self->session.proxy);
  g_clear_object (&self->settings);
  g_clear_object (&self->volume_monitor);

  G_OBJECT_CLASS (shell_autorun_manager_parent_class)->dispose (object);
}

static void
shell_autorun_manager_class_init (ShellAutorunManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_autorun_manager_dispose;
}

static void
shell_autorun_manager_init (ShellAutorunManager *self)
{
  self->settings = g_settings_new (MEDIA_HANDLING_SCHEMA);
  self->volume_monitor = g_volume_monitor_get ();
  self->cancellable = g_cancellable_new ();
  self->notifications = g_hash_table_new_full (NULL, NULL, g_object_unref, NULL);
  self->requests = g_ptr_array_new ();

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            "org.gnome.SessionManager", "/org/gnome/SessionManager",
                            "org.gnome.SessionManager", self->cancellable,
                            on_autorun_session_proxy, self);
}

/**
 * shell_autorun_manager_new:
 *
 * Returns: (transfer full): the autorun component
 */
ShellAutorunManager *
shell_autorun_manager_new (void)
{
  return g_object_new (SHELL_TYPE_AUTORUN_MANAGER, NULL);
}
