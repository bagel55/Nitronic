/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * ShellSessionMode:
 *
 * The stack of session modes (user, gdm, unlock-dialog, ...) and the
 * settings of the topmost one. Built-in modes are below; more can be
 * installed as JSON files in `nitronic-shell/modes` (or `gnome-shell/modes`)
 * under the system data directories.
 */

#include "config.h"

#include <json-glib/json-glib.h>

#include "shell-global.h"
#include "shell-session-mode.h"

#define DEFAULT_MODE "restrictive"

#ifdef HAVE_NETWORKMANAGER
#define NM_AGENT "\"networkAgent\", "
#else
#define NM_AGENT ""
#endif

/* unlockDialog is "login", "unlock" or null; "inherit" keeps the value the
 * previous mode had. Mode files cannot set it. */
static const struct {
  const char *name;
  const char *json;
} builtin_modes[] = {
  { "restrictive",
    "{"
    "\"parentMode\": null,"
    "\"stylesheetName\": \"gnome-shell.css\","
    "\"colorScheme\": \"prefer-dark\","
    "\"themeResourceName\": \"nitronic-shell-theme.gresource\","
    "\"hasOverview\": false,"
    "\"showCalendarEvents\": false,"
    "\"showWelcomeDialog\": false,"
    "\"allowSettings\": false,"
    "\"allowScreencast\": false,"
    "\"enabledExtensions\": [],"
    "\"hasRunDialog\": false,"
    "\"hasWorkspaces\": false,"
    "\"hasWindows\": false,"
    "\"hasNotifications\": false,"
    "\"hasWmMenus\": false,"
    "\"isLocked\": false,"
    "\"isGreeter\": false,"
    "\"isPrimary\": false,"
    "\"unlockDialog\": null,"
    "\"components\": [],"
    "\"panel\": {\"left\": [], \"center\": [], \"right\": []},"
    "\"panelStyle\": null"
    "}" },
  { "gdm",
    "{"
    "\"hasNotifications\": true,"
    "\"isGreeter\": true,"
    "\"isPrimary\": true,"
    "\"unlockDialog\": \"login\","
    "\"components\": [" NM_AGENT "\"polkitAgent\"],"
    "\"panel\": {\"left\": [], \"center\": [\"dateMenu\"],"
    "            \"right\": [\"dwellClick\", \"keyboard\", \"quickSettings\"]},"
    "\"panelStyle\": \"login-screen\""
    "}" },
  { "unlock-dialog",
    "{"
    "\"isLocked\": true,"
    "\"unlockDialog\": \"inherit\","
    "\"components\": [" NM_AGENT "\"polkitAgent\"],"
    "\"panel\": {\"left\": [], \"center\": [],"
    "            \"right\": [\"dwellClick\", \"a11y\", \"keyboard\", \"quickSettings\"]},"
    "\"panelStyle\": \"unlock-screen\""
    "}" },
  { "user",
    "{"
    "\"hasOverview\": true,"
    "\"showCalendarEvents\": true,"
    "\"showWelcomeDialog\": true,"
    "\"allowSettings\": true,"
    "\"allowScreencast\": true,"
    "\"hasRunDialog\": true,"
    "\"hasWorkspaces\": true,"
    "\"hasWindows\": true,"
    "\"hasWmMenus\": true,"
    "\"hasNotifications\": true,"
    "\"isLocked\": false,"
    "\"isPrimary\": true,"
    "\"unlockDialog\": \"unlock\","
    "\"components\": [\"polkitAgent\", \"keyring\", \"autorunManager\", "
    "                 \"automountManager\"" ", " NM_AGENT "\"\"],"
    "\"panel\": {\"left\": [\"activities\"], \"center\": [\"dateMenu\"],"
    "            \"right\": [\"screenRecording\", \"screenSharing\", \"dwellClick\","
    "                        \"a11y\", \"keyboard\", \"quickSettings\"]}"
    "}" },
};

typedef enum {
  KIND_STRING,
  KIND_BOOL,
  KIND_STRV,
} Kind;

enum {
  PROP_0,

  PROP_CURRENT_MODE,

  /* settings, in the order of the table below */
  PROP_PARENT_MODE,
  PROP_STYLESHEET_NAME,
  PROP_COLOR_SCHEME,
  PROP_THEME_RESOURCE_NAME,
  PROP_HAS_OVERVIEW,
  PROP_SHOW_CALENDAR_EVENTS,
  PROP_SHOW_WELCOME_DIALOG,
  PROP_ALLOW_SETTINGS,
  PROP_ALLOW_SCREENCAST,
  PROP_ENABLED_EXTENSIONS,
  PROP_HAS_RUN_DIALOG,
  PROP_HAS_WORKSPACES,
  PROP_HAS_WINDOWS,
  PROP_HAS_NOTIFICATIONS,
  PROP_HAS_WM_MENUS,
  PROP_IS_LOCKED,
  PROP_IS_GREETER,
  PROP_IS_PRIMARY,
  PROP_UNLOCK_DIALOG,
  PROP_COMPONENTS,
  PROP_PANEL_LEFT,
  PROP_PANEL_CENTER,
  PROP_PANEL_RIGHT,
  PROP_PANEL_STYLE,

  N_PROPS
};

#define FIRST_SETTING PROP_PARENT_MODE
#define N_SETTINGS (N_PROPS - FIRST_SETTING)

static const struct {
  const char *key;      /* JSON member; "panel.x" is a member of "panel" */
  const char *prop;
  Kind kind;
} settings[N_SETTINGS] = {
  { "parentMode",         "parent-mode",          KIND_STRING },
  { "stylesheetName",     "stylesheet-name",      KIND_STRING },
  { "colorScheme",        "color-scheme",         KIND_STRING },
  { "themeResourceName",  "theme-resource-name",  KIND_STRING },
  { "hasOverview",        "has-overview",         KIND_BOOL },
  { "showCalendarEvents", "show-calendar-events", KIND_BOOL },
  { "showWelcomeDialog",  "show-welcome-dialog",  KIND_BOOL },
  { "allowSettings",      "allow-settings",       KIND_BOOL },
  { "allowScreencast",    "allow-screencast",     KIND_BOOL },
  { "enabledExtensions",  "enabled-extensions",   KIND_STRV },
  { "hasRunDialog",       "has-run-dialog",       KIND_BOOL },
  { "hasWorkspaces",      "has-workspaces",       KIND_BOOL },
  { "hasWindows",         "has-windows",          KIND_BOOL },
  { "hasNotifications",   "has-notifications",    KIND_BOOL },
  { "hasWmMenus",         "has-wm-menus",         KIND_BOOL },
  { "isLocked",           "is-locked",            KIND_BOOL },
  { "isGreeter",          "is-greeter",           KIND_BOOL },
  { "isPrimary",          "is-primary",           KIND_BOOL },
  { "unlockDialog",       "unlock-dialog",        KIND_STRING },
  { "components",         "components",           KIND_STRV },
  { "panel.left",         "panel-left",           KIND_STRV },
  { "panel.center",       "panel-center",         KIND_STRV },
  { "panel.right",        "panel-right",          KIND_STRV },
  { "panelStyle",         "panel-style",          KIND_STRING },
};

typedef union {
  char *s;
  gboolean b;
  GStrv v;
} Value;

struct _ShellSessionMode
{
  GObject parent_instance;

  GPtrArray *stack;
  Value values[N_SETTINGS];
};

enum {
  UPDATED,
  N_SIGNALS
};

static GParamSpec *props[N_PROPS] = { NULL, };
static guint signals[N_SIGNALS] = { 0, };

G_DEFINE_TYPE (ShellSessionMode, shell_session_mode, G_TYPE_OBJECT)

/* name -> JsonObject */
static GHashTable *modes = NULL;

static JsonObject *
parse_object (const char  *data,
              gssize       len,
              GError     **error)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  JsonNode *root;

  if (!json_parser_load_from_data (parser, data, len, error))
    return NULL;

  root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Mode is not a JSON object");
      return NULL;
    }

  return json_object_ref (json_node_get_object (root));
}

static gboolean
is_setting_key (const char *key)
{
  for (int i = 0; i < N_SETTINGS; i++)
    {
      if (g_str_equal (settings[i].key, key) ||
          (g_str_equal (key, "panel") && g_str_has_prefix (settings[i].key, "panel.")))
        return TRUE;
    }
  return FALSE;
}

static void
load_mode_file (GFile      *file,
                const char *basename)
{
  g_autofree char *contents = NULL;
  g_autofree char *mode_name = NULL;
  g_autoptr (JsonObject) loaded = NULL;
  JsonObject *mode;
  gsize len;
  const char *suffix;
  GList *members, *l;

  suffix = g_strrstr (basename, ".json");
  mode_name = suffix ? g_strndup (basename, suffix - basename) : g_strdup (basename);

  if (g_hash_table_contains (modes, mode_name))
    return;

  if (!g_file_load_contents (file, NULL, &contents, &len, NULL, NULL))
    return;

  loaded = parse_object (contents, len, NULL);
  if (!loaded)
    return;

  mode = json_object_new ();
  members = json_object_get_members (loaded);
  for (l = members; l; l = l->next)
    {
      const char *key = l->data;

      if (g_str_equal (key, "unlockDialog") || !is_setting_key (key))
        continue;

      json_object_set_member (mode, key,
                              json_node_copy (json_object_get_member (loaded, key)));
    }
  g_list_free (members);

  json_object_set_boolean_member (mode, "isPrimary", TRUE);
  g_hash_table_insert (modes, g_steal_pointer (&mode_name), mode);
}

static void
load_modes (void)
{
  const char * const *data_dirs = g_get_system_data_dirs ();
  const char *subdirs[] = { "nitronic-shell", "gnome-shell" };

  if (!modes)
    {
      modes = g_hash_table_new_full (g_str_hash, g_str_equal,
                                     g_free, (GDestroyNotify) json_object_unref);

      for (gsize i = 0; i < G_N_ELEMENTS (builtin_modes); i++)
        {
          g_autoptr (GError) error = NULL;
          JsonObject *mode = parse_object (builtin_modes[i].json, -1, &error);

          if (!mode)
            g_error ("Built-in session mode %s: %s", builtin_modes[i].name, error->message);

          g_hash_table_insert (modes, g_strdup (builtin_modes[i].name), mode);
        }
    }

  for (int d = 0; data_dirs[d]; d++)
    {
      for (gsize s = 0; s < G_N_ELEMENTS (subdirs); s++)
        {
          g_autofree char *path = g_build_filename (data_dirs[d], subdirs[s], "modes", NULL);
          g_autoptr (GFile) dir = g_file_new_for_path (path);
          g_autoptr (GFileEnumerator) children = NULL;
          GFileInfo *info;
          GFile *child;

          children = g_file_enumerate_children (dir, G_FILE_ATTRIBUTE_STANDARD_NAME,
                                                G_FILE_QUERY_INFO_NONE, NULL, NULL);
          if (!children)
            continue;

          while (g_file_enumerator_iterate (children, &info, &child, NULL, NULL) && info)
            load_mode_file (child, g_file_info_get_name (info));
        }
    }
}

static gboolean
mode_is_primary (const char *name)
{
  JsonObject *mode = g_hash_table_lookup (modes, name);

  return mode &&
         json_object_has_member (mode, "isPrimary") &&
         json_object_get_boolean_member (mode, "isPrimary");
}

static JsonNode *
lookup_member (JsonObject *object,
               const char *key)
{
  const char *dot;

  if (!object)
    return NULL;

  dot = strchr (key, '.');
  if (dot)
    {
      g_autofree char *outer = g_strndup (key, dot - key);
      JsonNode *node = json_object_get_member (object, outer);

      if (!node || !JSON_NODE_HOLDS_OBJECT (node))
        return NULL;
      return json_object_get_member (json_node_get_object (node), dot + 1);
    }

  return json_object_get_member (object, key);
}

static GStrv
node_to_strv (JsonNode *node)
{
  g_autoptr (GStrvBuilder) builder = g_strv_builder_new ();

  if (JSON_NODE_HOLDS_ARRAY (node))
    {
      JsonArray *array = json_node_get_array (node);

      for (guint i = 0; i < json_array_get_length (array); i++)
        {
          const char *s = json_array_get_string_element (array, i);

          /* "" pads the built-in list when NetworkManager is off */
          if (s && *s)
            g_strv_builder_add (builder, s);
        }
    }

  return g_strv_builder_end (builder);
}

static void
clear_value (int     i,
             Value  *value)
{
  switch (settings[i].kind)
    {
    case KIND_STRING:
      g_clear_pointer (&value->s, g_free);
      break;
    case KIND_STRV:
      g_clear_pointer (&value->v, g_strfreev);
      break;
    case KIND_BOOL:
      value->b = FALSE;
      break;
    }
}

static void
sync_settings (ShellSessionMode *self)
{
  const char *name = shell_session_mode_get_current_mode (self);
  JsonObject *current = g_hash_table_lookup (modes, name);
  JsonObject *fallback = g_hash_table_lookup (modes, DEFAULT_MODE);
  JsonObject *parent = NULL;
  JsonNode *parent_node;

  parent_node = json_object_get_member (current, "parentMode");
  if (parent_node && JSON_NODE_HOLDS_VALUE (parent_node))
    parent = g_hash_table_lookup (modes, json_node_get_string (parent_node));

  g_object_freeze_notify (G_OBJECT (self));

  for (int i = 0; i < N_SETTINGS; i++)
    {
      JsonNode *node = lookup_member (current, settings[i].key);

      if (!node)
        node = lookup_member (parent, settings[i].key);
      if (!node)
        node = lookup_member (fallback, settings[i].key);
      if (!node)
        continue;

      if (i == PROP_UNLOCK_DIALOG - FIRST_SETTING &&
          JSON_NODE_HOLDS_VALUE (node) &&
          g_strcmp0 (json_node_get_string (node), "inherit") == 0)
        continue;

      clear_value (i, &self->values[i]);

      switch (settings[i].kind)
        {
        case KIND_STRING:
          if (JSON_NODE_HOLDS_VALUE (node))
            self->values[i].s = g_strdup (json_node_get_string (node));
          break;
        case KIND_BOOL:
          if (JSON_NODE_HOLDS_VALUE (node))
            self->values[i].b = json_node_get_boolean (node);
          break;
        case KIND_STRV:
          self->values[i].v = node_to_strv (node);
          break;
        }

      g_object_notify_by_pspec (G_OBJECT (self), props[FIRST_SETTING + i]);
    }

  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_CURRENT_MODE]);
  g_object_thaw_notify (G_OBJECT (self));

  g_signal_emit (self, signals[UPDATED], 0);
}

static void
shell_session_mode_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellSessionMode *self = SHELL_SESSION_MODE (object);
  int i;

  if (prop_id == PROP_CURRENT_MODE)
    {
      g_value_set_string (value, shell_session_mode_get_current_mode (self));
      return;
    }

  if (prop_id < FIRST_SETTING || prop_id >= N_PROPS)
    {
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      return;
    }

  i = prop_id - FIRST_SETTING;
  switch (settings[i].kind)
    {
    case KIND_STRING:
      g_value_set_string (value, self->values[i].s);
      break;
    case KIND_BOOL:
      g_value_set_boolean (value, self->values[i].b);
      break;
    case KIND_STRV:
      g_value_set_boxed (value, self->values[i].v);
      break;
    }
}

static void
shell_session_mode_finalize (GObject *object)
{
  ShellSessionMode *self = SHELL_SESSION_MODE (object);

  for (int i = 0; i < N_SETTINGS; i++)
    clear_value (i, &self->values[i]);
  g_ptr_array_unref (self->stack);

  G_OBJECT_CLASS (shell_session_mode_parent_class)->finalize (object);
}

static void
shell_session_mode_class_init (ShellSessionModeClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_session_mode_get_property;
  object_class->finalize = shell_session_mode_finalize;

  props[PROP_CURRENT_MODE] =
    g_param_spec_string ("current-mode", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);

  for (int i = 0; i < N_SETTINGS; i++)
    {
      GParamSpec *pspec = NULL;

      switch (settings[i].kind)
        {
        case KIND_STRING:
          pspec = g_param_spec_string (settings[i].prop, NULL, NULL, NULL,
                                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
          break;
        case KIND_BOOL:
          pspec = g_param_spec_boolean (settings[i].prop, NULL, NULL, FALSE,
                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
          break;
        case KIND_STRV:
          pspec = g_param_spec_boxed (settings[i].prop, NULL, NULL, G_TYPE_STRV,
                                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
          break;
        }
      props[FIRST_SETTING + i] = pspec;
    }

  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellSessionMode::updated:
   *
   * Emitted after the mode stack changed and the settings were updated.
   */
  signals[UPDATED] =
    g_signal_new ("updated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_session_mode_init (ShellSessionMode *self)
{
  const char *requested = shell_global_get_session_mode (shell_global_get ());

  load_modes ();

  self->stack = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (self->stack,
                   g_strdup (requested && mode_is_primary (requested) ? requested : "user"));
  sync_settings (self);
}

/**
 * shell_session_mode_get_default:
 *
 * Returns: (transfer none): the session mode stack
 */
ShellSessionMode *
shell_session_mode_get_default (void)
{
  static ShellSessionMode *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_SESSION_MODE, NULL);

  return instance;
}

const char *
shell_session_mode_get_current_mode (ShellSessionMode *self)
{
  g_return_val_if_fail (SHELL_IS_SESSION_MODE (self), NULL);

  return g_ptr_array_index (self->stack, self->stack->len - 1);
}

/**
 * shell_session_mode_push_mode:
 * @self: a #ShellSessionMode
 * @mode: the mode to enter
 */
void
shell_session_mode_push_mode (ShellSessionMode *self,
                              const char       *mode)
{
  g_return_if_fail (SHELL_IS_SESSION_MODE (self));
  g_return_if_fail (g_hash_table_contains (modes, mode));

  g_debug ("sessionMode: Pushing mode %s", mode);
  g_ptr_array_add (self->stack, g_strdup (mode));
  sync_settings (self);
}

/**
 * shell_session_mode_pop_mode:
 * @self: a #ShellSessionMode
 * @mode: the current mode, to leave
 * @error: return location for an error
 *
 * Returns: %TRUE if @mode was the current mode and was left
 */
gboolean
shell_session_mode_pop_mode (ShellSessionMode  *self,
                             const char        *mode,
                             GError           **error)
{
  g_return_val_if_fail (SHELL_IS_SESSION_MODE (self), FALSE);

  if (self->stack->len == 1 ||
      g_strcmp0 (shell_session_mode_get_current_mode (self), mode) != 0)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Invalid SessionMode.popMode");
      return FALSE;
    }

  g_debug ("sessionMode: Popping mode %s", mode);
  g_ptr_array_remove_index (self->stack, self->stack->len - 1);
  sync_settings (self);
  return TRUE;
}

/**
 * shell_session_mode_switch_mode:
 * @self: a #ShellSessionMode
 * @mode: the mode to replace the current one with
 */
void
shell_session_mode_switch_mode (ShellSessionMode *self,
                                const char       *mode)
{
  g_return_if_fail (SHELL_IS_SESSION_MODE (self));
  g_return_if_fail (g_hash_table_contains (modes, mode));

  if (g_strcmp0 (shell_session_mode_get_current_mode (self), mode) == 0)
    return;

  g_free (self->stack->pdata[self->stack->len - 1]);
  self->stack->pdata[self->stack->len - 1] = g_strdup (mode);
  sync_settings (self);
}

gboolean
shell_session_mode_get_allow_settings (ShellSessionMode *self)
{
  return self->values[PROP_ALLOW_SETTINGS - FIRST_SETTING].b;
}

gboolean
shell_session_mode_get_is_locked (ShellSessionMode *self)
{
  return self->values[PROP_IS_LOCKED - FIRST_SETTING].b;
}

gboolean
shell_session_mode_get_is_greeter (ShellSessionMode *self)
{
  return self->values[PROP_IS_GREETER - FIRST_SETTING].b;
}

gboolean
shell_session_mode_get_has_overview (ShellSessionMode *self)
{
  return self->values[PROP_HAS_OVERVIEW - FIRST_SETTING].b;
}

/**
 * shell_session_mode_list_modes:
 *
 * Prints the names of the primary modes, for `--list-modes`.
 */
void
shell_session_mode_list_modes (void)
{
  GHashTableIter iter;
  const char *name;

  load_modes ();

  g_hash_table_iter_init (&iter, modes);
  while (g_hash_table_iter_next (&iter, (gpointer *) &name, NULL))
    {
      if (mode_is_primary (name))
        g_print ("%s\n", name);
    }
}
