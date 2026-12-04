/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Installed apps: a desktop file written into the user's applications
 * folder (a folder that didn't exist at start, as on a fresh account)
 * reaches the shell's installed list, and leaves it when deleted. A folder
 * name (desktop-directories, also new) written with it is read, and an edit
 * to it afterwards, with no app changing, is seen too. */
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>

#include "shell-app-cache-private.h"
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

#define FOLDER_ID "nitronic-test.directory"

static gboolean
folder_named (gpointer data)
{
  g_autofree char *name = shell_app_cache_translate_folder (shell_app_cache_get_default (), FOLDER_ID);

  return g_strcmp0 (name, data) == 0;
}

static gboolean
write_folder (const char *path, const char *name, GError **error)
{
  g_autofree char *entry = g_strdup_printf ("[Desktop Entry]\nType=Directory\nName=%s\n", name);

  return g_file_set_contents (path, entry, -1, error);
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
  g_autofree char *folders = g_build_filename (g_get_user_data_dir (), "desktop-directories", NULL);
  g_autofree char *folder = g_build_filename (folders, FOLDER_ID, NULL);
  const char *entry = "[Desktop Entry]\nType=Application\nName=Install Test\nExec=true\n";

  shell_automation_wait_leisure ();
  if (is_installed ())
    return test_fail (error, "%s is installed before the test wrote it", APP_ID);

  if (g_mkdir_with_parents (dir, 0755) < 0 || g_mkdir_with_parents (folders, 0755) < 0)
    return test_fail (error, "can't make %s: %s", dir, g_strerror (errno));
  if (!write_folder (folder, "Test Folder", error))
    return FALSE;
  if (!g_file_set_contents (path, entry, -1, error))
    return FALSE;
  if (!shell_automation_wait_for (installed, NULL, UPDATE_TIMEOUT_MS))
    return test_fail (error, "an app written to %s never showed as installed", dir);
  if (!folder_named ("Test Folder"))
    return test_fail (error, "a folder name written with the app wasn't read");

  /* The folder didn't exist at start: its monitor came with the update */
  if (!write_folder (folder, "Renamed Folder", error))
    return FALSE;
  if (!shell_automation_wait_for (folder_named, "Renamed Folder", UPDATE_TIMEOUT_MS))
    return test_fail (error, "an edit to a folder name created after start was never seen");

  g_unlink (path);
  if (!shell_automation_wait_for (removed, NULL, UPDATE_TIMEOUT_MS))
    return test_fail (error, "a deleted app still shows as installed");
  return TRUE;
}
