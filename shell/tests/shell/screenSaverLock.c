/* SPDX-License-Identifier: GPL-2.0-or-later */
/* org.gnome.ScreenSaver's Lock answers as soon as there is an answer:
 * refused at once when lockdown disables locking, and at once when the lock
 * screen is already up, where it used to leave the caller (xdg-screensaver,
 * apps' lock buttons) waiting out the D-Bus timeout for a "lock-screen-shown"
 * that never came.
 *
 * Then the unlock dialog's Switch User: the jump to the login screen belongs
 * to the prompt it cancels, never to the dialog. It used to set a flag on the
 * dialog that nothing cleared, so every later prompt's end (Escape, the idle
 * timeout, even a right password) sent the user to the greeter. The jump
 * itself (libgdm through logind) can't be seen headless; the test checks the
 * prompts carry it only where they should.
 *
 * Then two ways the lock screen goes away before it finished showing up:
 * - an outside unlock (logind's Unlock, ScreenSaver's SetActive(false)) while
 *   a prompt's message is still showing waits for the message, and
 *   cancelling the prompt (Escape) then ends the message queue from inside
 *   the verifier's reset; the dialog, prompt and verifier went down inside
 *   that call and it wrote to freed memory. The test checks the shield is
 *   still up as the cancel returns.
 * - an unlock while the lock screen still slides in: a Lock call waiting for
 *   it to show was never answered, and sat out the D-Bus timeout.
 *
 * The headless shell makes no shield of its own (no logind session or GDM to
 * unlock with), so the test makes one, as the shell's startup would, and keeps
 * it for the run as the shell keeps its own. */
#include <clutter/clutter.h>

#include "shell-auth-prompt.h"
#include "shell-global.h"
#include "shell-lock-dialogs.h"
#include "shell-main.h"
#include "shell-screen-shield.h"
#include "st.h"
#include "test-dbus.h"

#define SHIELD_NAME "io.github.bagel55.Nitronic.Shell.ScreenShield"
#define SAVER_PATH "/org/gnome/ScreenSaver"
#define SAVER_IFACE "org.gnome.ScreenSaver"

/* Plenty for a reply the shell sends from the call's own handler, far short
 * of the D-Bus timeout a lost reply sits out */
#define PROMPT_REPLY_MS 3000

#define KEY_LANDING_MS 100

/* The unlock dialog's 300 ms crossfade slowed to 9 s, far longer than
 * virtual input takes to land even under the sanitizers */
#define SLOW_DOWN 30
#define SLOWED_FADE_MS (300 * SLOW_DOWN)

static ShellScreenShield *shield;
static ClutterVirtualInputDevice *keyboard;

static void
key_tap (guint keyval)
{
  guint64 now = g_get_monotonic_time ();

  clutter_virtual_input_device_notify_keyval (keyboard, now, keyval, CLUTTER_KEY_STATE_PRESSED);
  clutter_virtual_input_device_notify_keyval (keyboard, now + 1, keyval, CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (KEY_LANDING_MS);
}

/* Calls Lock and fails unless the reply (or error, when @expected_error is
 * not 0) comes within PROMPT_REPLY_MS */
static gboolean
lock_answers_promptly (GDBusConnection *bus, int expected_error, const char *what, GError **error)
{
  TestDBusCall *call = test_dbus_begin (bus, SHIELD_NAME, SAVER_PATH, SAVER_IFACE, "Lock", NULL);
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) call_error = NULL;

  if (!shell_automation_wait_for (test_dbus_call_done, call, PROMPT_REPLY_MS))
    /* The reply still lands on @call later: leak it rather than free it under the callback */
    return test_fail (error, "Lock %s got no reply within %d ms", what, PROMPT_REPLY_MS);

  reply = test_dbus_finish (call, "Lock", &call_error);
  if (expected_error)
    {
      if (reply)
        return test_fail (error, "Lock %s succeeded where it should be refused", what);
      if (!g_error_matches (call_error, G_DBUS_ERROR, expected_error))
        return test_fail (error, "Lock %s failed with \"%s\", not the expected error", what,
                          call_error->message);
    }
  else if (!reply)
    {
      return test_fail (error, "Lock %s failed: %s", what, call_error->message);
    }
  return TRUE;
}

static gboolean
shield_locked (gpointer data)
{
  gboolean locked;

  g_object_get (shield, "locked", &locked, NULL);
  return locked;
}

static gboolean
shield_unlocked (gpointer data)
{
  return !shield_locked (data);
}

static ClutterActor *
find_actor_of_type (ClutterActor *root, GType type)
{
  ClutterActor *child;

  if (G_TYPE_CHECK_INSTANCE_TYPE (root, type))
    return root;
  for (child = clutter_actor_get_first_child (root); child; child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *found = find_actor_of_type (child, type);

      if (found)
        return found;
    }
  return NULL;
}

static ClutterActor *
find_switch_user_button (ClutterActor *root)
{
  ClutterActor *child;

  if (ST_IS_WIDGET (root) && st_widget_has_style_class_name (ST_WIDGET (root), "switch-user-button"))
    return root;
  for (child = clutter_actor_get_first_child (root); child; child = clutter_actor_get_next_sibling (child))
    {
      ClutterActor *found = find_switch_user_button (child);

      if (found)
        return found;
    }
  return NULL;
}

typedef struct
{
  ClutterActor *dialog;
  GType prompt_type;
} PromptWait;

static ClutterActor *
current_prompt (PromptWait *wait)
{
  return find_actor_of_type (wait->dialog, wait->prompt_type);
}

static gboolean
prompt_exists (gpointer data)
{
  return current_prompt (data) != NULL;
}

static gboolean
prompt_gone (gpointer data)
{
  return current_prompt (data) == NULL;
}

/* How many "destroy" handlers @prompt carries (matching @data with
 * G_SIGNAL_MATCH_DATA): GLib counts them only by blocking them */
static guint
n_destroy_handlers (ClutterActor *prompt, gpointer data, GSignalMatchType match)
{
  guint id = g_signal_lookup ("destroy", CLUTTER_TYPE_ACTOR);
  guint n = g_signal_handlers_block_matched (prompt, G_SIGNAL_MATCH_ID | match, id, 0, NULL, NULL, data);

  g_signal_handlers_unblock_matched (prompt, G_SIGNAL_MATCH_ID | match, id, 0, NULL, NULL, data);
  return n;
}

static guint disarmed_count;

/* The prompt in @data is gone, or carries only @disarmed_count destroy handlers */
static gboolean
prompt_disarmed_or_gone (gpointer data)
{
  ClutterActor *prompt = current_prompt (data);

  return !prompt || n_destroy_handlers (prompt, NULL, 0) == disarmed_count;
}

/* Brings up a fresh prompt on the unlock dialog by a key, as a user does */
static ClutterActor *
raise_prompt (PromptWait *wait, GError **error)
{
  key_tap (CLUTTER_KEY_space);
  if (!shell_automation_wait_for (prompt_exists, wait, 5000))
    return test_fail (error, "a key on the lock screen brought up no prompt"), NULL;
  return current_prompt (wait);
}

static gboolean
find_label_text (ClutterActor *root, const char *text)
{
  ClutterActor *child;

  if (ST_IS_LABEL (root) && clutter_actor_is_mapped (root) &&
      g_strcmp0 (st_label_get_text (ST_LABEL (root)), text) == 0)
    return TRUE;
  for (child = clutter_actor_get_first_child (root); child; child = clutter_actor_get_next_sibling (child))
    if (find_label_text (child, text))
      return TRUE;
  return FALSE;
}

/* The headless session has no GDM: a prompt's verifier fails to start and
 * shows this for USER_READ_TIME_MIN (2 s) */
static gboolean
prompt_message_showing (gpointer data)
{
  return find_label_text (data, "Authentication error");
}

static gboolean
test_unlock_during_message (GError **error)
{
  PromptWait wait = { NULL, SHELL_TYPE_AUTH_PROMPT };

  wait.dialog = find_actor_of_type (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())),
                                    SHELL_TYPE_UNLOCK_DIALOG);
  if (!wait.dialog)
    return test_fail (error, "the locked shield has no unlock dialog");
  if (!raise_prompt (&wait, error))
    return FALSE;
  if (!shell_automation_wait_for (prompt_message_showing, wait.dialog, 5000))
    return test_fail (error, "the prompt showed no message from its verifier");

  /* Unlocked from outside: the shield waits for the message to be read */
  shell_screen_shield_deactivate (shield, FALSE);
  if (!shield_locked (NULL))
    return test_fail (error, "the shield went down without waiting for the prompt's message, "
                      "so nothing here was tested");

  /* Cancelling ends the wait from inside the prompt's reset. Called here
   * rather than by a key, so the check below runs as the call returns:
   * with animations off, a shield that tore down inside the reset has
   * already unlocked and freed the dialog the reset still uses */
  shell_unlock_dialog_cancel (SHELL_UNLOCK_DIALOG (wait.dialog));
  if (!shield_locked (NULL))
    return test_fail (error, "the shield went down inside the prompt's cancel");
  if (find_actor_of_type (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())),
                          SHELL_TYPE_UNLOCK_DIALOG) != wait.dialog)
    return test_fail (error, "the unlock dialog was destroyed inside the prompt's cancel");
  if (!shell_automation_wait_for (shield_unlocked, NULL, 5000))
    return test_fail (error, "the screen stayed locked after an outside unlock");
  return TRUE;
}

/* Lock, and the lock screen lifted again while it still slides in: the call
 * hears so at once */
static gboolean
test_unlock_during_raise (GDBusConnection *bus, GError **error)
{
  StSettings *settings = st_settings_get ();
  TestDBusCall *call;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) call_error = NULL;
  gboolean lifted = FALSE, ok = FALSE, answered;
  double slow_down;

  if (!st_settings_get_enable_animations (settings))
    {
      st_settings_uninhibit_animations (settings);
      lifted = TRUE;
    }
  slow_down = st_settings_get_slow_down_factor (settings);
  st_settings_set_slow_down_factor (settings, SLOW_DOWN);

  call = test_dbus_begin (bus, SHIELD_NAME, SAVER_PATH, SAVER_IFACE, "Lock", NULL);
  if (!shell_automation_wait_for (shield_locked, NULL, 5000))
    {
      test_fail (error, "Lock with animations on did not lock");
      goto out;
    }
  /* The slide takes 7.5 s slowed; the call waits for it */
  shell_automation_sleep (500);
  if (test_dbus_call_done (call))
    {
      test_fail (error, "Lock answered before the lock screen showed, so nothing here was tested");
      goto out;
    }

  shell_screen_shield_deactivate (shield, FALSE);
  answered = shell_automation_wait_for (test_dbus_call_done, call, PROMPT_REPLY_MS);
  if (!answered)
    {
      /* The reply still lands on @call later: leak it rather than free it */
      test_fail (error, "Lock got no reply within %d ms when the lock screen was lifted mid-slide",
                 PROMPT_REPLY_MS);
      goto out;
    }
  reply = test_dbus_finish (call, "Lock", &call_error);
  if (reply)
    {
      test_fail (error, "Lock succeeded though the screen was unlocked before it showed");
      goto out;
    }
  if (!g_error_matches (call_error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED))
    {
      test_fail (error, "Lock lifted mid-slide failed with \"%s\", not the expected error",
                 call_error->message);
      goto out;
    }
  ok = TRUE;

out:
  st_settings_set_slow_down_factor (settings, slow_down);
  if (lifted)
    st_settings_inhibit_animations (settings);
  if (!shell_automation_wait_for (shield_unlocked, NULL, 2 * SLOWED_FADE_MS) && ok)
    ok = test_fail (error, "the screen stayed locked after deactivating mid-slide");
  return ok;
}

static gboolean
test_switch_user (GError **error)
{
  StSettings *settings = st_settings_get ();
  PromptWait wait = { NULL, SHELL_TYPE_AUTH_PROMPT };
  g_autoptr (ClutterVirtualInputDevice) pointer = NULL;
  ClutterActor *prompt, *button;
  gboolean lifted = FALSE, ok = FALSE;
  double slow_down;
  guint baseline;

  wait.dialog = find_actor_of_type (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())),
                                    SHELL_TYPE_UNLOCK_DIALOG);
  if (!wait.dialog)
    return test_fail (error, "the locked shield has no unlock dialog");
  button = find_switch_user_button (wait.dialog);
  if (!button)
    return test_fail (error, "the unlock dialog has no Switch User button");

  prompt = raise_prompt (&wait, error);
  if (!prompt)
    return FALSE;

  /* The pointer that scrolls back later, settled over the dialog first */
  pointer = clutter_seat_create_virtual_device (
    clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (wait.dialog))),
    CLUTTER_POINTER_DEVICE);
  clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), 640, 360);
  shell_automation_sleep (5 * KEY_LANDING_MS);

  /* Nothing on a fresh prompt reaches back to the dialog when it ends: the
   * dialog-wide jump flag's handler was one of these */
  if (n_destroy_handlers (prompt, wait.dialog, G_SIGNAL_MATCH_DATA) != 0)
    return test_fail (error, "a fresh prompt runs a dialog handler when it is destroyed");
  baseline = disarmed_count = n_destroy_handlers (prompt, NULL, 0);

  /* The crossfade back to the clock has to take time for a prompt to be
   * brought back in it: lift the headless session's animation inhibit, and
   * slow it so virtual input lands well inside it */
  if (!st_settings_get_enable_animations (settings))
    {
      st_settings_uninhibit_animations (settings);
      lifted = TRUE;
    }
  slow_down = st_settings_get_slow_down_factor (settings);
  st_settings_set_slow_down_factor (settings, SLOW_DOWN);

  /* Switch User, then back to the prompt before the crossfade ends: the
   * user changed their mind, so the prompt is kept and no longer jumps */
  g_signal_emit_by_name (button, "clicked", 1);
  if (current_prompt (&wait) != prompt)
    {
      test_fail (error, "Switch User destroyed the prompt before the clock faded in");
      goto out;
    }
  if (n_destroy_handlers (prompt, NULL, 0) != baseline + 1)
    {
      test_fail (error, "Switch User did not tie the jump to its prompt (%u destroy handlers, %u before)",
                 n_destroy_handlers (prompt, NULL, 0), baseline);
      goto out;
    }
  /* Scroll down until the prompt is disarmed. Each notch follows a motion,
   * since a still pointer's scroll is lost once the page under it changed;
   * notches are also lost while a loaded input thread catches up, and a
   * repeat only shows the prompt again */
  for (int i = 0; i < 20 && !prompt_disarmed_or_gone (&wait); i++)
    {
      clutter_virtual_input_device_notify_absolute_motion (pointer, g_get_monotonic_time (), 640 + i % 2, 360);
      clutter_virtual_input_device_notify_discrete_scroll (pointer, g_get_monotonic_time (),
                                                           CLUTTER_SCROLL_DOWN, CLUTTER_SCROLL_SOURCE_WHEEL);
      shell_automation_wait_for (prompt_disarmed_or_gone, &wait, 2 * KEY_LANDING_MS);
    }
  /* Bringing the prompt back disarms it; then, past the rest of the
   * crossfade, the prompt is still there (the dialog went back to it) */
  if (!prompt_disarmed_or_gone (&wait))
    {
      test_fail (error, "a prompt brought back after Switch User would still switch when it ends");
      goto out;
    }
  shell_automation_sleep (SLOWED_FADE_MS + 1000);
  if (current_prompt (&wait) != prompt || n_destroy_handlers (prompt, NULL, 0) != baseline)
    {
      test_fail (error, "scrolling back during the crossfade did not keep the prompt (%s)",
                 current_prompt (&wait) != prompt ? "it was replaced or destroyed" : "it is armed again");
      goto out;
    }

  /* Switch User through to the end: its prompt goes once the clock is in */
  g_signal_emit_by_name (button, "clicked", 1);
  if (!shell_automation_wait_for (prompt_gone, &wait, 2 * SLOWED_FADE_MS))
    {
      test_fail (error, "the prompt Switch User cancelled was never destroyed");
      goto out;
    }

  /* Back in this session (Ctrl+Alt+Fn): the next prompt is a plain one */
  prompt = raise_prompt (&wait, error);
  if (!prompt)
    goto out;
  if (n_destroy_handlers (prompt, NULL, 0) != baseline ||
      n_destroy_handlers (prompt, wait.dialog, G_SIGNAL_MATCH_DATA) != 0)
    {
      test_fail (error, "the prompt after a Switch User would switch again when it ends");
      goto out;
    }
  ok = TRUE;

out:
  st_settings_set_slow_down_factor (settings, slow_down);
  if (lifted)
    st_settings_inhibit_animations (settings);
  return ok;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterSeat *seat = clutter_backend_get_default_seat (
    clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())))));
  g_autoptr (ClutterVirtualInputDevice) device = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);
  g_autoptr (GSettings) lockdown = g_settings_new ("org.gnome.desktop.lockdown");
  g_autoptr (GDBusConnection) bus = NULL;
  gboolean ok;

  keyboard = device;
  shell_automation_wait_leisure ();

  shield = shell_main_get_screen_shield ();
  if (!shield)
    shield = shell_screen_shield_new ();

  bus = test_dbus_connect (error);
  if (!bus)
    return FALSE;
  if (!test_dbus_wait_owner (bus, SHIELD_NAME, TRUE, 5000))
    return test_fail (error, "the shield never took its bus name");

  /* Locked down: refused at once, and nothing locks */
  g_settings_set_boolean (lockdown, "disable-lock-screen", TRUE);
  ok = lock_answers_promptly (bus, G_DBUS_ERROR_ACCESS_DENIED, "with locking disabled", error);
  g_settings_set_boolean (lockdown, "disable-lock-screen", FALSE);
  if (!ok)
    return FALSE;
  if (shield_locked (NULL))
    return test_fail (error, "Lock locked the screen with locking disabled");

  /* The first Lock answers once the lock screen is up; a second, with it
   * already up, answers at once */
  if (!lock_answers_promptly (bus, 0, "from an unlocked session", error))
    return FALSE;
  if (!shell_automation_wait_for (shield_locked, NULL, 5000))
    return test_fail (error, "Lock answered but the screen did not lock");
  if (!lock_answers_promptly (bus, 0, "with the lock screen already up", error))
    return FALSE;

  ok = test_switch_user (error);
  if (ok)
    ok = test_unlock_during_message (error);
  else
    shell_screen_shield_deactivate (shield, FALSE);
  if (!shell_automation_wait_for (shield_unlocked, NULL, 5000) && ok)
    ok = test_fail (error, "the screen stayed locked after deactivating the shield");

  if (ok)
    ok = test_unlock_during_raise (bus, error);

  g_dbus_connection_close_sync (bus, NULL, NULL);
  return ok;
}
