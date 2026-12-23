/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Monitors coming and going under the lock screen, as screens sleeping and
 * waking while the desktop is locked do: a monitor plugged under the clock,
 * then with the password prompt up, the primary moved to it, its scale
 * changed, the primary itself unplugged, and two monitors plugged and
 * unplugged together. After each step the shield must cover the whole
 * screen, the unlock dialog must have one background on each monitor and
 * none left for a removed one, and the prompt must sit on the primary with
 * key focus in its entry, keeping what was typed and taking the next key.
 * Once unlocked, nothing of the lock screen may be left on the stage. Space
 * raises the prompt without being typed into it, while any other key raises
 * it and is typed: the test locks again and checks a letter lands.
 *
 * The headless shell makes no shield of its own (no logind session or GDM
 * at startup), so the test makes one, as screenSaverLock does; the fake GDM
 * (test-gdm.h) opens the reauthentication channel and asks for the password,
 * so the prompt shows its entry as on a real session. */
#include "shell-auth-prompt.h"
#include "shell-auth-services.h"
#include "shell-lock-dialogs.h"
#include "shell-main.h"
#include "shell-screen-shield.h"
#include "shell-user-verifier.h"
#include "test-gdm.h"
#include "test-monitors.h"
#include "test-stage.h"

G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  g_autoptr (GSettings) login_screen = g_settings_new (SHELL_LOGIN_SCREEN_SCHEMA);

  /* As the NixOS module sets it: no gdm-switchable-auth PAM service. The
   * unlock dialog reads the greeter's settings too */
  g_settings_set_boolean (login_screen, SWITCHABLE_AUTHENTICATION_KEY, FALSE);
}

static ClutterActor *stage;
static ShellScreenShield *shield;
static ClutterVirtualInputDevice *keyboard;
static GDBusConnection *bus;
static GString *typed;

/* The prompt's entry has key focus and is waiting for a password */
static gboolean
prompt_focused (gpointer data)
{
  ClutterActor *prompt = test_stage_find_type (stage, SHELL_TYPE_AUTH_PROMPT);

  return prompt && test_stage_focused_entry (prompt);
}

/* @entry holds everything typed so far */
static gboolean
entry_holds_typed (gpointer entry)
{
  return g_strcmp0 (clutter_text_get_text (CLUTTER_TEXT (entry)), typed->str) == 0;
}

/* The lock screen as it should be on the current monitors; with @prompt, the
 * password prompt too, and a key typed into it lands */
static gboolean
check_lock (const char *step, gboolean prompt, GError **error)
{
  MetaDisplay *display = test_monitors_display ();
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  ClutterActor *group = shell_layout_manager_get_screen_shield_group (layout);
  int n = meta_display_get_n_monitors (display);
  int primary = meta_display_get_primary_monitor (display);
  g_autoptr (GPtrArray) backgrounds = g_ptr_array_new ();
  MtkRectangle geometry;
  graphene_rect_t extents;

  if (!test_stage_shield_locked (shield))
    return test_fail (error, "%s: the screen is no longer locked", step);
  if (!clutter_actor_is_mapped (group))
    return test_fail (error, "%s: the shield is not shown", step);
  if (!shell_automation_wait_for (test_stage_laid_out, group, 5000))
    return test_fail (error, "%s: the shield was never laid out", step);
  clutter_actor_get_transformed_extents (group, &extents);
  if ((int) extents.origin.x != 0 || (int) extents.origin.y != 0 ||
      (int) extents.size.width != shell_global_get_screen_width (shell_global_get ()) ||
      (int) extents.size.height != shell_global_get_screen_height (shell_global_get ()))
    return test_fail (error, "%s: the shield covers %g,%g %gx%g of a %dx%d screen", step,
                      extents.origin.x, extents.origin.y, extents.size.width, extents.size.height,
                      shell_global_get_screen_width (shell_global_get ()),
                      shell_global_get_screen_height (shell_global_get ()));

  test_stage_collect_style_class (stage, "screen-shield-background", backgrounds);
  if ((int) backgrounds->len != n)
    return test_fail (error, "%s: %u lock screen backgrounds for %d monitors", step, backgrounds->len, n);
  for (guint j = 0; j < backgrounds->len; j++)
    if (clutter_actor_is_mapped (backgrounds->pdata[j]) &&
        !shell_automation_wait_for (test_stage_laid_out, backgrounds->pdata[j], 5000))
      return test_fail (error, "%s: a lock screen background was never laid out", step);
  for (int i = 0; i < n; i++)
    {
      gboolean covered = FALSE;

      meta_display_get_monitor_geometry (display, i, &geometry);
      for (guint j = 0; j < backgrounds->len && !covered; j++)
        {
          covered = clutter_actor_is_mapped (backgrounds->pdata[j]) &&
                    test_stage_covers (backgrounds->pdata[j], &geometry);
        }
      if (!covered)
        return test_fail (error, "%s: no lock screen background covers monitor %d (%d,%d %dx%d)", step,
                          i, geometry.x, geometry.y, geometry.width, geometry.height);
    }

  if (prompt)
    {
      ClutterActor *focus;
      guint keyval = 'a' + typed->len;

      if (!shell_automation_wait_for (prompt_focused, NULL, 5000))
        return test_fail (error, "%s: the password entry lost key focus", step);
      /* The entry, not the whole prompt: the prompt's stack is as tall as
       * GNOME's and overflows a 960x540 logical monitor the same way */
      focus = clutter_stage_get_key_focus (CLUTTER_STAGE (stage));
      /* The entry shows when GDM's question lands, which can be the idle
       * before the check: it has no allocation until the next frame */
      if (!shell_automation_wait_for (test_stage_laid_out, focus, 5000))
        return test_fail (error, "%s: the password entry was never laid out", step);
      meta_display_get_monitor_geometry (display, primary, &geometry);
      clutter_actor_get_transformed_extents (focus, &extents);
      if (!test_stage_rect_contains (&geometry, &extents))
        return test_fail (error, "%s: the password entry at %g,%g %gx%g is off the primary (%d,%d %dx%d)",
                          step, extents.origin.x, extents.origin.y, extents.size.width, extents.size.height,
                          geometry.x, geometry.y, geometry.width, geometry.height);
      if (g_strcmp0 (clutter_text_get_text (CLUTTER_TEXT (focus)), typed->str) != 0)
        return test_fail (error, "%s: the entry holds \"%s\", not the \"%s\" typed", step,
                          clutter_text_get_text (CLUTTER_TEXT (focus)), typed->str);
      test_stage_key_tap (keyboard, keyval);
      g_string_append_c (typed, keyval);
      /* The key crosses the input thread: on a loaded machine it can land
       * after the tap's landing time */
      if (!shell_automation_wait_for (entry_holds_typed, focus, 5000))
        return test_fail (error, "%s: a key typed into the entry left \"%s\", not \"%s\"", step,
                          clutter_text_get_text (CLUTTER_TEXT (focus)), typed->str);
    }
  return TRUE;
}

static gboolean
plug (MetaVirtualMonitor **monitor, int width, int height, int n_after, const char *step,
      gboolean prompt, GError **error)
{
  *monitor = test_monitors_add (width, height, error);
  return *monitor && test_monitors_wait (n_after, step, error) && check_lock (step, prompt, error);
}

static gboolean
unplug (MetaVirtualMonitor **monitor, int n_after, const char *step, gboolean prompt, GError **error)
{
  test_monitors_remove (monitor);
  return test_monitors_wait (n_after, step, error) && check_lock (step, prompt, error);
}

/* Unplugged in nitronic_shell_test_run () whatever happened */
static MetaVirtualMonitor *b, *c, *d;

static gboolean
walk (GError **error)
{
  g_autoptr (GPtrArray) left = g_ptr_array_new ();
  ClutterText *entry;

  shell_screen_shield_lock (shield, FALSE);
  if (!shell_automation_wait_for (test_stage_shield_locked, shield, 5000))
    return test_fail (error, "the screen did not lock");
  if (!test_monitors_settle (error) || !check_lock ("locked", FALSE, error))
    return FALSE;

  if (!plug (&b, 1920, 1080, 2, "monitor plugged under the clock", FALSE, error))
    return FALSE;

  /* Space raises the prompt and, as in GNOME, isn't typed into it; the
   * fake GDM asks for the password */
  test_stage_key_tap (keyboard, CLUTTER_KEY_space);
  if (!shell_automation_wait_for (prompt_focused, NULL, 10000))
    return test_fail (error, "a key on the lock screen brought up no password entry");
  if (!test_monitors_settle (error) || !check_lock ("prompt up on two monitors", TRUE, error))
    return FALSE;

  if (!test_monitors_apply_config (bus, 1, -1, 1.0, error))
    return FALSE;
  if (!shell_automation_wait_for (test_monitors_primary_is, GINT_TO_POINTER (1), 5000))
    return test_fail (error, "the primary did not move to the plugged monitor");
  if (!test_monitors_settle (error) || !check_lock ("primary moved", TRUE, error))
    return FALSE;

  if (!test_monitors_apply_config (bus, 1, 1, 2.0, error))
    return FALSE;
  if (!shell_automation_wait_for (test_monitors_scale_is_2, GINT_TO_POINTER (1), 5000))
    return test_fail (error, "the primary's scale did not change to 2");
  if (!test_monitors_settle (error) || !check_lock ("primary scaled", TRUE, error))
    return FALSE;

  if (!unplug (&b, 1, "primary unplugged", TRUE, error))
    return FALSE;

  c = test_monitors_add (1024, 768, error);
  d = c ? test_monitors_add (800, 600, error) : NULL;
  if (!d || !test_monitors_wait (3, "two monitors plugged", error) ||
      !check_lock ("two monitors plugged", TRUE, error))
    return FALSE;
  test_monitors_remove (&c);
  if (!unplug (&d, 1, "two monitors unplugged", TRUE, error))
    return FALSE;

  /* Unlocked: nothing of the lock screen stays behind */
  shell_screen_shield_deactivate (shield, FALSE);
  if (!shell_automation_wait_for (test_stage_shield_unlocked, shield, 5000))
    return test_fail (error, "the screen stayed locked after deactivating the shield");
  if (!test_monitors_settle (error))
    return FALSE;
  test_stage_collect_style_class (stage, "screen-shield-background", left);
  if (left->len)
    return test_fail (error, "%u lock screen backgrounds left after unlocking", left->len);
  if (test_stage_find_type (stage, SHELL_TYPE_UNLOCK_DIALOG))
    return test_fail (error, "the unlock dialog outlived the unlock");
  if (clutter_actor_is_visible (shell_layout_manager_get_screen_shield_group (shell_layout_manager_get_default ())))
    return test_fail (error, "the shield is still shown after unlocking");

  /* Locked again, a letter on the clock raises the prompt and is typed */
  shell_screen_shield_lock (shield, FALSE);
  if (!shell_automation_wait_for (test_stage_shield_locked, shield, 5000))
    return test_fail (error, "the screen did not lock again");
  if (!test_monitors_settle (error))
    return FALSE;
  test_stage_key_tap (keyboard, CLUTTER_KEY_x);
  if (!shell_automation_wait_for (prompt_focused, NULL, 10000))
    return test_fail (error, "a letter on the lock screen brought up no password entry");
  entry = test_stage_focused_entry (test_stage_find_type (stage, SHELL_TYPE_AUTH_PROMPT));
  if (g_strcmp0 (clutter_text_get_text (entry), "x") != 0)
    return test_fail (error, "the letter that raised the prompt left \"%s\" in the entry, not \"x\"",
                      clutter_text_get_text (entry));
  shell_screen_shield_deactivate (shield, FALSE);
  if (!shell_automation_wait_for (test_stage_shield_unlocked, shield, 5000))
    return test_fail (error, "the screen stayed locked after deactivating the shield again");
  return TRUE;
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  g_autoptr (ClutterVirtualInputDevice) device = NULL;
  gboolean ok;

  stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  device = clutter_seat_create_virtual_device (
    clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (stage))),
    CLUTTER_KEYBOARD_DEVICE);
  keyboard = device;
  typed = g_string_new (NULL);
  shell_automation_wait_leisure ();

  shield = shell_main_get_screen_shield ();
  if (!shield)
    shield = shell_screen_shield_new ();

  ok = test_gdm_start (error) && (bus = test_dbus_connect (error)) && walk (error);
  if (!ok && test_stage_shield_locked (shield))
    shell_screen_shield_deactivate (shield, FALSE);
  shell_automation_wait_for (test_stage_shield_unlocked, shield, 5000);

  g_clear_object (&b);
  g_clear_object (&c);
  g_clear_object (&d);
  test_gdm_stop ();
  if (bus)
    g_dbus_connection_close_sync (bus, NULL, NULL);
  g_clear_object (&bus);
  g_string_free (typed, TRUE);
  return ok;
}
