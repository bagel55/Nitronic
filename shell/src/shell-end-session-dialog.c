/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Log out / power off / restart confirmation, opened by the session
 * manager over org.gnome.SessionManager.EndSessionDialog. Lists apps that
 * inhibit logout and other logged-in users, offers pending offline updates
 * (GNOME Software) with a low battery warning, counts down to the action,
 * and Alt turns Restart into "Boot Options" where logind supports it.
 * Replaces js/ui/endSessionDialog.js.
 */

#include "config.h"

#include <math.h>
#include <act/act.h>
#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>

#include "shell-app-system.h"
#include "shell-check-box.h"
#include "shell-end-session-dialog.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-user-widgets.h"
#include "shell-util.h"

#define ITEM_ICON_SIZE 64
#define LOW_BATTERY_THRESHOLD 30
#define MAX_USERS_IN_SESSION_DIALOG 5
#define INHIBIT_LOGOUT (1 << 0)
#define UPOWER_STATE_CHARGING 1
#define UPOWER_STATE_FULLY_CHARGED 4

#define LOGIND_BUS "org.freedesktop.login1"
#define LOGIND_PATH "/org/freedesktop/login1"
#define LOGIND_MANAGER "org.freedesktop.login1.Manager"

typedef enum
{
  TYPE_LOGOUT,
  TYPE_SHUTDOWN,
  TYPE_RESTART,
  TYPE_UPDATE_RESTART,
  N_TYPES
} DialogType;

typedef enum { CONFIRM_LOGOUT, CONFIRM_REBOOT, CONFIRM_SHUTDOWN } ConfirmSignal;

static const char * const confirm_signal_names[] = { "ConfirmedLogout", "ConfirmedReboot", "ConfirmedShutdown" };

struct _ShellEndSessionDialog
{
  ShellModalDialog parent_instance;

  GDBusConnection *session_bus;
  GDBusConnection *system_bus;
  guint registration_id;
  GCancellable *cancellable;

  ActUser *user;
  GDBusProxy *power;
  GDBusProxy *software;   /* offline updates, NULL if unavailable */
  gboolean can_reboot_to_boot_menu;

  DialogType type;
  guint total_seconds;
  double seconds_left;
  gint64 start_time;
  guint timer_id;
  gboolean update_prepared, update_scheduled;
  guint open_serial;
  int n_applications;
  int n_sessions;

  ShellMessageDialogContent *content;
  ShellCheckBox *check;
  StLabel *battery_warning;
  ShellListSection *app_section, *session_section;
  ClutterAction *alt_capture;
  StButton *reboot_button, *reboot_button_alt;
};

G_DEFINE_FINAL_TYPE (ShellEndSessionDialog, shell_end_session_dialog, SHELL_TYPE_MODAL_DIALOG)

/* Per-type texts */

static const char *
subject_for (DialogType type, gboolean with_updates)
{
  switch (type)
    {
    case TYPE_LOGOUT: return C_("title", "Log Out");
    case TYPE_SHUTDOWN: return with_updates ? C_("title", "Install Updates & Power Off") : C_("title", "Power Off");
    case TYPE_RESTART: return with_updates ? C_("title", "Install Updates & Restart") : C_("title", "Restart");
    case TYPE_UPDATE_RESTART: return C_("title", "Restart & Install Updates");
    default: return NULL;
    }
}

static char *
description_for (DialogType type, int seconds)
{
  switch (type)
    {
    case TYPE_LOGOUT:
      return g_strdup_printf (ngettext ("You will be logged out automatically in %d second",
                                        "You will be logged out automatically in %d seconds", seconds), seconds);
    case TYPE_SHUTDOWN:
      return g_strdup_printf (ngettext ("The system will power off automatically in %d second",
                                        "The system will power off automatically in %d seconds", seconds), seconds);
    case TYPE_RESTART:
      return g_strdup_printf (ngettext ("The system will restart automatically in %d second",
                                        "The system will restart automatically in %d seconds", seconds), seconds);
    case TYPE_UPDATE_RESTART:
      return g_strdup_printf (ngettext ("The system will automatically restart and install updates in %d second",
                                        "The system will automatically restart and install updates in %d seconds",
                                        seconds), seconds);
    default:
      return NULL;
    }
}

static const char *
check_box_text_for (DialogType type)
{
  return type == TYPE_SHUTDOWN || type == TYPE_RESTART ? C_("checkbox", "Install pending software updates") : NULL;
}

static gboolean
shows_battery_warning (DialogType type)
{
  return type != TYPE_LOGOUT;
}

static gboolean
shows_other_sessions (DialogType type)
{
  return type != TYPE_LOGOUT;
}

static ConfirmSignal
confirm_for (DialogType type)
{
  switch (type)
    {
    case TYPE_LOGOUT: return CONFIRM_LOGOUT;
    case TYPE_SHUTDOWN: return CONFIRM_SHUTDOWN;
    default: return CONFIRM_REBOOT;
    }
}

static const char *
confirm_label_for (DialogType type)
{
  switch (type)
    {
    case TYPE_LOGOUT: return C_("button", "Log Out");
    case TYPE_SHUTDOWN: return C_("button", "Power Off");
    case TYPE_RESTART: return C_("button", "Restart");
    default: return C_("button", "Restart & Install");
    }
}

/* Keep translations of strings GNOME has for future use */
G_GNUC_UNUSED static const char *future_strings[] = {
  NC_("button", "Install & Power Off"),
  NC_("checkbox", "Power off after updates are installed"),
};

/* The countdown shows 10 s steps until the last 10 seconds */
static int
round_seconds (double total, double left, int interval)
{
  int time = (int) ceil (left);

  if (time <= interval)
    return time;
  time += interval - 1;
  if (time > total)
    return (int) ceil (total);
  return time - time % interval;
}

/* Power */

static gboolean
battery_low (ShellEndSessionDialog *self)
{
  g_autoptr (GVariant) present = NULL, state = NULL, percentage = NULL;
  guint s;

  if (!self->power)
    return FALSE;
  present = g_dbus_proxy_get_cached_property (self->power, "IsPresent");
  state = g_dbus_proxy_get_cached_property (self->power, "State");
  percentage = g_dbus_proxy_get_cached_property (self->power, "Percentage");
  if (!present || !state || !percentage || !g_variant_get_boolean (present))
    return FALSE;
  s = g_variant_get_uint32 (state);
  if (s == UPOWER_STATE_CHARGING || s == UPOWER_STATE_FULLY_CHARGED)
    return FALSE;
  return g_variant_get_double (percentage) < LOW_BATTERY_THRESHOLD;
}

static gboolean
should_show_battery_warning (ShellEndSessionDialog *self)
{
  if (!shows_battery_warning (self->type) || !battery_low (self))
    return FALSE;
  if (st_button_get_checked (ST_BUTTON (self->check)))
    return TRUE;
  return self->update_scheduled;
}

static void
sync_dialog (ShellEndSessionDialog *self)
{
  ShellModalDialogState state = shell_modal_dialog_get_state (SHELL_MODAL_DIALOG (self));
  gboolean with_updates;
  g_autofree char *subject = NULL, *description = NULL;
  int display_time;

  if (state != SHELL_MODAL_DIALOG_STATE_OPENING && state != SHELL_MODAL_DIALOG_STATE_OPENED)
    return;

  with_updates = check_box_text_for (self->type) && st_button_get_checked (ST_BUTTON (self->check));
  subject = g_strdup (subject_for (self->type, with_updates));

  shell_actor_set_visible (CLUTTER_ACTOR (self->battery_warning), should_show_battery_warning (self));

  display_time = round_seconds (self->total_seconds, self->seconds_left, 10);

  if (self->type == TYPE_LOGOUT && self->user && act_user_is_loaded (self->user) &&
      act_user_get_real_name (self->user))
    {
      const char *real_name = act_user_get_real_name (self->user);
      g_free (subject);
      subject = g_strdup_printf (C_("title", "Log Out %s"), real_name);
      description = g_strdup_printf (ngettext ("%s will be logged out automatically in %d second",
                                               "%s will be logged out automatically in %d seconds",
                                               display_time), real_name, display_time);
    }
  if (!description)
    description = description_for (self->type, display_time);

  g_object_set (self->content, "title", subject, "description", description, NULL);
  shell_actor_set_visible (CLUTTER_ACTOR (self->app_section), self->n_applications > 0);
  shell_actor_set_visible (CLUTTER_ACTOR (self->session_section), self->n_sessions > 0);
}

/* Signals out */

static void
emit_dbus (ShellEndSessionDialog *self, const char *name)
{
  if (self->session_bus)
    g_dbus_connection_emit_signal (self->session_bus, NULL, "/org/gnome/SessionManager/EndSessionDialog",
                                   "org.gnome.SessionManager.EndSessionDialog", name, NULL, NULL);
}

static void
stop_timer (ShellEndSessionDialog *self)
{
  g_clear_handle_id (&self->timer_id, g_source_remove);
  self->seconds_left = 0;
}

static void
stop_alt_capture (ShellEndSessionDialog *self)
{
  self->reboot_button = NULL;
  self->reboot_button_alt = NULL;
}

/* Offline updates (GNOME Software), best effort */

static void
software_call (ShellEndSessionDialog *self, const char *method, GVariant *params,
               GAsyncReadyCallback callback, gpointer data)
{
  g_dbus_proxy_call (self->software, method, params, G_DBUS_CALL_FLAGS_NONE, -1,
                     self->cancellable, callback, data);
}

typedef struct
{
  ShellEndSessionDialog *self;
  ConfirmSignal signal;
  gboolean set_shutdown;
} ConfirmData;

static void
finish_confirm (ShellEndSessionDialog *self, ConfirmSignal signal)
{
  shell_modal_dialog_fade_out_dialog (SHELL_MODAL_DIALOG (self));
  stop_timer (self);
  stop_alt_capture (self);
  emit_dbus (self, confirm_signal_names[signal]);
}

static void
on_software_done (GObject *source, GAsyncResult *res, gpointer data)
{
  ConfirmData *c = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  ConfirmSignal signal = c->signal;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_free (c);
      return;
    }
  if (error && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
    g_message ("End session dialog: checking for offline updates failed: %s", error->message);

  /* If the action could be changed to shut down after updating, reboot now
   * to apply the updates; the updater powers off afterwards. */
  if (c->set_shutdown && ret)
    signal = CONFIRM_REBOOT;

  finish_confirm (c->self, signal);
  g_free (c);
}

static void
confirm (ShellEndSessionDialog *self, ConfirmSignal signal)
{
  ConfirmData *c;

  if (self->software)
    {
      c = g_new0 (ConfirmData, 1);
      c->self = self;
      c->signal = signal;

      if (clutter_actor_is_visible (CLUTTER_ACTOR (self->check)))
        {
          if (st_button_get_checked (ST_BUTTON (self->check)))
            {
              if (signal == CONFIRM_REBOOT)
                {
                  software_call (self, "SetAction", g_variant_new ("(s)", "reboot"), on_software_done, c);
                  return;
                }
              if (signal == CONFIRM_SHUTDOWN)
                {
                  c->set_shutdown = TRUE;
                  software_call (self, "SetAction", g_variant_new ("(s)", "shutdown"), on_software_done, c);
                  return;
                }
            }
          else
            {
              software_call (self, "Cancel", NULL, on_software_done, c);
              return;
            }
        }
      else if (self->type == TYPE_UPDATE_RESTART && (self->update_prepared || self->update_scheduled))
        {
          software_call (self, "SetAction", g_variant_new ("(s)", "reboot"), on_software_done, c);
          return;
        }
      g_free (c);
    }
  finish_confirm (self, signal);
}

/* Buttons */

static void
cancel (ShellEndSessionDialog *self)
{
  stop_timer (self);
  stop_alt_capture (self);
  emit_dbus (self, "Canceled");
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
  emit_dbus (self, "Closed");
}

static void
on_cancel (gpointer data)
{
  cancel (data);
}

static void
on_closed_confirm (ShellModalDialog *dialog, gpointer data)
{
  ShellEndSessionDialog *self = SHELL_END_SESSION_DIALOG (dialog);
  ConfirmSignal signal = GPOINTER_TO_INT (data);

  g_signal_handlers_disconnect_by_func (dialog, on_closed_confirm, data);
  confirm (self, signal);
}

static void
on_confirm_button (gpointer data)
{
  ShellEndSessionDialog *self = data;

  /* Act once the dialog is closed; no Closed signal (the action follows) */
  g_signal_connect (self, "closed", G_CALLBACK (on_closed_confirm), GINT_TO_POINTER (confirm_for (self->type)));
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static void
on_closed_boot_menu (ShellModalDialog *dialog, gpointer data)
{
  ShellEndSessionDialog *self = SHELL_END_SESSION_DIALOG (dialog);

  g_signal_handlers_disconnect_by_func (dialog, on_closed_boot_menu, data);
  if (self->system_bus)
    /* Show the boot menu for 60 seconds */
    g_dbus_connection_call (self->system_bus, LOGIND_BUS, LOGIND_PATH, LOGIND_MANAGER,
                            "SetRebootToBootLoaderMenu", g_variant_new ("(t)", (guint64) 60000000),
                            NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  confirm (self, CONFIRM_REBOOT);
}

static void
on_boot_options (gpointer data)
{
  ShellEndSessionDialog *self = data;
  g_signal_connect (self, "closed", G_CALLBACK (on_closed_boot_menu), NULL);
  shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
}

static gboolean
on_alt (ClutterKeyController *controller, gboolean pressed, ShellEndSessionDialog *self)
{
  uint32_t key = 0;

  clutter_key_controller_get_key (controller, &key, NULL, NULL);
  if ((key != CLUTTER_KEY_Alt_L && key != CLUTTER_KEY_Alt_R) || !self->reboot_button)
    return CLUTTER_EVENT_PROPAGATE;
  shell_actor_set_visible (CLUTTER_ACTOR (self->reboot_button), !pressed);
  shell_actor_set_visible (CLUTTER_ACTOR (self->reboot_button_alt), pressed);
  return CLUTTER_EVENT_PROPAGATE;
}

static gboolean
on_alt_press (ClutterKeyController *c, ShellEndSessionDialog *self)
{
  return on_alt (c, TRUE, self);
}

static gboolean
on_alt_release (ClutterKeyController *c, ShellEndSessionDialog *self)
{
  return on_alt (c, FALSE, self);
}

static void
update_buttons (ShellEndSessionDialog *self)
{
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (self);
  StButton *button;

  shell_modal_dialog_clear_buttons (dialog);
  shell_modal_dialog_add_button (dialog, _("Cancel"), on_cancel, self, NULL, CLUTTER_KEY_Escape, FALSE);
  button = shell_modal_dialog_add_button (dialog, confirm_label_for (self->type), on_confirm_button, self, NULL, 0, FALSE);

  if (self->can_reboot_to_boot_menu && confirm_for (self->type) == CONFIRM_REBOOT)
    {
      self->reboot_button = button;
      self->reboot_button_alt = shell_modal_dialog_add_button (dialog, C_("button", "Boot Options"),
                                                               on_boot_options, self, NULL, 0, FALSE);
      clutter_actor_hide (CLUTTER_ACTOR (self->reboot_button_alt));
      clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->alt_capture), TRUE);
    }
}

/* Countdown */

static gboolean
timer_tick (gpointer data)
{
  ShellEndSessionDialog *self = data;
  double elapsed = (g_get_monotonic_time () - self->start_time) / 1e6;

  self->seconds_left = self->total_seconds - elapsed;
  if (self->seconds_left > 0)
    {
      sync_dialog (self);
      return G_SOURCE_CONTINUE;
    }
  self->timer_id = 0;
  confirm (self, confirm_for (self->type));
  return G_SOURCE_REMOVE;
}

static void
start_timer (ShellEndSessionDialog *self)
{
  self->start_time = g_get_monotonic_time ();
  self->seconds_left = self->total_seconds;
  self->timer_id = g_timeout_add_seconds (1, timer_tick, self);
  g_source_set_name_by_id (self->timer_id, "[nitronic-shell] end session countdown");
}

/* Inhibiting apps */

typedef struct
{
  ShellEndSessionDialog *self;
  guint serial;
  char *path;
  char *app_id;
  guint flags;
} InhibitorData;

static void
inhibitor_data_free (InhibitorData *d)
{
  g_free (d->path);
  g_free (d->app_id);
  g_free (d);
}

static void
inhibitor_call (InhibitorData *d, const char *method, GAsyncReadyCallback cb)
{
  g_dbus_connection_call (d->self->session_bus, "org.gnome.SessionManager", d->path,
                          "org.gnome.SessionManager.Inhibitor", method, NULL, NULL,
                          G_DBUS_CALL_FLAGS_NONE, -1, d->self->cancellable, cb, d);
}

static void
inhibitor_drop (InhibitorData *d)
{
  /* A service, not an app, or not inhibiting logout */
  d->self->n_applications--;
  sync_dialog (d->self);
  inhibitor_data_free (d);
}

static gboolean
inhibitor_stale (InhibitorData *d, GError *error)
{
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      inhibitor_data_free (d);
      return TRUE;
    }
  if (d->serial != d->self->open_serial)
    {
      inhibitor_data_free (d);
      return TRUE;
    }
  return FALSE;
}

static void
on_reason (GObject *source, GAsyncResult *res, gpointer data)
{
  InhibitorData *d = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);
  ShellApp *app;
  const char *reason = NULL;

  if (inhibitor_stale (d, error))
    return;
  app = shell_app_system_lookup_heuristic_basename (shell_app_system_get_default (), d->app_id);
  if (!app)
    {
      inhibitor_drop (d);
      return;
    }
  if (ret)
    g_variant_get (ret, "(&s)", &reason);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_list_section_get_list (d->self->app_section)),
                           g_object_new (SHELL_TYPE_LIST_SECTION_ITEM,
                                         "icon-actor", shell_app_create_icon_texture (app, ITEM_ICON_SIZE),
                                         "title", shell_app_get_name (app),
                                         "description", reason,
                                         NULL));
  sync_dialog (d->self);
  inhibitor_data_free (d);
}

static void
on_flags (GObject *source, GAsyncResult *res, gpointer data)
{
  InhibitorData *d = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);

  if (inhibitor_stale (d, error))
    return;
  if (!ret)
    {
      inhibitor_drop (d);
      return;
    }
  g_variant_get (ret, "(u)", &d->flags);
  if (!(d->flags & INHIBIT_LOGOUT))
    {
      inhibitor_drop (d);
      return;
    }
  inhibitor_call (d, "GetReason", on_reason);
}

static void
on_app_id (GObject *source, GAsyncResult *res, gpointer data)
{
  InhibitorData *d = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);
  const char *app_id;

  if (inhibitor_stale (d, error))
    return;
  if (!ret)
    {
      /* Session-generated inhibitors can vanish early */
      g_message ("End session dialog: nitronic-session gave us a dead inhibitor: %s", d->path);
      inhibitor_drop (d);
      return;
    }
  g_variant_get (ret, "(&s)", &app_id);
  d->app_id = g_str_has_suffix (app_id, ".desktop") ? g_strdup (app_id) : g_strconcat (app_id, ".desktop", NULL);
  if (!shell_app_system_lookup_heuristic_basename (shell_app_system_get_default (), d->app_id))
    {
      inhibitor_drop (d);
      return;
    }
  inhibitor_call (d, "GetFlags", on_flags);
}

/* Other sessions */

typedef struct
{
  ShellEndSessionDialog *self;
  guint serial;
  char *current_path;
  GVariant *sessions;   /* a(susso) */
  gsize index;
} SessionsData;

static void sessions_next (SessionsData *d);

static void
sessions_data_free (SessionsData *d)
{
  g_free (d->current_path);
  g_clear_pointer (&d->sessions, g_variant_unref);
  g_free (d);
}

static void
on_session_props (GObject *source, GAsyncResult *res, gpointer data)
{
  SessionsData *d = data;
  ShellEndSessionDialog *self = d->self;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);
  g_autoptr (GVariant) props = NULL;
  const char *klass = NULL, *state = NULL, *type = NULL, *user_name, *path;
  gboolean remote = FALSE;
  ActUser *user;
  const char *real_name;
  g_autofree char *label = NULL;
  ShellAvatar *avatar;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED) || d->serial != self->open_serial)
    {
      sessions_data_free (d);
      return;
    }

  g_variant_get_child (d->sessions, d->index, "(&su&s&s&o)", NULL, NULL, &user_name, NULL, &path);
  d->index++;

  if (!ret || g_strcmp0 (path, d->current_path) == 0)
    {
      sessions_next (d);
      return;
    }

  props = g_variant_get_child_value (ret, 0);
  g_variant_lookup (props, "Class", "&s", &klass);
  g_variant_lookup (props, "State", "&s", &state);
  g_variant_lookup (props, "Type", "&s", &type);
  g_variant_lookup (props, "Remote", "b", &remote);

  if (g_strcmp0 (klass, "user") != 0 || g_strcmp0 (state, "closing") == 0)
    {
      sessions_next (d);
      return;
    }

  user = act_user_manager_get_user (act_user_manager_get_default (), user_name);
  avatar = shell_avatar_new (G_OBJECT (user), ITEM_ICON_SIZE);
  shell_avatar_update (avatar);

  real_name = act_user_get_real_name (user);
  if (!real_name)
    real_name = user_name;
  if (remote)
    /* Translators: Remote here refers to a remote session, like a ssh login */
    label = g_strdup_printf (_("%s (remote)"), real_name);
  else if (g_strcmp0 (type, "tty") == 0)
    /* Translators: Console here refers to a tty like a VT console */
    label = g_strdup_printf (_("%s (console)"), real_name);
  else
    label = g_strdup (user_name);

  clutter_actor_add_child (CLUTTER_ACTOR (shell_list_section_get_list (self->session_section)),
                           g_object_new (SHELL_TYPE_LIST_SECTION_ITEM,
                                         "icon-actor", avatar, "title", label, NULL));
  self->n_sessions++;
  sync_dialog (self);

  if (self->n_sessions >= MAX_USERS_IN_SESSION_DIALOG)
    {
      sessions_data_free (d);
      return;
    }
  sessions_next (d);
}

static void
sessions_next (SessionsData *d)
{
  const char *path;

  if (d->index >= g_variant_n_children (d->sessions))
    {
      sessions_data_free (d);
      return;
    }
  g_variant_get_child (d->sessions, d->index, "(&su&s&s&o)", NULL, NULL, NULL, NULL, &path);
  g_dbus_connection_call (d->self->system_bus, LOGIND_BUS, path, "org.freedesktop.DBus.Properties",
                          "GetAll", g_variant_new ("(s)", "org.freedesktop.login1.Session"),
                          G_VARIANT_TYPE ("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, -1,
                          d->self->cancellable, on_session_props, d);
}

static void
on_list_sessions (GObject *source, GAsyncResult *res, gpointer data)
{
  SessionsData *d = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);

  if (!ret || d->serial != d->self->open_serial)
    {
      sessions_data_free (d);
      return;
    }
  d->sessions = g_variant_get_child_value (ret, 0);
  sessions_next (d);
}

static void
on_current_session (GObject *source, GAsyncResult *res, gpointer data)
{
  SessionsData *d = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      sessions_data_free (d);
      return;
    }
  if (ret)
    g_variant_get (ret, "(o)", &d->current_path);
  g_dbus_connection_call (d->self->system_bus, LOGIND_BUS, LOGIND_PATH, LOGIND_MANAGER, "ListSessions",
                          NULL, G_VARIANT_TYPE ("(a(susso))"), G_DBUS_CALL_FLAGS_NONE, -1,
                          d->self->cancellable, on_list_sessions, d);
}

static void
load_sessions (ShellEndSessionDialog *self)
{
  SessionsData *d;
  const char *id = g_getenv ("XDG_SESSION_ID");

  if (!self->system_bus)
    return;
  d = g_new0 (SessionsData, 1);
  d->self = self;
  d->serial = self->open_serial;
  g_dbus_connection_call (self->system_bus, LOGIND_BUS, LOGIND_PATH, LOGIND_MANAGER, "GetSession",
                          g_variant_new ("(s)", id && *id ? id : "auto"), G_VARIANT_TYPE ("(o)"),
                          G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable, on_current_session, d);
}

/* Open */

typedef struct
{
  ShellEndSessionDialog *self;
  GDBusMethodInvocation *invocation;
  guint type;
  guint total_seconds;
  GStrv inhibitors;
} OpenData;

static void
open_data_free (OpenData *o)
{
  g_object_unref (o->invocation);
  g_strfreev (o->inhibitors);
  g_free (o);
}

static void
open_finish (OpenData *o)
{
  ShellEndSessionDialog *self = o->self;
  const char *check_text;
  gboolean check_visible;

  /* Only consider updates when GNOME Software is there */
  self->type = o->type;
  if (self->software && self->type == TYPE_RESTART && self->update_scheduled)
    self->type = TYPE_UPDATE_RESTART;
  self->total_seconds = o->total_seconds;
  self->open_serial++;

  self->n_applications = 0;
  clutter_actor_destroy_all_children (CLUTTER_ACTOR (shell_list_section_get_list (self->app_section)));
  self->n_sessions = 0;
  clutter_actor_destroy_all_children (CLUTTER_ACTOR (shell_list_section_get_list (self->session_section)));

  if (self->type >= N_TYPES)
    {
      g_dbus_method_invocation_return_dbus_error (o->invocation, "org.gnome.Shell.ModalDialog.Error.UnknownType",
                                                  "Unknown dialog type requested");
      open_data_free (o);
      return;
    }

  for (guint i = 0; o->inhibitors[i]; i++)
    {
      InhibitorData *d = g_new0 (InhibitorData, 1);
      d->self = self;
      d->serial = self->open_serial;
      d->path = g_strdup (o->inhibitors[i]);
      self->n_applications++;
      inhibitor_call (d, "GetAppId", on_app_id);
    }

  if (shows_other_sessions (self->type))
    load_sessions (self);

  check_text = check_box_text_for (self->type);
  shell_check_box_set_label_text (self->check, check_text ? check_text : "");
  check_visible = check_text && (self->update_prepared || self->update_scheduled);
  shell_actor_set_visible (CLUTTER_ACTOR (self->check), check_visible);
  st_button_set_checked (ST_BUTTON (self->check), check_visible && !battery_low (self));
  shell_actor_set_visible (CLUTTER_ACTOR (self->battery_warning), should_show_battery_warning (self));

  stop_alt_capture (self);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->alt_capture), FALSE);
  update_buttons (self);

  if (!shell_modal_dialog_open (SHELL_MODAL_DIALOG (self)))
    {
      g_dbus_method_invocation_return_dbus_error (o->invocation, "org.gnome.Shell.ModalDialog.Error.GrabFailed",
                                                  "Cannot grab pointer and keyboard");
      open_data_free (o);
      return;
    }

  stop_timer (self);
  start_timer (self);
  sync_dialog (self);
  g_dbus_method_invocation_return_value (o->invocation, NULL);
  open_data_free (o);
}

/* An Open whose lookups the dialog's dispose cancelled: answer the caller
 * and touch nothing of the dialog. */
static gboolean
open_cancelled (OpenData *o, GError *error)
{
  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return FALSE;
  g_dbus_method_invocation_return_gerror (o->invocation, error);
  open_data_free (o);
  return TRUE;
}

static void
on_update_state (GObject *source, GAsyncResult *res, gpointer data)
{
  OpenData *o = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), res, &error);
  const char *state;

  if (!ret && open_cancelled (o, error))
    return;

  if (ret)
    {
      g_variant_get (ret, "(&s)", &state);
      o->self->update_prepared = g_str_equal (state, "prepared");
      o->self->update_scheduled = g_str_equal (state, "scheduled");
    }
  else
    {
      g_message ("End session dialog: failed to get update info from GNOME Software: %s", error->message);
    }
  open_finish (o);
}

static void
on_software_proxy (GObject *source, GAsyncResult *res, gpointer data)
{
  OpenData *o = data;
  ShellEndSessionDialog *self;
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_finish (res, &error);
  g_autofree char *owner = proxy ? g_dbus_proxy_get_name_owner (proxy) : NULL;

  if (!proxy && open_cancelled (o, error))
    return;

  self = o->self;
  if (!proxy)
    g_debug ("End session dialog: no offline updates service: %s", error->message);
  if (proxy && owner)
    self->software = proxy;
  else
    g_clear_object (&proxy);

  if (self->software)
    g_dbus_proxy_call (self->software, "GetState", NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                       self->cancellable, on_update_state, o);
  else
    open_finish (o);
}

static void
method_call (GDBusConnection *connection, const char *sender, const char *path,
             const char *iface, const char *method, GVariant *params,
             GDBusMethodInvocation *invocation, gpointer data)
{
  ShellEndSessionDialog *self = data;

  if (g_str_equal (method, "Open"))
    {
      OpenData *o = g_new0 (OpenData, 1);
      guint timestamp;

      o->self = self;
      o->invocation = g_object_ref (invocation);
      g_variant_get (params, "(uuu^ao)", &o->type, &timestamp, &o->total_seconds, &o->inhibitors);
      self->update_prepared = self->update_scheduled = FALSE;

      /* Start GNOME Software only when needed: it's delayed after login on purpose */
      if (!self->software && g_strcmp0 (shell_global_get_session_mode (shell_global_get ()), "gdm") != 0)
        g_dbus_proxy_new (self->session_bus, G_DBUS_PROXY_FLAGS_NONE, NULL, "org.gnome.Software",
                          "/org/gnome/Software/OfflineUpdates", "org.gnome.Software.OfflineUpdates",
                          self->cancellable, on_software_proxy, o);
      else if (self->software)
        g_dbus_proxy_call (self->software, "GetState", NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           self->cancellable, on_update_state, o);
      else
        open_finish (o);
    }
  else if (g_str_equal (method, "Close"))
    {
      shell_modal_dialog_close (SHELL_MODAL_DIALOG (self));
      emit_dbus (self, "Closed");
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
}

static const GDBusInterfaceVTable vtable = { method_call, NULL, NULL };

static void
on_can_reboot_menu (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);
  const char *result;

  if (!ret)
    return;
  g_variant_get (ret, "(&s)", &result);
  SHELL_END_SESSION_DIALOG (data)->can_reboot_to_boot_menu =
    g_str_equal (result, "yes") || g_str_equal (result, "challenge");
}

static void
on_power_changed (GDBusProxy *proxy, GVariant *changed, GStrv invalidated, ShellEndSessionDialog *self)
{
  sync_dialog (self);
}

static void
on_power_proxy (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_finish (res, &error);
  ShellEndSessionDialog *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_debug ("End session dialog: no battery proxy: %s", error->message);
      return;
    }
  self = data;
  self->power = proxy;
  g_signal_connect (proxy, "g-properties-changed", G_CALLBACK (on_power_changed), self);
  sync_dialog (self);
}

static void
on_check_clicked (ShellEndSessionDialog *self)
{
  sync_dialog (self);
}

static void
on_opened (ShellEndSessionDialog *self)
{
  sync_dialog (self);
}

static void
shell_end_session_dialog_constructed (GObject *object)
{
  ShellEndSessionDialog *self = SHELL_END_SESSION_DIALOG (object);
  ShellModalDialog *dialog = SHELL_MODAL_DIALOG (object);
  ClutterActor *layout;
  ClutterText *t;
  g_autoptr (GError) error = NULL;

  G_OBJECT_CLASS (shell_end_session_dialog_parent_class)->constructed (object);
  layout = CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog));

  self->cancellable = g_cancellable_new ();
  self->session_bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  self->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);

  if (self->system_bus)
    {
      g_dbus_connection_call (self->system_bus, LOGIND_BUS, LOGIND_PATH, LOGIND_MANAGER,
                              "CanRebootToBootLoaderMenu", NULL, G_VARIANT_TYPE ("(s)"),
                              G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable, on_can_reboot_menu, self);
      g_dbus_proxy_new (self->system_bus, G_DBUS_PROXY_FLAGS_NONE, NULL, "org.freedesktop.UPower",
                        "/org/freedesktop/UPower/devices/DisplayDevice", "org.freedesktop.UPower.Device",
                        self->cancellable, on_power_proxy, self);
    }

  self->user = g_object_ref (act_user_manager_get_user (act_user_manager_get_default (), g_get_user_name ()));
  g_signal_connect_object (self->user, "notify::is-loaded", G_CALLBACK (sync_dialog), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->user, "changed", G_CALLBACK (sync_dialog), self, G_CONNECT_SWAPPED);

  g_signal_connect (self, "opened", G_CALLBACK (on_opened), NULL);

  self->content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, NULL);
  self->check = shell_check_box_new (NULL);
  g_signal_connect_swapped (self->check, "clicked", G_CALLBACK (on_check_clicked), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self->content), CLUTTER_ACTOR (self->check));

  self->battery_warning = g_object_new (ST_TYPE_LABEL, "style-class", "end-session-dialog-battery-warning",
                                        "text", _("Low battery power: please plug in before installing updates"),
                                        NULL);
  t = CLUTTER_TEXT (st_label_get_clutter_text (self->battery_warning));
  clutter_text_set_ellipsize (t, PANGO_ELLIPSIZE_NONE);
  clutter_text_set_line_wrap (t, TRUE);
  clutter_actor_add_child (CLUTTER_ACTOR (self->content), CLUTTER_ACTOR (self->battery_warning));
  clutter_actor_add_child (layout, CLUTTER_ACTOR (self->content));

  self->app_section = g_object_new (SHELL_TYPE_LIST_SECTION,
                                    "title", _("Some applications are busy or have unsaved work"), NULL);
  clutter_actor_add_child (layout, CLUTTER_ACTOR (self->app_section));
  self->session_section = g_object_new (SHELL_TYPE_LIST_SECTION, "title", _("Other users are logged in"), NULL);
  clutter_actor_add_child (layout, CLUTTER_ACTOR (self->session_section));

  self->alt_capture = clutter_key_controller_new (NULL);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->alt_capture), FALSE);
  g_signal_connect (self->alt_capture, "key-press", G_CALLBACK (on_alt_press), self);
  g_signal_connect (self->alt_capture, "key-release", G_CALLBACK (on_alt_release), self);
  clutter_actor_add_action_full (CLUTTER_ACTOR (self), "alt-capture-controller",
                                 CLUTTER_PHASE_CAPTURE, self->alt_capture);

  if (self->session_bus)
    {
      self->registration_id =
        g_dbus_connection_register_object (self->session_bus, "/org/gnome/SessionManager/EndSessionDialog",
                                           shell_util_lookup_dbus_interface ("org.gnome.SessionManager.EndSessionDialog"),
                                           &vtable, self, NULL, &error);
      if (!self->registration_id)
        g_warning ("End session dialog: %s", error->message);
    }
}

static void
shell_end_session_dialog_dispose (GObject *object)
{
  ShellEndSessionDialog *self = SHELL_END_SESSION_DIALOG (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  stop_timer (self);
  if (self->registration_id)
    g_dbus_connection_unregister_object (self->session_bus, self->registration_id);
  self->registration_id = 0;
  if (self->power)
    g_signal_handlers_disconnect_by_data (self->power, self);
  g_clear_object (&self->power);
  g_clear_object (&self->software);
  if (self->user)
    g_signal_handlers_disconnect_by_data (self->user, self);
  g_clear_object (&self->user);
  g_clear_object (&self->session_bus);
  g_clear_object (&self->system_bus);
  G_OBJECT_CLASS (shell_end_session_dialog_parent_class)->dispose (object);
}

static void
shell_end_session_dialog_class_init (ShellEndSessionDialogClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = shell_end_session_dialog_constructed;
  object_class->dispose = shell_end_session_dialog_dispose;
}

static void
shell_end_session_dialog_init (ShellEndSessionDialog *self)
{
}

/**
 * shell_end_session_dialog_new:
 *
 * Returns: (transfer none): the end session dialog service, exported at
 *   /org/gnome/SessionManager/EndSessionDialog
 */
ShellEndSessionDialog *
shell_end_session_dialog_new (void)
{
  return g_object_new (SHELL_TYPE_END_SESSION_DIALOG,
                       "dialog-style-class", "end-session-dialog",
                       "destroy-on-close", FALSE,
                       NULL);
}
