/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Tray icons for apps: the StatusNotifierItem protocol (what Discord, Steam,
 * Nextcloud and other "app indicators" use) and their menus
 * (com.canonical.dbusmenu).
 *
 * The watcher owns org.kde.StatusNotifierWatcher and tracks the items apps
 * register. If another watcher already owns the name, it follows that one
 * as a host instead, and takes the name over once it is free.
 */

#include "config.h"

#include <string.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

#include "shell-tray-item-private.h"

#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define ITEM_INTERFACE "org.kde.StatusNotifierItem"
#define MENU_INTERFACE "com.canonical.dbusmenu"
#define ICON_SIZE 32

/* Menu nodes */

void
shell_tray_menu_node_free (ShellTrayMenuNode *node)
{
  if (!node)
    return;

  g_free (node->label);
  g_clear_object (&node->icon);
  g_clear_pointer (&node->children, g_ptr_array_unref);
  g_free (node);
}

static char *
strip_mnemonic (const char *label)
{
  GString *out = g_string_new (NULL);

  for (const char *p = label; *p; p++)
    {
      if (*p == '_')
        {
          if (p[1] == '_')
            {
              g_string_append_c (out, '_');
              p++;
            }
          continue;
        }
      g_string_append_c (out, *p);
    }

  return g_string_free (out, FALSE);
}

static GIcon *
icon_from_png (GVariant *bytes)
{
  gsize len;
  const guchar *data = g_variant_get_fixed_array (bytes, &len, 1);
  g_autoptr (GInputStream) stream = NULL;

  if (len == 0)
    return NULL;

  stream = g_memory_input_stream_new_from_data (g_memdup2 (data, len), len, g_free);
  return G_ICON (gdk_pixbuf_new_from_stream (stream, NULL, NULL));
}

static ShellTrayMenuNode *
parse_menu_node (GVariant *value)
{
  ShellTrayMenuNode *node = g_new0 (ShellTrayMenuNode, 1);
  g_autoptr (GVariant) props = NULL;
  g_autoptr (GVariant) children = NULL;
  GVariantIter iter;
  GVariant *child;
  const char *str;
  gboolean b;
  int i;

  g_variant_get (value, "(i@a{sv}@av)", &node->id, &props, &children);

  node->enabled = TRUE;
  node->visible = TRUE;
  node->children = g_ptr_array_new_with_free_func ((GDestroyNotify) shell_tray_menu_node_free);

  if (g_variant_lookup (props, "label", "&s", &str))
    node->label = strip_mnemonic (str);
  if (g_variant_lookup (props, "enabled", "b", &b))
    node->enabled = b;
  if (g_variant_lookup (props, "visible", "b", &b))
    node->visible = b;
  if (g_variant_lookup (props, "type", "&s", &str))
    node->separator = g_strcmp0 (str, "separator") == 0;
  if (g_variant_lookup (props, "children-display", "&s", &str))
    node->submenu = g_strcmp0 (str, "submenu") == 0;
  if (g_variant_lookup (props, "toggle-type", "&s", &str))
    node->toggle = g_strcmp0 (str, "checkmark") == 0 ? 1 : g_strcmp0 (str, "radio") == 0 ? 2 : 0;
  if (g_variant_lookup (props, "toggle-state", "i", &i))
    node->toggled = i == 1;

  if (g_variant_lookup (props, "icon-name", "&s", &str) && *str)
    node->icon = g_themed_icon_new_with_default_fallbacks (str);
  else
    {
      g_autoptr (GVariant) data = g_variant_lookup_value (props, "icon-data", G_VARIANT_TYPE_BYTESTRING);

      if (data)
        node->icon = icon_from_png (data);
    }

  g_variant_iter_init (&iter, children);
  while ((child = g_variant_iter_next_value (&iter)))
    {
      g_autoptr (GVariant) inner = g_variant_get_variant (child);

      if (g_variant_is_of_type (inner, G_VARIANT_TYPE ("(ia{sv}av)")))
        g_ptr_array_add (node->children, parse_menu_node (inner));
      g_variant_unref (child);
    }

  if (node->children->len > 0)
    node->submenu = TRUE;

  return node;
}

/* Items */

struct _ShellTrayItem
{
  GObject parent_instance;

  GDBusConnection *connection;
  char *bus_name;
  char *path;
  char *key;
  GDBusProxy *proxy;
  GCancellable *cancellable;
  guint refresh_id;

  char *title;
  char *tooltip;
  char *status;
  GIcon *icon;
  gboolean item_is_menu;

  char *menu_path;
  guint menu_signal_id;
  ShellTrayMenuNode *menu;
  GVariant *menu_layout;
  gboolean menu_loading;
  gboolean menu_dirty;   /* changed while loading: load again */
};

enum
{
  ITEM_CHANGED,
  ITEM_MENU_CHANGED,
  N_ITEM_SIGNALS
};

static guint item_signals[N_ITEM_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellTrayItem, shell_tray_item, G_TYPE_OBJECT)

static char *
get_string (ShellTrayItem *self,
            const char    *name)
{
  g_autoptr (GVariant) value = g_dbus_proxy_get_cached_property (self->proxy, name);

  if (value && (g_variant_is_of_type (value, G_VARIANT_TYPE_STRING) ||
                g_variant_is_of_type (value, G_VARIANT_TYPE_OBJECT_PATH)))
    return g_variant_dup_string (value, NULL);

  return NULL;
}

static char *
find_icon_file (const char *dir,
                const char *name,
                int         depth)
{
  static const char *exts[] = { ".svg", ".png", ".xpm", "" };
  g_autoptr (GDir) gdir = NULL;
  const char *entry;

  for (guint i = 0; i < G_N_ELEMENTS (exts); i++)
    {
      g_autofree char *file = g_strconcat (dir, "/", name, exts[i], NULL);

      if (*exts[i] && g_file_test (file, G_FILE_TEST_IS_REGULAR))
        return g_steal_pointer (&file);
    }

  if (depth <= 0 || !(gdir = g_dir_open (dir, 0, NULL)))
    return NULL;

  while ((entry = g_dir_read_name (gdir)))
    {
      g_autofree char *sub = g_build_filename (dir, entry, NULL);
      char *found;

      if (!g_file_test (sub, G_FILE_TEST_IS_DIR))
        continue;
      if ((found = find_icon_file (sub, name, depth - 1)))
        return found;
    }

  return NULL;
}

/* IconPixmap: a(iiay), ARGB32 in network byte order; picks the size
 * closest above ICON_SIZE.
 */
static GIcon *
icon_from_pixmaps (GVariant *pixmaps)
{
  GVariantIter iter;
  g_autoptr (GVariant) best = NULL;
  int best_w = 0, best_h = 0;
  int w, h;
  GVariant *data;

  if (!pixmaps || !g_variant_is_of_type (pixmaps, G_VARIANT_TYPE ("a(iiay)")))
    return NULL;

  g_variant_iter_init (&iter, pixmaps);
  while (g_variant_iter_next (&iter, "(ii@ay)", &w, &h, &data))
    {
      gboolean better = !best ||
                        (best_w < ICON_SIZE && w > best_w) ||
                        (w >= ICON_SIZE && w < best_w);

      if (w > 0 && h > 0 && g_variant_get_size (data) >= (gsize) w * h * 4 && better)
        {
          g_clear_pointer (&best, g_variant_unref);
          best = g_variant_ref (data);
          best_w = w;
          best_h = h;
        }
      g_variant_unref (data);
    }

  if (!best)
    return NULL;

  {
    gsize len;
    const guchar *src = g_variant_get_fixed_array (best, &len, 1);
    guchar *rgba = g_malloc ((gsize) best_w * best_h * 4);

    for (int i = 0; i < best_w * best_h; i++)
      {
        rgba[i * 4 + 0] = src[i * 4 + 1];
        rgba[i * 4 + 1] = src[i * 4 + 2];
        rgba[i * 4 + 2] = src[i * 4 + 3];
        rgba[i * 4 + 3] = src[i * 4 + 0];
      }

    return G_ICON (gdk_pixbuf_new_from_data (rgba, GDK_COLORSPACE_RGB, TRUE, 8,
                                             best_w, best_h, best_w * 4,
                                             (GdkPixbufDestroyNotify) g_free, NULL));
  }
}

static GIcon *
resolve_icon (ShellTrayItem *self,
              const char    *name_prop,
              const char    *pixmap_prop)
{
  g_autofree char *name = get_string (self, name_prop);
  g_autofree char *theme_path = get_string (self, "IconThemePath");
  g_autoptr (GVariant) pixmaps = NULL;

  if (name && *name)
    {
      if (g_path_is_absolute (name) && g_file_test (name, G_FILE_TEST_IS_REGULAR))
        {
          g_autoptr (GFile) file = g_file_new_for_path (name);

          return g_file_icon_new (file);
        }

      if (theme_path && *theme_path)
        {
          g_autofree char *file_path = find_icon_file (theme_path, name, 4);

          if (file_path)
            {
              g_autoptr (GFile) file = g_file_new_for_path (file_path);

              return g_file_icon_new (file);
            }
        }

      return g_themed_icon_new_with_default_fallbacks (name);
    }

  pixmaps = g_dbus_proxy_get_cached_property (self->proxy, pixmap_prop);
  return icon_from_pixmaps (pixmaps);
}

static void load_menu (ShellTrayItem *self);

static void
update_from_properties (ShellTrayItem *self)
{
  g_autoptr (GVariant) tooltip = NULL;
  g_autoptr (GVariant) is_menu = NULL;
  g_autofree char *menu_path = NULL;
  GIcon *icon = NULL;

  g_free (self->title);
  self->title = get_string (self, "Title");
  g_free (self->status);
  self->status = get_string (self, "Status");

  g_clear_pointer (&self->tooltip, g_free);
  tooltip = g_dbus_proxy_get_cached_property (self->proxy, "ToolTip");
  if (tooltip && g_variant_is_of_type (tooltip, G_VARIANT_TYPE ("(sa(iiay)ss)")))
    {
      const char *title, *body;

      g_variant_get (tooltip, "(&s@a(iiay)&s&s)", NULL, NULL, &title, &body);
      self->tooltip = g_strdup (*title ? title : body);
    }

  is_menu = g_dbus_proxy_get_cached_property (self->proxy, "ItemIsMenu");
  self->item_is_menu = is_menu && g_variant_is_of_type (is_menu, G_VARIANT_TYPE_BOOLEAN) &&
                       g_variant_get_boolean (is_menu);

  if (g_strcmp0 (self->status, "NeedsAttention") == 0)
    icon = resolve_icon (self, "AttentionIconName", "AttentionIconPixmap");
  if (!icon)
    icon = resolve_icon (self, "IconName", "IconPixmap");
  if (!icon)
    icon = g_themed_icon_new ("image-missing");
  g_set_object (&self->icon, icon);
  g_object_unref (icon);

  menu_path = get_string (self, "Menu");
  if (menu_path && g_strcmp0 (menu_path, "/") == 0)
    g_clear_pointer (&menu_path, g_free);

  if (g_strcmp0 (menu_path, self->menu_path) != 0)
    {
      if (self->menu_signal_id)
        g_dbus_connection_signal_unsubscribe (self->connection, self->menu_signal_id);
      self->menu_signal_id = 0;
      g_clear_pointer (&self->menu, shell_tray_menu_node_free);
      g_clear_pointer (&self->menu_layout, g_variant_unref);
      g_free (self->menu_path);
      self->menu_path = g_steal_pointer (&menu_path);
      load_menu (self);
    }

  g_signal_emit (self, item_signals[ITEM_CHANGED], 0);
}

static void
on_get_all (GObject      *source,
            GAsyncResult *result,
            gpointer      user_data)
{
  ShellTrayItem *self = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) props = NULL;
  GVariantIter iter;
  const char *name;
  GVariant *value;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, NULL);
  if (!reply)
    {
      g_object_unref (self);
      return;
    }

  g_variant_get (reply, "(@a{sv})", &props);
  g_variant_iter_init (&iter, props);
  while (g_variant_iter_next (&iter, "{&sv}", &name, &value))
    {
      g_dbus_proxy_set_cached_property (self->proxy, name, value);
      g_variant_unref (value);
    }

  update_from_properties (self);
  g_object_unref (self);
}

static gboolean
refresh (gpointer user_data)
{
  ShellTrayItem *self = user_data;

  self->refresh_id = 0;
  g_dbus_connection_call (self->connection, self->bus_name, self->path,
                          "org.freedesktop.DBus.Properties", "GetAll",
                          g_variant_new ("(s)", ITEM_INTERFACE),
                          G_VARIANT_TYPE ("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, -1,
                          self->cancellable, on_get_all, g_object_ref (self));
  return G_SOURCE_REMOVE;
}

static void
on_item_signal (GDBusProxy *proxy,
                const char *sender,
                const char *signal_name,
                GVariant   *parameters,
                gpointer    user_data)
{
  ShellTrayItem *self = user_data;

  /* NewIcon, NewStatus, NewTitle, NewToolTip, ... carry no values */
  if (!self->refresh_id)
    self->refresh_id = g_timeout_add (50, refresh, self);
}

static void
on_properties_changed (GDBusProxy *proxy,
                       GVariant   *changed,
                       GStrv       invalidated,
                       gpointer    user_data)
{
  update_from_properties (user_data);
}

/* Menus */

static void on_menu_signal (GDBusConnection *connection,
                            const char      *sender,
                            const char      *path,
                            const char      *interface,
                            const char      *signal_name,
                            GVariant        *parameters,
                            gpointer         user_data);

static void
on_layout (GObject      *source,
           GAsyncResult *result,
           gpointer      user_data)
{
  g_autoptr (ShellTrayItem) self = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) layout = NULL;
  g_autoptr (GError) error = NULL;
  guint revision;

  self->menu_loading = FALSE;
  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED) || !self->menu_path)
    return;

  /* An update (or a new menu path) arrived while this reply was on its way:
   * it may be stale, fetch again */
  if (self->menu_dirty)
    {
      self->menu_dirty = FALSE;
      load_menu (self);
      return;
    }

  if (reply)
    {
      g_variant_get (reply, "(u@(ia{sv}av))", &revision, &layout);

      /* Apps resend unchanged menus (e.g. on AboutToShow) */
      if (!self->menu_layout || !g_variant_equal (layout, self->menu_layout))
        {
          g_clear_pointer (&self->menu_layout, g_variant_unref);
          self->menu_layout = g_variant_ref (layout);
          g_clear_pointer (&self->menu, shell_tray_menu_node_free);
          self->menu = parse_menu_node (layout);
          g_signal_emit (self, item_signals[ITEM_MENU_CHANGED], 0);
        }
    }
}

static void
load_menu (ShellTrayItem *self)
{
  if (!self->menu_path)
    return;

  if (!self->menu_signal_id)
    {
      self->menu_signal_id =
        g_dbus_connection_signal_subscribe (self->connection, self->bus_name,
                                            MENU_INTERFACE, NULL, self->menu_path, NULL,
                                            G_DBUS_SIGNAL_FLAGS_NONE,
                                            on_menu_signal, self, NULL);
    }

  if (self->menu_loading)
    {
      self->menu_dirty = TRUE;
      return;
    }

  self->menu_loading = TRUE;
  g_dbus_connection_call (self->connection, self->bus_name, self->menu_path,
                          MENU_INTERFACE, "GetLayout",
                          g_variant_new ("(ii@as)", 0, -1, g_variant_new_strv (NULL, 0)),
                          G_VARIANT_TYPE ("(u(ia{sv}av))"), G_DBUS_CALL_FLAGS_NONE, -1,
                          self->cancellable, on_layout, g_object_ref (self));
}

static void
on_menu_signal (GDBusConnection *connection,
                                const char      *sender,
                                const char      *path,
                                const char      *interface,
                                const char      *signal_name,
                                GVariant        *parameters,
                                gpointer         user_data)
{
  ShellTrayItem *self = user_data;

  if (g_strcmp0 (signal_name, "LayoutUpdated") == 0 ||
      g_strcmp0 (signal_name, "ItemsPropertiesUpdated") == 0)
    load_menu (self);
}

static void
on_proxy_ready (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  ShellTrayItem *self = user_data;
  GDBusProxy *proxy = g_dbus_proxy_new_finish (result, NULL);

  if (proxy)
    {
      self->proxy = proxy;
      g_signal_connect_object (proxy, "g-signal", G_CALLBACK (on_item_signal), self, 0);
      g_signal_connect_object (proxy, "g-properties-changed",
                               G_CALLBACK (on_properties_changed), self, 0);
      update_from_properties (self);
    }

  g_object_unref (self);
}

static ShellTrayItem *
shell_tray_item_new (GDBusConnection *connection,
                     const char      *bus_name,
                     const char      *path)
{
  ShellTrayItem *self = g_object_new (SHELL_TYPE_TRAY_ITEM, NULL);

  self->connection = g_object_ref (connection);
  self->bus_name = g_strdup (bus_name);
  self->path = g_strdup (path);
  self->key = g_strconcat (bus_name, path, NULL);
  self->cancellable = g_cancellable_new ();

  g_dbus_proxy_new (connection,
                    G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START |
                    G_DBUS_PROXY_FLAGS_GET_INVALIDATED_PROPERTIES,
                    NULL, bus_name, path, ITEM_INTERFACE,
                    self->cancellable, on_proxy_ready, g_object_ref (self));

  return self;
}

static void
shell_tray_item_dispose (GObject *object)
{
  ShellTrayItem *self = SHELL_TRAY_ITEM (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_handle_id (&self->refresh_id, g_source_remove);
  if (self->menu_signal_id)
    g_dbus_connection_signal_unsubscribe (self->connection, self->menu_signal_id);
  self->menu_signal_id = 0;
  g_clear_object (&self->proxy);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->icon);
  g_clear_pointer (&self->menu, shell_tray_menu_node_free);
  g_clear_pointer (&self->menu_layout, g_variant_unref);

  G_OBJECT_CLASS (shell_tray_item_parent_class)->dispose (object);
}

static void
shell_tray_item_finalize (GObject *object)
{
  ShellTrayItem *self = SHELL_TRAY_ITEM (object);

  g_clear_object (&self->connection);
  g_free (self->bus_name);
  g_free (self->path);
  g_free (self->key);
  g_free (self->title);
  g_free (self->tooltip);
  g_free (self->status);
  g_free (self->menu_path);

  G_OBJECT_CLASS (shell_tray_item_parent_class)->finalize (object);
}

static void
shell_tray_item_class_init (ShellTrayItemClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_tray_item_dispose;
  object_class->finalize = shell_tray_item_finalize;

  item_signals[ITEM_CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  item_signals[ITEM_MENU_CHANGED] =
    g_signal_new ("menu-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_tray_item_init (ShellTrayItem *self)
{
}

const char *
shell_tray_item_get_key (ShellTrayItem *self)
{
  return self->key;
}

const char *
shell_tray_item_get_title (ShellTrayItem *self)
{
  return self->title;
}

const char *
shell_tray_item_get_tooltip (ShellTrayItem *self)
{
  return self->tooltip ? self->tooltip : self->title;
}

gboolean
shell_tray_item_get_visible (ShellTrayItem *self)
{
  return self->proxy && g_strcmp0 (self->status, "Passive") != 0;
}

gboolean
shell_tray_item_get_attention (ShellTrayItem *self)
{
  return g_strcmp0 (self->status, "NeedsAttention") == 0;
}

GIcon *
shell_tray_item_get_icon (ShellTrayItem *self)
{
  return self->icon;
}

gboolean
shell_tray_item_has_menu (ShellTrayItem *self)
{
  return self->menu_path != NULL;
}

gboolean
shell_tray_item_is_menu (ShellTrayItem *self)
{
  return self->item_is_menu;
}

ShellTrayMenuNode *
shell_tray_item_get_menu (ShellTrayItem *self)
{
  return self->menu;
}

static void
call_item (ShellTrayItem *self,
           const char    *method,
           GVariant      *args)
{
  g_dbus_connection_call (self->connection, self->bus_name, self->path,
                          ITEM_INTERFACE, method, args, NULL,
                          G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

void
shell_tray_item_activate (ShellTrayItem *self,
                          int            x,
                          int            y)
{
  call_item (self, "Activate", g_variant_new ("(ii)", x, y));
}

void
shell_tray_item_secondary_activate (ShellTrayItem *self,
                                    int            x,
                                    int            y)
{
  call_item (self, "SecondaryActivate", g_variant_new ("(ii)", x, y));
}

void
shell_tray_item_scroll (ShellTrayItem *self,
                        int            delta,
                        gboolean       horizontal)
{
  call_item (self, "Scroll", g_variant_new ("(is)", delta, horizontal ? "horizontal" : "vertical"));
}

static void
on_about_to_show (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  ShellTrayItem *self = user_data;
  g_autoptr (GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, NULL);
  gboolean need_update = FALSE;

  if (reply)
    g_variant_get (reply, "(b)", &need_update);

  /* Some apps fill their menu only now; fetch it either way */
  load_menu (self);
  g_object_unref (self);
}

void
shell_tray_item_menu_about_to_show (ShellTrayItem *self,
                                    int            id)
{
  if (!self->menu_path)
    return;

  g_dbus_connection_call (self->connection, self->bus_name, self->menu_path,
                          MENU_INTERFACE, "AboutToShow", g_variant_new ("(i)", id),
                          G_VARIANT_TYPE ("(b)"), G_DBUS_CALL_FLAGS_NONE, -1,
                          self->cancellable, on_about_to_show, g_object_ref (self));
}

void
shell_tray_item_menu_clicked (ShellTrayItem *self,
                              int            id,
                              guint32        timestamp)
{
  if (!self->menu_path)
    return;

  g_dbus_connection_call (self->connection, self->bus_name, self->menu_path,
                          MENU_INTERFACE, "Event",
                          g_variant_new ("(isvu)", id, "clicked", g_variant_new_int32 (0), timestamp),
                          NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* Watcher */

static const char watcher_xml[] =
  "<node>"
  "  <interface name='org.kde.StatusNotifierWatcher'>"
  "    <method name='RegisterStatusNotifierItem'><arg type='s' direction='in'/></method>"
  "    <method name='RegisterStatusNotifierHost'><arg type='s' direction='in'/></method>"
  "    <property name='RegisteredStatusNotifierItems' type='as' access='read'/>"
  "    <property name='IsStatusNotifierHostRegistered' type='b' access='read'/>"
  "    <property name='ProtocolVersion' type='i' access='read'/>"
  "    <signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>"
  "    <signal name='StatusNotifierItemUnregistered'><arg type='s'/></signal>"
  "    <signal name='StatusNotifierHostRegistered'/>"
  "    <signal name='StatusNotifierHostUnregistered'/>"
  "  </interface>"
  "</node>";

typedef struct
{
  ShellTrayItem *item;
  guint name_watch;
} WatchedItem;

struct _ShellTrayWatcher
{
  GObject parent_instance;

  GDBusConnection *connection;
  GHashTable *items; /* key -> WatchedItem */
  guint own_id;
  guint object_id;
  gboolean owner;

  /* Following another watcher */
  guint other_watch;
  guint other_signals[2];
};

enum
{
  ITEM_ADDED,
  ITEM_REMOVED,
  N_WATCHER_SIGNALS
};

static guint watcher_signals[N_WATCHER_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellTrayWatcher, shell_tray_watcher, G_TYPE_OBJECT)

static void
watched_item_free (gpointer data)
{
  WatchedItem *w = data;

  if (w->name_watch)
    g_bus_unwatch_name (w->name_watch);
  g_object_unref (w->item);
  g_free (w);
}

static void
remove_item (ShellTrayWatcher *self,
             const char       *key)
{
  WatchedItem *w = g_hash_table_lookup (self->items, key);
  g_autoptr (ShellTrayItem) item = NULL;

  if (!w)
    return;

  item = g_object_ref (w->item);
  g_hash_table_remove (self->items, key);
  g_signal_emit (self, watcher_signals[ITEM_REMOVED], 0, item);

  if (self->owner && self->connection)
    g_dbus_connection_emit_signal (self->connection, NULL, WATCHER_PATH, WATCHER_NAME,
                                   "StatusNotifierItemUnregistered",
                                   g_variant_new ("(s)", key), NULL);
}

typedef struct
{
  ShellTrayWatcher *watcher;
  char *key;
} VanishData;

static void
vanish_data_free (gpointer data)
{
  VanishData *v = data;

  g_free (v->key);
  g_free (v);
}

static void
on_item_vanished (GDBusConnection *connection,
                  const char      *name,
                  gpointer         user_data)
{
  VanishData *v = user_data;
  g_autofree char *key = g_strdup (v->key);

  remove_item (v->watcher, key);
}

static void
add_item (ShellTrayWatcher *self,
          const char       *bus_name,
          const char       *path)
{
  g_autofree char *key = g_strconcat (bus_name, path, NULL);
  WatchedItem *w;
  VanishData *v;

  if (g_hash_table_contains (self->items, key))
    return;

  w = g_new0 (WatchedItem, 1);
  w->item = shell_tray_item_new (self->connection, bus_name, path);
  g_hash_table_insert (self->items, g_strdup (key), w);

  v = g_new0 (VanishData, 1);
  v->watcher = self;
  v->key = g_strdup (key);
  w->name_watch = g_bus_watch_name_on_connection (self->connection, bus_name,
                                                  G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                  NULL, on_item_vanished,
                                                  v, vanish_data_free);

  g_signal_emit (self, watcher_signals[ITEM_ADDED], 0, w->item);

  if (self->owner)
    g_dbus_connection_emit_signal (self->connection, NULL, WATCHER_PATH, WATCHER_NAME,
                                   "StatusNotifierItemRegistered",
                                   g_variant_new ("(s)", key), NULL);
}

/* "service" is a bus name, an object path on the sender, or bus name and
 * path run together (":1.42/org/ayatana/NotificationItem/x").
 */
static void
add_item_from_service (ShellTrayWatcher *self,
                       const char       *sender,
                       const char       *service)
{
  const char *slash;

  if (service[0] == '/')
    {
      if (sender)
        add_item (self, sender, service);
    }
  else if ((slash = strchr (service, '/')))
    {
      g_autofree char *bus = g_strndup (service, slash - service);

      add_item (self, bus, slash);
    }
  else
    add_item (self, service, "/StatusNotifierItem");
}

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  ShellTrayWatcher *self = user_data;
  const char *service;

  if (g_strcmp0 (method_name, "RegisterStatusNotifierItem") == 0)
    {
      g_variant_get (parameters, "(&s)", &service);
      add_item_from_service (self, sender, service);
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
  else
    {
      g_dbus_method_invocation_return_value (invocation, NULL);
    }
}

static GVariant *
handle_get_property (GDBusConnection *connection,
                     const char      *sender,
                     const char      *object_path,
                     const char      *interface_name,
                     const char      *property_name,
                     GError         **error,
                     gpointer         user_data)
{
  ShellTrayWatcher *self = user_data;

  if (g_strcmp0 (property_name, "RegisteredStatusNotifierItems") == 0)
    {
      GVariantBuilder builder;
      GHashTableIter iter;
      gpointer key;

      g_variant_builder_init (&builder, G_VARIANT_TYPE ("as"));
      g_hash_table_iter_init (&iter, self->items);
      while (g_hash_table_iter_next (&iter, &key, NULL))
        g_variant_builder_add (&builder, "s", key);
      return g_variant_builder_end (&builder);
    }
  if (g_strcmp0 (property_name, "IsStatusNotifierHostRegistered") == 0)
    return g_variant_new_boolean (TRUE);
  if (g_strcmp0 (property_name, "ProtocolVersion") == 0)
    return g_variant_new_int32 (0);

  return NULL;
}

static const GDBusInterfaceVTable watcher_vtable = {
  handle_method_call,
  handle_get_property,
  NULL,
};

static void
clear_items (ShellTrayWatcher *self)
{
  GList *keys = g_hash_table_get_keys (self->items);

  for (GList *l = keys; l; l = l->next)
    {
      g_autofree char *key = g_strdup (l->data);

      remove_item (self, key);
    }
  g_list_free (keys);
}

static void stop_following (ShellTrayWatcher *self);

static void
on_name_acquired (GDBusConnection *connection,
                  const char      *name,
                  gpointer         user_data)
{
  ShellTrayWatcher *self = user_data;

  stop_following (self);
  clear_items (self);
  self->owner = TRUE;
  /* Apps watch the name and register again with the new owner */
  g_dbus_connection_emit_signal (connection, NULL, WATCHER_PATH, WATCHER_NAME,
                                 "StatusNotifierHostRegistered", NULL, NULL);
}

/* Following another watcher */

static void
on_other_signal (GDBusConnection *connection,
                 const char      *sender,
                 const char      *path,
                 const char      *interface,
                 const char      *signal_name,
                 GVariant        *parameters,
                 gpointer         user_data)
{
  ShellTrayWatcher *self = user_data;
  const char *key;

  if (self->owner || !g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(s)")))
    return;

  g_variant_get (parameters, "(&s)", &key);

  if (g_strcmp0 (signal_name, "StatusNotifierItemRegistered") == 0)
    add_item_from_service (self, sender, key);
  else
    {
      g_autofree char *full = key[0] == '/' ? g_strconcat (sender, key, NULL) : g_strdup (key);

      if (!strchr (full, '/'))
        {
          g_autofree char *with_path = g_strconcat (full, "/StatusNotifierItem", NULL);

          remove_item (self, with_path);
        }
      else
        remove_item (self, full);
    }
}

static void
on_other_items (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  ShellTrayWatcher *self = user_data;
  g_autoptr (GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, NULL);
  g_autoptr (GVariant) value = NULL;
  g_autofree const char **items = NULL;

  if (!reply || self->owner)
    return;

  g_variant_get (reply, "(v)", &value);
  if (!g_variant_is_of_type (value, G_VARIANT_TYPE_STRING_ARRAY))
    return;

  items = g_variant_get_strv (value, NULL);
  for (int i = 0; items[i]; i++)
    add_item_from_service (self, NULL, items[i]);
}

static void
on_other_appeared (GDBusConnection *connection,
                   const char      *name,
                   const char      *owner,
                   gpointer         user_data)
{
  ShellTrayWatcher *self = user_data;

  if (self->owner)
    return;

  g_dbus_connection_call (connection, WATCHER_NAME, WATCHER_PATH, WATCHER_NAME,
                          "RegisterStatusNotifierHost",
                          g_variant_new ("(s)", g_dbus_connection_get_unique_name (connection)),
                          NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
  g_dbus_connection_call (connection, WATCHER_NAME, WATCHER_PATH,
                          "org.freedesktop.DBus.Properties", "Get",
                          g_variant_new ("(ss)", WATCHER_NAME, "RegisteredStatusNotifierItems"),
                          G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, -1,
                          NULL, on_other_items, self);
}

static void
on_other_vanished (GDBusConnection *connection,
                   const char      *name,
                   gpointer         user_data)
{
  ShellTrayWatcher *self = user_data;

  if (!self->owner)
    clear_items (self);
}

static void
start_following (ShellTrayWatcher *self)
{
  if (self->other_watch)
    return;

  self->other_signals[0] =
    g_dbus_connection_signal_subscribe (self->connection, WATCHER_NAME, WATCHER_NAME,
                                        "StatusNotifierItemRegistered", WATCHER_PATH, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE, on_other_signal, self, NULL);
  self->other_signals[1] =
    g_dbus_connection_signal_subscribe (self->connection, WATCHER_NAME, WATCHER_NAME,
                                        "StatusNotifierItemUnregistered", WATCHER_PATH, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE, on_other_signal, self, NULL);
  self->other_watch = g_bus_watch_name_on_connection (self->connection, WATCHER_NAME,
                                                      G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                      on_other_appeared, on_other_vanished,
                                                      self, NULL);
}

static void
stop_following (ShellTrayWatcher *self)
{
  for (guint i = 0; i < G_N_ELEMENTS (self->other_signals); i++)
    if (self->other_signals[i])
      {
        g_dbus_connection_signal_unsubscribe (self->connection, self->other_signals[i]);
        self->other_signals[i] = 0;
      }
  g_clear_handle_id (&self->other_watch, g_bus_unwatch_name);
}

static void
on_name_lost (GDBusConnection *connection,
              const char      *name,
              gpointer         user_data)
{
  ShellTrayWatcher *self = user_data;

  if (!connection)
    return;

  if (self->owner)
    clear_items (self);
  self->owner = FALSE;
  start_following (self);
}

static void
shell_tray_watcher_class_init (ShellTrayWatcherClass *klass)
{
  watcher_signals[ITEM_ADDED] =
    g_signal_new ("item-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_TRAY_ITEM);
  watcher_signals[ITEM_REMOVED] =
    g_signal_new ("item-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_TRAY_ITEM);
}

static void
shell_tray_watcher_init (ShellTrayWatcher *self)
{
  g_autoptr (GDBusNodeInfo) info = NULL;

  self->items = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, watched_item_free);
  self->connection = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  if (!self->connection)
    return;

  info = g_dbus_node_info_new_for_xml (watcher_xml, NULL);
  self->object_id = g_dbus_connection_register_object (self->connection, WATCHER_PATH,
                                                       info->interfaces[0], &watcher_vtable,
                                                       self, NULL, NULL);

  /* Queued: if another watcher has the name, follow it until it is free */
  self->own_id = g_bus_own_name_on_connection (self->connection, WATCHER_NAME,
                                               G_BUS_NAME_OWNER_FLAGS_NONE,
                                               on_name_acquired, on_name_lost,
                                               self, NULL);
}

ShellTrayWatcher *
shell_tray_watcher_get_default (void)
{
  static ShellTrayWatcher *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_TRAY_WATCHER, NULL);

  return instance;
}

/* Returns: (transfer container) */
GList *
shell_tray_watcher_get_items (ShellTrayWatcher *self)
{
  GList *items = NULL;
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init (&iter, self->items);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    items = g_list_prepend (items, ((WatchedItem *) value)->item);

  return items;
}
