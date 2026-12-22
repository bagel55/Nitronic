/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The login screen asks GDM for the chosen user's running session first; GDM
 * refuses with AccessDenied when there is none, which is nearly every login.
 * Verification must then go on from a fresh session for the same user
 * (BeginVerificationForUser), as GNOME's userVerifier.js did. Starting it
 * with no user made PAM ask "Username:" under the user already chosen.
 *
 * The fake GDM (test-gdm.h) refuses the reauthentication channel and records
 * which user each verification began for. */
#include <gdm/gdm-client.h>

#include "shell-user-verifier.h"
#include "test-gdm.h"

static gboolean
begun (gpointer data)
{
  g_autofree char *user = test_gdm_dup_user ();

  return user || g_atomic_int_get (&test_gdm.began_without_user);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  g_autoptr (GdmClient) client = NULL;
  g_autoptr (ShellUserVerifier) verifier = NULL;
  g_autofree char *user = NULL;

  test_gdm.refuse_reauthentication = TRUE;
  if (!test_gdm_start (error))
    {
      test_gdm_stop ();
      return FALSE;
    }

  client = gdm_client_new ();
  {
    /* as the login and unlock dialogs do; libgdm expects them */
    const char *extensions[] = {
      gdm_user_verifier_choice_list_interface_info ()->name,
      gdm_user_verifier_custom_json_interface_info ()->name,
      NULL,
    };

    gdm_client_set_enabled_extensions (client, extensions);
  }
  verifier = shell_user_verifier_new (client, FALSE);
  shell_user_verifier_begin (verifier, "bagel", NULL);

  shell_automation_wait_for (begun, NULL, 10000);

  shell_user_verifier_destroy (verifier);
  g_clear_object (&verifier);
  g_clear_object (&client);
  user = test_gdm_dup_user ();
  test_gdm_stop ();

  if (!g_atomic_int_get (&test_gdm.reauth_refused))
    return test_fail (error, "the verifier never asked for the user's running session");
  if (g_atomic_int_get (&test_gdm.began_without_user))
    return test_fail (error, "verification began with no user after GDM refused reauthentication");
  if (g_strcmp0 (user, "bagel") != 0)
    return test_fail (error, "verification began for '%s', not 'bagel'",
                      user ? user : "(nobody)");

  return TRUE;
}
