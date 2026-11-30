/* Nitronic settings backend.
 *
 * A GSettings backend (GIO module) that keeps Nitronic's own settings, everything under
 * /io/github/bagel55/nitronic/, as plain text in ~/.config/nitronic/<component>.ini,
 * and passes every other path through to dconf, so settings other apps share
 * (org.gnome.desktop.*, ...) keep working as before.
 *
 *   /io/github/bagel55/nitronic/compositor/edge-tiling       -> compositor.ini [general] edge-tiling
 *   /io/github/bagel55/nitronic/shell/keybindings/toggle-... -> shell.ini [keybindings] toggle-...
 *
 * Values are GVariant text, as `gsettings get` prints them. Files are re-read when
 * they change on disk, so edits made by hand or by another process apply live.
 *
 * On first use it imports the user's existing values from dconf's GNOME paths once
 * (see import_from_dconf), leaving the dconf copies in place.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define G_SETTINGS_ENABLE_BACKEND
#include <gio/gio.h>
#include <gio/gsettingsbackend.h>
#include <glib/gstdio.h>
#include <dconf.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define ROOT "/io/github/bagel55/nitronic/"
#define TOP_GROUP "general"
#define IMPORTED_MARKER ".imported-from-dconf"
#define IMPORT_LOCK ".importing"

typedef struct
{
  GSettingsBackend parent_instance;

  DConfClient *dconf;
  char *dir;                  /* ~/.config/nitronic */
  GMutex lock;
  GHashTable *files;          /* component name -> GKeyFile*, as last read or written */
  GFileMonitor *monitor;
} NitronicSettingsBackend;

typedef GSettingsBackendClass NitronicSettingsBackendClass;

static GType nitronic_settings_backend_get_type (void);
G_DEFINE_DYNAMIC_TYPE (NitronicSettingsBackend, nitronic_settings_backend, G_TYPE_SETTINGS_BACKEND)

#define NITRONIC_SETTINGS_BACKEND(o) ((NitronicSettingsBackend *) (o))

static gboolean
is_ours (const char *key)
{
  return g_str_has_prefix (key, ROOT);
}

/* Splits ROOT "comp/a/b/name" into comp, group ("a/b", or TOP_GROUP) and name.
 * For a path (ending in '/') name is NULL. Returns FALSE if there is no component. */
static gboolean
split_key (const char *key,
           char      **comp,
           char      **group,
           char      **name)
{
  const char *rest = key + strlen (ROOT);
  const char *slash = strchr (rest, '/');
  const char *last;

  if (slash == NULL || slash == rest)
    return FALSE;

  *comp = g_strndup (rest, slash - rest);
  rest = slash + 1;
  last = strrchr (rest, '/');

  if (last == NULL)
    {
      *group = g_strdup (TOP_GROUP);
      *name = *rest ? g_strdup (rest) : NULL;
    }
  else
    {
      *group = g_strndup (rest, last - rest);
      *name = last[1] ? g_strdup (last + 1) : NULL;
    }

  return TRUE;
}

static char *
join_key (const char *comp,
          const char *group,
          const char *name)
{
  if (g_str_equal (group, TOP_GROUP))
    return g_strconcat (ROOT, comp, "/", name, NULL);

  return g_strconcat (ROOT, comp, "/", group, "/", name, NULL);
}

static char *
file_path (NitronicSettingsBackend *self,
           const char              *comp)
{
  g_autofree char *base = g_strconcat (comp, ".ini", NULL);

  return g_build_filename (self->dir, base, NULL);
}

static GKeyFile *
load_file (NitronicSettingsBackend *self,
           const char              *comp)
{
  g_autofree char *path = file_path (self, comp);
  GKeyFile *kf = g_key_file_new ();

  g_key_file_load_from_file (kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);

  return kf;
}

/* Cached copy of a component's file; caller holds self->lock. */
static GKeyFile *
get_file (NitronicSettingsBackend *self,
          const char              *comp)
{
  GKeyFile *kf = g_hash_table_lookup (self->files, comp);

  if (kf == NULL)
    {
      kf = load_file (self, comp);
      g_hash_table_insert (self->files, g_strdup (comp), kf);
    }

  return kf;
}

static gboolean
save_file (NitronicSettingsBackend *self,
           const char              *comp,
           GKeyFile                *kf)
{
  g_autofree char *path = file_path (self, comp);
  g_autofree char *data = NULL;
  g_autoptr (GError) error = NULL;
  gsize len;

  g_mkdir_with_parents (self->dir, 0700);

  data = g_key_file_to_data (kf, &len, NULL);
  if (!g_file_set_contents_full (path, data, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error))
    {
      g_warning ("Nitronic settings: could not save %s: %s", path, error->message);
      return FALSE;
    }

  return TRUE;
}

/* Keys whose value differs between two versions of a component's file. */
static GPtrArray *
diff_files (const char *comp,
            GKeyFile   *a,
            GKeyFile   *b)
{
  GPtrArray *changed = g_ptr_array_new_with_free_func (g_free);
  GKeyFile *files[2] = { a, b };

  for (int i = 0; i < 2; i++)
    {
      g_auto (GStrv) groups = g_key_file_get_groups (files[i], NULL);

      for (int g = 0; groups[g]; g++)
        {
          g_auto (GStrv) keys = g_key_file_get_keys (files[i], groups[g], NULL, NULL);

          for (int k = 0; keys && keys[k]; k++)
            {
              g_autofree char *va = g_key_file_get_value (a, groups[g], keys[k], NULL);
              g_autofree char *vb = g_key_file_get_value (b, groups[g], keys[k], NULL);

              /* a key present in both is only reported from the first file */
              if (i == 1 && va != NULL)
                continue;
              if (g_strcmp0 (va, vb) != 0)
                g_ptr_array_add (changed, join_key (comp, groups[g], keys[k]));
            }
        }
    }

  return changed;
}

/* Re-reads a component's file and returns the keys that changed since it was last
 * seen; caller holds self->lock and emits the changes after releasing it. */
static GPtrArray *
refresh_file (NitronicSettingsBackend *self,
              const char              *comp)
{
  GKeyFile *fresh = load_file (self, comp);
  GKeyFile *old = g_hash_table_lookup (self->files, comp);
  GPtrArray *changed;

  if (old == NULL)
    {
      g_autoptr (GKeyFile) empty = g_key_file_new ();
      changed = diff_files (comp, empty, fresh);
    }
  else
    changed = diff_files (comp, old, fresh);

  g_hash_table_insert (self->files, g_strdup (comp), fresh);

  return changed;
}

static void
emit_changed (NitronicSettingsBackend *self,
              GPtrArray               *keys)
{
  for (guint i = 0; i < keys->len; i++)
    g_settings_backend_changed (G_SETTINGS_BACKEND (self), keys->pdata[i], NULL);
}

static void
file_changed (GFileMonitor      *monitor,
              GFile             *file,
              GFile             *other_file,
              GFileMonitorEvent  event,
              gpointer           user_data)
{
  NitronicSettingsBackend *self = user_data;
  g_autoptr (GPtrArray) changed = NULL;
  g_autofree char *base = NULL;
  GFile *target = (event == G_FILE_MONITOR_EVENT_RENAMED && other_file) ? other_file : file;

  base = g_file_get_basename (target);
  if (base[0] == '.' || !g_str_has_suffix (base, ".ini"))
    return;

  base[strlen (base) - strlen (".ini")] = '\0';

  g_mutex_lock (&self->lock);
  changed = refresh_file (self, base);
  g_mutex_unlock (&self->lock);

  emit_changed (self, changed);
}

/* Write one value (NULL resets) into the cached file; caller holds self->lock. */
static gboolean
set_in_file (NitronicSettingsBackend *self,
             const char              *key,
             GVariant                *value,
             GHashTable              *dirty)
{
  g_autofree char *comp = NULL, *group = NULL, *name = NULL;
  GKeyFile *kf;

  if (!split_key (key, &comp, &group, &name) || name == NULL)
    return FALSE;

  kf = get_file (self, comp);

  if (value)
    {
      g_autofree char *text = g_variant_print (value, FALSE);
      g_key_file_set_value (kf, group, name, text);
    }
  else
    {
      g_key_file_remove_key (kf, group, name, NULL);
      if (g_key_file_has_group (kf, group))
        {
          g_auto (GStrv) left = g_key_file_get_keys (kf, group, NULL, NULL);
          if (left == NULL || left[0] == NULL)
            g_key_file_remove_group (kf, group, NULL);
        }
    }

  g_hash_table_add (dirty, g_steal_pointer (&comp));

  return TRUE;
}

/* Before changing a file, pick up whatever another process wrote to it since we last
 * read it; returns those changes for emission. Caller holds self->lock. */
static GPtrArray *
refresh_for_write (NitronicSettingsBackend *self,
                   const char              *key)
{
  g_autofree char *comp = NULL, *group = NULL, *name = NULL;

  if (!split_key (key, &comp, &group, &name))
    return g_ptr_array_new_with_free_func (g_free);

  return refresh_file (self, comp);
}

static void
save_dirty (NitronicSettingsBackend *self,
            GHashTable              *dirty)
{
  GHashTableIter iter;
  const char *comp;

  g_hash_table_iter_init (&iter, dirty);
  while (g_hash_table_iter_next (&iter, (gpointer *) &comp, NULL))
    save_file (self, comp, g_hash_table_lookup (self->files, comp));
}

/* GSettingsBackend */

static GVariant *
read_ours (NitronicSettingsBackend *self,
           const char              *key,
           const GVariantType      *expected_type)
{
  g_autofree char *comp = NULL, *group = NULL, *name = NULL;
  g_autofree char *text = NULL;
  GVariant *value = NULL;

  if (!split_key (key, &comp, &group, &name) || name == NULL)
    return NULL;

  g_mutex_lock (&self->lock);
  text = g_key_file_get_value (get_file (self, comp), group, name, NULL);
  g_mutex_unlock (&self->lock);

  if (text)
    {
      g_autoptr (GError) error = NULL;

      value = g_variant_parse (expected_type, text, NULL, NULL, &error);
      if (value == NULL)
        g_warning ("Nitronic settings: ignoring %s=%s in %s.ini: %s", name, text, comp, error->message);
    }

  return value;
}

static GVariant *
nitronic_settings_backend_read (GSettingsBackend   *backend,
                                const char         *key,
                                const GVariantType *expected_type,
                                gboolean            default_value)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);
  GVariant *value;

  if (!is_ours (key))
    return dconf_client_read_full (self->dconf, key,
                                   default_value ? DCONF_READ_DEFAULT_VALUE : DCONF_READ_FLAGS_NONE,
                                   NULL);

  if (default_value)
    return NULL;

  value = read_ours (self, key, expected_type);
  return value ? g_variant_take_ref (value) : NULL;
}

static GVariant *
nitronic_settings_backend_read_user_value (GSettingsBackend   *backend,
                                           const char         *key,
                                           const GVariantType *expected_type)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);
  GVariant *value;

  if (!is_ours (key))
    return dconf_client_read_full (self->dconf, key, DCONF_READ_USER_VALUE, NULL);

  value = read_ours (self, key, expected_type);
  return value ? g_variant_take_ref (value) : NULL;
}

static gboolean
write_ours (NitronicSettingsBackend *self,
            const char              *key,
            GVariant                *value,
            gpointer                 origin_tag)
{
  g_autoptr (GHashTable) dirty = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr (GPtrArray) external = NULL;
  gboolean ok;

  g_mutex_lock (&self->lock);
  external = refresh_for_write (self, key);
  ok = set_in_file (self, key, value, dirty);
  save_dirty (self, dirty);
  g_mutex_unlock (&self->lock);

  emit_changed (self, external);
  if (ok)
    g_settings_backend_changed (G_SETTINGS_BACKEND (self), key, origin_tag);

  return ok;
}

static gboolean
nitronic_settings_backend_write (GSettingsBackend *backend,
                                 const char       *key,
                                 GVariant         *value,
                                 gpointer          origin_tag)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);
  g_autoptr (GVariant) owned = g_variant_ref_sink (value);

  if (!is_ours (key))
    return dconf_client_write_fast (self->dconf, key, owned, NULL);

  return write_ours (self, key, owned, origin_tag);
}

static void
nitronic_settings_backend_reset (GSettingsBackend *backend,
                                 const char       *key,
                                 gpointer          origin_tag)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);

  if (!is_ours (key))
    dconf_client_write_fast (self->dconf, key, NULL, NULL);
  else
    write_ours (self, key, NULL, origin_tag);
}

typedef struct
{
  NitronicSettingsBackend *self;
  DConfChangeset *dconf_changes;
  GHashTable *dirty;
  GPtrArray *ours;
} TreeWrite;

static gboolean
tree_write_one (gpointer key,
                gpointer value,
                gpointer user_data)
{
  TreeWrite *tw = user_data;

  if (is_ours (key))
    {
      if (set_in_file (tw->self, key, value, tw->dirty))
        g_ptr_array_add (tw->ours, g_strdup (key));
    }
  else
    dconf_changeset_set (tw->dconf_changes, key, value);

  return FALSE;
}

static gboolean
tree_refresh_one (gpointer key,
                  gpointer value,
                  gpointer user_data)
{
  TreeWrite *tw = user_data;

  if (is_ours (key))
    {
      g_autoptr (GPtrArray) external = refresh_for_write (tw->self, key);
      for (guint i = 0; i < external->len; i++)
        g_ptr_array_add (tw->ours, g_strdup (external->pdata[i]));
    }

  return FALSE;
}

static gboolean
nitronic_settings_backend_write_tree (GSettingsBackend *backend,
                                      GTree            *tree,
                                      gpointer          origin_tag)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);
  g_autoptr (GPtrArray) external = g_ptr_array_new_with_free_func (g_free);
  TreeWrite tw = {
    .self = self,
    .dconf_changes = dconf_changeset_new (),
    .dirty = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL),
    .ours = g_ptr_array_new_with_free_func (g_free),
  };
  gboolean ok = TRUE;

  g_mutex_lock (&self->lock);
  {
    TreeWrite refresh = { .self = self, .ours = external };
    g_tree_foreach (tree, tree_refresh_one, &refresh);
  }
  g_tree_foreach (tree, tree_write_one, &tw);
  save_dirty (self, tw.dirty);
  g_mutex_unlock (&self->lock);

  emit_changed (self, external);
  for (guint i = 0; i < tw.ours->len; i++)
    g_settings_backend_changed (backend, tw.ours->pdata[i], origin_tag);

  if (!dconf_changeset_is_empty (tw.dconf_changes))
    ok = dconf_client_change_fast (self->dconf, tw.dconf_changes, NULL);

  dconf_changeset_unref (tw.dconf_changes);
  g_hash_table_unref (tw.dirty);
  g_ptr_array_unref (tw.ours);

  return ok;
}

static gboolean
nitronic_settings_backend_get_writable (GSettingsBackend *backend,
                                        const char       *key)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);

  if (is_ours (key))
    return TRUE;

  return dconf_client_is_writable (self->dconf, key);
}

static void
nitronic_settings_backend_subscribe (GSettingsBackend *backend,
                                     const char       *name)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);

  if (!is_ours (name))
    dconf_client_watch_fast (self->dconf, name);
}

static void
nitronic_settings_backend_unsubscribe (GSettingsBackend *backend,
                                       const char       *name)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (backend);

  if (!is_ours (name))
    dconf_client_unwatch_fast (self->dconf, name);
}

static void
nitronic_settings_backend_sync (GSettingsBackend *backend)
{
  dconf_client_sync (NITRONIC_SETTINGS_BACKEND (backend)->dconf);
}

static GPermission *
nitronic_settings_backend_get_permission (GSettingsBackend *backend,
                                          const char       *path)
{
  return g_simple_permission_new (TRUE);
}

/* dconf notifications */

static void
dconf_changed (DConfClient        *client,
               const char         *prefix,
               const char * const *changes,
               const char         *tag,
               gpointer            user_data)
{
  GSettingsBackend *backend = user_data;

  if (changes[0] == NULL)
    return;

  if (changes[1] == NULL && changes[0][0] == '\0')
    {
      if (g_str_has_suffix (prefix, "/"))
        g_settings_backend_path_changed (backend, prefix, NULL);
      else
        g_settings_backend_changed (backend, prefix, NULL);
    }
  else
    g_settings_backend_keys_changed (backend, prefix, changes, NULL);
}

static void
dconf_writability_changed (DConfClient *client,
                           const char  *path,
                           gpointer     user_data)
{
  GSettingsBackend *backend = user_data;

  if (g_str_has_suffix (path, "/"))
    g_settings_backend_path_writable_changed (backend, path);
  else
    g_settings_backend_writable_changed (backend, path);
}

/* One-time import of the values GNOME's names kept in dconf. */

static const struct
{
  const char *from;
  const char *to;
} import_map[] = {
  { "/org/gnome/mutter/", ROOT "compositor/" },
  { "/org/gnome/shell/", ROOT "shell/" },
  { "/org/gnome/settings-daemon/", ROOT "daemon/" },
  { "/org/gnome/login-screen/", ROOT "greeter/" },
  { "/org/gnome/gnome-session/", ROOT "session/" },
  { "/org/gnome/nitronic-session/", ROOT "session/" },
  { "/org/gnome/control-center/", ROOT "settings/" },
  { "/org/gnome/portal/", ROOT "portal/" },
};

/* GNOME-path prefixes that may appear inside values (e.g. the list of custom
 * keybinding paths) and must point to the new place. */
static char *
rewrite_paths (const char *s)
{
  GString *out = g_string_new (s);

  for (gsize i = 0; i < G_N_ELEMENTS (import_map); i++)
    g_string_replace (out, import_map[i].from, import_map[i].to, 0);

  return g_string_free (out, FALSE);
}

static GVariant *
rewrite_value (GVariant *value)
{
  if (g_variant_is_of_type (value, G_VARIANT_TYPE_STRING))
    {
      g_autofree char *s = rewrite_paths (g_variant_get_string (value, NULL));
      return g_variant_new_string (s);
    }

  if (g_variant_is_of_type (value, G_VARIANT_TYPE_STRING_ARRAY))
    {
      g_autofree const char **in = g_variant_get_strv (value, NULL);
      g_autoptr (GPtrArray) out = g_ptr_array_new_with_free_func (g_free);

      for (int i = 0; in[i]; i++)
        g_ptr_array_add (out, rewrite_paths (in[i]));

      return g_variant_new_strv ((const char * const *) out->pdata, out->len);
    }

  return g_variant_ref (value);
}

static void
import_dir (NitronicSettingsBackend *self,
            const char              *from,
            const char              *to,
            GHashTable              *dirty,
            guint                   *count)
{
  g_auto (GStrv) names = dconf_client_list (self->dconf, from, NULL);

  for (int i = 0; names && names[i]; i++)
    {
      g_autofree char *src = g_strconcat (from, names[i], NULL);
      g_autofree char *dst = g_strconcat (to, names[i], NULL);

      /* GNOME extensions' settings have nothing to map to */
      if (g_str_equal (src, "/org/gnome/shell/extensions/"))
        continue;

      if (g_str_has_suffix (names[i], "/"))
        import_dir (self, src, dst, dirty, count);
      else
        {
          g_autoptr (GVariant) value = dconf_client_read_full (self->dconf, src, DCONF_READ_USER_VALUE, NULL);

          if (value)
            {
              g_autoptr (GVariant) rewritten = rewrite_value (value);
              if (set_in_file (self, dst, rewritten, dirty))
                (*count)++;
            }
        }
    }
}

static void
import_from_dconf (NitronicSettingsBackend *self)
{
  g_autofree char *marker = g_build_filename (self->dir, IMPORTED_MARKER, NULL);
  g_autofree char *lock = g_build_filename (self->dir, IMPORT_LOCK, NULL);
  g_autoptr (GHashTable) dirty = NULL;
  GStatBuf st;
  guint count = 0;
  int fd;

  if (g_file_test (marker, G_FILE_TEST_EXISTS))
    return;

  g_mkdir_with_parents (self->dir, 0700);

  /* another process is importing; a lock older than a minute is left over from a crash */
  if (g_stat (lock, &st) == 0 && st.st_mtime + 60 < g_get_real_time () / G_USEC_PER_SEC)
    g_unlink (lock);

  fd = g_open (lock, O_CREAT | O_EXCL | O_WRONLY, 0600);
  if (fd < 0)
    return;
  close (fd);

  dirty = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  g_mutex_lock (&self->lock);
  for (gsize i = 0; i < G_N_ELEMENTS (import_map); i++)
    import_dir (self, import_map[i].from, import_map[i].to, dirty, &count);
  save_dirty (self, dirty);
  g_mutex_unlock (&self->lock);

  g_file_set_contents (marker, "Settings were imported from dconf once; delete this file to import again.\n", -1, NULL);
  g_unlink (lock);

  if (count)
    g_message ("Nitronic settings: imported %u values from dconf into %s", count, self->dir);
}

/* GObject */

static void
nitronic_settings_backend_init (NitronicSettingsBackend *self)
{
  g_autoptr (GFile) dir = NULL;

  g_mutex_init (&self->lock);
  self->dir = g_build_filename (g_get_user_config_dir (), "nitronic", NULL);
  self->files = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_key_file_unref);

  self->dconf = dconf_client_new ();
  g_signal_connect_object (self->dconf, "changed", G_CALLBACK (dconf_changed), self, 0);
  g_signal_connect_object (self->dconf, "writability-changed", G_CALLBACK (dconf_writability_changed), self, 0);

  import_from_dconf (self);

  g_mkdir_with_parents (self->dir, 0700);
  dir = g_file_new_for_path (self->dir);
  self->monitor = g_file_monitor_directory (dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
  if (self->monitor)
    g_signal_connect (self->monitor, "changed", G_CALLBACK (file_changed), self);
}

static void
nitronic_settings_backend_finalize (GObject *object)
{
  NitronicSettingsBackend *self = NITRONIC_SETTINGS_BACKEND (object);

  if (self->monitor)
    {
      g_signal_handlers_disconnect_by_data (self->monitor, self);
      g_file_monitor_cancel (self->monitor);
      g_object_unref (self->monitor);
    }
  g_clear_object (&self->dconf);
  g_hash_table_unref (self->files);
  g_free (self->dir);
  g_mutex_clear (&self->lock);

  G_OBJECT_CLASS (nitronic_settings_backend_parent_class)->finalize (object);
}

static void
nitronic_settings_backend_class_init (NitronicSettingsBackendClass *class)
{
  GObjectClass *object_class = G_OBJECT_CLASS (class);

  object_class->finalize = nitronic_settings_backend_finalize;

  class->read = nitronic_settings_backend_read;
  class->read_user_value = nitronic_settings_backend_read_user_value;
  class->write = nitronic_settings_backend_write;
  class->write_tree = nitronic_settings_backend_write_tree;
  class->reset = nitronic_settings_backend_reset;
  class->get_writable = nitronic_settings_backend_get_writable;
  class->subscribe = nitronic_settings_backend_subscribe;
  class->unsubscribe = nitronic_settings_backend_unsubscribe;
  class->sync = nitronic_settings_backend_sync;
  class->get_permission = nitronic_settings_backend_get_permission;
}

static void
nitronic_settings_backend_class_finalize (NitronicSettingsBackendClass *class)
{
}

/* GIO module entry points. Priority above dconf's (100), so it is the default
 * wherever this module is on GIO_EXTRA_MODULES; GSETTINGS_BACKEND=dconf still
 * selects plain dconf (the login screen does). */

G_MODULE_EXPORT void
g_io_module_load (GIOModule *module)
{
  g_type_module_use (G_TYPE_MODULE (module));
  nitronic_settings_backend_register_type (G_TYPE_MODULE (module));
  g_io_extension_point_implement (G_SETTINGS_BACKEND_EXTENSION_POINT_NAME,
                                  nitronic_settings_backend_get_type (),
                                  "nitronic", 200);
}

G_MODULE_EXPORT void
g_io_module_unload (GIOModule *module)
{
  g_assert_not_reached ();
}

G_MODULE_EXPORT char **
g_io_module_query (void)
{
  return g_strsplit (G_SETTINGS_BACKEND_EXTENSION_POINT_NAME, "!", 0);
}
