/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Installed apps: a desktop file written into the user's applications
 * folder (a folder that didn't exist at start, as on a fresh account)
 * reaches the shell's installed list, and leaves it when deleted. */
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>

#include "shell-app-system.h"
#include "test-util.h"

#define APP_ID "nitronic-test-install.desktop"
/* GLib's monitor, then the app cache's five seconds of coalescing */
#define UPDATE_TIMEOUT_MS 30000

static gboolean
is_installed (void)
{
  for (GList *l = shell_app_system_get_installed (shell_app_system_get_default ()); l; l = l->next)
    if (g_strcmp0 (g_app_info_get_id (l->data), APP_ID) == 0)
      return TRUE;
  return FALSE;
}

static gboolean
installed (gpointer data)
{
  return is_installed ();
}

static gboolean
removed (gpointer data)
{
  return !is_installed ();
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  g_autofree char *dir = g_build_filename (g_get_user_data_dir (), "applications", NULL);
  g_autofree char *path = g_build_filename (dir, APP_ID, NULL);
  const char *entry = "[Desktop Entry]\nType=Application\nName=Install Test\nExec=true\n";

  shell_automation_wait_leisure ();
  if (is_installed ())
    return test_fail (error, "%s is installed before the test wrote it", APP_ID);

  if (g_mkdir_with_parents (dir, 0755) < 0)
    return test_fail (error, "can't make %s: %s", dir, g_strerror (errno));
  if (!g_file_set_contents (path, entry, -1, error))
    return FALSE;
  if (!shell_automation_wait_for (installed, NULL, UPDATE_TIMEOUT_MS))
    return test_fail (error, "an app written to %s never showed as installed", dir);

  g_unlink (path);
  if (!shell_automation_wait_for (removed, NULL, UPDATE_TIMEOUT_MS))
    return test_fail (error, "a deleted app still shows as installed");
  return TRUE;
}
