/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellScreenShield: locking. Fades the screen when the session goes
 * idle, locks it (on idle, on demand, before suspend, on logind's
 * request), shows the unlock or login dialog, keeps logind's locked hint
 * and a sleep inhibitor in sync, and serves org.gnome.ScreenSaver.
 * Replaces js/ui/screenShield.js and ScreenSaverDBus in js/ui/shellDBus.js.
 *
 * If you set org.gnome.desktop.session.idle-delay directly in dconf
 * rather than through Settings, also set the daemon's power plugin
 * sleep-display-ac and sleep-display-battery to the same value, so the
 * screen blanks when it fades out.
 */

#include "config.h"

#include <glib/gi18n.h>
#include <act/act.h>
#include <meta/compositor.h>
#include <meta/meta-backend.h>
#include <meta/meta-cursor-tracker.h>
#include <meta/meta-idle-monitor.h>
#include <meta/meta-later.h>

#include "shell-auth-devices.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-lightbox.h"
#include "shell-lock-dialogs.h"
#include "shell-login-manager.h"
#include "shell-screen-shield.h"
#include "shell-session-mode.h"
#include "shell-util.h"
#include "shell-schemas.h"
#include "shell-wall-clock.h"

#define LOCK_ENABLED_KEY "lock-enabled"
#define LOCK_DELAY_KEY "lock-delay"
#define DISABLE_LOCK_KEY "disable-lock-screen"
#define LOCKED_STATE_STR "screenShield.locked"

#define PRESENCE_STATUS_IDLE 3

/* STANDARD_FADE_TIME: when the session goes idle; MANUAL_FADE_TIME: when
 * lowering the shield on request or cancelling the dialog;
 * CURTAIN_SLIDE_TIME: raising the shield before unlocking */
#define STANDARD_FADE_TIME 10000
#define MANUAL_FADE_TIME 300
#define CURTAIN_SLIDE_TIME 300
#define OVERVIEW_ANIMATION_TIME 250

typedef enum
{
  LOCK_SCREEN_HIDDEN,
  LOCK_SCREEN_SHOWING,
  LOCK_SCREEN_SHOWN,
  LOCK_SCREEN_HIDING,
} LockScreenState;

struct _ShellScreenShield
{
  GObject parent_instance;

  ClutterActor *actor;
  ClutterActor *lock_screen_group;
  ClutterActor *lock_dialog_group;
  LockScreenState lock_screen_state;

  GDBusProxy *presence;
  GDBusProxy *login_session;
  GSettings *settings;
  GSettings *lock_settings;
  GCancellable *cancellable;

  guint saver_registration;
  guint saver_name;
  GPtrArray *lock_invocations;

  StWidget *dialog;
  ClutterGrab *grab;
  gboolean is_greeter;
  gboolean is_active;
  gboolean is_locked;
  gboolean auth_blocked;
  gboolean inhibited;
  GCancellable *inhibit_cancellable;
  GInputStream *inhibitor;
  gint64 activation_time;
  guint became_active_id;
  guint lock_timeout_id;

  ShellLightbox *long_lightbox;
  ShellLightbox *short_lightbox;
  MetaIdleMonitor *idle_monitor;
  MetaCursorTracker *cursor_tracker;
  ClutterAction *motion_listener;
  gboolean cursor_visible_inhibited;
};

G_DEFINE_FINAL_TYPE (ShellScreenShield, shell_screen_shield, G_TYPE_OBJECT)

enum { PROP_0, PROP_ACTIVE, PROP_LOCKED, PROP_AUTH_BLOCKED, N_PROPS };
static GParamSpec *props[N_PROPS];

enum { ACTIVE_CHANGED, WAKE_UP_SCREEN, SIG_LOCK_SCREEN_SHOWN, N_SIGNALS };
static guint signals[N_SIGNALS];

static float
stage_height (void)
{
  return clutter_actor_get_height (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
}

/* The dialog, whichever it is */

static void
dialog_activate (ShellScreenShield *self)
{
  if (SHELL_IS_LOGIN_DIALOG (self->dialog))
    shell_login_dialog_activate (SHELL_LOGIN_DIALOG (self->dialog));
  else if (SHELL_IS_UNLOCK_DIALOG (self->dialog))
    shell_unlock_dialog_activate (SHELL_UNLOCK_DIALOG (self->dialog));
}

static void
dialog_cancel (ShellScreenShield *self)
{
  if (SHELL_IS_LOGIN_DIALOG (self->dialog))
    shell_login_dialog_cancel (SHELL_LOGIN_DIALOG (self->dialog));
  else if (SHELL_IS_UNLOCK_DIALOG (self->dialog))
    shell_unlock_dialog_cancel (SHELL_UNLOCK_DIALOG (self->dialog));
}

static void
dialog_finish (ShellScreenShield   *self,
               ShellLockDialogDone  done)
{
  if (SHELL_IS_LOGIN_DIALOG (self->dialog))
    shell_login_dialog_finish (SHELL_LOGIN_DIALOG (self->dialog), done, self);
  else
    shell_unlock_dialog_finish (SHELL_UNLOCK_DIALOG (self->dialog), done, self);
}

static void
focus_dialog (ShellScreenShield *self)
{
  if (self->is_greeter)
    dialog_activate (self);
  else
    clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->dialog));
}

/* State */

static void sync_inhibitor (ShellScreenShield *self);

static void
set_active (ShellScreenShield *self,
            gboolean           active)
{
  gboolean was_active = self->is_active;

  self->is_active = active;
  if (was_active != active)
    {
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ACTIVE]);
      g_signal_emit (self, signals[ACTIVE_CHANGED], 0);
    }

  sync_inhibitor (self);
}

static void
set_locked (ShellScreenShield *self,
            gboolean           locked)
{
  gboolean was_locked = self->is_locked;

  self->is_locked = locked;
  if (was_locked != locked)
    {
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_LOCKED]);
    }

  if (self->login_session)
    g_dbus_proxy_call (self->login_session, "SetLockedHint", g_variant_new ("(b)", locked),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void
become_modal (ShellScreenShield *self)
{
  if (self->grab)
    return;
  self->grab = shell_global_push_modal (shell_global_get (), shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()),
                                        SHELL_ACTION_MODE_LOCK_SCREEN);
}

/* Sleep inhibitor */

static void
on_inhibited (GObject      *source,
              GAsyncResult *res,
              gpointer      data)
{
  g_autoptr (GError) error = NULL;
  GInputStream *inhibitor = shell_login_manager_inhibit_finish (SHELL_LOGIN_MANAGER (source), res, &error);
  ShellScreenShield *self;

  if (error)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_message ("Screen shield: failed to inhibit suspend: %s", error->message);
      return;
    }

  self = data;
  g_clear_object (&self->inhibitor);
  self->inhibitor = inhibitor;
}

static void
sync_inhibitor (ShellScreenShield *self)
{
  gboolean lock_enabled = g_settings_get_boolean (self->settings, LOCK_ENABLED_KEY);
  gboolean lock_locked = g_settings_get_boolean (self->lock_settings, DISABLE_LOCK_KEY);
  const char *unlock_dialog = shell_session_mode_get_unlock_dialog (shell_session_mode_get_default ());
  gboolean inhibit;

  inhibit = shell_util_dbus_proxy_get_boolean (self->login_session, "Active") && !self->is_active &&
            lock_enabled && !lock_locked && unlock_dialog && *unlock_dialog;

  if (inhibit == self->inhibited)
    return;
  self->inhibited = inhibit;

  if (self->inhibit_cancellable)
    g_cancellable_cancel (self->inhibit_cancellable);
  g_clear_object (&self->inhibit_cancellable);
  self->inhibit_cancellable = g_cancellable_new ();

  if (inhibit)
    {
      shell_login_manager_inhibit (shell_login_manager_get_default (),
                                   _("Nitronic needs to lock the screen"),
                                   self->inhibit_cancellable, on_inhibited, self);
    }
  else
    {
      if (self->inhibitor)
        g_input_stream_close (self->inhibitor, NULL, NULL);
      g_clear_object (&self->inhibitor);
    }
}

/* Pointer */

static void
show_pointer (ShellScreenShield *self)
{
  if (self->cursor_visible_inhibited)
    {
      ClutterSeat *seat = clutter_backend_get_default_seat (
        clutter_context_get_backend (clutter_actor_get_context (self->actor)));

      meta_cursor_tracker_uninhibit_cursor_visibility (self->cursor_tracker);
      clutter_seat_uninhibit_unfocus (seat);
      self->cursor_visible_inhibited = FALSE;
    }

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->motion_listener), FALSE);
}

static void
hide_pointer (ShellScreenShield *self)
{
  if (!self->cursor_visible_inhibited)
    {
      ClutterSeat *seat = clutter_backend_get_default_seat (
        clutter_context_get_backend (clutter_actor_get_context (self->actor)));

      clutter_seat_inhibit_unfocus (seat);
      meta_cursor_tracker_inhibit_cursor_visibility (self->cursor_tracker);
      self->cursor_visible_inhibited = TRUE;
    }
}

static void
hide_pointer_until_motion (ShellScreenShield *self)
{
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->motion_listener), TRUE);
  hide_pointer (self);
}

/* Fading */

static void on_user_became_active (MetaIdleMonitor *monitor, guint watch_id, gpointer data);

static void
activate_fade (ShellScreenShield *self,
               ShellLightbox     *lightbox,
               guint              time)
{
  clutter_actor_set_child_above_sibling (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), CLUTTER_ACTOR (lightbox), NULL);
  shell_lightbox_light_on (lightbox, time);

  if (self->became_active_id == 0)
    self->became_active_id = meta_idle_monitor_add_user_active_watch (self->idle_monitor,
                                                                      on_user_became_active,
                                                                      self, NULL);
}

static void
on_user_became_active (MetaIdleMonitor *monitor,
                       guint            watch_id,
                       gpointer         data)
{
  ShellScreenShield *self = data;

  /* Either we're already locked and go back to the curtain, or the
   * session went idle but the lightbox isn't fully up yet: then hide it
   * and go back to the desktop (deactivate() makes sure nothing is left
   * behind; with the long lightbox shown we're necessarily active) */
  meta_idle_monitor_remove_watch (self->idle_monitor, self->became_active_id);
  self->became_active_id = 0;

  if (self->is_locked)
    {
      shell_lightbox_light_off (self->long_lightbox, 0);
      shell_lightbox_light_off (self->short_lightbox, 0);
    }
  else
    {
      shell_screen_shield_deactivate (self, FALSE);
    }
}

/* With a curtain fully up nothing behind it can be seen: the clocks stop */
static void
sync_blanked (ShellScreenShield *self)
{
  shell_wall_clock_set_blanked (shell_wall_clock_get_default (),
                                shell_lightbox_get_active (self->long_lightbox) ||
                                shell_lightbox_get_active (self->short_lightbox));
}

static void
on_long_lightbox (ShellScreenShield *self)
{
  sync_blanked (self);
  if (shell_lightbox_get_active (self->long_lightbox))
    shell_screen_shield_activate (self, FALSE);
}

static void
on_short_lightbox (ShellScreenShield *self)
{
  sync_blanked (self);
  if (shell_lightbox_get_active (self->short_lightbox))
    set_active (self, TRUE);
}

static void
wake_up_screen (ShellScreenShield *self)
{
  if (!self->is_active)
    return; /* already awake, or not yet asleep */
  on_user_became_active (self->idle_monitor, 0, self);
  g_signal_emit (self, signals[WAKE_UP_SCREEN], 0);
}

static void
on_lock_timeout (gpointer data)
{
  ShellScreenShield *self = data;

  self->lock_timeout_id = 0;
  shell_screen_shield_lock (self, FALSE);
}

static void
on_status_changed (ShellScreenShield *self,
                   guint              status)
{
  if (status != PRESENCE_STATUS_IDLE)
    return;

  if (self->dialog)
    dialog_cancel (self);

  /* Already on the way */
  if (clutter_actor_is_visible (CLUTTER_ACTOR (self->long_lightbox)))
    return;

  become_modal (self);

  if (self->activation_time == 0)
    self->activation_time = g_get_monotonic_time ();

  if (g_settings_get_boolean (self->settings, LOCK_ENABLED_KEY) && !self->is_locked)
    {
      guint timeout = MAX (shell_ease_adjust_time (STANDARD_FADE_TIME),
                           g_settings_get_uint (self->settings, LOCK_DELAY_KEY) * 1000);

      self->lock_timeout_id = g_timeout_add_once (timeout, on_lock_timeout, self);
      g_source_set_name_by_id (self->lock_timeout_id, "[nitronic-shell] lock");
    }

  activate_fade (self, self->long_lightbox, STANDARD_FADE_TIME);
}

/* org.gnome.ScreenSaver.Lock callers wait for "lock-screen-shown"; when the
 * lock screen won't get there, they hear so now rather than at the D-Bus
 * timeout. Each invocation leaves the queue as it is answered, so none is
 * answered twice. */
static void
fail_lock_invocations (ShellScreenShield *self,
                       const char        *message)
{
  g_autoptr (GPtrArray) invocations = NULL;

  if (!self->lock_invocations || self->lock_invocations->len == 0)
    return;

  invocations = g_steal_pointer (&self->lock_invocations);
  self->lock_invocations = g_ptr_array_new ();
  for (guint i = 0; i < invocations->len; i++)
    g_dbus_method_invocation_return_error_literal (invocations->pdata[i], G_DBUS_ERROR,
                                                   G_DBUS_ERROR_FAILED, message);
}

/* The lock screen curtain */

static void
hide_lock_screen_complete (ClutterActor *actor,
                           gboolean      finished,
                           gpointer      data)
{
  ShellScreenShield *self = data;

  if (!finished)   /* GNOME's onComplete: only a finished fade */
    return;

  self->lock_screen_state = LOCK_SCREEN_HIDDEN;
  clutter_actor_hide (self->lock_screen_group);

  if (self->dialog)
    {
      clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->dialog));
      st_widget_navigate_focus (self->dialog, NULL, ST_DIR_TAB_FORWARD, FALSE);
    }
}

static void
hide_lock_screen (ShellScreenShield *self,
                  gboolean           animate)
{
  float height, delta, velocity, translation_y;
  guint duration;

  if (self->lock_screen_state == LOCK_SCREEN_HIDDEN)
    return;

  /* Hidden while still sliding in: "lock-screen-shown" won't come */
  if (self->lock_screen_state == LOCK_SCREEN_SHOWING)
    fail_lock_invocations (self, "The screen was unlocked before the lock screen showed");

  self->lock_screen_state = LOCK_SCREEN_HIDING;
  clutter_actor_remove_all_transitions (self->lock_dialog_group);

  /* Slide the lock screen out at the same speed wherever it starts */
  height = stage_height ();
  clutter_actor_get_translation (self->lock_dialog_group, NULL, &translation_y, NULL);
  delta = height + translation_y;
  velocity = height / CURTAIN_SLIDE_TIME;
  duration = animate ? delta / velocity : 0;

  if (shell_ease_use_motion ())
    shell_ease_float (self->lock_dialog_group, "translation-y", -height, duration,
                      CLUTTER_EASE_OUT_QUAD, hide_lock_screen_complete, self);
  else
    shell_ease_opacity (self->lock_dialog_group, 0, duration, CLUTTER_EASE_OUT_QUAD,
                        hide_lock_screen_complete, self);

  show_pointer (self);
}

static void
on_fade_beat (gpointer data)
{
  ShellScreenShield *self = data;

  activate_fade (self, self->short_lightbox, MANUAL_FADE_TIME);
}

static void
lock_screen_shown (ShellScreenShield *self,
                   gboolean           fade_to_black,
                   gboolean           animate_fade)
{
  hide_pointer_until_motion (self);

  self->lock_screen_state = LOCK_SCREEN_SHOWN;

  if (fade_to_black && animate_fade)
    {
      /* Take a beat */
      g_source_set_name_by_id (g_timeout_add_once (MANUAL_FADE_TIME, on_fade_beat, self),
                               "[nitronic-shell] activate fade");
    }
  else
    {
      if (fade_to_black)
        activate_fade (self, self->short_lightbox, 0);
      set_active (self, TRUE);
    }

  g_signal_emit (self, signals[SIG_LOCK_SCREEN_SHOWN], 0);
}

static void
on_lock_screen_raised (ClutterActor *actor,
                       gboolean      finished,
                       gpointer      data)
{
  ShellScreenShield *self = data;
  gboolean fade_to_black = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (actor), "shell-fade-to-black"));

  if (!finished)   /* GNOME's onComplete: only a finished fade */
    return;

  lock_screen_shown (self, fade_to_black, TRUE);
}

static void
reset_lock_screen (ShellScreenShield *self,
                   gboolean           animate_lock_screen,
                   gboolean           fade_to_black)
{
  /* Only when completely hidden, so the shield doesn't go down if the
   * lock delay fires while the user is dragging */
  if (self->lock_screen_state != LOCK_SCREEN_HIDDEN)
    return;

  clutter_actor_show (self->lock_screen_group);
  self->lock_screen_state = LOCK_SCREEN_SHOWING;

  if (animate_lock_screen)
    {
      g_object_set_data (G_OBJECT (self->lock_dialog_group), "shell-fade-to-black",
                         GINT_TO_POINTER (fade_to_black));
      clutter_actor_remove_all_transitions (self->lock_dialog_group);

      if (shell_ease_use_motion ())
        {
          clutter_actor_set_translation (self->lock_dialog_group, 0, -stage_height (), 0);
          shell_ease_float (self->lock_dialog_group, "translation-y", 0, OVERVIEW_ANIMATION_TIME,
                            CLUTTER_EASE_OUT_QUAD, on_lock_screen_raised, self);
        }
      else
        {
          clutter_actor_set_opacity (self->lock_dialog_group, 0);
          shell_ease_opacity (self->lock_dialog_group, 255, OVERVIEW_ANIMATION_TIME,
                              CLUTTER_EASE_OUT_QUAD, on_lock_screen_raised, self);
        }
    }
  else
    {
      clutter_actor_set_translation (self->lock_dialog_group, 0, 0, 0);
      clutter_actor_set_opacity (self->lock_dialog_group, 255);
      lock_screen_shown (self, fade_to_black, FALSE);
    }

  focus_dialog (self);
}

static void
on_unlock_failed (ShellScreenShield *self)
{
  reset_lock_screen (self, TRUE, FALSE);
}

static gboolean
ensure_unlock_dialog (ShellScreenShield *self,
                      gboolean           allow_cancel)
{
  if (!self->dialog)
    {
      const char *kind = shell_session_mode_get_unlock_dialog (shell_session_mode_get_default ());
      gboolean opened;

      if (g_strcmp0 (kind, "login") == 0)
        {
          ShellLoginDialog *dialog = shell_login_dialog_new (self->lock_dialog_group);

          self->dialog = ST_WIDGET (dialog);
          opened = shell_login_dialog_open (dialog);
        }
      else if (g_strcmp0 (kind, "unlock") == 0)
        {
          ShellUnlockDialog *dialog = shell_unlock_dialog_new (self->lock_dialog_group);

          self->dialog = ST_WIDGET (dialog);
          shell_unlock_dialog_set_auth_blocked (dialog, self->auth_blocked);
          opened = shell_unlock_dialog_open (dialog);
        }
      else
        {
          /* This session mode can't lock */
          shell_screen_shield_deactivate (self, TRUE);
          return FALSE;
        }

      if (!opened)
        {
          /* Can't really happen: we're modal already */
          g_message ("Screen shield: could not open login dialog: failed to acquire grab");
          shell_screen_shield_deactivate (self, TRUE);
          return FALSE;
        }

      g_signal_connect_swapped (self->dialog, "failed", G_CALLBACK (on_unlock_failed), self);
      g_signal_connect_swapped (self->dialog, "wake-up-screen", G_CALLBACK (wake_up_screen), self);
    }

  if (SHELL_IS_UNLOCK_DIALOG (self->dialog))
    shell_unlock_dialog_set_allow_cancel (SHELL_UNLOCK_DIALOG (self->dialog), allow_cancel);
  focus_dialog (self);
  return TRUE;
}

static void
activate_dialog (ShellScreenShield *self)
{
  if (self->is_locked)
    {
      ensure_unlock_dialog (self, TRUE);
      dialog_activate (self);
    }
  else
    {
      shell_screen_shield_deactivate (self, TRUE);
    }
}

/* Deactivating */

static void
complete_deactivate (ClutterActor *actor,
                     gboolean      finished,
                     gpointer      data)
{
  ShellScreenShield *self = data;

  if (!finished)   /* GNOME's onComplete: only a finished fade */
    return;

  if (self->dialog)
    {
      clutter_actor_destroy (CLUTTER_ACTOR (self->dialog));
      self->dialog = NULL;
    }

  clutter_actor_hide (self->actor);

  if (self->became_active_id != 0)
    meta_idle_monitor_remove_watch (self->idle_monitor, self->became_active_id);
  self->became_active_id = 0;
  g_clear_handle_id (&self->lock_timeout_id, g_source_remove);

  self->activation_time = 0;
  set_active (self, FALSE);
  set_locked (self, FALSE);
  shell_global_set_runtime_state (shell_global_get (), LOCKED_STATE_STR, NULL);
}

static void
continue_deactivate (ShellScreenShield *self,
                     gboolean           animate)
{
  hide_lock_screen (self, animate);

  if (g_strcmp0 (shell_session_mode_get_current_mode (shell_session_mode_get_default ()),
                 "unlock-dialog") == 0)
    shell_session_mode_pop_mode (shell_session_mode_get_default (), "unlock-dialog", NULL);

  g_signal_emit (self, signals[WAKE_UP_SCREEN], 0);

  if (self->is_greeter)
    {
      /* Keep the modal, the shield and the dialog, but stop being active
       * so the session resets its idle counter and the screen stops
       * blanking */
      self->activation_time = 0;
      set_active (self, FALSE);
      return;
    }

  if (SHELL_IS_UNLOCK_DIALOG (self->dialog))
    shell_unlock_dialog_pop_modal (SHELL_UNLOCK_DIALOG (self->dialog));

  if (self->grab)
    shell_global_pop_modal (shell_global_get (), self->grab);
  self->grab = NULL;

  shell_lightbox_light_off (self->long_lightbox, 0);
  shell_lightbox_light_off (self->short_lightbox, 0);

  if (shell_ease_use_motion ())
    shell_ease_float (self->lock_dialog_group, "translation-y", -stage_height (),
                      OVERVIEW_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, complete_deactivate, self);
  else
    shell_ease_opacity (self->lock_dialog_group, 0, OVERVIEW_ANIMATION_TIME,
                        CLUTTER_EASE_OUT_QUAD, complete_deactivate, self);
}

static void
continue_deactivate_animated (gpointer data)
{
  continue_deactivate (data, TRUE);
}

static void
continue_deactivate_instantly (gpointer data)
{
  continue_deactivate (data, FALSE);
}

/**
 * shell_screen_shield_deactivate:
 * @self: the shield
 * @animate: whether to slide the shield away
 *
 * Lowers the shield, once the dialog showed its last messages.
 */
void
shell_screen_shield_deactivate (ShellScreenShield *self,
                                gboolean           animate)
{
  /* No unlocking through logind etc. while locked by parental controls */
  if (self->auth_blocked)
    {
      shell_screen_shield_lock (self, FALSE);
      return;
    }

  if (self->dialog)
    dialog_finish (self, animate ? continue_deactivate_animated : continue_deactivate_instantly);
  else
    continue_deactivate (self, animate);
}

/**
 * shell_screen_shield_activate:
 * @self: the shield
 * @animate: whether to slide the shield in
 *
 * Raises the shield.
 *
 * Returns: %FALSE when this session mode has no dialog to raise it with
 */
gboolean
shell_screen_shield_activate (ShellScreenShield *self,
                              gboolean           animate)
{
  if (self->activation_time == 0)
    self->activation_time = g_get_monotonic_time ();

  if (!ensure_unlock_dialog (self, TRUE))
    return FALSE;

  clutter_actor_show (self->actor);

  if (g_strcmp0 (shell_session_mode_get_current_mode (shell_session_mode_get_default ()),
                 "unlock-dialog") != 0)
    {
      self->is_greeter = shell_session_mode_get_is_greeter (shell_session_mode_get_default ());
      if (!self->is_greeter)
        shell_session_mode_push_mode (shell_session_mode_get_default (), "unlock-dialog");
    }

  /* Becoming active (and so ActiveChanged) waits for the lock screen to
   * show, or the settings daemon would blank the screen mid-animation */
  reset_lock_screen (self, animate, TRUE);
  return TRUE;
}

/**
 * shell_screen_shield_lock:
 * @self: the shield
 * @animate: whether to slide the shield in
 *
 * Locks the screen, unless locking is locked down.
 */
void
shell_screen_shield_lock (ShellScreenShield *self,
                          gboolean           animate)
{
  StClipboard *clipboard = st_clipboard_get_default ();
  ActUser *user;
  gboolean lock;

  if (g_settings_get_boolean (self->lock_settings, DISABLE_LOCK_KEY))
    {
      g_message ("Screen shield: screen lock is locked down, not locking");
      return;
    }

  become_modal (self);

  /* Clear the clipboard so its contents can't be pasted into the unlock
   * dialog's password entry and unmasked */
  st_clipboard_set_text (clipboard, ST_CLIPBOARD_TYPE_CLIPBOARD, "");
  st_clipboard_set_text (clipboard, ST_CLIPBOARD_TYPE_PRIMARY, "");

  user = act_user_manager_get_user (act_user_manager_get_default (), g_get_user_name ());

  /* Nothing went up, so nothing is locked */
  if (!shell_screen_shield_activate (self, animate))
    return;

  lock = self->is_greeter || act_user_get_password_mode (user) != ACT_USER_PASSWORD_MODE_NONE;
  set_locked (self, lock);
}

/**
 * shell_screen_shield_show_dialog:
 * @self: the shield
 *
 * Shows the login dialog of the greeter.
 */
void
shell_screen_shield_show_dialog (ShellScreenShield *self)
{
  become_modal (self);
  clutter_actor_show (self->actor);
  self->is_greeter = shell_session_mode_get_is_greeter (shell_session_mode_get_default ());
  self->is_locked = TRUE;
  ensure_unlock_dialog (self, TRUE);
}

static gboolean
lock_later (gpointer data)
{
  shell_screen_shield_lock (data, FALSE);
  return G_SOURCE_REMOVE;
}

/**
 * shell_screen_shield_lock_if_was_locked:
 * @self: the shield
 *
 * Locks again if the previous shell crashed while locked.
 */
void
shell_screen_shield_lock_if_was_locked (ShellScreenShield *self)
{
  g_autoptr (GVariant) was_locked = NULL;

  if (!g_settings_get_boolean (self->settings, LOCK_ENABLED_KEY))
    return;

  was_locked = shell_global_get_runtime_state (shell_global_get (), "b", LOCKED_STATE_STR);
  if (!was_locked)
    return;

  meta_laters_add (shell_global_get_laters (shell_global_get ()),
                   META_LATER_BEFORE_REDRAW, lock_later, self, NULL);
}

/**
 * shell_screen_shield_set_auth_blocked:
 * @self: the shield
 * @blocked: whether parental controls keep the session locked
 */
void
shell_screen_shield_set_auth_blocked (ShellScreenShield *self,
                                      gboolean           blocked)
{
  if (self->auth_blocked == blocked)
    return;

  self->auth_blocked = blocked;
  if (SHELL_IS_UNLOCK_DIALOG (self->dialog))
    shell_unlock_dialog_set_auth_blocked (SHELL_UNLOCK_DIALOG (self->dialog), blocked);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_AUTH_BLOCKED]);
}

/* Outside events */

static void
on_presence_signal (GDBusProxy        *proxy,
                    const char        *sender,
                    const char        *signal_name,
                    GVariant          *parameters,
                    ShellScreenShield *self)
{
  guint status;

  if (!g_str_equal (signal_name, "StatusChanged"))
    return;
  g_variant_get (parameters, "(u)", &status);
  on_status_changed (self, status);
}

static void
on_presence_ready (GObject      *source,
                   GAsyncResult *res,
                   gpointer      data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  g_autoptr (GVariant) status = NULL;
  ShellScreenShield *self;

  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Screen shield: error while reading nitronic-session presence: %s", error->message);
      return;
    }

  self = data;
  self->presence = proxy;
  g_signal_connect (proxy, "g-signal", G_CALLBACK (on_presence_signal), self);

  status = g_dbus_proxy_get_cached_property (proxy, "status");
  if (status)
    on_status_changed (self, g_variant_get_uint32 (status));
}

static void
on_session_signal (GDBusProxy        *proxy,
                   const char        *sender,
                   const char        *signal_name,
                   GVariant          *parameters,
                   ShellScreenShield *self)
{
  if (g_str_equal (signal_name, "Lock"))
    shell_screen_shield_lock (self, FALSE);
  else if (g_str_equal (signal_name, "Unlock"))
    shell_screen_shield_deactivate (self, FALSE);
}

static void
on_login_session (GObject      *source,
                  GAsyncResult *res,
                  gpointer      data)
{
  GDBusProxy *proxy = shell_login_manager_get_current_session_proxy_finish (SHELL_LOGIN_MANAGER (source),
                                                                          res, NULL);
  ShellScreenShield *self = data;

  if (!proxy)
    return;

  self->login_session = proxy;
  g_signal_connect (proxy, "g-signal", G_CALLBACK (on_session_signal), self);
  g_signal_connect_swapped (proxy, "g-properties-changed", G_CALLBACK (sync_inhibitor), self);
  sync_inhibitor (self);
}

static void
on_prepare_for_sleep (ShellLoginManager *manager,
                      gboolean           about_to_suspend,
                      ShellScreenShield *self)
{
  if (about_to_suspend)
    {
      if (self->dialog)
        dialog_cancel (self);
      if (g_settings_get_boolean (self->settings, LOCK_ENABLED_KEY))
        shell_screen_shield_lock (self, TRUE);
    }
  else
    {
      wake_up_screen (self);
    }
}

static void
on_smartcard_inserted (ShellSmartcardManager *manager,
                       GDBusProxy            *token,
                       ShellScreenShield     *self)
{
  if (self->is_locked && shell_smartcard_token_get_used_to_login (token))
    activate_dialog (self);
}

static void
on_credentials (ShellCredentialManager *manager,
                const char             *token,
                ShellScreenShield      *self)
{
  if (self->is_locked)
    activate_dialog (self);
}

/* org.gnome.ScreenSaver */

static void
on_lock_screen_shown_reply (ShellScreenShield *self)
{
  g_autoptr (GPtrArray) invocations = g_steal_pointer (&self->lock_invocations);

  self->lock_invocations = g_ptr_array_new ();
  for (guint i = 0; i < invocations->len; i++)
    g_dbus_method_invocation_return_value (invocations->pdata[i], NULL);
}

static void
handle_saver_method (GDBusConnection       *connection,
                     const char            *sender,
                     const char            *object_path,
                     const char            *interface_name,
                     const char            *method_name,
                     GVariant              *parameters,
                     GDBusMethodInvocation *invocation,
                     gpointer               user_data)
{
  ShellScreenShield *self = user_data;

  if (g_str_equal (method_name, "Lock"))
    {
      /* Locking locked down is refused at once, so callers such as
       * xdg-screensaver don't sit out the D-Bus timeout */
      if (g_settings_get_boolean (self->lock_settings, DISABLE_LOCK_KEY))
        {
          g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR,
                                                         G_DBUS_ERROR_ACCESS_DENIED,
                                                         "Screen locking is disabled");
          return;
        }

      /* The reply waits for "lock-screen-shown", which may come inside the
       * lock call (no animation). When the lock screen was already up, was
       * still lifting, or this session mode has no dialog to lock with, no
       * signal will come: answer now from where locking got to. */
      g_ptr_array_add (self->lock_invocations, invocation);
      shell_screen_shield_lock (self, TRUE);
      if (self->lock_screen_state != LOCK_SCREEN_SHOWING &&
          g_ptr_array_remove_fast (self->lock_invocations, invocation))
        {
          if (self->lock_screen_state == LOCK_SCREEN_SHOWN || self->is_locked)
            g_dbus_method_invocation_return_value (invocation, NULL);
          else
            g_dbus_method_invocation_return_error_literal (invocation, G_DBUS_ERROR,
                                                           G_DBUS_ERROR_FAILED,
                                                           "Could not lock the screen");
        }
    }
  else if (g_str_equal (method_name, "SetActive"))
    {
      gboolean active;

      g_variant_get (parameters, "(b)", &active);
      if (active)
        shell_screen_shield_activate (self, TRUE);
      else
        shell_screen_shield_deactivate (self, FALSE);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else if (g_str_equal (method_name, "GetActive"))
    {
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(b)", self->is_active));
    }
  else if (g_str_equal (method_name, "GetActiveTime"))
    {
      guint32 seconds = self->activation_time > 0
        ? (g_get_monotonic_time () - self->activation_time) / G_USEC_PER_SEC : 0;

      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(u)", seconds));
    }
}

static const GDBusInterfaceVTable saver_vtable = { handle_saver_method, NULL, NULL };

static void
emit_saver_signal (ShellScreenShield *self,
                   const char        *name,
                   GVariant          *parameters)
{
  GDBusConnection *bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);

  if (bus && self->saver_registration)
    g_dbus_connection_emit_signal (bus, NULL, "/org/gnome/ScreenSaver", "org.gnome.ScreenSaver",
                                   name, parameters, NULL);
  else if (parameters)
    g_variant_unref (g_variant_ref_sink (parameters));
  g_clear_object (&bus);
}

static void
on_active_changed (ShellScreenShield *self)
{
  emit_saver_signal (self, "ActiveChanged", g_variant_new ("(b)", self->is_active));
}

static void
on_wake_up_screen (ShellScreenShield *self)
{
  emit_saver_signal (self, "WakeUpScreen", NULL);
}

static void
export_screensaver (ShellScreenShield *self)
{
  g_autoptr (GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  GDBusInterfaceInfo *info = shell_util_lookup_dbus_interface ("org.gnome.ScreenSaver");
  g_autoptr (GError) error = NULL;

  self->lock_invocations = g_ptr_array_new ();
  g_signal_connect (self, "lock-screen-shown", G_CALLBACK (on_lock_screen_shown_reply), NULL);
  g_signal_connect (self, "active-changed", G_CALLBACK (on_active_changed), NULL);
  g_signal_connect (self, "wake-up-screen", G_CALLBACK (on_wake_up_screen), NULL);

  if (!bus || !info)
    return;

  self->saver_registration =
    g_dbus_connection_register_object (bus, "/org/gnome/ScreenSaver", info, &saver_vtable,
                                       self, NULL, &error);
  if (!self->saver_registration)
    {
      g_warning ("Screen shield: failed to export org.gnome.ScreenSaver: %s", error->message);
      return;
    }

  self->saver_name = g_bus_own_name_on_connection (bus, "io.github.bagel55.Nitronic.Shell.ScreenShield",
                                                   G_BUS_NAME_OWNER_FLAGS_NONE,
                                                   NULL, NULL, NULL, NULL);
}

/* Lifetime */

static void
shell_screen_shield_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ShellScreenShield *self = SHELL_SCREEN_SHIELD (object);

  switch (prop_id)
    {
    case PROP_ACTIVE:
      g_value_set_boolean (value, self->is_active);
      break;
    case PROP_LOCKED:
      g_value_set_boolean (value, self->is_locked);
      break;
    case PROP_AUTH_BLOCKED:
      g_value_set_boolean (value, self->auth_blocked);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_screen_shield_set_property (GObject      *object,
                                  guint         prop_id,
                                  const GValue *value,
                                  GParamSpec   *pspec)
{
  switch (prop_id)
    {
    case PROP_AUTH_BLOCKED:
      shell_screen_shield_set_auth_blocked (SHELL_SCREEN_SHIELD (object), g_value_get_boolean (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_screen_shield_finalize (GObject *object)
{
  ShellScreenShield *self = SHELL_SCREEN_SHIELD (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  /* Plain handlers: the logind session proxy is shared through
   * ShellLoginManager and outlives this shield */
  if (self->presence)
    g_signal_handlers_disconnect_by_data (self->presence, self);
  g_clear_object (&self->presence);
  if (self->login_session)
    g_signal_handlers_disconnect_by_data (self->login_session, self);
  g_clear_object (&self->login_session);
  g_clear_object (&self->settings);
  g_clear_object (&self->lock_settings);
  g_clear_object (&self->inhibitor);
  g_clear_object (&self->inhibit_cancellable);
  fail_lock_invocations (self, "The shell is exiting");
  g_clear_pointer (&self->lock_invocations, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_screen_shield_parent_class)->finalize (object);
}

static void
shell_screen_shield_class_init (ShellScreenShieldClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GType type = G_TYPE_FROM_CLASS (klass);

  object_class->get_property = shell_screen_shield_get_property;
  object_class->set_property = shell_screen_shield_set_property;
  object_class->finalize = shell_screen_shield_finalize;

  props[PROP_ACTIVE] =
    g_param_spec_boolean ("active", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_LOCKED] =
    g_param_spec_boolean ("locked", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  /**
   * ShellScreenShield:auth-blocked:
   *
   * Whether parental controls' screen time limit keeps the session
   * locked; the unlock screen then shows a shield instead of the prompt.
   */
  props[PROP_AUTH_BLOCKED] =
    g_param_spec_boolean ("auth-blocked", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[ACTIVE_CHANGED] = g_signal_new ("active-changed", type, G_SIGNAL_RUN_LAST,
                                          0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[WAKE_UP_SCREEN] = g_signal_new ("wake-up-screen", type, G_SIGNAL_RUN_LAST,
                                          0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIG_LOCK_SCREEN_SHOWN] = g_signal_new ("lock-screen-shown", type, G_SIGNAL_RUN_LAST,
                                             0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_screen_shield_init (ShellScreenShield *self)
{
}

/**
 * shell_screen_shield_new:
 *
 * Returns: (transfer full): the screen shield
 */
ShellScreenShield *
shell_screen_shield_new (void)
{
  ShellScreenShield *self = g_object_new (SHELL_TYPE_SCREEN_SHIELD, NULL);
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  graphene_point_t pivot = GRAPHENE_POINT_INIT (0.5f, 0.5f);

  self->cancellable = g_cancellable_new ();
  self->actor = shell_layout_manager_get_screen_shield_group (shell_layout_manager_get_default ());
  self->lock_screen_state = LOCK_SCREEN_HIDDEN;

  self->lock_screen_group = g_object_new (ST_TYPE_WIDGET, "x-expand", TRUE, "y-expand", TRUE,
                                          "reactive", TRUE, "can-focus", TRUE,
                                          "name", "lockScreenGroup", "visible", FALSE, NULL);
  self->lock_dialog_group = g_object_new (ST_TYPE_WIDGET, "x-expand", TRUE, "y-expand", TRUE,
                                          "reactive", TRUE, "can-focus", TRUE,
                                          "pivot-point", &pivot,
                                          "name", "lockDialogGroup", NULL);
  clutter_actor_add_child (self->actor, self->lock_screen_group);
  clutter_actor_add_child (self->actor, self->lock_dialog_group);

  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface ("org.gnome.SessionManager.Presence"),
                            "org.gnome.SessionManager", "/org/gnome/SessionManager/Presence",
                            "org.gnome.SessionManager.Presence", self->cancellable,
                            on_presence_ready, self);

  export_screensaver (self);

  g_signal_connect (shell_smartcard_manager_get_default (), "smartcard-inserted",
                    G_CALLBACK (on_smartcard_inserted), self);
  g_signal_connect (shell_credential_manager_get_ovirt (), "user-authenticated",
                    G_CALLBACK (on_credentials), self);
  g_signal_connect (shell_login_manager_get_default (), "prepare-for-sleep",
                    G_CALLBACK (on_prepare_for_sleep), self);
  shell_login_manager_get_current_session_proxy (shell_login_manager_get_default (),
                                                 self->cancellable, on_login_session, self);

  self->settings = g_settings_new (SCREENSAVER_SCHEMA);
  g_signal_connect_swapped (self->settings, "changed::" LOCK_ENABLED_KEY,
                            G_CALLBACK (sync_inhibitor), self);
  self->lock_settings = g_settings_new (LOCKDOWN_SCHEMA);
  g_signal_connect_swapped (self->lock_settings, "changed::" DISABLE_LOCK_KEY,
                            G_CALLBACK (sync_inhibitor), self);

  /* The long lightbox fades slowly from session to idle; the short one
   * quickly to black when locking by hand */
  self->long_lightbox = shell_lightbox_new (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), TRUE, 1, FALSE);
  g_signal_connect_swapped (self->long_lightbox, "notify::active", G_CALLBACK (on_long_lightbox), self);
  self->short_lightbox = shell_lightbox_new (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), TRUE, 1, FALSE);
  g_signal_connect_swapped (self->short_lightbox, "notify::active", G_CALLBACK (on_short_lightbox), self);

  self->idle_monitor = meta_backend_get_core_idle_monitor (backend);
  self->cursor_tracker = meta_backend_get_cursor_tracker (backend);

  self->motion_listener = clutter_motion_controller_new ();
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->motion_listener), FALSE);
  g_signal_connect_swapped (self->motion_listener, "motion", G_CALLBACK (show_pointer), self);
  clutter_actor_add_action (self->lock_dialog_group, self->motion_listener);

  sync_inhibitor (self);
  return self;
}
