/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Installed apps: a desktop file written into the user's applications
 * folder (a folder that didn't exist at start, as on a fresh account)
 * reaches the shell's installed list, and leaves it when deleted. A folder
 * name (desktop-directories, also new) written with it is read, and an edit
 * to it afterwards, with no app changing, is seen too. An edit to the app's
 * file in place is seen, and so is a new default app (the date menu's
 * calendar button follows one); a file written into ~/.config that is
 * neither, which GLib's monitor reports all the same, changes nothing.
 * An app's file that is a symlink (as home-manager installs them) is
 * followed when it is pointed at another file.
 * With the app grid open, a default folder empty at start (Pardus: no app
 * of its category installed) appears once an app of its category does, and
 * goes again with it. */
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <unistd.h>

#include "shell-app-cache-private.h"
#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-overview.h"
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

static guint n_installed_changed;

static void
on_installed_changed (void)
{
  n_installed_changed++;
}

static gboolean
updated_since (gpointer data)
{
  return shell_app_cache_get_n_updates (shell_app_cache_get_default ()) > GPOINTER_TO_UINT (data);
}

static gboolean
named (gpointer data)
{
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (), APP_ID);

  return app && g_strcmp0 (shell_app_get_name (app), data) == 0;
}

/* Writes @contents to @path and waits for the cache to read it: returns
 * whether the shell's installed list changed */
static gboolean
write_and_read (const char  *path,
                const char  *contents,
                gboolean    *changed,
                GError     **error)
{
  guint updates = shell_app_cache_get_n_updates (shell_app_cache_get_default ());
  guint emitted = n_installed_changed;

  if (!g_file_set_contents (path, contents, -1, error))
    return FALSE;
  if (!shell_automation_wait_for (updated_since, GUINT_TO_POINTER (updates), UPDATE_TIMEOUT_MS))
    return test_fail (error, "the app cache never read a change to %s", path);
  /* The list is refreshed in the same turn the cache applies an update */
  *changed = n_installed_changed > emitted;
  return TRUE;
}

static gboolean
executable_is (gpointer data)
{
  GDesktopAppInfo *info = shell_app_cache_get_info (shell_app_cache_get_default (), APP_ID);

  return info && g_strcmp0 (g_app_info_get_executable (G_APP_INFO (info)), data) == 0;
}

/* Points @path at @target, replacing what is there in one step */
static gboolean
link_to (const char *path, const char *target, GError **error)
{
  g_autofree char *tmp = g_strconcat (path, ".link", NULL);

  g_unlink (tmp);
  if (symlink (target, tmp) < 0 || g_rename (tmp, path) < 0)
    return test_fail (error, "can't link %s to %s: %s", path, target, g_strerror (errno));
  return TRUE;
}

static guint
count_folder_icons (ClutterActor *actor)
{
  ClutterActor *child;
  guint n = 0;

  if (G_TYPE_CHECK_INSTANCE_TYPE (actor, g_type_from_name ("ShellFolderIcon")) &&
      clutter_actor_is_mapped (actor))
    n++;
  for (child = clutter_actor_get_first_child (actor); child; child = clutter_actor_get_next_sibling (child))
    n += count_folder_icons (child);
  return n;
}

static gboolean
folder_icons_are (gpointer data)
{
  return count_folder_icons (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()))) ==
         GPOINTER_TO_UINT (data);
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
  g_autofree char *other = g_build_filename (g_get_user_config_dir (), "monitors.xml", NULL);
  g_autofree char *mimeapps = g_build_filename (g_get_user_config_dir (), "mimeapps.list", NULL);
  g_autofree char *target_a = g_build_filename (g_get_home_dir (), "install-test-a.desktop", NULL);
  g_autofree char *target_b = g_build_filename (g_get_home_dir (), "install-test-b.desktop", NULL);
  const char *entry = "[Desktop Entry]\nType=Application\nName=Install Test\nExec=true\nMimeType=text/calendar;\n";
  const char *edited = "[Desktop Entry]\nType=Application\nName=Edited Test\nExec=true\nMimeType=text/calendar;\n";
  const char *pardus = "[Desktop Entry]\nType=Application\nName=Edited Test\nExec=true\nMimeType=text/calendar;\n"
                       "Categories=X-Pardus-Apps;\n";
  guint n_folders;
  g_autoptr (GAppInfo) calendar = NULL;
  gboolean changed;

  g_signal_connect (shell_app_system_get_default (), "installed-changed",
                    G_CALLBACK (on_installed_changed), NULL);

  shell_automation_wait_leisure ();
  if (is_installed ())
    return test_fail (error, "%s is installed before the test wrote it", APP_ID);

  /* The grid stays open, so it follows each change as it lands */
  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_leisure ();
  shell_overview_show_apps (shell_overview_get_default ());
  shell_automation_sleep (1000);
  shell_automation_wait_leisure ();
  n_folders = count_folder_icons (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));

  if (g_mkdir_with_parents (dir, 0755) < 0 || g_mkdir_with_parents (folders, 0755) < 0 ||
      g_mkdir_with_parents (g_get_user_config_dir (), 0700) < 0)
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

  /* Not an app: GLib reports any file written straight into ~/.config */
  if (!write_and_read (other, "<monitors version=\"2\"/>\n", &changed, error))
    return FALSE;
  if (changed)
    return test_fail (error, "a write to %s, which holds no app, read as apps changing", other);
  if (!named ("Install Test"))
    return test_fail (error, "the app's name changed with no edit to it");

  /* The same text written again is the same app */
  if (!write_and_read (path, entry, &changed, error))
    return FALSE;
  if (changed)
    return test_fail (error, "the app's file rewritten with the same text read as a change");

  if (!write_and_read (path, edited, &changed, error))
    return FALSE;
  if (!changed || !named ("Edited Test"))
    return test_fail (error, "an edit to the app's name in its file was never seen");

  if (!write_and_read (mimeapps, "[Default Applications]\ntext/calendar=" APP_ID "\n", &changed, error))
    return FALSE;
  calendar = g_app_info_get_default_for_type ("text/calendar", FALSE);
  if (!changed || !calendar || g_strcmp0 (g_app_info_get_id (calendar), APP_ID) != 0)
    return test_fail (error, "a new default calendar app wasn't reported as apps changing");

  /* Symlinked, then pointed at another file: the cache follows */
  if (!g_file_set_contents (target_a, "[Desktop Entry]\nType=Application\nName=Edited Test\nExec=true\n", -1, error) ||
      !g_file_set_contents (target_b, "[Desktop Entry]\nType=Application\nName=Edited Test\nExec=false\n", -1, error) ||
      !link_to (path, target_a, error))
    return FALSE;
  if (!shell_automation_wait_for (executable_is, "true", UPDATE_TIMEOUT_MS))
    return test_fail (error, "the app's file replaced by a symlink was never read");
  if (!link_to (path, target_b, error))
    return FALSE;
  if (!shell_automation_wait_for (executable_is, "false", UPDATE_TIMEOUT_MS))
    return test_fail (error, "the app's symlink pointed at another file was never followed");

  /* A plain file again, not written through the link */
  g_unlink (path);
  if (!write_and_read (path, pardus, &changed, error))
    return FALSE;
  if (!shell_automation_wait_for (folder_icons_are, GUINT_TO_POINTER (n_folders + 1), 10000))
    return test_fail (error, "an empty default folder didn't appear when an app of its category was installed");

  g_unlink (path);
  if (!shell_automation_wait_for (removed, NULL, UPDATE_TIMEOUT_MS))
    return test_fail (error, "a deleted app still shows as installed");
  if (!shell_automation_wait_for (folder_icons_are, GUINT_TO_POINTER (n_folders), 10000))
    return test_fail (error, "a default folder stayed in the grid when its only app was deleted");
  return TRUE;
}
