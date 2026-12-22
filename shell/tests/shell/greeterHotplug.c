/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Monitors coming and going under the login screen, as a docked laptop's
 * screens do while the greeter waits: a monitor plugged under the username
 * prompt, then with the password prompt up, the primary moved to it, its
 * scale changed, the primary itself unplugged, and two monitors plugged and
 * unplugged together. After each step the shield must cover the whole
 * screen, the login dialog must fill the primary and only it, and the
 * prompt's entry must sit on the primary with key focus, keeping what was
 * typed and taking the next key.
 *
 * Run with --mode gdm. The headless shell makes no shield (no logind seat),
 * so the test makes one before startup and shows its dialog when startup is
 * prepared, as the greeter's startup does, so the dialog sees startup
 * complete and the user list setting as on a real greeter;
 * the fake GDM (test-gdm.h) answers the greeter's session and asks for the
 * username and password. AccountsService has no users here, so the list is
 * turned off and the dialog asks for a username, as with disable-user-list. */
#include "shell-lock-dialogs.h"
#include "shell-main.h"
#include "shell-auth-services.h"
#include "shell-user-verifier.h"
#include "shell-screen-shield.h"
#include "shell-session-mode.h"
#include "test-gdm.h"
#include "test-monitors.h"
#include "test-stage.h"

static ClutterActor *stage;
static ClutterVirtualInputDevice *keyboard;
static GDBusConnection *bus;
static GString *typed;
static ShellScreenShield *shield;
static gboolean shown;

static void
on_startup_prepared (void)
{
  shell_screen_shield_show_dialog (shield);
  shown = TRUE;
}

/* After initialize_ui, before the layout manager prepares startup */
static gboolean
make_shield (gpointer data)
{
  shield = shell_main_get_screen_shield ();
  if (!shield)
    shield = shell_screen_shield_new ();
  g_signal_connect (shell_layout_manager_get_default (), "startup-prepared",
                    G_CALLBACK (on_startup_prepared), NULL);
  return G_SOURCE_REMOVE;
}

G_MODULE_EXPORT void
nitronic_shell_test_init (void)
{
  g_autoptr (GSettings) login_screen = g_settings_new (SHELL_LOGIN_SCREEN_SCHEMA);

  /* The dialog's GDM client calls GDM synchronously at once */
  test_gdm_start_early ();
  g_settings_set_boolean (login_screen, "disable-user-list", TRUE);
  /* As the NixOS module sets it: no gdm-switchable-auth PAM service */
  g_settings_set_boolean (login_screen, SWITCHABLE_AUTHENTICATION_KEY, FALSE);
  g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_HIGH, make_shield, NULL, NULL),
                           "[nitronic-shell] greeterHotplug shield");
}

static ClutterActor *
login_dialog (void)
{
  return test_stage_find_type (stage, SHELL_TYPE_LOGIN_DIALOG);
}

static gboolean
entry_focused (gpointer data)
{
  ClutterActor *dialog = login_dialog ();

  return dialog && test_stage_focused_entry (dialog);
}

/* GDM began verifying the user typed */
static gboolean
user_sent (gpointer data)
{
  g_autofree char *user = test_gdm_dup_user ();

  return g_strcmp0 (user, data) == 0;
}

/* The login screen as it should be on the current monitors: the shield over
 * the whole screen, the dialog on the primary, its entry focused there,
 * holding what was typed and taking one more key */
static gboolean
check_greeter (const char *step, GError **error)
{
  MetaDisplay *display = test_monitors_display ();
  ClutterActor *group = shell_layout_manager_get_screen_shield_group (shell_layout_manager_get_default ());
  ClutterActor *dialog = login_dialog ();
  MtkRectangle geometry = { 0, 0,
                            shell_global_get_screen_width (shell_global_get ()),
                            shell_global_get_screen_height (shell_global_get ()) };
  graphene_rect_t extents;
  ClutterText *entry;
  guint keyval = 'a' + typed->len % 26;

  if (!clutter_actor_is_mapped (group) || !test_stage_covers (group, &geometry))
    {
      clutter_actor_get_transformed_extents (group, &extents);
      return test_fail (error, "%s: the shield (%s) covers %g,%g %gx%g of a %dx%d screen", step,
                        clutter_actor_is_mapped (group) ? "shown" : "hidden",
                        extents.origin.x, extents.origin.y, extents.size.width, extents.size.height,
                        geometry.width, geometry.height);
    }

  meta_display_get_monitor_geometry (display, meta_display_get_primary_monitor (display), &geometry);
  if (!dialog || !clutter_actor_is_mapped (dialog))
    return test_fail (error, "%s: the login dialog is not shown", step);
  if (!test_stage_covers (dialog, &geometry))
    {
      clutter_actor_get_transformed_extents (dialog, &extents);
      return test_fail (error, "%s: the login dialog at %g,%g %gx%g doesn't fill the primary (%d,%d %dx%d)",
                        step, extents.origin.x, extents.origin.y, extents.size.width, extents.size.height,
                        geometry.x, geometry.y, geometry.width, geometry.height);
    }

  if (!shell_automation_wait_for (entry_focused, NULL, 5000))
    return test_fail (error, "%s: the login prompt's entry lost key focus", step);
  entry = test_stage_focused_entry (dialog);
  clutter_actor_get_transformed_extents (CLUTTER_ACTOR (entry), &extents);
  if (!test_stage_rect_contains (&geometry, &extents))
    return test_fail (error, "%s: the entry at %g,%g %gx%g is off the primary (%d,%d %dx%d)", step,
                      extents.origin.x, extents.origin.y, extents.size.width, extents.size.height,
                      geometry.x, geometry.y, geometry.width, geometry.height);
  if (g_strcmp0 (clutter_text_get_text (entry), typed->str) != 0)
    return test_fail (error, "%s: the entry holds \"%s\", not the \"%s\" typed", step,
                      clutter_text_get_text (entry), typed->str);
  test_stage_key_tap (keyboard, keyval);
  g_string_append_c (typed, keyval);
  if (g_strcmp0 (clutter_text_get_text (entry), typed->str) != 0)
    return test_fail (error, "%s: a key typed into the entry left \"%s\", not \"%s\"", step,
                      clutter_text_get_text (entry), typed->str);
  return TRUE;
}

static gboolean
plug (MetaVirtualMonitor **monitor, int width, int height, int n_after, const char *step, GError **error)
{
  *monitor = test_monitors_add (width, height, error);
  return *monitor && test_monitors_wait (n_after, step, error) && check_greeter (step, error);
}

static gboolean
unplug (MetaVirtualMonitor **monitor, int n_after, const char *step, GError **error)
{
  test_monitors_remove (monitor);
  return test_monitors_wait (n_after, step, error) && check_greeter (step, error);
}

/* Unplugged in nitronic_shell_test_run () whatever happened */
static MetaVirtualMonitor *b, *c, *d;

static gboolean
walk (GError **error)
{
  if (!shell_automation_wait_for (entry_focused, NULL, 10000))
    return test_fail (error, "the login dialog asked for no username");
  if (!test_monitors_settle (error) || !check_greeter ("username prompt", error))
    return FALSE;
  if (!plug (&b, 1920, 1080, 2, "monitor plugged under the username prompt", error))
    return FALSE;

  /* The username goes to GDM, which asks for the password */
  test_stage_key_tap (keyboard, CLUTTER_KEY_Return);
  if (!shell_automation_wait_for (user_sent, typed->str, 10000))
    return test_fail (error, "the username \"%s\" never reached GDM", typed->str);
  g_string_truncate (typed, 0);
  if (!test_monitors_settle (error) || !check_greeter ("password prompt on two monitors", error))
    return FALSE;

  if (!test_monitors_apply_config (bus, 1, -1, 1.0, error))
    return FALSE;
  if (!shell_automation_wait_for (test_monitors_primary_is, GINT_TO_POINTER (1), 5000))
    return test_fail (error, "the primary did not move to the plugged monitor");
  if (!test_monitors_settle (error) || !check_greeter ("primary moved", error))
    return FALSE;

  if (!test_monitors_apply_config (bus, 1, 1, 2.0, error))
    return FALSE;
  if (!shell_automation_wait_for (test_monitors_scale_is_2, GINT_TO_POINTER (1), 5000))
    return test_fail (error, "the primary's scale did not change to 2");
  if (!test_monitors_settle (error) || !check_greeter ("primary scaled", error))
    return FALSE;

  if (!unplug (&b, 1, "primary unplugged", error))
    return FALSE;

  c = test_monitors_add (1024, 768, error);
  d = c ? test_monitors_add (800, 600, error) : NULL;
  if (!d || !test_monitors_wait (3, "two monitors plugged", error) ||
      !check_greeter ("two monitors plugged", error))
    return FALSE;
  test_monitors_remove (&c);
  return unplug (&d, 1, "two monitors unplugged", error);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  g_autoptr (ClutterVirtualInputDevice) device = NULL;
  gboolean ok;

  if (!shell_session_mode_get_is_greeter (shell_session_mode_get_default ()))
    return test_fail (error, "run greeterHotplug with --mode gdm");

  stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  device = clutter_seat_create_virtual_device (
    clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (stage))),
    CLUTTER_KEYBOARD_DEVICE);
  keyboard = device;
  typed = g_string_new (NULL);
  shell_automation_wait_leisure ();

  if (!test_gdm_serving ())
    return test_fail (error, "could not serve org.gnome.DisplayManager on the system bus");
  if (!shown)
    return test_fail (error, "startup was prepared before the test's shield existed");

  bus = test_dbus_connect (error);
  ok = bus && walk (error);

  g_clear_object (&b);
  g_clear_object (&c);
  g_clear_object (&d);
  test_monitors_settle (NULL);
  /* GDM outlives its greeter: the fake keeps serving through the shell's
   * exit, else the dialog sees its session vanish and asks for a new one */
  if (bus)
    g_dbus_connection_close_sync (bus, NULL, NULL);
  g_clear_object (&bus);
  g_string_free (typed, TRUE);
  return ok;
}
