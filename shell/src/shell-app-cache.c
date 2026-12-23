/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Caches what the shell reads about installed apps (their GAppInfo and
 * folder names) off the compositor thread, so it never reads the disk.
 */

#include "config.h"

#include <sys/stat.h>

#include "shell-app-cache-private.h"

#include "shell-global-private.h"

/**
 * ShellAppCache:
 *
 * Application information cache
 *
 * The #ShellAppCache is responsible for caching information about #GAppInfo
 * to ensure that the compositor thread never needs to perform disk reads to
 * access them. All of the work is done off-thread. When the new data has
 * been loaded, a #ShellAppCache::changed signal is emitted.
 *
 * Additionally, the #ShellAppCache caches information about translations for
 * directories. This allows translation provided in [Desktop Entry] GKeyFiles
 * to be available when building StLabel and other elements without performing
 * costly disk reads.
 *
 * Various monitors are used to keep this information up to date while the
 * Shell is running.
 */

#define DEFAULT_TIMEOUT_SECONDS 5

/* What an app's desktop file, or a file of default and added apps, held
 * when it was read: an update whose files all hold the same, with the same
 * folder names, changed nothing. GLib's monitor fires on much that isn't
 * an app (any file written straight into ~/.config, monitors.xml among
 * them), and on NixOS on every profile switch, which rebuilds desktop
 * files with the same text. Kept by content, not by inode or time, since
 * a rebuilt store file is a new file with the same text. */
typedef struct
{
  char     *filename;
  char     *checksum;
  gboolean  unsure;  /* changed while being read: never matches */
} AppFile;

struct _ShellAppCache
{
  GObject          parent_instance;

  GAppInfoMonitor *monitor;
  GHashTable      *dir_monitors;  /* path -> GFileMonitor */
  GHashTable      *folders;
  GCancellable    *cancellable;
  GList           *app_infos;
  GHashTable      *infos_by_id;   /* id -> GDesktopAppInfo, in app_infos */
  GHashTable      *files;         /* id -> AppFile, or NULL until known */

  guint            queued_update;
  guint            n_updates;
};

typedef struct
{
  GList      *app_infos;
  GHashTable *folders;
  GHashTable *files;      /* id -> AppFile */
  GHashTable *old_files;  /* the cache's, read only; NULL if unknown */
  GHashTable *old_folders;
  gboolean    changed;
} CacheState;

G_DEFINE_TYPE (ShellAppCache, shell_app_cache, G_TYPE_OBJECT)

enum {
  CHANGED,
  N_SIGNALS
};

static guint signals [N_SIGNALS];

static void monitor_desktop_directories (ShellAppCache *self);

static void
app_file_free (gpointer data)
{
  AppFile *file = data;

  g_free (file->filename);
  g_free (file->checksum);
  g_free (file);
}

static gboolean
app_file_equal (const AppFile *a,
                const AppFile *b)
{
  return !a->unsure && !b->unsure &&
         g_strcmp0 (a->checksum, b->checksum) == 0 &&
         g_str_equal (a->filename, b->filename);
}

/* A file changed after @read_since_ns may have changed after GLib parsed
 * it, so it is marked unsure and the next update takes it as changed: the
 * monitor fires again for that write. The margin covers GLib's cached
 * parse lagging a write: its monitor drops the cache only once the write's
 * event arrives, which a file monitor's rate limit delays by up to 0.8 s;
 * file times come from a coarse clock besides. Kept per file, not as a
 * window around each read for any app info event: GLib's event names no
 * file, and one for an unrelated write in ~/.config would reload it all. */
#define UNSURE_MARGIN_NS (G_GINT64_CONSTANT (2) * G_GINT64_CONSTANT (1000000000))

static gint64
ctime_ns (const struct stat *st)
{
  return (gint64) st->st_ctim.tv_sec * G_GINT64_CONSTANT (1000000000) + st->st_ctim.tv_nsec;
}

/* When @filename last changed, or any symlink its path resolves through:
 * pointing a link at another file (home-manager's links, a profile's
 * generation) changes what the path holds while the file it now reaches
 * keeps its own, older times. Directories don't count, since one changes
 * with any file written in it. */
static gboolean
newest_change (const char *filename,
               gint64     *changed_ns)
{
  g_autoptr (GString) done = g_string_new ("");
  g_autoptr (GPtrArray) rest = g_ptr_array_new_with_free_func (g_free);  /* reversed */
  g_auto (GStrv) parts = g_strsplit (filename, "/", -1);
  struct stat st;
  int links = 0;

  *changed_ns = 0;
  for (int i = g_strv_length (parts) - 1; i >= 0; i--)
    g_ptr_array_add (rest, g_strdup (parts[i]));

  while (rest->len)
    {
      g_autofree char *part = g_ptr_array_steal_index (rest, rest->len - 1);
      gsize len = done->len;

      if (!*part || g_str_equal (part, "."))
        continue;
      if (g_str_equal (part, ".."))
        {
          char *slash = strrchr (done->str, '/');

          g_string_truncate (done, slash ? (gsize) (slash - done->str) : 0);
          continue;
        }

      g_string_append_c (done, '/');
      g_string_append (done, part);
      if (lstat (done->str, &st) != 0)
        return FALSE;
      if (S_ISLNK (st.st_mode))
        {
          g_autofree char *target = g_file_read_link (done->str, NULL);
          g_auto (GStrv) target_parts = NULL;

          if (!target || ++links > 40)
            return FALSE;
          *changed_ns = MAX (*changed_ns, ctime_ns (&st));
          g_string_truncate (done, g_path_is_absolute (target) ? 0 : len);
          target_parts = g_strsplit (target, "/", -1);
          for (int i = g_strv_length (target_parts) - 1; i >= 0; i--)
            g_ptr_array_add (rest, g_strdup (target_parts[i]));
        }
    }

  if (stat (filename, &st) != 0)
    return FALSE;
  *changed_ns = MAX (*changed_ns, ctime_ns (&st));
  return TRUE;
}

/* What @filename holds; NULL if it doesn't exist. One that can't be read
 * is kept by its error, so it reads as the same until that changes. */
static AppFile *
read_app_file (const char *filename,
               gint64      read_since_ns)
{
  AppFile *file;
  g_autoptr (GError) error = NULL;
  g_autofree char *contents = NULL;
  gint64 changed_ns;
  gsize length;

  if (!newest_change (filename, &changed_ns))
    return NULL;

  file = g_new0 (AppFile, 1);
  file->filename = g_strdup (filename);
  file->unsure = changed_ns >= read_since_ns - UNSURE_MARGIN_NS;
  if (g_file_get_contents (filename, &contents, &length, &error))
    file->checksum = g_compute_checksum_for_data (G_CHECKSUM_SHA256, (const guchar *) contents, length);
  else
    file->checksum = g_strdup_printf ("unreadable: %d", error->code);
  return file;
}

static void
add_association_files (GHashTable          *files,
                       const char          *dir,
                       const char * const  *desktops,
                       gint64               read_since_ns)
{
  static const char * const names[] = { "mimeapps.list", "defaults.list", "mimeinfo.cache" };

  for (guint i = 0; desktops[i]; i++)
    {
      g_autofree char *name = g_strdup_printf ("%s-mimeapps.list", desktops[i]);
      g_autofree char *path = g_build_filename (dir, name, NULL);
      AppFile *file = read_app_file (path, read_since_ns);

      if (file)
        g_hash_table_insert (files, g_steal_pointer (&path), file);
    }
  for (guint i = 0; i < G_N_ELEMENTS (names); i++)
    {
      g_autofree char *path = g_build_filename (dir, names[i], NULL);
      AppFile *file = read_app_file (path, read_since_ns);

      if (file)
        g_hash_table_insert (files, g_steal_pointer (&path), file);
    }
}

/* Reads what each app's file holds now, by desktop id, and what the files
 * GLib reads default and added apps from hold, by path (an id has no '/').
 * The date menu's calendar button follows the default calendar app, which
 * changes only in those. */
static GHashTable *
read_app_files (GList  *app_infos,
                gint64  read_since_ns)
{
  GHashTable *files = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, app_file_free);
  const char * const *config_dirs = g_get_system_config_dirs ();
  const char * const *data_dirs = g_get_system_data_dirs ();
  const char *current = g_getenv ("XDG_CURRENT_DESKTOP");
  g_autofree char *lower = g_ascii_strdown (current ? current : "", -1);
  g_auto (GStrv) desktops = g_strsplit (lower, ":", -1);
  g_autofree char *user_apps = g_build_filename (g_get_user_data_dir (), "applications", NULL);

  for (GList *l = app_infos; l; l = l->next)
    {
      const char *filename = g_desktop_app_info_get_filename (l->data);
      AppFile *file = filename ? read_app_file (filename, read_since_ns) : NULL;

      /* No file, or gone since GLib listed it (its deletion's event is
       * on its way): the same as long as it stays so */
      if (!file)
        {
          file = g_new0 (AppFile, 1);
          file->filename = g_strdup (filename ? filename : "");
        }
      g_hash_table_insert (files, g_strdup (g_app_info_get_id (l->data)), file);
    }

  add_association_files (files, g_get_user_config_dir (), (const char * const *) desktops, read_since_ns);
  for (guint i = 0; config_dirs[i]; i++)
    add_association_files (files, config_dirs[i], (const char * const *) desktops, read_since_ns);
  add_association_files (files, user_apps, (const char * const *) desktops, read_since_ns);
  for (guint i = 0; data_dirs[i]; i++)
    {
      g_autofree char *apps = g_build_filename (data_dirs[i], "applications", NULL);

      add_association_files (files, apps, (const char * const *) desktops, read_since_ns);
    }

  return files;
}

static gboolean
app_files_equal (GHashTable *a,
                 GHashTable *b)
{
  GHashTableIter iter;
  gpointer id, file;

  if (!a || !b || g_hash_table_size (a) != g_hash_table_size (b))
    return FALSE;

  g_hash_table_iter_init (&iter, a);
  while (g_hash_table_iter_next (&iter, &id, &file))
    {
      AppFile *other = g_hash_table_lookup (b, id);

      if (!other || !app_file_equal (file, other))
        return FALSE;
    }
  return TRUE;
}

static gboolean
folders_equal (GHashTable *a,
               GHashTable *b)
{
  GHashTableIter iter;
  gpointer name, translated;

  if (g_hash_table_size (a) != g_hash_table_size (b))
    return FALSE;

  g_hash_table_iter_init (&iter, a);
  while (g_hash_table_iter_next (&iter, &name, &translated))
    {
      if (g_strcmp0 (translated, g_hash_table_lookup (b, name)) != 0)
        return FALSE;
    }
  return TRUE;
}

static GHashTable *
index_by_id (GList *app_infos)
{
  GHashTable *infos = g_hash_table_new (g_str_hash, g_str_equal);

  /* First listed wins, as GLib's lookups by id do */
  for (GList *l = app_infos; l; l = l->next)
    {
      const char *id = g_app_info_get_id (l->data);

      if (id && !g_hash_table_contains (infos, id))
        g_hash_table_insert (infos, (char *) id, l->data);
    }
  return infos;
}

static void
cache_state_free (CacheState *state)
{
  g_clear_pointer (&state->folders, g_hash_table_unref);
  g_clear_pointer (&state->files, g_hash_table_unref);
  g_clear_pointer (&state->old_files, g_hash_table_unref);
  g_clear_pointer (&state->old_folders, g_hash_table_unref);
  g_list_free_full (state->app_infos, g_object_unref);
  g_free (state);
}

static CacheState *
cache_state_new (void)
{
  CacheState *state;

  state = g_new0 (CacheState, 1);
  state->folders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);

  return g_steal_pointer (&state);
}

/**
 * shell_app_cache_get_default:
 *
 * Gets the default #ShellAppCache.
 *
 * Returns: (transfer none): a #ShellAppCache
 */
ShellAppCache *
shell_app_cache_get_default (void)
{
  return shell_global_get_app_cache (shell_global_get ());
}

static void
load_folder (GHashTable *folders,
             const char *path)
{
  g_autoptr(GDir) dir = NULL;
  const char *name;

  g_assert (folders != NULL);
  g_assert (path != NULL);

  dir = g_dir_open (path, 0, NULL);
  if (dir == NULL)
    return;

  while ((name = g_dir_read_name (dir)))
    {
      g_autofree gchar *filename = NULL;
      g_autoptr(GKeyFile) keyfile = NULL;

      /* First added wins */
      if (g_hash_table_contains (folders, name))
        continue;

      filename = g_build_filename (path, name, NULL);
      keyfile = g_key_file_new ();

      if (g_key_file_load_from_file (keyfile, filename, G_KEY_FILE_NONE, NULL))
        {
          gchar *translated;

          translated = g_key_file_get_locale_string (keyfile,
                                                     "Desktop Entry", "Name",
                                                     NULL, NULL);

          if (translated != NULL)
            g_hash_table_insert (folders, g_strdup (name), translated);
        }
    }
}

static void
load_folders (GHashTable *folders)
{
  const char * const *dirs;
  g_autofree gchar *userdir = NULL;
  guint i;

  g_assert (folders != NULL);

  userdir = g_build_filename (g_get_user_data_dir (), "desktop-directories", NULL);
  load_folder (folders, userdir);

  dirs = g_get_system_data_dirs ();
  for (i = 0; dirs[i] != NULL; i++)
    {
      g_autofree gchar *sysdir = g_build_filename (dirs[i], "desktop-directories", NULL);
      load_folder (folders, sysdir);
    }
}

static void
shell_app_cache_worker (GTask        *task,
                        gpointer      source_object,
                        gpointer      task_data,
                        GCancellable *cancellable)
{
  CacheState *state = task_data;
  gint64 read_since_ns = g_get_real_time () * 1000;

  g_assert (G_IS_TASK (task));
  g_assert (SHELL_IS_APP_CACHE (source_object));

  state->app_infos = g_app_info_get_all ();
  load_folders (state->folders);
  state->files = read_app_files (state->app_infos, read_since_ns);
  state->changed = !app_files_equal (state->files, state->old_files) ||
                   !folders_equal (state->folders, state->old_folders);

  g_task_return_boolean (task, TRUE);
}

typedef struct
{
  GList  *app_infos;
  gint64  read_since_ns;
} FilesTask;

static void
files_task_free (gpointer data)
{
  FilesTask *files = data;

  g_list_free_full (files->app_infos, g_object_unref);
  g_free (files);
}

static void
read_files_worker (GTask        *task,
                   gpointer      source_object,
                   gpointer      task_data,
                   GCancellable *cancellable)
{
  FilesTask *files = task_data;

  g_task_return_pointer (task, read_app_files (files->app_infos, files->read_since_ns),
                         (GDestroyNotify) g_hash_table_unref);
}

static void
read_files_cb (GObject      *object,
               GAsyncResult *result,
               gpointer      user_data)
{
  ShellAppCache *cache = SHELL_APP_CACHE (object);
  GHashTable *files = g_task_propagate_pointer (G_TASK (result), NULL);

  /* An update since read the files itself */
  if (!files)
    return;
  g_clear_pointer (&cache->files, g_hash_table_unref);
  cache->files = files;
}

/* The startup list is read on this thread, as the first frame needs it;
 * what its files are is read off it, for the first update to compare */
static void
read_files_async (ShellAppCache *cache,
                  gint64         read_since_ns)
{
  g_autoptr (GTask) task = g_task_new (cache, cache->cancellable, read_files_cb, NULL);
  FilesTask *files = g_new0 (FilesTask, 1);

  files->app_infos = g_list_copy_deep (cache->app_infos, (GCopyFunc) g_object_ref, NULL);
  files->read_since_ns = read_since_ns;
  g_task_set_source_tag (task, read_files_async);
  g_task_set_task_data (task, files, files_task_free);
  g_task_run_in_thread (task, read_files_worker);
}

static void
apply_update_cb (GObject      *object,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  ShellAppCache *cache = (ShellAppCache *)object;
  CacheState *state = g_task_get_task_data (G_TASK (result));

  g_assert (SHELL_IS_APP_CACHE (cache));
  g_assert (G_IS_TASK (result));
  g_assert (user_data == NULL);

  if (!g_task_propagate_boolean (G_TASK (result), NULL))
    return;   /* cancelled: a newer update is on its way */

  cache->n_updates++;

  /* A folder created since the last look gets its monitor */
  monitor_desktop_directories (cache);

  if (!state->changed)
    {
      /* Same apps from the same files: keep the infos everything holds */
      return;
    }

  g_list_free_full (cache->app_infos, g_object_unref);
  cache->app_infos = g_steal_pointer (&state->app_infos);
  g_clear_pointer (&cache->infos_by_id, g_hash_table_unref);
  cache->infos_by_id = index_by_id (cache->app_infos);
  g_clear_pointer (&cache->files, g_hash_table_unref);
  cache->files = g_steal_pointer (&state->files);

  g_clear_pointer (&cache->folders, g_hash_table_unref);
  cache->folders = g_steal_pointer (&state->folders);

  g_signal_emit (cache, signals[CHANGED], 0);
}

static void
shell_app_cache_do_update (gpointer user_data)
{
  ShellAppCache *cache = user_data;
  g_autoptr(GTask) task = NULL;
  CacheState *state;

  cache->queued_update = 0;

  /* Reset the cancellable state so we don't race with
   * two updates coming back overlapped and applying the
   * information in the wrong order.
   */
  g_cancellable_cancel (cache->cancellable);
  g_clear_object (&cache->cancellable);
  cache->cancellable = g_cancellable_new ();

  state = cache_state_new ();
  state->old_files = cache->files ? g_hash_table_ref (cache->files) : NULL;
  state->old_folders = g_hash_table_ref (cache->folders);

  task = g_task_new (cache, cache->cancellable, apply_update_cb, NULL);
  g_task_set_source_tag (task, shell_app_cache_do_update);
  g_task_set_task_data (task, state, (GDestroyNotify) cache_state_free);
  g_task_set_return_on_cancel (task, FALSE);
  g_task_run_in_thread (task, shell_app_cache_worker);
}

static void
shell_app_cache_queue_update (ShellAppCache *self)
{
  g_assert (SHELL_IS_APP_CACHE (self));

  if (self->queued_update != 0)
    g_source_remove (self->queued_update);

  self->queued_update = g_timeout_add_seconds_once (DEFAULT_TIMEOUT_SECONDS,
                                                    shell_app_cache_do_update,
                                                    self);
  g_source_set_name_by_id (self->queued_update, "[nitronic-shell] app cache update");
}

static void
monitor_desktop_directories_for_data_dir (ShellAppCache *self,
                                          const gchar   *directory)
{
  g_autofree gchar *subdir = NULL;
  g_autoptr(GFile) file = NULL;
  g_autoptr(GFileMonitor) monitor = NULL;

  g_assert (SHELL_IS_APP_CACHE (self));

  if (directory == NULL)
    return;

  /* Only a folder that exists: GLib polls a missing path every 4 s for
   * as long as it is monitored, and most data dirs have none (all but a
   * few on NixOS). One that appears later is picked up at the next update
   * (monitor_desktop_directories); it comes with apps installed into the
   * same data dir, which the app info monitor reports. */
  subdir = g_build_filename (directory, "desktop-directories", NULL);
  if (g_hash_table_contains (self->dir_monitors, subdir) ||
      !g_file_test (subdir, G_FILE_TEST_IS_DIR))
    return;
  file = g_file_new_for_path (subdir);
  monitor = g_file_monitor_directory (file, G_FILE_MONITOR_NONE, NULL, NULL);

  if (monitor != NULL)
    {
      g_file_monitor_set_rate_limit (monitor, DEFAULT_TIMEOUT_SECONDS * 1000);
      g_signal_connect_object (monitor,
                               "changed",
                               G_CALLBACK (shell_app_cache_queue_update),
                               self,
                               G_CONNECT_SWAPPED);
      g_hash_table_insert (self->dir_monitors, g_steal_pointer (&subdir), g_steal_pointer (&monitor));
    }
}

static gboolean
is_gone (gpointer key,
         gpointer value,
         gpointer user_data)
{
  return !g_file_test (key, G_FILE_TEST_IS_DIR);
}

/* Watches each data dir's desktop-directories that exists and isn't
 * watched yet, and stops watching one that is gone: GLib would poll it
 * every 4 s until it came back. Its deletion's event queued this update. */
static void
monitor_desktop_directories (ShellAppCache *self)
{
  const gchar * const *sysdirs = g_get_system_data_dirs ();

  g_hash_table_foreach_remove (self->dir_monitors, is_gone, NULL);

  monitor_desktop_directories_for_data_dir (self, g_get_user_data_dir ());
  for (guint i = 0; sysdirs[i] != NULL; i++)
    monitor_desktop_directories_for_data_dir (self, sysdirs[i]);
}

static void
shell_app_cache_finalize (GObject *object)
{
  ShellAppCache *self = (ShellAppCache *)object;

  g_clear_object (&self->monitor);

  g_clear_handle_id (&self->queued_update, g_source_remove);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_pointer (&self->dir_monitors, g_hash_table_unref);
  g_clear_pointer (&self->folders, g_hash_table_unref);
  g_clear_pointer (&self->infos_by_id, g_hash_table_unref);
  g_clear_pointer (&self->files, g_hash_table_unref);
  g_list_free_full (self->app_infos, g_object_unref);

  G_OBJECT_CLASS (shell_app_cache_parent_class)->finalize (object);
}

static void
shell_app_cache_class_init (ShellAppCacheClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_app_cache_finalize;

  /**
   * ShellAppCache::changed:
   *
   * The "changed" signal is emitted when the cache has updated
   * information about installed applications.
   */
  signals [CHANGED] =
    g_signal_new ("changed",
                  G_TYPE_FROM_CLASS (klass),
                  G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
}

static void
shell_app_cache_init (ShellAppCache *self)
{
  gint64 read_since_ns = g_get_real_time () * 1000;

  /* Monitor directories for translation changes */
  self->dir_monitors = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  monitor_desktop_directories (self);

  /* Load translated directory names immediately */
  self->folders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  load_folders (self->folders);

  /* Setup AppMonitor to track changes */
  self->monitor = g_app_info_monitor_get ();
  g_signal_connect_object (self->monitor,
                           "changed",
                           G_CALLBACK (shell_app_cache_queue_update),
                           self,
                           G_CONNECT_SWAPPED);
  self->app_infos = g_app_info_get_all ();
  self->infos_by_id = index_by_id (self->app_infos);
  self->cancellable = g_cancellable_new ();
  read_files_async (self, read_since_ns);
}

/**
 * shell_app_cache_get_all:
 * @cache: (nullable): a #ShellAppCache or %NULL
 *
 * Like g_app_info_get_all() but always returns a
 * cached set of application info so the caller can be
 * sure that I/O will not happen on the current thread.
 *
 * Returns: (transfer none) (element-type GAppInfo):
 *   a #GList of references to #GAppInfo.
 */
GList *
shell_app_cache_get_all (ShellAppCache *cache)
{
  g_return_val_if_fail (SHELL_IS_APP_CACHE (cache), NULL);

  return cache->app_infos;
}

/**
 * shell_app_cache_get_info:
 * @cache: (nullable): a #ShellAppCache or %NULL
 * @id: the application id
 *
 * A replacement for g_desktop_app_info_new() that will lookup the
 * information from the cache instead of (re)loading from disk.
 *
 * Returns: (nullable) (transfer none): a #GDesktopAppInfo or %NULL
 */
GDesktopAppInfo *
shell_app_cache_get_info (ShellAppCache *cache,
                          const char    *id)
{
  g_return_val_if_fail (SHELL_IS_APP_CACHE (cache), NULL);

  if (id == NULL)
    return NULL;
  return g_hash_table_lookup (cache->infos_by_id, id);
}

/**
 * shell_app_cache_get_n_updates:
 * @cache: a #ShellAppCache
 *
 * Returns: how many updates have been read and applied or dropped as
 *   unchanged, for tests
 */
guint
shell_app_cache_get_n_updates (ShellAppCache *cache)
{
  g_return_val_if_fail (SHELL_IS_APP_CACHE (cache), 0);

  return cache->n_updates;
}

/**
 * shell_app_cache_translate_folder:
 * @cache: (nullable): a #ShellAppCache or %NULL
 * @name: the folder name
 *
 * Gets the translated folder name for @name if any exists.
 *
 * Returns: (nullable): the translated string or %NULL if there is no
 *   translation.
 */
char *
shell_app_cache_translate_folder (ShellAppCache *cache,
                                  const char    *name)
{
  g_return_val_if_fail (SHELL_IS_APP_CACHE (cache), NULL);

  if (name == NULL)
    return NULL;

  return g_strdup (g_hash_table_lookup (cache->folders, name));
}
