/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The apps pinned to the dash, kept in the favorite-apps setting and
 * filtered through the user's parental controls.
 * Replaces js/ui/appFavorites.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>

#include "shell-app-favorites.h"
#include "shell-app-system.h"
#include "shell-global.h"
#include "shell-notification.h"
#include "shell-parental-controls.h"

#define FAVORITE_APPS_KEY "favorite-apps"

struct _ShellAppFavorites
{
  GObject parent_instance;

  GPtrArray *favorites;   /* ShellApp, in order */
};

enum
{
  CHANGED,
  N_SIGNALS,
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellAppFavorites, shell_app_favorites, G_TYPE_OBJECT)

static gboolean
app_allowed (ShellApp *app)
{
  GDesktopAppInfo *info = shell_app_get_app_info (app);

  return info &&
         shell_parental_controls_should_show_app (shell_parental_controls_get_default (),
                                                  G_APP_INFO (info));
}

static void
reload (ShellAppFavorites *self)
{
  ShellAppSystem *app_system = shell_app_system_get_default ();
  g_auto (GStrv) ids = g_settings_get_strv (shell_global_get_settings (shell_global_get ()), FAVORITE_APPS_KEY);

  g_ptr_array_set_size (self->favorites, 0);
  for (int i = 0; ids[i]; i++)
    {
      ShellApp *app = shell_app_system_lookup_app (app_system, ids[i]);

      if (!app || !app_allowed (app) || g_ptr_array_find (self->favorites, app, NULL))
        continue;
      g_ptr_array_add (self->favorites, g_object_ref (app));
    }
}

static void
update_favorites (ShellAppFavorites *self)
{
  g_autoptr (GPtrArray) old = g_ptr_array_copy (self->favorites, (GCopyFunc) g_object_ref, NULL);
  gboolean changed;

  g_ptr_array_set_free_func (old, g_object_unref);
  reload (self);

  changed = old->len != self->favorites->len;
  for (guint i = 0; !changed && i < old->len; i++)
    changed = old->pdata[i] != self->favorites->pdata[i];

  if (changed)
    g_signal_emit (self, signals[CHANGED], 0);
}

static GPtrArray *
get_ids (ShellAppFavorites *self)
{
  GPtrArray *ids = g_ptr_array_new_with_free_func (g_free);

  for (guint i = 0; i < self->favorites->len; i++)
    g_ptr_array_add (ids, g_strdup (shell_app_get_id (self->favorites->pdata[i])));
  return ids;
}

static void
save_ids (GPtrArray *ids)
{
  g_ptr_array_add (ids, NULL);
  g_settings_set_strv (shell_global_get_settings (shell_global_get ()), FAVORITE_APPS_KEY, (const char * const *) ids->pdata);
  g_ptr_array_remove_index (ids, ids->len - 1);
}

static int
find_id (ShellAppFavorites *self,
         const char        *app_id)
{
  for (guint i = 0; i < self->favorites->len; i++)
    {
      if (g_strcmp0 (shell_app_get_id (self->favorites->pdata[i]), app_id) == 0)
        return i;
    }
  return -1;
}

static gboolean
add_favorite (ShellAppFavorites *self,
              const char        *app_id,
              int                pos)
{
  g_autoptr (GPtrArray) ids = NULL;
  ShellApp *app;

  if (find_id (self, app_id) >= 0)
    return FALSE;

  app = shell_app_system_lookup_app (shell_app_system_get_default (), app_id);
  if (!app || !app_allowed (app))
    return FALSE;

  ids = get_ids (self);
  if (pos < 0 || (guint) pos > ids->len)
    g_ptr_array_add (ids, g_strdup (app_id));
  else
    g_ptr_array_insert (ids, pos, g_strdup (app_id));
  save_ids (ids);
  return TRUE;
}

static gboolean
remove_favorite (ShellAppFavorites *self,
                 const char        *app_id)
{
  g_autoptr (GPtrArray) ids = NULL;
  int index = find_id (self, app_id);

  if (index < 0)
    return FALSE;

  ids = get_ids (self);
  g_ptr_array_remove_index (ids, index);
  save_ids (ids);
  return TRUE;
}

typedef struct
{
  char *app_id;
  int pos;      /* -1 to remove on undo */
} UndoData;

static void
undo_data_free (gpointer data)
{
  UndoData *undo = data;

  g_free (undo->app_id);
  g_free (undo);
}

static void
on_undo (gpointer data)
{
  UndoData *undo = data;
  ShellAppFavorites *self = shell_app_favorites_get_default ();

  if (undo->pos < 0)
    remove_favorite (self, undo->app_id);
  else
    add_favorite (self, undo->app_id, undo->pos);
}

static void
show_notification (const char *title,
                   const char *app_id,
                   int         undo_pos)
{
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  ShellNotification *notification = shell_notification_new (source);
  UndoData *undo = g_new0 (UndoData, 1);

  undo->app_id = g_strdup (app_id);
  undo->pos = undo_pos;

  shell_notification_set_title (notification, title);
  shell_notification_set_is_transient (notification, TRUE);
  g_object_set (notification, "for-feedback", TRUE, NULL);
  shell_notification_add_action (notification, _("Undo"), on_undo, undo, undo_data_free);
  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);   /* the source holds it until it's destroyed */
}

static void
shell_app_favorites_finalize (GObject *object)
{
  ShellAppFavorites *self = SHELL_APP_FAVORITES (object);

  g_clear_pointer (&self->favorites, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_app_favorites_parent_class)->finalize (object);
}

static void
shell_app_favorites_class_init (ShellAppFavoritesClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_app_favorites_finalize;

  signals[CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_app_favorites_init (ShellAppFavorites *self)
{
  self->favorites = g_ptr_array_new_with_free_func (g_object_unref);

  g_signal_connect_object (shell_parental_controls_get_default (), "app-filter-changed",
                           G_CALLBACK (update_favorites), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_app_system_get_default (), "installed-changed",
                           G_CALLBACK (update_favorites), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_settings (shell_global_get ()), "changed::" FAVORITE_APPS_KEY,
                           G_CALLBACK (update_favorites), self, G_CONNECT_SWAPPED);

  reload (self);
}

/**
 * shell_app_favorites_get_default:
 *
 * Returns: (transfer none): the favorites
 */
ShellAppFavorites *
shell_app_favorites_get_default (void)
{
  static ShellAppFavorites *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_APP_FAVORITES, NULL);
  return instance;
}

/**
 * shell_app_favorites_get_favorites:
 * @self: the favorites
 *
 * Returns: (transfer container) (element-type ShellApp): the favorite apps, in order
 */
GList *
shell_app_favorites_get_favorites (ShellAppFavorites *self)
{
  GList *list = NULL;

  g_return_val_if_fail (SHELL_IS_APP_FAVORITES (self), NULL);

  for (int i = self->favorites->len - 1; i >= 0; i--)
    list = g_list_prepend (list, self->favorites->pdata[i]);
  return list;
}

guint
shell_app_favorites_get_n_favorites (ShellAppFavorites *self)
{
  g_return_val_if_fail (SHELL_IS_APP_FAVORITES (self), 0);

  return self->favorites->len;
}

/**
 * shell_app_favorites_get_position:
 * @self: the favorites
 * @app: an app
 *
 * Returns: the position of @app among the favorites, or -1
 */
int
shell_app_favorites_get_position (ShellAppFavorites *self,
                                  ShellApp          *app)
{
  guint index;

  g_return_val_if_fail (SHELL_IS_APP_FAVORITES (self), -1);

  if (!g_ptr_array_find (self->favorites, app, &index))
    return -1;
  return index;
}

gboolean
shell_app_favorites_is_favorite (ShellAppFavorites *self,
                                 const char        *app_id)
{
  g_return_val_if_fail (SHELL_IS_APP_FAVORITES (self), FALSE);

  return find_id (self, app_id) >= 0;
}

/**
 * shell_app_favorites_add_favorite_at_pos:
 * @self: the favorites
 * @app_id: the app to pin
 * @pos: the position, or -1 for the end
 *
 * Pins the app and shows a notification offering to undo it.
 */
void
shell_app_favorites_add_favorite_at_pos (ShellAppFavorites *self,
                                         const char        *app_id,
                                         int                pos)
{
  g_autofree char *title = NULL;
  ShellApp *app;

  g_return_if_fail (SHELL_IS_APP_FAVORITES (self));

  if (!add_favorite (self, app_id, pos))
    return;

  app = shell_app_system_lookup_app (shell_app_system_get_default (), app_id);
  title = g_strdup_printf (_("%s Pinned to Dash"), shell_app_get_name (app));
  show_notification (title, app_id, -1);
}

void
shell_app_favorites_add_favorite (ShellAppFavorites *self,
                                  const char        *app_id)
{
  shell_app_favorites_add_favorite_at_pos (self, app_id, -1);
}

void
shell_app_favorites_move_favorite_to_pos (ShellAppFavorites *self,
                                          const char        *app_id,
                                          int                pos)
{
  g_return_if_fail (SHELL_IS_APP_FAVORITES (self));

  remove_favorite (self, app_id);
  add_favorite (self, app_id, pos);
}

/**
 * shell_app_favorites_remove_favorite:
 * @self: the favorites
 * @app_id: the app to unpin
 *
 * Unpins the app and shows a notification offering to undo it.
 */
void
shell_app_favorites_remove_favorite (ShellAppFavorites *self,
                                     const char        *app_id)
{
  g_autofree char *title = NULL;
  g_autoptr (ShellApp) app = NULL;
  int pos;

  g_return_if_fail (SHELL_IS_APP_FAVORITES (self));

  pos = find_id (self, app_id);
  if (pos < 0)
    return;

  app = g_object_ref (self->favorites->pdata[pos]);
  if (!remove_favorite (self, app_id))
    return;

  title = g_strdup_printf (_("%s Unpinned From Dash"), shell_app_get_name (app));
  show_notification (title, app_id, pos);
}
