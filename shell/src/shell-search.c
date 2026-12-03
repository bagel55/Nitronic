/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Search in the overview: the providers (installed apps and system actions,
 * and other apps over D-Bus), the results view and the controller tying it
 * to the search entry. Replaces js/ui/search.js,
 * js/ui/remoteSearch.js and js/ui/searchController.js.
 */

#include "config.h"

#include <gio/gdesktopappinfo.h>
#include <clutter/clutter-pango.h>
#include <glib/gi18n-lib.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-action-modes.h"
#include "shell-app-display.h"
#include "shell-app-system.h"
#include "shell-app-usage.h"
#include "shell-ease.h"
#include "shell-entry-menu.h"
#include "shell-global.h"
#include "shell-icon-grid.h"
#include "shell-layout-manager.h"
#include "shell-overview.h"
#include "shell-parental-controls.h"
#include "shell-search.h"
#include "shell-search-private.h"
#include "shell-spinner.h"
#include "shell-switcher-popup.h"
#include "shell-system-actions.h"
#include "shell-util.h"

#define SEARCH_PROVIDERS_SCHEMA "org.gnome.desktop.search-providers"
#define KEY_FILE_GROUP "Shell Search Provider"

#define MAX_LIST_SEARCH_RESULTS_ROWS 5
#define SEARCH_SPINNER_SIZE 64
#define SEARCH_TIMEOUT 150
#define LIST_RESULT_ICON_SIZE 24
#define PROVIDER_ICON_SIZE 32

static const char search_provider_xml[] =
  "<node>"
  "<interface name='org.gnome.Shell.SearchProvider'>"
  "<method name='GetInitialResultSet'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='as' direction='out'/>"
  "</method>"
  "<method name='GetSubsearchResultSet'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='as' direction='out'/>"
  "</method>"
  "<method name='GetResultMetas'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='aa{sv}' direction='out'/>"
  "</method>"
  "<method name='ActivateResult'>"
  "  <arg type='s' direction='in'/>"
  "</method>"
  "</interface>"
  "</node>";

static const char search_provider2_xml[] =
  "<node>"
  "<interface name='org.gnome.Shell.SearchProvider2'>"
  "<method name='GetInitialResultSet'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='as' direction='out'/>"
  "</method>"
  "<method name='GetSubsearchResultSet'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='as' direction='out'/>"
  "</method>"
  "<method name='GetResultMetas'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='aa{sv}' direction='out'/>"
  "</method>"
  "<method name='ActivateResult'>"
  "  <arg type='s' direction='in'/>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='u' direction='in'/>"
  "</method>"
  "<method name='LaunchSearch'>"
  "  <arg type='as' direction='in'/>"
  "  <arg type='u' direction='in'/>"
  "</method>"
  "</interface>"
  "</node>";

typedef struct _ShellSearchResultsView ShellSearchResultsView;
typedef struct _ShellSearchResultsBase ShellSearchResultsBase;

/* Highlighting the search terms in result descriptions */

GRegex *
_shell_search_highlighter_new (GStrv terms)
{
  g_autoptr (GString) pattern = g_string_new (NULL);

  for (int i = 0; terms && terms[i]; i++)
    {
      g_autofree char *escaped = NULL;

      if (!*terms[i])
        continue;
      escaped = g_regex_escape_string (terms[i], -1);
      if (pattern->len > 0)
        g_string_append_c (pattern, '|');
      g_string_append (pattern, escaped);
    }

  if (pattern->len == 0)
    return NULL;

  return g_regex_new (pattern->str, G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, NULL);
}

char *
_shell_search_highlight_terms (GRegex     *regex,
                               const char *text)
{
  g_autoptr (GMatchInfo) match = NULL;
  g_autoptr (GString) result = g_string_new (NULL);
  int last_end = 0;

  if (!regex)
    return g_markup_escape_text (text, -1);

  g_regex_match (regex, text, 0, &match);
  while (g_match_info_matches (match))
    {
      int start, end;

      if (g_match_info_fetch_pos (match, 0, &start, &end) && end > start)
        {
          g_autofree char *unmatched = g_markup_escape_text (text + last_end, start - last_end);
          g_autofree char *matched = g_markup_escape_text (text + start, end - start);

          g_string_append (result, unmatched);
          g_string_append_printf (result, "<b>%s</b>", matched);
          last_end = end;
        }
      g_match_info_next (match, NULL);
    }

  {
    g_autofree char *unmatched = g_markup_escape_text (text + last_end, -1);

    g_string_append (result, unmatched);
  }

  return g_string_free (g_steal_pointer (&result), FALSE);
}

/* ResultMeta: what a provider tells about a result */

typedef struct
{
  grefcount ref;
  char *id;
  char *name;
  char *description;
  char *clipboard_text;

  ShellApp *app;          /* an app result */
  char *icon_name;        /* a system action */
  GVariant *meta;         /* a remote result: a{sv} */
} ResultMeta;

static ResultMeta *
result_meta_new (const char *id,
                 const char *name)
{
  ResultMeta *meta = g_new0 (ResultMeta, 1);

  g_ref_count_init (&meta->ref);
  meta->id = g_strdup (id);
  meta->name = g_strdup (name);
  return meta;
}

static ResultMeta *
result_meta_ref (ResultMeta *meta)
{
  g_ref_count_inc (&meta->ref);
  return meta;
}

static void
result_meta_unref (ResultMeta *meta)
{
  if (!g_ref_count_dec (&meta->ref))
    return;

  g_free (meta->id);
  g_free (meta->name);
  g_free (meta->description);
  g_free (meta->clipboard_text);
  g_clear_object (&meta->app);
  g_free (meta->icon_name);
  g_clear_pointer (&meta->meta, g_variant_unref);
  g_free (meta);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (ResultMeta, result_meta_unref)

static ClutterActor *
result_meta_create_icon (int      size,
                         gpointer data)
{
  ResultMeta *meta = data;
  g_autoptr (GIcon) gicon = NULL;
  g_autoptr (GVariant) value = NULL;

  if (meta->app)
    return shell_app_create_icon_texture (meta->app, size);

  if (meta->icon_name)
    {
      StThemeContext *context = st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ()));
      int scale_factor = st_theme_context_get_scale_factor (context);

      return g_object_new (ST_TYPE_ICON,
                           "icon-name", meta->icon_name,
                           "width", (float) (size * scale_factor),
                           "height", (float) (size * scale_factor),
                           "style-class", "system-action-icon",
                           NULL);
    }

  if (!meta->meta)
    return NULL;

  if ((value = g_variant_lookup_value (meta->meta, "icon", NULL)))
    {
      gicon = g_icon_deserialize (value);
    }
  else if ((value = g_variant_lookup_value (meta->meta, "gicon", G_VARIANT_TYPE_STRING)))
    {
      gicon = g_icon_new_for_string (g_variant_get_string (value, NULL), NULL);
    }
  else if ((value = g_variant_lookup_value (meta->meta, "icon-data", G_VARIANT_TYPE ("(iiibiiay)"))))
    {
      int width, height, rowstride, bits_per_sample, n_channels;
      gboolean has_alpha;
      g_autoptr (GVariant) data_variant = NULL;
      gsize len;
      const guchar *bytes;

      g_variant_get (value, "(iiibii@ay)", &width, &height, &rowstride, &has_alpha,
                     &bits_per_sample, &n_channels, &data_variant);
      bytes = g_variant_get_fixed_array (data_variant, &len, 1);
      if (len > 0)
        {
          /* The pixbuf frees its data: give it a copy the variant doesn't own */
          guchar *copy = g_memdup2 (bytes, len);

          gicon = G_ICON (shell_util_create_pixbuf_from_data (copy, len, GDK_COLORSPACE_RGB,
                                                              has_alpha, bits_per_sample,
                                                              width, height, rowstride));
          if (!gicon)
            g_free (copy);
        }
    }

  if (!gicon)
    return NULL;

  return g_object_new (ST_TYPE_ICON, "gicon", gicon, "icon-size", size, NULL);
}

/* ShellSearchProvider */

#define SHELL_TYPE_SEARCH_PROVIDER (shell_search_provider_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellSearchProvider, shell_search_provider, SHELL, SEARCH_PROVIDER, GObject)

struct _ShellSearchProviderClass
{
  GObjectClass parent_class;

  void           (*get_result_set)        (ShellSearchProvider  *self,
                                           GStrv                 previous,
                                           GStrv                 terms,
                                           GCancellable         *cancellable,
                                           GAsyncReadyCallback   callback,
                                           gpointer              user_data);
  void           (*get_result_metas)      (ShellSearchProvider  *self,
                                           GStrv                 ids,
                                           GCancellable         *cancellable,
                                           GAsyncReadyCallback   callback,
                                           gpointer              user_data);
  GStrv          (*filter_results)        (ShellSearchProvider  *self,
                                           GStrv                 results,
                                           int                   max_number);
  void           (*activate_result)       (ShellSearchProvider  *self,
                                           const char           *id,
                                           GStrv                 terms);
  void           (*launch_search)         (ShellSearchProvider  *self,
                                           GStrv                 terms);
  ClutterActor * (*create_result_object)  (ShellSearchProvider  *self,
                                           ResultMeta           *meta);
};

typedef struct
{
  char *id;
  GDesktopAppInfo *app_info;
  gboolean is_remote;
  gboolean can_launch_search;
  int max_results;
  gboolean search_in_progress;
  ShellSearchResultsBase *display;   /* owned by the view's content */
} ShellSearchProviderPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellSearchProvider, shell_search_provider, G_TYPE_OBJECT)

#define PROVIDER_PRIV(o) ((ShellSearchProviderPrivate *) shell_search_provider_get_instance_private (SHELL_SEARCH_PROVIDER (o)))

static GStrv
shell_search_provider_real_filter_results (ShellSearchProvider *self,
                                           GStrv                results,
                                           int                  max_number)
{
  guint n = g_strv_length (results);
  GStrv filtered = g_new0 (char *, MIN (n, (guint) max_number) + 1);

  for (guint i = 0; i < n && i < (guint) max_number; i++)
    filtered[i] = g_strdup (results[i]);
  return filtered;
}

static void
shell_search_provider_real_activate_result (ShellSearchProvider *self,
                                            const char          *id,
                                            GStrv                terms)
{
}

static void
shell_search_provider_real_launch_search (ShellSearchProvider *self,
                                          GStrv                terms)
{
}

static ClutterActor *
shell_search_provider_real_create_result_object (ShellSearchProvider *self,
                                                 ResultMeta          *meta)
{
  return NULL;
}

static void
shell_search_provider_finalize (GObject *object)
{
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (object);

  g_free (priv->id);
  g_clear_object (&priv->app_info);

  G_OBJECT_CLASS (shell_search_provider_parent_class)->finalize (object);
}

static void
shell_search_provider_class_init (ShellSearchProviderClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_search_provider_finalize;

  klass->filter_results = shell_search_provider_real_filter_results;
  klass->activate_result = shell_search_provider_real_activate_result;
  klass->launch_search = shell_search_provider_real_launch_search;
  klass->create_result_object = shell_search_provider_real_create_result_object;
}

static void
shell_search_provider_init (ShellSearchProvider *self)
{
  PROVIDER_PRIV (self)->max_results = -1;
}

static GStrv
provider_result_set_finish (GAsyncResult *result)
{
  g_autoptr (GError) error = NULL;
  GStrv results = g_task_propagate_pointer (G_TASK (result), &error);

  return results ? results : g_new0 (char *, 1);
}

static GPtrArray *
provider_result_metas_finish (GAsyncResult *result,
                              GError      **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* AppSearchProvider: installed apps and system actions */

typedef ShellSearchProvider ShellAppSearchProvider;
typedef ShellSearchProviderClass ShellAppSearchProviderClass;

static GType shell_app_search_provider_get_type (void);
G_DEFINE_TYPE (ShellAppSearchProvider, shell_app_search_provider, SHELL_TYPE_SEARCH_PROVIDER)

static int
compare_by_usage (gconstpointer a,
                  gconstpointer b)
{
  return shell_app_usage_compare (shell_app_usage_get_default (),
                                  *(const char **) a, *(const char **) b);
}

static GStrv
app_search (GStrv terms)
{
  ShellAppSystem *app_system = shell_app_system_get_default ();
  ShellParentalControls *parental = shell_parental_controls_get_default ();
  g_autofree char *query = g_strjoinv (" ", terms);
  char ***groups = shell_app_system_search (query);
  g_autoptr (GPtrArray) results = g_ptr_array_new_with_free_func (g_free);
  g_auto (GStrv) actions = NULL;

  for (int i = 0; groups && groups[i]; i++)
    {
      g_autoptr (GPtrArray) group = g_ptr_array_new ();

      for (int j = 0; groups[i][j]; j++)
        {
          ShellApp *app = shell_app_system_lookup_app (app_system, groups[i][j]);
          GDesktopAppInfo *info = app ? shell_app_get_app_info (app) : NULL;

          if (info && shell_parental_controls_should_show_app (parental, G_APP_INFO (info)))
            g_ptr_array_add (group, groups[i][j]);
        }

      g_ptr_array_sort (group, compare_by_usage);
      for (guint j = 0; j < group->len; j++)
        g_ptr_array_add (results, g_strdup (group->pdata[j]));
      g_strfreev (groups[i]);
    }
  g_free (groups);

  actions = shell_system_actions_get_matching_actions (shell_system_actions_get_default (),
                                                       (const char * const *) terms);
  for (int i = 0; actions && actions[i]; i++)
    g_ptr_array_add (results, g_strdup (actions[i]));

  g_ptr_array_add (results, NULL);
  return (GStrv) g_ptr_array_free (g_steal_pointer (&results), FALSE);
}

typedef struct
{
  GTask *task;
  GStrv terms;
  gulong handler_id;
} PendingSearch;

static void
on_parental_initialized (ShellParentalControls *parental,
                         gpointer               data)
{
  PendingSearch *pending = data;

  if (!shell_parental_controls_get_initialized (parental))
    return;

  g_signal_handler_disconnect (parental, pending->handler_id);
  g_task_return_pointer (pending->task, app_search (pending->terms), (GDestroyNotify) g_strfreev);
  g_object_unref (pending->task);
  g_strfreev (pending->terms);
  g_free (pending);
}

static void
app_provider_get_result_set (ShellSearchProvider *self,
                             GStrv                previous,
                             GStrv                terms,
                             GCancellable        *cancellable,
                             GAsyncReadyCallback  callback,
                             gpointer             user_data)
{
  ShellParentalControls *parental = shell_parental_controls_get_default ();
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  /* Defer until the parental controls are initialised, so the results
   * can be filtered correctly */
  if (!shell_parental_controls_get_initialized (parental))
    {
      PendingSearch *pending = g_new0 (PendingSearch, 1);

      pending->task = task;
      pending->terms = g_strdupv (terms);
      pending->handler_id = g_signal_connect (parental, "app-filter-changed",
                                              G_CALLBACK (on_parental_initialized), pending);
      return;
    }

  g_task_return_pointer (task, app_search (terms), (GDestroyNotify) g_strfreev);
  g_object_unref (task);
}

static void
app_provider_get_result_metas (ShellSearchProvider *self,
                               GStrv                ids,
                               GCancellable        *cancellable,
                               GAsyncReadyCallback  callback,
                               gpointer             user_data)
{
  ShellAppSystem *app_system = shell_app_system_get_default ();
  ShellSystemActions *actions = shell_system_actions_get_default ();
  GPtrArray *metas = g_ptr_array_new_with_free_func ((GDestroyNotify) result_meta_unref);
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  for (int i = 0; ids[i]; i++)
    {
      ResultMeta *meta;

      if (g_str_has_suffix (ids[i], ".desktop"))
        {
          ShellApp *app = shell_app_system_lookup_app (app_system, ids[i]);

          if (!app)
            continue;
          meta = result_meta_new (shell_app_get_id (app), shell_app_get_name (app));
          meta->app = g_object_ref (app);
        }
      else
        {
          meta = result_meta_new (ids[i], shell_system_actions_get_name (actions, ids[i]));
          meta->icon_name = g_strdup (shell_system_actions_get_icon_name (actions, ids[i]));
        }
      g_ptr_array_add (metas, meta);
    }

  g_task_return_pointer (task, metas, (GDestroyNotify) g_ptr_array_unref);
  g_object_unref (task);
}

/* The grid result of a system action */
static ClutterActor *grid_search_result_new (ShellSearchProvider *provider,
                                             ResultMeta          *meta,
                                             gboolean             system_action);

static ClutterActor *
app_provider_create_result_object (ShellSearchProvider *self,
                                   ResultMeta          *meta)
{
  if (meta->app)
    return CLUTTER_ACTOR (shell_app_icon_new (meta->app, TRUE, FALSE));
  return grid_search_result_new (self, meta, TRUE);
}

static void
shell_app_search_provider_class_init (ShellAppSearchProviderClass *klass)
{
  klass->get_result_set = app_provider_get_result_set;
  klass->get_result_metas = app_provider_get_result_metas;
  klass->create_result_object = app_provider_create_result_object;
}

static void
shell_app_search_provider_init (ShellAppSearchProvider *self)
{
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (self);

  priv->id = g_strdup ("applications");
  priv->max_results = 6;
}

/* RemoteSearchProvider: another app, over D-Bus */

#define SHELL_TYPE_REMOTE_SEARCH_PROVIDER (shell_remote_search_provider_get_type ())
G_DECLARE_FINAL_TYPE (ShellRemoteSearchProvider, shell_remote_search_provider,
                      SHELL, REMOTE_SEARCH_PROVIDER, ShellSearchProvider)

struct _ShellRemoteSearchProvider
{
  ShellSearchProvider parent_instance;

  GDBusProxy *proxy;
  gboolean version2;
  gboolean default_enabled;
};

G_DEFINE_FINAL_TYPE (ShellRemoteSearchProvider, shell_remote_search_provider, SHELL_TYPE_SEARCH_PROVIDER)

static void
log_remote_error (ShellSearchProvider *self,
                  GError              *error,
                  const char          *during)
{
  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_message ("Received error from D-Bus search provider %s%s: %s",
               PROVIDER_PRIV (self)->id, during, error->message);
}

static void
on_result_set_reply (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  GTask *task = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  GStrv results = NULL;

  if (reply)
    g_variant_get (reply, "(^as)", &results);
  else
    log_remote_error (g_task_get_source_object (task), error, "");

  g_task_return_pointer (task, results ? results : g_new0 (char *, 1), (GDestroyNotify) g_strfreev);
  g_object_unref (task);
}

static void
remote_provider_get_result_set (ShellSearchProvider *provider,
                                GStrv                previous,
                                GStrv                terms,
                                GCancellable        *cancellable,
                                GAsyncReadyCallback  callback,
                                gpointer             user_data)
{
  ShellRemoteSearchProvider *self = SHELL_REMOTE_SEARCH_PROVIDER (provider);
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  if (previous)
    g_dbus_proxy_call (self->proxy, "GetSubsearchResultSet",
                       g_variant_new ("(^as^as)", previous, terms),
                       G_DBUS_CALL_FLAGS_NONE, -1, cancellable, on_result_set_reply, task);
  else
    g_dbus_proxy_call (self->proxy, "GetInitialResultSet",
                       g_variant_new ("(^as)", terms),
                       G_DBUS_CALL_FLAGS_NONE, -1, cancellable, on_result_set_reply, task);
}

static char *
lookup_string (GVariant   *dict,
               const char *key)
{
  g_autoptr (GVariant) value = g_variant_lookup_value (dict, key, G_VARIANT_TYPE_STRING);

  return value ? g_variant_dup_string (value, NULL) : NULL;
}

static void
on_result_metas_reply (GObject      *source,
                       GAsyncResult *result,
                       gpointer      user_data)
{
  GTask *task = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  g_autoptr (GVariant) list = NULL;
  GPtrArray *metas = g_ptr_array_new_with_free_func ((GDestroyNotify) result_meta_unref);
  GVariantIter iter;
  GVariant *dict;

  if (!reply)
    {
      log_remote_error (g_task_get_source_object (task), error, " during GetResultMetas");
      g_task_return_pointer (task, metas, (GDestroyNotify) g_ptr_array_unref);
      g_object_unref (task);
      return;
    }

  list = g_variant_get_child_value (reply, 0);
  g_variant_iter_init (&iter, list);
  while ((dict = g_variant_iter_next_value (&iter)))
    {
      g_autofree char *id = lookup_string (dict, "id");
      g_autofree char *name = lookup_string (dict, "name");
      ResultMeta *meta = result_meta_new (id, name);

      meta->description = lookup_string (dict, "description");
      meta->clipboard_text = lookup_string (dict, "clipboardText");
      meta->meta = dict;
      g_ptr_array_add (metas, meta);
    }

  g_task_return_pointer (task, metas, (GDestroyNotify) g_ptr_array_unref);
  g_object_unref (task);
}

static void
remote_provider_get_result_metas (ShellSearchProvider *provider,
                                  GStrv                ids,
                                  GCancellable        *cancellable,
                                  GAsyncReadyCallback  callback,
                                  gpointer             user_data)
{
  ShellRemoteSearchProvider *self = SHELL_REMOTE_SEARCH_PROVIDER (provider);
  GTask *task = g_task_new (self, cancellable, callback, user_data);

  g_dbus_proxy_call (self->proxy, "GetResultMetas", g_variant_new ("(^as)", ids),
                     G_DBUS_CALL_FLAGS_NONE, -1, cancellable, on_result_metas_reply, task);
}

static GStrv
remote_provider_filter_results (ShellSearchProvider *self,
                                GStrv                results,
                                int                  max_number)
{
  g_autoptr (GPtrArray) filtered = NULL;
  int n_regular = 0, n_special = 0;

  if ((int) g_strv_length (results) <= max_number)
    return g_strdupv (results);

  filtered = g_ptr_array_new ();
  for (int i = 0; results[i]; i++)
    {
      if (!g_str_has_prefix (results[i], "special:") && n_regular++ < max_number)
        g_ptr_array_add (filtered, g_strdup (results[i]));
    }
  for (int i = 0; results[i]; i++)
    {
      if (g_str_has_prefix (results[i], "special:") && n_special++ < max_number)
        g_ptr_array_add (filtered, g_strdup (results[i]));
    }
  g_ptr_array_add (filtered, NULL);
  return (GStrv) g_ptr_array_free (g_steal_pointer (&filtered), FALSE);
}

static void
on_call_done (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);

  if (!reply)
    g_warning ("Search provider call failed: %s", error->message);
}

static void
remote_provider_activate_result (ShellSearchProvider *provider,
                                 const char          *id,
                                 GStrv                terms)
{
  ShellRemoteSearchProvider *self = SHELL_REMOTE_SEARCH_PROVIDER (provider);
  const char * const empty[] = { NULL };

  if (self->version2)
    g_dbus_proxy_call (self->proxy, "ActivateResult",
                       g_variant_new ("(s^asu)", id, terms ? terms : (GStrv) empty,
                                      shell_global_get_current_time (shell_global_get ())),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_call_done, NULL);
  else
    g_dbus_proxy_call (self->proxy, "ActivateResult", g_variant_new ("(s)", id),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_call_done, NULL);
}

static void
remote_provider_launch_search (ShellSearchProvider *provider,
                               GStrv                terms)
{
  ShellRemoteSearchProvider *self = SHELL_REMOTE_SEARCH_PROVIDER (provider);
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (provider);

  if (self->version2)
    {
      g_dbus_proxy_call (self->proxy, "LaunchSearch",
                         g_variant_new ("(^asu)", terms,
                                        shell_global_get_current_time (shell_global_get ())),
                         G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_call_done, NULL);
    }
  else
    {
      g_autoptr (GAppLaunchContext) context = NULL;
      g_autoptr (GError) error = NULL;

      /* The provider is not compatible with the new version of the
       * interface, launch the app itself but warn so we can catch the
       * error in logs */
      g_message ("Search provider %s does not implement LaunchSearch", priv->id);
      context = shell_global_create_app_launch_context (shell_global_get (), 0, -1);
      if (!g_app_info_launch (G_APP_INFO (priv->app_info), NULL, context, &error))
        g_warning ("Failed to launch %s: %s", priv->id, error->message);
    }
}

static void
shell_remote_search_provider_finalize (GObject *object)
{
  ShellRemoteSearchProvider *self = SHELL_REMOTE_SEARCH_PROVIDER (object);

  g_clear_object (&self->proxy);

  G_OBJECT_CLASS (shell_remote_search_provider_parent_class)->finalize (object);
}

static void
shell_remote_search_provider_class_init (ShellRemoteSearchProviderClass *klass)
{
  ShellSearchProviderClass *provider_class = SHELL_SEARCH_PROVIDER_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = shell_remote_search_provider_finalize;

  provider_class->get_result_set = remote_provider_get_result_set;
  provider_class->get_result_metas = remote_provider_get_result_metas;
  provider_class->filter_results = remote_provider_filter_results;
  provider_class->activate_result = remote_provider_activate_result;
  provider_class->launch_search = remote_provider_launch_search;
}

static void
shell_remote_search_provider_init (ShellRemoteSearchProvider *self)
{
}

static GDBusInterfaceInfo *
interface_info (gboolean version2)
{
  static GDBusNodeInfo *info1 = NULL, *info2 = NULL;
  GDBusNodeInfo **info = version2 ? &info2 : &info1;

  if (!*info)
    *info = g_dbus_node_info_new_for_xml (version2 ? search_provider2_xml : search_provider_xml, NULL);
  return (*info)->interfaces[0];
}

static ShellSearchProvider *
remote_search_provider_new (GDesktopAppInfo *app_info,
                            const char      *bus_name,
                            const char      *object_path,
                            gboolean         auto_start,
                            gboolean         version2)
{
  ShellRemoteSearchProvider *self = g_object_new (SHELL_TYPE_REMOTE_SEARCH_PROVIDER, NULL);
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (self);
  GDBusInterfaceInfo *info = interface_info (version2);
  GDBusProxyFlags flags = G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES;

  if (auto_start)
    flags |= G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START_AT_CONSTRUCTION;
  else
    flags |= G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START;

  self->version2 = version2;
  self->proxy = g_object_new (G_TYPE_DBUS_PROXY,
                              "g-bus-type", G_BUS_TYPE_SESSION,
                              "g-name", bus_name,
                              "g-object-path", object_path,
                              "g-interface-info", info,
                              "g-interface-name", info->name,
                              "g-flags", flags,
                              NULL);
  g_async_initable_init_async (G_ASYNC_INITABLE (self->proxy), G_PRIORITY_DEFAULT, NULL, NULL, NULL);

  priv->app_info = g_object_ref (app_info);
  priv->id = g_strdup (g_app_info_get_id (G_APP_INFO (app_info)));
  priv->is_remote = TRUE;
  priv->can_launch_search = version2;

  return SHELL_SEARCH_PROVIDER (self);
}

static ShellSearchProvider *
load_remote_search_provider (const char *path,
                             GHashTable *object_paths)
{
  g_autoptr (GKeyFile) keyfile = g_key_file_new ();
  g_autofree char *bus_name = NULL;
  g_autofree char *object_path = NULL;
  g_autofree char *desktop_id = NULL;
  g_autofree char *version = NULL;
  g_autoptr (GDesktopAppInfo) app_info = NULL;
  g_autoptr (GError) error = NULL;
  ShellSearchProvider *provider;
  gboolean auto_start = TRUE, default_disabled;

  if (!g_key_file_load_from_file (keyfile, path, G_KEY_FILE_NONE, NULL))
    return NULL;
  if (!g_key_file_has_group (keyfile, KEY_FILE_GROUP))
    return NULL;

  bus_name = g_key_file_get_string (keyfile, KEY_FILE_GROUP, "BusName", &error);
  if (!bus_name)
    goto failed;
  object_path = g_key_file_get_string (keyfile, KEY_FILE_GROUP, "ObjectPath", &error);
  if (!object_path)
    goto failed;

  if (g_hash_table_contains (object_paths, object_path))
    return NULL;

  desktop_id = g_key_file_get_string (keyfile, KEY_FILE_GROUP, "DesktopId", NULL);
  app_info = desktop_id ? g_desktop_app_info_new (desktop_id) : NULL;
  if (!app_info)
    {
      g_message ("Ignoring search provider %s: missing DesktopId", path);
      return NULL;
    }
  if (!g_app_info_should_show (G_APP_INFO (app_info)))
    return NULL;

  if (g_key_file_has_key (keyfile, KEY_FILE_GROUP, "AutoStart", NULL))
    auto_start = g_key_file_get_boolean (keyfile, KEY_FILE_GROUP, "AutoStart", NULL);

  version = g_key_file_get_string (keyfile, KEY_FILE_GROUP, "Version", NULL);

  provider = remote_search_provider_new (app_info, bus_name, object_path, auto_start,
                                         version && g_ascii_strtoll (version, NULL, 10) >= 2);

  default_disabled = g_key_file_get_boolean (keyfile, KEY_FILE_GROUP, "DefaultDisabled", NULL);
  SHELL_REMOTE_SEARCH_PROVIDER (provider)->default_enabled = !default_disabled;

  g_hash_table_add (object_paths, g_strdup (object_path));
  return provider;

failed:
  g_message ("Failed to add search provider %s: %s", path, error->message);
  return NULL;
}

static GStrv sort_order_for_compare;

static int
compare_providers (gconstpointer a,
                   gconstpointer b)
{
  ShellSearchProvider *provider_a = *(ShellSearchProvider **) a;
  ShellSearchProvider *provider_b = *(ShellSearchProvider **) b;
  GAppInfo *info_a = G_APP_INFO (PROVIDER_PRIV (provider_a)->app_info);
  GAppInfo *info_b = G_APP_INFO (PROVIDER_PRIV (provider_b)->app_info);
  int index_a = -1, index_b = -1;

  for (int i = 0; sort_order_for_compare[i]; i++)
    {
      if (index_a < 0 && g_str_equal (sort_order_for_compare[i], g_app_info_get_id (info_a)))
        index_a = i;
      if (index_b < 0 && g_str_equal (sort_order_for_compare[i], g_app_info_get_id (info_b)))
        index_b = i;
    }

  /* If no provider is found in the order, use alphabetical order */
  if (index_a == -1 && index_b == -1)
    return g_utf8_collate (g_app_info_get_name (info_a), g_app_info_get_name (info_b));

  /* A provider not in the order sorts after the other */
  if (index_a == -1)
    return 1;
  if (index_b == -1)
    return -1;

  return index_a - index_b;
}

static GPtrArray *
load_remote_search_providers (GSettings *settings)
{
  GPtrArray *providers = g_ptr_array_new_with_free_func (g_object_unref);
  g_autoptr (GHashTable) object_paths = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  const char * const *data_dirs;
  g_auto (GStrv) sort_order = NULL;
  g_auto (GStrv) disabled = NULL;
  g_auto (GStrv) enabled = NULL;

  if (g_settings_get_boolean (settings, "disable-external"))
    return providers;

  /* Nitronic's own folder first, then gnome-shell/, where other software
   * still installs search providers */
  data_dirs = g_get_system_data_dirs ();
  for (int i = 0; data_dirs[i]; i++)
    {
      const char *subdirs[] = { "nitronic-shell", "gnome-shell" };

      for (guint j = 0; j < G_N_ELEMENTS (subdirs); j++)
        {
          g_autofree char *path = g_build_filename (data_dirs[i], subdirs[j], "search-providers", NULL);
          g_autoptr (GDir) dir = g_dir_open (path, 0, NULL);
          const char *name;

          if (!dir)
            continue;

          while ((name = g_dir_read_name (dir)))
            {
              g_autofree char *file = g_build_filename (path, name, NULL);
              ShellSearchProvider *provider = load_remote_search_provider (file, object_paths);

              if (provider)
                g_ptr_array_add (providers, provider);
            }
        }
    }

  disabled = g_settings_get_strv (settings, "disabled");
  enabled = g_settings_get_strv (settings, "enabled");

  for (guint i = 0; i < providers->len;)
    {
      ShellSearchProvider *provider = providers->pdata[i];
      const char *app_id = PROVIDER_PRIV (provider)->id;
      gboolean keep = SHELL_REMOTE_SEARCH_PROVIDER (provider)->default_enabled
                      ? !g_strv_contains ((const char * const *) disabled, app_id)
                      : g_strv_contains ((const char * const *) enabled, app_id);

      if (keep)
        i++;
      else
        g_ptr_array_remove_index (providers, i);
    }

  sort_order = g_settings_get_strv (settings, "sort-order");
  sort_order_for_compare = sort_order;
  g_ptr_array_sort (providers, compare_providers);
  sort_order_for_compare = NULL;

  return providers;
}

/* SearchResult: a result button */

#define SHELL_TYPE_SEARCH_RESULT (shell_search_result_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellSearchResult, shell_search_result, SHELL, SEARCH_RESULT, StButton)

struct _ShellSearchResultClass
{
  StButtonClass parent_class;
};

typedef struct
{
  ShellSearchProvider *provider;
  ResultMeta *meta;
  ShellSearchResultsView *view;   /* weak */
  gboolean system_action;
  StLabel *description_label;
} ShellSearchResultPrivate;

G_DEFINE_TYPE_WITH_PRIVATE (ShellSearchResult, shell_search_result, ST_TYPE_BUTTON)

#define RESULT_PRIV(o) ((ShellSearchResultPrivate *) shell_search_result_get_instance_private (SHELL_SEARCH_RESULT (o)))

static GStrv results_view_get_terms (ShellSearchResultsView *self);
static GRegex *results_view_get_highlighter (ShellSearchResultsView *self);

static void
search_result_activate (ShellSearchResult *self)
{
  ShellSearchResultPrivate *priv = RESULT_PRIV (self);

  if (priv->system_action)
    {
      shell_system_actions_activate_action (shell_system_actions_get_default (), priv->meta->id);
      shell_overview_hide (shell_overview_get_default ());
      return;
    }

  SHELL_SEARCH_PROVIDER_GET_CLASS (priv->provider)->activate_result (priv->provider, priv->meta->id,
                                                                     priv->view ? results_view_get_terms (priv->view) : NULL);

  if (priv->meta->clipboard_text)
    st_clipboard_set_text (st_clipboard_get_default (), ST_CLIPBOARD_TYPE_CLIPBOARD,
                           priv->meta->clipboard_text);
  shell_overview_toggle (shell_overview_get_default ());
}

static void
shell_search_result_clicked (StButton *button,
                             int       clicked_button)
{
  search_result_activate (SHELL_SEARCH_RESULT (button));
}

static void
shell_search_result_finalize (GObject *object)
{
  ShellSearchResultPrivate *priv = RESULT_PRIV (object);

  g_clear_object (&priv->provider);
  g_clear_pointer (&priv->meta, result_meta_unref);
  g_clear_weak_pointer (&priv->view);

  G_OBJECT_CLASS (shell_search_result_parent_class)->finalize (object);
}

static void
shell_search_result_class_init (ShellSearchResultClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_search_result_finalize;
  ST_BUTTON_CLASS (klass)->clicked = shell_search_result_clicked;
}

static void
shell_search_result_init (ShellSearchResult *self)
{
  clutter_actor_set_reactive (CLUTTER_ACTOR (self), TRUE);
  st_widget_set_can_focus (ST_WIDGET (self), TRUE);
  st_widget_set_track_hover (ST_WIDGET (self), TRUE);
}

static ShellSearchResult *
search_result_new (ShellSearchProvider    *provider,
                   ResultMeta             *meta,
                   ShellSearchResultsView *view)
{
  ShellSearchResult *self = g_object_new (SHELL_TYPE_SEARCH_RESULT, NULL);
  ShellSearchResultPrivate *priv = RESULT_PRIV (self);

  priv->provider = g_object_ref (provider);
  priv->meta = result_meta_ref (meta);
  g_set_weak_pointer (&priv->view, view);
  return self;
}

static void
highlight_description (ShellSearchResult *self)
{
  ShellSearchResultPrivate *priv = RESULT_PRIV (self);
  g_auto (GStrv) lines = NULL;
  g_autofree char *markup = NULL;

  if (!priv->description_label || !priv->view)
    return;

  lines = g_strsplit (priv->meta->description, "\n", 2);
  markup = _shell_search_highlight_terms (results_view_get_highlighter (priv->view), lines[0] ? lines[0] : "");
  clutter_text_set_markup ((st_label_get_clutter_text (priv->description_label)), markup);
}

static ClutterActor *
list_search_result_new (ShellSearchProvider    *provider,
                        ResultMeta             *meta,
                        ShellSearchResultsView *view)
{
  ShellSearchResult *self = search_result_new (provider, meta, view);
  ShellSearchResultPrivate *priv = RESULT_PRIV (self);
  ClutterActor *content, *title_box, *icon;
  StLabel *title;

  st_widget_set_style_class_name (ST_WIDGET (self), "list-search-result");

  content = g_object_new (ST_TYPE_BOX_LAYOUT,
                          "style-class", "list-search-result-content",
                          "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                          "x-align", CLUTTER_ACTOR_ALIGN_START,
                          "x-expand", TRUE,
                          "y-expand", TRUE,
                          NULL);
  st_bin_set_child (ST_BIN (self), content);

  title_box = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "style-class", "list-search-result-title",
                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            NULL);
  clutter_actor_add_child (content, title_box);

  /* An icon for, or thumbnail of, content */
  icon = result_meta_create_icon (LIST_RESULT_ICON_SIZE, meta);
  if (icon)
    clutter_actor_add_child (title_box, icon);

  title = g_object_new (ST_TYPE_LABEL,
                        "text", meta->name,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  clutter_actor_add_child (title_box, CLUTTER_ACTOR (title));
  st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (title));

  if (meta->description && *meta->description)
    {
      priv->description_label = g_object_new (ST_TYPE_LABEL,
                                              "style-class", "list-search-result-description",
                                              "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                              NULL);
      clutter_actor_add_child (content, CLUTTER_ACTOR (priv->description_label));

      atk_object_add_relationship (clutter_actor_get_accessible (CLUTTER_ACTOR (self)),
                                   ATK_RELATION_DESCRIBED_BY,
                                   clutter_actor_get_accessible (CLUTTER_ACTOR (priv->description_label)));

      if (view)
        g_signal_connect_object (view, "terms-changed", G_CALLBACK (highlight_description),
                                 self, G_CONNECT_SWAPPED);
      highlight_description (self);
    }

  return CLUTTER_ACTOR (self);
}

static ClutterActor *
grid_search_result_new_full (ShellSearchProvider    *provider,
                             ResultMeta             *meta,
                             ShellSearchResultsView *view,
                             gboolean                system_action)
{
  ShellSearchResult *self = search_result_new (provider, meta, view);
  ShellBaseIcon *icon;

  RESULT_PRIV (self)->system_action = system_action;
  st_widget_set_style_class_name (ST_WIDGET (self), "grid-search-result");

  icon = shell_base_icon_new (meta->name, TRUE, FALSE, result_meta_create_icon,
                              result_meta_ref (meta), (GDestroyNotify) result_meta_unref);
  st_bin_set_child (ST_BIN (self),
                    g_object_new (ST_TYPE_BIN,
                                  "child", icon,
                                  "x-align", CLUTTER_ACTOR_ALIGN_START,
                                  "x-expand", TRUE,
                                  "y-expand", TRUE,
                                  NULL));
  if (shell_base_icon_get_label (icon))
    st_widget_set_label_actor (ST_WIDGET (self), CLUTTER_ACTOR (shell_base_icon_get_label (icon)));

  return CLUTTER_ACTOR (self);
}

static ClutterActor *
grid_search_result_new (ShellSearchProvider *provider,
                        ResultMeta          *meta,
                        gboolean             system_action)
{
  return grid_search_result_new_full (provider, meta, NULL, system_action);
}

/* Activating any result: app icons from the app provider, or buttons */
static void
activate_result (ClutterActor *result)
{
  if (SHELL_IS_APP_ICON (result))
    shell_app_icon_activate (SHELL_APP_ICON (result), 0);
  else if (SHELL_IS_SEARCH_RESULT (result))
    search_result_activate (SHELL_SEARCH_RESULT (result));
}

/* ProviderInfo: the app of a list of results */

typedef struct
{
  StButton parent_instance;

  ShellSearchProvider *provider;
  ClutterActor *content;
  StLabel *more_label;
} ShellProviderInfo;

typedef StButtonClass ShellProviderInfoClass;

static GType shell_provider_info_get_type (void);
G_DEFINE_TYPE (ShellProviderInfo, shell_provider_info, ST_TYPE_BUTTON)

static void
shell_provider_info_finalize (GObject *object)
{
  ShellProviderInfo *self = (ShellProviderInfo *) object;

  g_clear_object (&self->provider);

  G_OBJECT_CLASS (shell_provider_info_parent_class)->finalize (object);
}

static void
shell_provider_info_class_init (ShellProviderInfoClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_provider_info_finalize;
}

static void
shell_provider_info_init (ShellProviderInfo *self)
{
}

static ShellProviderInfo *
provider_info_new (ShellSearchProvider *provider)
{
  GAppInfo *app_info = G_APP_INFO (PROVIDER_PRIV (provider)->app_info);
  ShellProviderInfo *self;
  ClutterActor *icon, *details, *name;

  self = g_object_new (shell_provider_info_get_type (),
                       "style-class", "search-provider-icon",
                       "reactive", TRUE,
                       "can-focus", TRUE,
                       "accessible-name", g_app_info_get_name (app_info),
                       "track-hover", TRUE,
                       "y-align", CLUTTER_ACTOR_ALIGN_START,
                       NULL);
  self->provider = g_object_ref (provider);

  self->content = g_object_new (ST_TYPE_BOX_LAYOUT,
                                "orientation", CLUTTER_ORIENTATION_HORIZONTAL,
                                "style-class", "list-search-provider-content",
                                NULL);
  st_bin_set_child (ST_BIN (self), self->content);

  icon = g_object_new (ST_TYPE_ICON,
                       "icon-size", PROVIDER_ICON_SIZE,
                       "gicon", g_app_info_get_icon (app_info),
                       NULL);

  details = g_object_new (ST_TYPE_BOX_LAYOUT,
                          "style-class", "list-search-provider-details",
                          "orientation", CLUTTER_ORIENTATION_VERTICAL,
                          "x-expand", TRUE,
                          "y-expand", FALSE,
                          NULL);

  name = g_object_new (ST_TYPE_LABEL,
                       "text", g_app_info_get_name (app_info),
                       "x-align", CLUTTER_ACTOR_ALIGN_START,
                       "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       "y-expand", TRUE,
                       NULL);

  self->more_label = g_object_new (ST_TYPE_LABEL, "x-align", CLUTTER_ACTOR_ALIGN_START, NULL);

  clutter_actor_add_child (details, name);
  clutter_actor_add_child (details, CLUTTER_ACTOR (self->more_label));
  clutter_actor_add_child (self->content, icon);
  clutter_actor_add_child (self->content, details);

  return self;
}

static void
provider_info_animate_launch (ShellProviderInfo *self)
{
  GAppInfo *app_info = G_APP_INFO (PROVIDER_PRIV (self->provider)->app_info);
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (),
                                               g_app_info_get_id (app_info));

  if (app && shell_app_get_state (app) == SHELL_APP_STATE_STOPPED)
    shell_zoom_out_actor (self->content);
}

static void
provider_info_set_more_count (ShellProviderInfo *self,
                              int                count)
{
  g_autofree char *text = g_strdup_printf (g_dngettext (GETTEXT_PACKAGE, "%d more", "%d more", count),
                                           count);

  st_label_set_text (self->more_label, text);
  shell_actor_set_visible (CLUTTER_ACTOR (self->more_label), count > 0);
}

/* SearchResultsBase: the results of one provider */

struct _ShellSearchResultsBase
{
  StBoxLayout parent_instance;

  ShellSearchProvider *provider;   /* weak */
  ShellSearchResultsView *view;    /* weak */
  GStrv terms;
  ClutterActor *focus_child;

  StBin *result_display_bin;
  GHashTable *result_displays;     /* id → ClutterActor (ref) */
  GCancellable *cancellable;

  gboolean is_list;
  /* List */
  ClutterActor *container;
  ShellProviderInfo *provider_info;
  ClutterActor *content;
  /* Grid */
  ClutterActor *grid;
  int max_results;
  gulong notify_allocation_id;
  guint update_search_later_id;
  GPtrArray *pending_results;
  GStrv pending_terms;
};

typedef StBoxLayoutClass ShellSearchResultsBaseClass;

enum
{
  BASE_PROP_0,
  BASE_PROP_FOCUS_CHILD,
  N_BASE_PROPS,
};

static GParamSpec *base_props[N_BASE_PROPS];

static GType shell_search_results_base_get_type (void);
G_DEFINE_TYPE (ShellSearchResultsBase, shell_search_results_base, ST_TYPE_BOX_LAYOUT)

#define SHELL_SEARCH_RESULTS_BASE(o) ((ShellSearchResultsBase *) (o))

static void
results_key_focus_in (ClutterActor           *actor,
                      ShellSearchResultsBase *self)
{
  if (self->focus_child == actor)
    return;
  self->focus_child = actor;
  g_object_notify_by_pspec (G_OBJECT (self), base_props[BASE_PROP_FOCUS_CHILD]);
}

static void
clear_result_display (ShellSearchResultsBase *self)
{
  if (self->is_list)
    clutter_actor_remove_all_children (self->content);
  else
    clutter_actor_remove_all_children (self->grid);
}

static void
results_clear (ShellSearchResultsBase *self)
{
  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();

  clear_result_display (self);
  g_hash_table_remove_all (self->result_displays);
  clutter_actor_hide (CLUTTER_ACTOR (self));
}

static ClutterActor *
results_get_first_result (ShellSearchResultsBase *self)
{
  ClutterActor *child;

  if (self->is_list)
    return clutter_actor_get_first_child (self->content);

  for (child = clutter_actor_get_first_child (self->grid);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (clutter_actor_is_visible (child))
        return child;
    }
  return NULL;
}

static int columns_for_width (ClutterActor *grid,
                              float         width);

static int
get_max_displayed_results (ShellSearchResultsBase *self)
{
  ClutterActorBox allocation;
  float width;
  int n_cols;

  if (self->is_list)
    return MAX_LIST_SEARCH_RESULTS_ROWS;

  clutter_actor_get_allocation_box (CLUTTER_ACTOR (self), &allocation);
  width = clutter_actor_box_get_width (&allocation);
  if (width == 0)
    return self->max_results;

  n_cols = columns_for_width (self->grid, width);
  if (n_cols < 0)
    return self->max_results;

  if (self->max_results < 0)
    return n_cols;

  return MIN (n_cols, self->max_results);
}

static void
add_result_item (ShellSearchResultsBase *self,
                 ClutterActor           *display)
{
  clutter_actor_add_child (self->is_list ? self->content : self->grid, display);
}

static ClutterActor *
create_result_display (ShellSearchResultsBase *self,
                       ResultMeta             *meta)
{
  ShellSearchProvider *provider = self->provider;
  ClutterActor *display;

  display = SHELL_SEARCH_PROVIDER_GET_CLASS (provider)->create_result_object (provider, meta);
  if (display)
    return display;

  if (self->is_list)
    return list_search_result_new (provider, meta, self->view);
  return grid_search_result_new_full (provider, meta, self->view, FALSE);
}

/* An update of the results: fetching the metas of the results not shown yet */
typedef struct
{
  ShellSearchResultsBase *results;
  GStrv shown;          /* the results to show */
  GStrv needed;         /* those without a display yet */
  int more_count;
  GCancellable *cancellable;
  GTask *task;
} UpdateData;

static void
update_data_free (UpdateData *data)
{
  g_object_unref (data->results);
  g_strfreev (data->shown);
  g_strfreev (data->needed);
  g_clear_object (&data->cancellable);
  g_free (data);
}

static void
fill_results (UpdateData *data)
{
  ShellSearchResultsBase *self = data->results;
  ShellSearchProviderPrivate *ppriv;

  /* To avoid CSS transitions causing flickering when the first search
   * result stays the same, we hide the content while filling in the
   * results */
  clutter_actor_hide (CLUTTER_ACTOR (self));
  clear_result_display (self);
  for (int i = 0; data->shown[i]; i++)
    {
      ClutterActor *display = g_hash_table_lookup (self->result_displays, data->shown[i]);

      if (display)
        add_result_item (self, display);
    }

  ppriv = self->provider ? PROVIDER_PRIV (self->provider) : NULL;
  if (self->is_list && self->provider_info)
    provider_info_set_more_count (self->provider_info,
                                  ppriv && ppriv->can_launch_search ? data->more_count : 0);
  clutter_actor_show (CLUTTER_ACTOR (self));
}

static void
on_result_metas (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  UpdateData *data = user_data;
  ShellSearchResultsBase *self = data->results;
  g_autoptr (GError) error = NULL;
  g_autoptr (GPtrArray) metas = provider_result_metas_finish (result, &error);
  const char *provider_id = PROVIDER_PRIV (source)->id;
  guint n_needed = g_strv_length (data->needed);

  if (g_cancellable_is_cancelled (data->cancellable))
    {
      if (metas && metas->len > 0)
        g_warning ("Search provider %s returned results after the request was canceled",
                   provider_id);
      g_task_return_boolean (data->task, FALSE);
      goto out;
    }

  if (!metas || metas->len != n_needed)
    {
      g_warning ("Wrong number of result metas returned by search provider %s: expected %u but got %u",
                 provider_id, n_needed, metas ? metas->len : 0);
      clear_result_display (self);
      g_task_return_boolean (data->task, FALSE);
      goto out;
    }

  for (guint i = 0; i < metas->len; i++)
    {
      ResultMeta *meta = metas->pdata[i];

      if (!meta->name || !meta->id)
        {
          g_warning ("Invalid result meta returned from search provider %s", provider_id);
          clear_result_display (self);
          g_task_return_boolean (data->task, FALSE);
          goto out;
        }
    }

  for (guint i = 0; i < metas->len; i++)
    {
      ClutterActor *display = create_result_display (self, metas->pdata[i]);

      g_signal_connect_object (display, "key-focus-in", G_CALLBACK (results_key_focus_in), self, 0);
      g_hash_table_insert (self->result_displays, g_strdup (data->needed[i]),
                           g_object_ref_sink (display));
    }

  fill_results (data);
  g_task_return_boolean (data->task, TRUE);

out:
  g_object_unref (data->task);
  update_data_free (data);
}

static void
results_update_search (ShellSearchResultsBase *self,
                       GStrv                   provider_results,
                       GStrv                   terms,
                       GAsyncReadyCallback     callback,
                       gpointer                user_data)
{
  GTask *task = g_task_new (self, NULL, callback, user_data);
  ShellSearchProvider *provider = self->provider;
  UpdateData *data;
  g_autoptr (GPtrArray) needed = NULL;
  int max_results;
  guint n_results;

  g_strfreev (self->terms);
  self->terms = g_strdupv (terms);

  n_results = provider_results ? g_strv_length (provider_results) : 0;
  if (n_results == 0 || !provider)
    {
      clear_result_display (self);
      clutter_actor_hide (CLUTTER_ACTOR (self));
      g_task_return_boolean (task, TRUE);
      g_object_unref (task);
      return;
    }

  data = g_new0 (UpdateData, 1);
  data->results = g_object_ref (self);
  data->task = task;

  max_results = get_max_displayed_results (self);
  data->shown = max_results > -1
                ? SHELL_SEARCH_PROVIDER_GET_CLASS (provider)->filter_results (provider, provider_results,
                                                                              max_results)
                : g_strdupv (provider_results);
  data->more_count = MAX ((int) n_results - (int) g_strv_length (data->shown), 0);

  needed = g_ptr_array_new ();
  for (int i = 0; data->shown[i]; i++)
    {
      if (!g_hash_table_contains (self->result_displays, data->shown[i]))
        g_ptr_array_add (needed, g_strdup (data->shown[i]));
    }
  g_ptr_array_add (needed, NULL);
  data->needed = (GStrv) g_ptr_array_free (g_steal_pointer (&needed), FALSE);

  if (!data->needed[0])
    {
      fill_results (data);
      g_task_return_boolean (task, TRUE);
      g_object_unref (task);
      update_data_free (data);
      return;
    }

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();
  data->cancellable = g_object_ref (self->cancellable);

  SHELL_SEARCH_PROVIDER_GET_CLASS (provider)->get_result_metas (provider, data->needed,
                                                                data->cancellable,
                                                                on_result_metas, data);
}

/* Grids show as many results as fit: redo the update when the width changes */

static gboolean
update_search_later (gpointer user_data)
{
  ShellSearchResultsBase *self = user_data;
  g_auto (GStrv) results = NULL;

  self->update_search_later_id = 0;
  if (!self->pending_results)
    return G_SOURCE_REMOVE;

  results = g_strdupv ((GStrv) self->pending_results->pdata);
  results_update_search (self, results, self->pending_terms, NULL, NULL);
  return G_SOURCE_REMOVE;
}

static void
on_grid_allocation_changed (ShellSearchResultsBase *self)
{
  if (self->update_search_later_id)
    return;

  self->update_search_later_id =
    meta_laters_add (shell_global_get_laters (shell_global_get ()), META_LATER_BEFORE_REDRAW,
                     update_search_later, self, NULL);
}

static void
grid_update_search (ShellSearchResultsBase *self,
                    GStrv                   provider_results,
                    GStrv                   terms,
                    GAsyncReadyCallback     callback,
                    gpointer                user_data)
{
  g_clear_signal_handler (&self->notify_allocation_id, self);
  if (self->update_search_later_id)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->update_search_later_id);
      self->update_search_later_id = 0;
    }

  /* Make sure the maximum number of results is updated after width changes */
  g_clear_pointer (&self->pending_results, g_ptr_array_unref);
  self->pending_results = g_ptr_array_new_with_free_func (g_free);
  for (int i = 0; provider_results && provider_results[i]; i++)
    g_ptr_array_add (self->pending_results, g_strdup (provider_results[i]));
  g_ptr_array_add (self->pending_results, NULL);
  g_strfreev (self->pending_terms);
  self->pending_terms = g_strdupv (terms);

  self->notify_allocation_id = g_signal_connect_swapped (self, "notify::allocation",
                                                         G_CALLBACK (on_grid_allocation_changed),
                                                         self);

  results_update_search (self, provider_results, terms, callback, user_data);
}

static void
update_search (ShellSearchResultsBase *self,
               GStrv                   provider_results,
               GStrv                   terms,
               GAsyncReadyCallback     callback,
               gpointer                user_data)
{
  if (self->is_list)
    results_update_search (self, provider_results, terms, callback, user_data);
  else
    grid_update_search (self, provider_results, terms, callback, user_data);
}

static void
shell_search_results_base_get_property (GObject    *object,
                                        guint       prop_id,
                                        GValue     *value,
                                        GParamSpec *pspec)
{
  ShellSearchResultsBase *self = SHELL_SEARCH_RESULTS_BASE (object);

  switch (prop_id)
    {
    case BASE_PROP_FOCUS_CHILD:
      g_value_set_object (value, self->focus_child);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_search_results_base_destroy (ClutterActor *actor)
{
  ShellSearchResultsBase *self = SHELL_SEARCH_RESULTS_BASE (actor);

  g_cancellable_cancel (self->cancellable);
  if (self->update_search_later_id)
    {
      meta_laters_remove (shell_global_get_laters (shell_global_get ()), self->update_search_later_id);
      self->update_search_later_id = 0;
    }
  g_clear_signal_handler (&self->notify_allocation_id, self);
  if (self->result_displays)
    g_hash_table_remove_all (self->result_displays);
  g_clear_pointer (&self->terms, g_strfreev);
  self->focus_child = NULL;

  CLUTTER_ACTOR_CLASS (shell_search_results_base_parent_class)->destroy (actor);
}

static void
shell_search_results_base_finalize (GObject *object)
{
  ShellSearchResultsBase *self = SHELL_SEARCH_RESULTS_BASE (object);

  g_clear_weak_pointer (&self->provider);
  g_clear_weak_pointer (&self->view);
  g_clear_pointer (&self->result_displays, g_hash_table_unref);
  g_clear_object (&self->cancellable);
  g_clear_pointer (&self->terms, g_strfreev);
  g_clear_pointer (&self->pending_results, g_ptr_array_unref);
  g_clear_pointer (&self->pending_terms, g_strfreev);

  G_OBJECT_CLASS (shell_search_results_base_parent_class)->finalize (object);
}

static void
shell_search_results_base_class_init (ShellSearchResultsBaseClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_search_results_base_get_property;
  object_class->finalize = shell_search_results_base_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_search_results_base_destroy;

  base_props[BASE_PROP_FOCUS_CHILD] =
    g_param_spec_object ("focus-child", NULL, NULL, CLUTTER_TYPE_ACTOR,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_BASE_PROPS, base_props);
}

static void
destroy_and_unref (gpointer actor)
{
  clutter_actor_destroy (actor);
  g_object_unref (actor);
}

static void
shell_search_results_base_init (ShellSearchResultsBase *self)
{
  self->result_displays = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                                 destroy_and_unref);
  self->cancellable = g_cancellable_new ();
}

/* GridSearchResultsLayout: results side by side, as many as fit */

typedef struct
{
  ClutterLayoutManager parent_instance;

  ClutterActor *container;   /* weak */
  int spacing;
} ShellGridSearchResultsLayout;

typedef ClutterLayoutManagerClass ShellGridSearchResultsLayoutClass;

static GType shell_grid_search_results_layout_get_type (void);
G_DEFINE_TYPE (ShellGridSearchResultsLayout, shell_grid_search_results_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void
grid_results_layout_set_container (ClutterLayoutManager *manager,
                                   ClutterActor         *container)
{
  ShellGridSearchResultsLayout *self = (ShellGridSearchResultsLayout *) manager;

  g_set_weak_pointer (&self->container, container);
}

static void
grid_results_layout_get_preferred_width (ClutterLayoutManager *manager,
                                         ClutterActor         *container,
                                         float                 for_height,
                                         float                *min_width_p,
                                         float                *nat_width_p)
{
  ShellGridSearchResultsLayout *self = (ShellGridSearchResultsLayout *) manager;
  float min_width = 0, nat_width = 0;
  gboolean first = TRUE;
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (container);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;

      if (!clutter_actor_is_visible (child))
        continue;

      clutter_actor_get_preferred_width (child, for_height, &child_min, &child_nat);
      min_width = MAX (min_width, child_min);
      nat_width += child_nat;

      if (first)
        first = FALSE;
      else
        nat_width += self->spacing;
    }

  if (min_width_p)
    *min_width_p = min_width;
  if (nat_width_p)
    *nat_width_p = nat_width;
}

static void
grid_results_layout_get_preferred_height (ClutterLayoutManager *manager,
                                          ClutterActor         *container,
                                          float                 for_width,
                                          float                *min_height_p,
                                          float                *nat_height_p)
{
  float min_height = 0, nat_height = 0;
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (container);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      float child_min, child_nat;

      if (!clutter_actor_is_visible (child))
        continue;

      clutter_actor_get_preferred_height (child, for_width, &child_min, &child_nat);
      min_height = MAX (min_height, child_min);
      nat_height = MAX (nat_height, child_nat);
    }

  if (min_height_p)
    *min_height_p = min_height;
  if (nat_height_p)
    *nat_height_p = nat_height;
}

static void
grid_results_layout_allocate (ClutterLayoutManager  *manager,
                              ClutterActor          *container,
                              const ClutterActorBox *box)
{
  ShellGridSearchResultsLayout *self = (ShellGridSearchResultsLayout *) manager;
  float width = clutter_actor_box_get_width (box);
  gboolean ltr = !shell_util_is_rtl (container);
  float accumulated_width = 0;
  gboolean first = TRUE;
  ClutterActor *child;

  for (child = clutter_actor_get_first_child (container);
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      ClutterActorBox child_box;
      float child_width, child_height, x;

      if (!clutter_actor_is_visible (child))
        continue;

      if (first)
        first = FALSE;
      else
        accumulated_width += self->spacing;

      clutter_actor_get_preferred_width (child, -1, &child_width, NULL);
      clutter_actor_get_preferred_height (child, -1, &child_height, NULL);

      x = ltr ? accumulated_width : width - accumulated_width - child_width;
      accumulated_width += child_width;

      if (accumulated_width <= width)
        clutter_actor_box_init (&child_box, x, 0, x + child_width, child_height);
      else
        clutter_actor_box_init (&child_box, x, 0, x, 0);

      clutter_actor_allocate (child, &child_box);
      if (ST_IS_WIDGET (child))
        st_widget_set_can_focus (ST_WIDGET (child), clutter_actor_box_get_area (&child_box) > 0);
    }
}

static void
shell_grid_search_results_layout_class_init (ShellGridSearchResultsLayoutClass *klass)
{
  klass->set_container = grid_results_layout_set_container;
  klass->get_preferred_width = grid_results_layout_get_preferred_width;
  klass->get_preferred_height = grid_results_layout_get_preferred_height;
  klass->allocate = grid_results_layout_allocate;
}

static void
shell_grid_search_results_layout_init (ShellGridSearchResultsLayout *self)
{
}

static int
columns_for_width (ClutterActor *grid,
                   float         width)
{
  ShellGridSearchResultsLayout *layout =
    (ShellGridSearchResultsLayout *) clutter_actor_get_layout_manager (grid);
  float min_width;
  int n_cols = 0;

  if (!layout->container)
    return -1;

  grid_results_layout_get_preferred_width (CLUTTER_LAYOUT_MANAGER (layout), grid, -1, &min_width, NULL);
  if (min_width == 0)
    return -1;

  while (width > min_width)
    {
      width -= min_width;
      if (n_cols > 0)
        width -= layout->spacing;
      n_cols++;
    }

  return n_cols;
}

static void
on_grid_style_changed (ClutterActor *grid)
{
  ShellGridSearchResultsLayout *layout =
    (ShellGridSearchResultsLayout *) clutter_actor_get_layout_manager (grid);
  int spacing = (int) st_theme_node_get_length (st_widget_get_theme_node (ST_WIDGET (grid)), "spacing");

  if (layout->spacing == spacing)
    return;
  layout->spacing = spacing;
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (layout));
}

static void
on_provider_info_clicked (ShellSearchResultsBase *self)
{
  provider_info_animate_launch (self->provider_info);
  if (self->provider)
    SHELL_SEARCH_PROVIDER_GET_CLASS (self->provider)->launch_search (self->provider, self->terms);
  shell_overview_toggle (shell_overview_get_default ());
}

static ShellSearchResultsBase *
search_results_new (ShellSearchProvider    *provider,
                    ShellSearchResultsView *view,
                    gboolean                is_list)
{
  ShellSearchResultsBase *self = g_object_new (shell_search_results_base_get_type (),
                                               "style-class", "search-section",
                                               "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                               NULL);

  g_set_weak_pointer (&self->provider, provider);
  g_set_weak_pointer (&self->view, view);
  self->is_list = is_list;

  self->result_display_bin = ST_BIN (st_bin_new ());
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->result_display_bin));
  clutter_actor_add_child (CLUTTER_ACTOR (self),
                           g_object_new (ST_TYPE_WIDGET, "style-class", "search-section-separator", NULL));

  if (is_list)
    {
      self->container = g_object_new (ST_TYPE_BOX_LAYOUT,
                                      "style-class", "search-section-content",
                                      "x-expand", TRUE,
                                      NULL);
      self->provider_info = provider_info_new (provider);
      g_signal_connect_object (self->provider_info, "key-focus-in",
                               G_CALLBACK (results_key_focus_in), self, 0);
      g_signal_connect_object (self->provider_info, "clicked",
                               G_CALLBACK (on_provider_info_clicked), self, G_CONNECT_SWAPPED);
      clutter_actor_add_child (self->container, CLUTTER_ACTOR (self->provider_info));

      self->content = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "style-class", "list-search-results",
                                    "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                    "x-expand", TRUE,
                                    NULL);
      clutter_actor_add_child (self->container, self->content);
      st_bin_set_child (self->result_display_bin, self->container);
    }
  else
    {
      self->grid = g_object_new (ST_TYPE_WIDGET,
                                 "style-class", "grid-search-results",
                                 "layout-manager", g_object_new (shell_grid_search_results_layout_get_type (), NULL),
                                 NULL);
      g_signal_connect (self->grid, "style-changed", G_CALLBACK (on_grid_style_changed), NULL);
      st_bin_set_child (self->result_display_bin,
                        g_object_new (ST_TYPE_BIN,
                                      "child", self->grid,
                                      "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                      NULL));
      self->max_results = PROVIDER_PRIV (provider)->max_results;
    }

  return self;
}

/* MaxWidthBox: a box centering its content within its max-width */

typedef StBoxLayout ShellMaxWidthBox;
typedef StBoxLayoutClass ShellMaxWidthBoxClass;

static GType shell_max_width_box_get_type (void);
G_DEFINE_TYPE (ShellMaxWidthBox, shell_max_width_box, ST_TYPE_BOX_LAYOUT)

static void
shell_max_width_box_allocate (ClutterActor          *actor,
                              const ClutterActorBox *box)
{
  StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (actor));
  int max_width = st_theme_node_get_max_width (node);
  float avail_width = box->x2 - box->x1;
  ClutterActorBox adjusted = *box;

  if (max_width >= 0 && avail_width > max_width)
    {
      float excess = avail_width - max_width;

      adjusted.x1 += floorf (excess / 2);
      adjusted.x2 -= floorf (excess / 2);
    }

  CLUTTER_ACTOR_CLASS (shell_max_width_box_parent_class)->allocate (actor, &adjusted);
}

static void
shell_max_width_box_class_init (ShellMaxWidthBoxClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->allocate = shell_max_width_box_allocate;
}

static void
shell_max_width_box_init (ShellMaxWidthBox *self)
{
}

/* SearchResultsView */

struct _ShellSearchResultsView
{
  StBoxLayout parent_instance;

  ClutterActor *content;
  ClutterActor *scroll_view;
  ClutterActor *status_container;
  ShellSpinner *status_spinner;
  StLabel *status_text;

  gboolean highlight_default;
  ClutterActor *default_result;   /* weak */
  gboolean starting_search;
  gboolean is_sub_search;

  GStrv terms;
  GHashTable *results;            /* provider id → GStrv */

  GPtrArray *providers;           /* ShellSearchProvider (ref) */
  GRegex *highlighter;

  GSettings *search_settings;
  guint search_timeout_id;
  GCancellable *cancellable;
};

typedef StBoxLayoutClass ShellSearchResultsViewClass;

enum
{
  TERMS_CHANGED,
  N_VIEW_SIGNALS,
};

static guint view_signals[N_VIEW_SIGNALS];

static GType shell_search_results_view_get_type (void);
G_DEFINE_TYPE (ShellSearchResultsView, shell_search_results_view, ST_TYPE_BOX_LAYOUT)

static GStrv
results_view_get_terms (ShellSearchResultsView *self)
{
  return self->terms;
}

static GRegex *
results_view_get_highlighter (ShellSearchResultsView *self)
{
  return self->highlighter;
}

static void
on_focus_child_changed (ShellSearchResultsBase *display,
                        GParamSpec             *pspec,
                        ShellSearchResultsView *self)
{
  if (display->focus_child)
    shell_ensure_actor_visible_in_scroll_view (ST_SCROLL_VIEW (self->scroll_view), display->focus_child);
}

static void
ensure_provider_display (ShellSearchResultsView *self,
                         ShellSearchProvider    *provider)
{
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (provider);
  ShellSearchResultsBase *display;

  if (priv->display)
    return;

  display = search_results_new (provider, self, priv->app_info != NULL);
  g_signal_connect_object (display, "notify::focus-child",
                           G_CALLBACK (on_focus_child_changed), self, 0);
  clutter_actor_hide (CLUTTER_ACTOR (display));
  clutter_actor_add_child (self->content, CLUTTER_ACTOR (display));
  priv->display = display;
}

static void
register_provider (ShellSearchResultsView *self,
                   ShellSearchProvider    *provider)
{
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (provider);

  priv->search_in_progress = FALSE;

  /* Filter out unwanted providers */
  if (priv->app_info &&
      !shell_parental_controls_should_show_app (shell_parental_controls_get_default (),
                                                G_APP_INFO (priv->app_info)))
    return;

  g_ptr_array_add (self->providers, g_object_ref (provider));
  ensure_provider_display (self, provider);
}

static void
unregister_provider (ShellSearchResultsView *self,
                     ShellSearchProvider    *provider)
{
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (provider);

  if (priv->display)
    clutter_actor_destroy (CLUTTER_ACTOR (priv->display));
  priv->display = NULL;
  g_ptr_array_remove (self->providers, provider);
}

static void
reload_remote_providers (ShellSearchResultsView *self)
{
  g_autoptr (GPtrArray) providers = NULL;

  for (guint i = 0; i < self->providers->len;)
    {
      ShellSearchProvider *provider = self->providers->pdata[i];

      if (PROVIDER_PRIV (provider)->is_remote)
        unregister_provider (self, provider);
      else
        i++;
    }

  providers = load_remote_search_providers (self->search_settings);
  for (guint i = 0; i < providers->len; i++)
    register_provider (self, providers->pdata[i]);
}

static void
set_selected (ShellSearchResultsView *self,
              ClutterActor           *result,
              gboolean                selected)
{
  if (!result || !ST_IS_WIDGET (result))
    return;

  if (selected)
    {
      st_widget_add_style_pseudo_class (ST_WIDGET (result), "selected");
      shell_ensure_actor_visible_in_scroll_view (ST_SCROLL_VIEW (self->scroll_view), result);
    }
  else
    {
      st_widget_remove_style_pseudo_class (ST_WIDGET (result), "selected");
    }
}

static void
maybe_set_initial_selection (ShellSearchResultsView *self)
{
  ClutterActor *new_default = NULL;

  for (guint i = 0; i < self->providers->len; i++)
    {
      ShellSearchResultsBase *display = PROVIDER_PRIV (self->providers->pdata[i])->display;
      ClutterActor *first;

      if (!display || !clutter_actor_is_visible (CLUTTER_ACTOR (display)))
        continue;

      first = results_get_first_result (display);
      if (first)
        {
          new_default = first;
          break;
        }
    }

  if (new_default != self->default_result)
    {
      set_selected (self, self->default_result, FALSE);
      set_selected (self, new_default, self->highlight_default);
      g_set_weak_pointer (&self->default_result, new_default);
    }
}

static gboolean
get_search_in_progress (ShellSearchResultsView *self)
{
  if (self->starting_search)
    return TRUE;

  for (guint i = 0; i < self->providers->len; i++)
    {
      if (PROVIDER_PRIV (self->providers->pdata[i])->search_in_progress)
        return TRUE;
    }
  return FALSE;
}

static void
update_search_progress (ShellSearchResultsView *self)
{
  gboolean have_results = FALSE;

  for (guint i = 0; i < self->providers->len && !have_results; i++)
    {
      ShellSearchResultsBase *display = PROVIDER_PRIV (self->providers->pdata[i])->display;

      have_results = display && results_get_first_result (display) != NULL;
    }

  shell_actor_set_visible (self->scroll_view, have_results);
  shell_actor_set_visible (self->status_container, !have_results);

  if (!have_results)
    {
      if (get_search_in_progress (self))
        {
          shell_spinner_play (self->status_spinner);
          st_label_set_text (self->status_text, _("Searching"));
        }
      else
        {
          shell_spinner_stop (self->status_spinner);
          st_label_set_text (self->status_text, _("No results"));
        }
    }
}

static void
clear_search_timeout (ShellSearchResultsView *self)
{
  g_clear_handle_id (&self->search_timeout_id, g_source_remove);
}

static void
clear_display (ShellSearchResultsView *self)
{
  for (guint i = 0; i < self->providers->len; i++)
    {
      ShellSearchResultsBase *display = PROVIDER_PRIV (self->providers->pdata[i])->display;

      if (display)
        results_clear (display);
    }
}

static void
reset (ShellSearchResultsView *self)
{
  g_clear_pointer (&self->terms, g_strfreev);
  self->terms = g_new0 (char *, 1);
  g_hash_table_remove_all (self->results);
  clear_display (self);
  clear_search_timeout (self);
  g_clear_weak_pointer (&self->default_result);
  self->starting_search = FALSE;

  /* Searches still running were cancelled */
  for (guint i = 0; i < self->providers->len; i++)
    PROVIDER_PRIV (self->providers->pdata[i])->search_in_progress = FALSE;

  update_search_progress (self);
}

typedef struct
{
  ShellSearchResultsView *view;
  ShellSearchProvider *provider;
  GStrv terms;
  GCancellable *cancellable;
} ProviderSearch;

static void
provider_search_free (ProviderSearch *search)
{
  g_object_unref (search->view);
  g_object_unref (search->provider);
  g_strfreev (search->terms);
  g_object_unref (search->cancellable);
  g_free (search);
}

static void
on_display_updated (GObject      *source,
                    GAsyncResult *result,
                    gpointer      user_data)
{
  ProviderSearch *search = user_data;
  ShellSearchResultsView *self = search->view;

  if (!g_cancellable_is_cancelled (search->cancellable))
    {
      PROVIDER_PRIV (search->provider)->search_in_progress = FALSE;
      maybe_set_initial_selection (self);
      update_search_progress (self);
    }

  provider_search_free (search);
}

static void
on_provider_results (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  ProviderSearch *search = user_data;
  ShellSearchResultsView *self = search->view;
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (search->provider);
  GStrv results = provider_result_set_finish (result);

  /* A newer search took over */
  if (g_cancellable_is_cancelled (search->cancellable) || !priv->display)
    {
      g_strfreev (results);
      provider_search_free (search);
      return;
    }

  g_hash_table_insert (self->results, g_strdup (priv->id), results);
  update_search (priv->display, results, search->terms, on_display_updated, search);
}

static void
do_provider_search (ShellSearchResultsView *self,
                    ShellSearchProvider    *provider,
                    GStrv                   previous_results)
{
  ShellSearchProviderPrivate *priv = PROVIDER_PRIV (provider);
  ProviderSearch *search = g_new0 (ProviderSearch, 1);

  priv->search_in_progress = TRUE;

  search->view = g_object_ref (self);
  search->provider = g_object_ref (provider);
  search->terms = g_strdupv (self->terms);
  search->cancellable = g_object_ref (self->cancellable);

  SHELL_SEARCH_PROVIDER_GET_CLASS (provider)->get_result_set (provider,
                                                              self->is_sub_search ? previous_results : NULL,
                                                              search->terms, self->cancellable,
                                                              on_provider_results, search);
}

static void
do_search (ShellSearchResultsView *self)
{
  g_autoptr (GHashTable) previous_results = self->results;
  g_autoptr (GPtrArray) providers = g_ptr_array_copy (self->providers, (GCopyFunc) g_object_ref, NULL);

  self->starting_search = FALSE;
  self->results = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_strfreev);

  g_ptr_array_set_free_func (providers, g_object_unref);
  for (guint i = 0; i < providers->len; i++)
    {
      ShellSearchProvider *provider = providers->pdata[i];

      do_provider_search (self, provider,
                          g_hash_table_lookup (previous_results, PROVIDER_PRIV (provider)->id));
    }

  update_search_progress (self);
  clear_search_timeout (self);
}

static void
on_search_timeout (gpointer data)
{
  ShellSearchResultsView *self = data;

  self->search_timeout_id = 0;
  do_search (self);
}

static void
results_view_set_terms (ShellSearchResultsView *self,
                        GStrv                   terms)
{
  g_autofree char *search_string = g_strjoinv (" ", terms);
  g_autofree char *previous_string = g_strjoinv (" ", self->terms);
  gboolean is_sub_search = FALSE;

  /* Check for the case of making a duplicate previous search before
   * setting state of the current search or cancelling the search. This
   * will prevent incorrect state being as a result of a duplicate search
   * while the previous search is still active. */
  if (g_str_equal (search_string, previous_string))
    return;

  self->starting_search = TRUE;

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  self->cancellable = g_cancellable_new ();

  if (!terms[0])
    {
      reset (self);
      return;
    }

  if (self->terms[0])
    is_sub_search = g_str_has_prefix (search_string, previous_string);

  g_strfreev (self->terms);
  self->terms = g_strdupv (terms);
  self->is_sub_search = is_sub_search;
  update_search_progress (self);

  if (self->search_timeout_id == 0)
    self->search_timeout_id = g_timeout_add_once (SEARCH_TIMEOUT, on_search_timeout, self);

  g_clear_pointer (&self->highlighter, g_regex_unref);
  self->highlighter = _shell_search_highlighter_new (self->terms);

  g_signal_emit (self, view_signals[TERMS_CHANGED], 0);
}

static void
results_view_activate_default (ShellSearchResultsView *self)
{
  /* If we have a search queued up, force the search now */
  if (self->search_timeout_id > 0)
    do_search (self);

  if (self->default_result)
    activate_result (self->default_result);
}

static void
results_view_highlight_default (ShellSearchResultsView *self,
                                gboolean                highlight)
{
  self->highlight_default = highlight;
  set_selected (self, self->default_result, highlight);
}

static void
results_view_popup_menu_default (ShellSearchResultsView *self)
{
  /* If we have a search queued up, force the search now */
  if (self->search_timeout_id > 0)
    do_search (self);

  if (self->default_result)
    g_signal_emit_by_name (self->default_result, "popup-menu");
}

static void
results_view_navigate_focus (ShellSearchResultsView *self,
                             StDirectionType         direction)
{
  gboolean rtl = shell_util_is_rtl (CLUTTER_ACTOR (self));

  if (direction == ST_DIR_TAB_BACKWARD ||
      direction == (rtl ? ST_DIR_RIGHT : ST_DIR_LEFT) ||
      direction == ST_DIR_UP)
    {
      st_widget_navigate_focus (ST_WIDGET (self), NULL, direction, FALSE);
      return;
    }

  st_widget_navigate_focus (ST_WIDGET (self), self->default_result, direction, FALSE);
}

static void
shell_search_results_view_destroy (ClutterActor *actor)
{
  ShellSearchResultsView *self = (ShellSearchResultsView *) actor;

  clear_search_timeout (self);
  g_cancellable_cancel (self->cancellable);

  CLUTTER_ACTOR_CLASS (shell_search_results_view_parent_class)->destroy (actor);
}

static void
shell_search_results_view_finalize (GObject *object)
{
  ShellSearchResultsView *self = (ShellSearchResultsView *) object;

  g_strfreev (self->terms);
  g_clear_pointer (&self->results, g_hash_table_unref);
  g_clear_pointer (&self->providers, g_ptr_array_unref);
  g_clear_pointer (&self->highlighter, g_regex_unref);
  g_clear_object (&self->search_settings);
  g_clear_object (&self->cancellable);
  g_clear_weak_pointer (&self->default_result);

  G_OBJECT_CLASS (shell_search_results_view_parent_class)->finalize (object);
}

static void
shell_search_results_view_class_init (ShellSearchResultsViewClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_search_results_view_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = shell_search_results_view_destroy;

  view_signals[TERMS_CHANGED] =
    g_signal_new ("terms-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_search_results_view_init (ShellSearchResultsView *self)
{
  self->terms = g_new0 (char *, 1);
  self->results = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_strfreev);
  self->providers = g_ptr_array_new_with_free_func (g_object_unref);
  self->cancellable = g_cancellable_new ();
}

static ShellSearchResultsView *
search_results_view_new (void)
{
  ShellSearchResultsView *self = g_object_new (shell_search_results_view_get_type (),
                                               "name", "searchResults",
                                               "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                               "x-expand", TRUE,
                                               "y-expand", TRUE,
                                               "reactive", TRUE,
                                               NULL);
  ShellAppSystem *app_system = shell_app_system_get_default ();
  g_autoptr (ShellSearchProvider) app_provider = NULL;

  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()), ST_WIDGET (self));

  g_signal_connect_object (shell_parental_controls_get_default (), "app-filter-changed",
                           G_CALLBACK (reload_remote_providers), self, G_CONNECT_SWAPPED);

  self->content = g_object_new (shell_max_width_box_get_type (),
                                "name", "searchResultsContent",
                                "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                "x-expand", TRUE,
                                NULL);

  self->scroll_view = g_object_new (ST_TYPE_SCROLL_VIEW,
                                    "overlay-scrollbars", TRUE,
                                    "style-class", "search-display vfade",
                                    "x-expand", TRUE,
                                    "y-expand", TRUE,
                                    "child", self->content,
                                    NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->scroll_view);

  self->status_container = g_object_new (ST_TYPE_BOX_LAYOUT,
                                         "style-class", "search-statusbox",
                                         "orientation", CLUTTER_ORIENTATION_VERTICAL,
                                         "x-expand", TRUE,
                                         "y-expand", TRUE,
                                         "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                         "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                                         NULL);
  self->status_spinner = shell_spinner_new (SEARCH_SPINNER_SIZE, FALSE, FALSE);
  self->status_text = g_object_new (ST_TYPE_LABEL, "style-class", "search-statustext", NULL);
  clutter_actor_add_child (self->status_container, CLUTTER_ACTOR (self->status_spinner));
  clutter_actor_add_child (self->status_container, CLUTTER_ACTOR (self->status_text));
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->status_container);

  self->search_settings = g_settings_new (SEARCH_PROVIDERS_SCHEMA);
  g_signal_connect_object (self->search_settings, "changed::disabled",
                           G_CALLBACK (reload_remote_providers), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->search_settings, "changed::enabled",
                           G_CALLBACK (reload_remote_providers), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->search_settings, "changed::disable-external",
                           G_CALLBACK (reload_remote_providers), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->search_settings, "changed::sort-order",
                           G_CALLBACK (reload_remote_providers), self, G_CONNECT_SWAPPED);

  app_provider = g_object_new (shell_app_search_provider_get_type (), NULL);
  register_provider (self, app_provider);

  g_signal_connect_object (app_system, "installed-changed",
                           G_CALLBACK (reload_remote_providers), self, G_CONNECT_SWAPPED);
  reload_remote_providers (self);

  return self;
}

/* ShellSearchEntry */

struct _ShellSearchEntry
{
  StEntry parent_instance;
};

enum
{
  ACTIVATE_NEW_INSTANCE,
  N_ENTRY_SIGNALS,
};

static guint entry_signals[N_ENTRY_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellSearchEntry, shell_search_entry, ST_TYPE_ENTRY)

static gboolean
on_activate_new_instance_binding (GObject             *object,
                                  const char          *action_name,
                                  guint                key_val,
                                  ClutterModifierType  modifiers,
                                  gpointer             data)
{
  g_signal_emit (object, entry_signals[ACTIVATE_NEW_INSTANCE], 0);
  return CLUTTER_EVENT_STOP;
}

static void
shell_search_entry_class_init (ShellSearchEntryClass *klass)
{
  ClutterBindingPool *pool;

  entry_signals[ACTIVATE_NEW_INSTANCE] =
    g_signal_new ("activate-new-instance", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "activate-new-instance", CLUTTER_KEY_Return,
                                       CLUTTER_CONTROL_MASK,
                                       G_CALLBACK (on_activate_new_instance_binding), NULL, NULL);
}

static void
shell_search_entry_init (ShellSearchEntry *self)
{
}

/**
 * shell_search_entry_new:
 *
 * Returns: a new search entry
 */
ShellSearchEntry *
shell_search_entry_new (void)
{
  /* Translators: this is the text displayed in the search entry when no
   * search is active; it should not exceed ~30 characters. */
  return g_object_new (SHELL_TYPE_SEARCH_ENTRY,
                       "style-class", "search-entry",
                       "hint-text", _("Type to search"),
                       "track-hover", TRUE,
                       "can-focus", TRUE,
                       NULL);
}

/* FocusTrap: takes the focus only when tabbing */

typedef StWidget ShellFocusTrap;
typedef StWidgetClass ShellFocusTrapClass;

static GType shell_focus_trap_get_type (void);
G_DEFINE_TYPE (ShellFocusTrap, shell_focus_trap, ST_TYPE_WIDGET)

static gboolean
shell_focus_trap_navigate_focus (StWidget        *widget,
                                 ClutterActor    *from,
                                 StDirectionType  direction)
{
  if (direction == ST_DIR_TAB_FORWARD || direction == ST_DIR_TAB_BACKWARD)
    return ST_WIDGET_CLASS (shell_focus_trap_parent_class)->navigate_focus (widget, from, direction);
  return FALSE;
}

static void
shell_focus_trap_class_init (ShellFocusTrapClass *klass)
{
  ST_WIDGET_CLASS (klass)->navigate_focus = shell_focus_trap_navigate_focus;
}

static void
shell_focus_trap_init (ShellFocusTrap *self)
{
}

/* ShellSearchController */

struct _ShellSearchController
{
  StWidget parent_instance;

  StButton *show_apps_button;
  gboolean search_active;

  StEntry *entry;
  ClutterText *text;
  StIcon *clear_icon;
  gulong icon_clicked_id;

  ClutterAction *search_entry_key_controller;
  ShellSearchResultsView *search_results;
  ClutterActor *focus_trap;

  ClutterAction *stage_key_controller;
  ClutterAction *click_gesture;
};

enum
{
  PROP_0,
  PROP_SEARCH_ACTIVE,
  N_PROPS,
};

static GParamSpec *props[N_PROPS];

G_DEFINE_FINAL_TYPE (ShellSearchController, shell_search_controller, ST_TYPE_WIDGET)

static ClutterStage *
stage (void)
{
  return shell_global_get_stage (shell_global_get ());
}

static void
set_search_active (ShellSearchController *self,
                   gboolean               active)
{
  if (self->search_active == active)
    return;

  self->search_active = active;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_SEARCH_ACTIVE]);
}

/**
 * shell_search_controller_reset:
 * @self: the search controller
 *
 * Clears the search.
 */
void
shell_search_controller_reset (ShellSearchController *self)
{
  /* Don't drop the key focus on Clutter's side if anything but the
   * overview has pushed a modal (e.g. system modals when activated using
   * the overview) */
  if (shell_global_get_modal_count (shell_global_get ()) <= 1)
    clutter_stage_set_key_focus (stage (), NULL);

  st_entry_set_text (self->entry, "");

  clutter_text_set_cursor_visible (self->text, TRUE);
  clutter_text_set_selection (self->text, 0, 0);
}

static gboolean
on_stage_key_press (ClutterKeyController  *controller,
                    ShellSearchController *self)
{
  guint32 symbol;

  /* Ignore events while anything but the overview has pushed a modal
   * (system modals, looking glass, ...) */
  if (shell_global_get_modal_count (shell_global_get ()) > 1)
    return CLUTTER_EVENT_PROPAGATE;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);
  if (symbol == CLUTTER_KEY_Escape)
    {
      if (self->search_active)
        shell_search_controller_reset (self);
      else if (st_button_get_checked (self->show_apps_button))
        st_button_set_checked (self->show_apps_button, FALSE);
      else
        shell_overview_hide (shell_overview_get_default ());
      return CLUTTER_EVENT_STOP;
    }
  return CLUTTER_EVENT_PROPAGATE;
}

static void
search_cancelled (ShellSearchController *self)
{
  set_search_active (self, FALSE);

  /* Leave the entry focused when it doesn't have any text; when replacing
   * a selected search term, Clutter emits two 'text-changed' signals, one
   * for deleting the previous text and one for the new one - the second
   * one is handled incorrectly when we remove focus */
  if (*clutter_text_get_text (self->text))
    shell_search_controller_reset (self);
}

static void
on_stage_key_focus_changed (ShellSearchController *self)
{
  ClutterActor *focus = clutter_stage_get_key_focus (stage ());
  gboolean appear_focused = focus &&
                            (clutter_actor_contains (CLUTTER_ACTOR (self->entry), focus) ||
                             clutter_actor_contains (CLUTTER_ACTOR (self->search_results), focus));

  clutter_text_set_cursor_visible (self->text, appear_focused);

  if (appear_focused)
    st_widget_add_style_pseudo_class (ST_WIDGET (self->entry), "focus");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self->entry), "focus");
}

static void
detach_from_stage (ClutterAction *action)
{
  ClutterActor *stage_actor = CLUTTER_ACTOR (stage ());

  if (action && clutter_actor_meta_get_actor (CLUTTER_ACTOR_META (action)) == stage_actor)
    clutter_actor_remove_action (stage_actor, action);
}

static void
on_entry_mapped (ShellSearchController *self)
{
  if (clutter_actor_is_mapped (CLUTTER_ACTOR (self->entry)))
    {
      /* Enable 'find-as-you-type' */
      clutter_text_set_cursor_visible (self->text, TRUE);
      clutter_text_set_selection (self->text, 0, 0);

      clutter_actor_add_action_full (CLUTTER_ACTOR (stage ()), "reset-search",
                                     CLUTTER_PHASE_CAPTURE, self->click_gesture);
    }
  else
    {
      /* Disable 'find-as-you-type' */
      detach_from_stage (self->click_gesture);
    }
}

static gboolean
is_activated (ShellSearchController *self)
{
  /* The entry does not show the hint */
  return g_strcmp0 (clutter_text_get_text (self->text), st_entry_get_text (self->entry)) == 0;
}

static GStrv
get_terms_for_search_string (const char *search_string)
{
  g_autofree char *stripped = g_strstrip (g_strdup (search_string));
  g_autoptr (GPtrArray) terms = g_ptr_array_new_with_free_func (g_free);
  g_auto (GStrv) parts = NULL;

  if (!*stripped)
    return g_new0 (char *, 1);

  parts = g_regex_split_simple ("\\s+", stripped, 0, 0);
  for (int i = 0; parts[i]; i++)
    {
      if (*parts[i])
        g_ptr_array_add (terms, g_strdup (parts[i]));
    }
  g_ptr_array_add (terms, NULL);
  return (GStrv) g_ptr_array_free (g_steal_pointer (&terms), FALSE);
}

static void
on_text_changed (ShellSearchController *self)
{
  g_auto (GStrv) terms = get_terms_for_search_string (st_entry_get_text (self->entry));
  gboolean active = terms[0] != NULL;

  results_view_set_terms (self->search_results, terms);

  if (active)
    {
      set_search_active (self, TRUE);

      st_entry_set_secondary_icon (self->entry, CLUTTER_ACTOR (self->clear_icon));

      if (self->icon_clicked_id == 0)
        self->icon_clicked_id = g_signal_connect_swapped (self->entry, "secondary-icon-clicked",
                                                          G_CALLBACK (shell_search_controller_reset),
                                                          self);
    }
  else
    {
      g_clear_signal_handler (&self->icon_clicked_id, self->entry);
      st_entry_set_secondary_icon (self->entry, NULL);
      search_cancelled (self);
    }
}

static gboolean
on_entry_key_press (ClutterKeyController  *controller,
                    ShellSearchController *self)
{
  guint32 symbol;

  clutter_key_controller_get_key (controller, &symbol, NULL, NULL);

  if (symbol == CLUTTER_KEY_Escape)
    {
      if (is_activated (self))
        {
          shell_search_controller_reset (self);
          return CLUTTER_EVENT_STOP;
        }
    }
  else if (self->search_active)
    {
      guint arrow_next;
      StDirectionType next_direction;

      if (shell_util_is_rtl (CLUTTER_ACTOR (self->entry)))
        {
          arrow_next = CLUTTER_KEY_Left;
          next_direction = ST_DIR_LEFT;
        }
      else
        {
          arrow_next = CLUTTER_KEY_Right;
          next_direction = ST_DIR_RIGHT;
        }

      if (symbol == CLUTTER_KEY_Tab)
        {
          results_view_navigate_focus (self->search_results, ST_DIR_TAB_FORWARD);
          return CLUTTER_EVENT_STOP;
        }
      else if (symbol == CLUTTER_KEY_ISO_Left_Tab)
        {
          st_widget_set_can_focus (ST_WIDGET (self->focus_trap), FALSE);
          results_view_navigate_focus (self->search_results, ST_DIR_TAB_BACKWARD);
          st_widget_set_can_focus (ST_WIDGET (self->focus_trap), TRUE);
          return CLUTTER_EVENT_STOP;
        }
      else if (symbol == CLUTTER_KEY_Down)
        {
          results_view_navigate_focus (self->search_results, ST_DIR_DOWN);
          return CLUTTER_EVENT_STOP;
        }
      else if (symbol == arrow_next && clutter_text_get_cursor_position (self->text) == -1)
        {
          results_view_navigate_focus (self->search_results, next_direction);
          return CLUTTER_EVENT_STOP;
        }
    }
  return CLUTTER_EVENT_PROPAGATE;
}

static gboolean
maybe_cancel_search (ClutterGesture        *gesture,
                     ShellSearchController *self)
{
  const ClutterEvent *event = clutter_gesture_get_point_event (gesture, 0);
  ClutterActor *target = event ? clutter_stage_get_event_actor (stage (), event) : NULL;
  ClutterActor *keyboard_box = shell_layout_manager_get_keyboard_box (shell_layout_manager_get_default ());

  if (target != CLUTTER_ACTOR (self->text) &&
      clutter_actor_has_key_focus (CLUTTER_ACTOR (self->text)) &&
      !*clutter_text_get_text (self->text) &&
      !clutter_text_has_preedit (self->text) &&
      !(target && keyboard_box && clutter_actor_contains (keyboard_box, target)))
    {
      /* The user clicked outside after activating the entry, but with no
       * search term entered and no keyboard button pressed: cancel the
       * search */
      shell_search_controller_reset (self);
    }
  return FALSE;
}

static void
on_overview_showing (ShellSearchController *self)
{
  clutter_text_set_input_interceptor (self->text, CLUTTER_ACTOR (stage ()));
  clutter_actor_add_action (CLUTTER_ACTOR (stage ()), self->stage_key_controller);
}

static void
on_overview_hiding (ShellSearchController *self)
{
  clutter_text_set_input_interceptor (self->text, NULL);
  clutter_actor_remove_action (CLUTTER_ACTOR (stage ()), self->stage_key_controller);
}

static void
on_text_key_focus_in (ShellSearchController *self)
{
  results_view_highlight_default (self->search_results, TRUE);
}

static void
on_text_key_focus_out (ShellSearchController *self)
{
  results_view_highlight_default (self->search_results, FALSE);
}

static void
on_text_activate (ShellSearchController *self)
{
  results_view_activate_default (self->search_results);
}

static void
on_entry_popup_menu (ShellSearchController *self)
{
  ShellPopupMenu *menu;

  if (!self->search_active)
    return;

  menu = shell_entry_get_context_menu (self->entry);
  if (menu)
    shell_popup_menu_base_close (SHELL_POPUP_MENU_BASE (menu), SHELL_POPUP_ANIMATION_FULL);
  results_view_popup_menu_default (self->search_results);
}

static void
on_show_apps_toggled (ShellSearchController *self)
{
  set_search_active (self, FALSE);
}

static void
shell_search_controller_unmap (ClutterActor *actor)
{
  shell_search_controller_reset (SHELL_SEARCH_CONTROLLER (actor));

  CLUTTER_ACTOR_CLASS (shell_search_controller_parent_class)->unmap (actor);
}

static void
shell_search_controller_get_property (GObject    *object,
                                      guint       prop_id,
                                      GValue     *value,
                                      GParamSpec *pspec)
{
  ShellSearchController *self = SHELL_SEARCH_CONTROLLER (object);

  switch (prop_id)
    {
    case PROP_SEARCH_ACTIVE:
      g_value_set_boolean (value, self->search_active);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_search_controller_destroy (ClutterActor *actor)
{
  ShellSearchController *self = SHELL_SEARCH_CONTROLLER (actor);

  detach_from_stage (self->click_gesture);
  detach_from_stage (self->stage_key_controller);

  CLUTTER_ACTOR_CLASS (shell_search_controller_parent_class)->destroy (actor);
}

static void
shell_search_controller_finalize (GObject *object)
{
  ShellSearchController *self = SHELL_SEARCH_CONTROLLER (object);

  g_clear_object (&self->clear_icon);
  g_clear_object (&self->stage_key_controller);
  g_clear_object (&self->click_gesture);

  G_OBJECT_CLASS (shell_search_controller_parent_class)->finalize (object);
}

static void
shell_search_controller_class_init (ShellSearchControllerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->get_property = shell_search_controller_get_property;
  object_class->finalize = shell_search_controller_finalize;
  actor_class->unmap = shell_search_controller_unmap;
  actor_class->destroy = shell_search_controller_destroy;

  props[PROP_SEARCH_ACTIVE] =
    g_param_spec_boolean ("search-active", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_search_controller_init (ShellSearchController *self)
{
}

/**
 * shell_search_controller_new:
 * @entry: the search entry
 * @show_apps_button: the dash's button showing the app grid
 *
 * Returns: a new search controller
 */
ShellSearchController *
shell_search_controller_new (ShellSearchEntry *entry,
                             StButton         *show_apps_button)
{
  ShellSearchController *self = g_object_new (SHELL_TYPE_SEARCH_CONTROLLER,
                                              "name", "searchController",
                                              "layout-manager", clutter_bin_layout_new (),
                                              "x-expand", TRUE,
                                              "y-expand", TRUE,
                                              "visible", FALSE,
                                              NULL);

  self->show_apps_button = show_apps_button;
  g_signal_connect_object (show_apps_button, "notify::checked",
                           G_CALLBACK (on_show_apps_toggled), self, G_CONNECT_SWAPPED);

  self->entry = ST_ENTRY (entry);
  shell_entry_add_context_menu (self->entry, SHELL_ACTION_MODE_POPUP);

  self->text = (st_entry_get_clutter_text (self->entry));
  g_signal_connect_object (self->text, "text-changed", G_CALLBACK (on_text_changed),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->text, "key-focus-in", G_CALLBACK (on_text_key_focus_in),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->text, "key-focus-out", G_CALLBACK (on_text_key_focus_out),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->text, "activate", G_CALLBACK (on_text_activate),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->entry, "activate-new-instance", G_CALLBACK (on_text_activate),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->entry, "popup-menu", G_CALLBACK (on_entry_popup_menu),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->entry, "notify::mapped", G_CALLBACK (on_entry_mapped),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (stage (), "notify::key-focus", G_CALLBACK (on_stage_key_focus_changed),
                           self, G_CONNECT_SWAPPED);

  st_entry_set_primary_icon (self->entry,
                             g_object_new (ST_TYPE_ICON,
                                           "style-class", "search-entry-icon",
                                           "icon-name", "edit-find-symbolic",
                                           NULL));
  self->clear_icon = g_object_ref_sink (g_object_new (ST_TYPE_ICON,
                                                      "style-class", "search-entry-icon",
                                                      "icon-name", "edit-clear-symbolic",
                                                      NULL));

  self->search_entry_key_controller = clutter_key_controller_new (NULL);
  g_signal_connect_object (self->search_entry_key_controller, "key-press",
                           G_CALLBACK (on_entry_key_press), self, 0);
  clutter_actor_add_action_full (CLUTTER_ACTOR (self->entry), "search-key-selection",
                                 CLUTTER_PHASE_CAPTURE, self->search_entry_key_controller);

  self->search_results = search_results_view_new ();
  clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (self->search_results));
  shell_ctrl_alt_tab_manager_add_group (shell_ctrl_alt_tab_manager_get_default (),
                                        CLUTTER_ACTOR (self->entry), _("Search"),
                                        "shell-focus-search-symbolic",
                                        SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE);

  /* Since the entry isn't inside the results container we install this
   * dummy widget as the last results container child so that we can
   * include the entry in the keynav tab path */
  self->focus_trap = g_object_new (shell_focus_trap_get_type (), "can-focus", TRUE, NULL);
  g_signal_connect_object (self->focus_trap, "key-focus-in", G_CALLBACK (clutter_actor_grab_key_focus),
                           self->entry, G_CONNECT_SWAPPED);
  clutter_actor_add_child (CLUTTER_ACTOR (self->search_results), self->focus_trap);

  st_focus_manager_add_group (shell_global_get_focus_manager (shell_global_get ()),
                              ST_WIDGET (self->search_results));

  self->stage_key_controller = g_object_ref_sink (clutter_key_controller_new (NULL));
  g_signal_connect_object (self->stage_key_controller, "key-press",
                           G_CALLBACK (on_stage_key_press), self, 0);

  g_signal_connect_object (shell_overview_get_default (), "showing", G_CALLBACK (on_overview_showing),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_overview_get_default (), "hiding", G_CALLBACK (on_overview_hiding),
                           self, G_CONNECT_SWAPPED);

  /* Connected to the stage while the entry is mapped */
  self->click_gesture = g_object_ref_sink (clutter_click_gesture_new ());
  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (self->click_gesture), TRUE);
  g_signal_connect_object (self->click_gesture, "may-recognize",
                           G_CALLBACK (maybe_cancel_search), self, 0);

  return self;
}

gboolean
shell_search_controller_get_search_active (ShellSearchController *self)
{
  return self->search_active;
}

void
shell_search_controller_prepare_to_enter_overview (ShellSearchController *self)
{
  shell_search_controller_reset (self);
  set_search_active (self, FALSE);
}

void
shell_search_controller_prepare_to_leave_overview (ShellSearchController *self)
{
  set_search_active (self, FALSE);
}
