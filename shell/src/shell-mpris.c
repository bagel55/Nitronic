/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Media players on the session bus speaking MPRIS, for the media controls
 * in the message list and on the lock screen.
 */

#include "config.h"

#include <glib/gi18n-lib.h>

#include "shell-app-system.h"
#include "shell-mpris.h"

#define MPRIS_PLAYER_PREFIX "org.mpris.MediaPlayer2."
#define MPRIS_PATH "/org/mpris/MediaPlayer2"
#define MPRIS_IFACE "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER_IFACE "org.mpris.MediaPlayer2.Player"

/* ShellMprisPlayer */

struct _ShellMprisPlayer
{
  GObject parent_instance;

  char *bus_name;
  GCancellable *cancellable;
  GDBusProxy *mpris_proxy;
  GDBusProxy *player_proxy;

  gboolean can_play;
  GStrv track_artists;
  char *track_title;
  char *track_cover_url;
  ShellApp *app;
  ShellMessageSource *source;
};

G_DEFINE_FINAL_TYPE (ShellMprisPlayer, shell_mpris_player, G_TYPE_OBJECT)

enum
{
  PLAYER_PROP_0,
  PLAYER_PROP_CAN_PLAY,
  PLAYER_PROP_STATUS,
  PLAYER_PROP_TRACK_ARTISTS,
  PLAYER_PROP_TRACK_TITLE,
  PLAYER_PROP_TRACK_COVER_URL,
  PLAYER_PROP_CAN_GO_NEXT,
  PLAYER_PROP_CAN_GO_PREVIOUS,
  PLAYER_PROP_APP,
  PLAYER_PROP_SOURCE,
  PLAYER_N_PROPS
};

static GParamSpec *player_props[PLAYER_N_PROPS];

enum
{
  PLAYER_CHANGED,
  PLAYER_N_SIGNALS
};

static guint player_signals[PLAYER_N_SIGNALS];

static GVariant *
proxy_get (GDBusProxy         *proxy,
           const char         *name,
           const GVariantType *type)
{
  GVariant *value;

  if (!proxy)
    return NULL;

  value = g_dbus_proxy_get_cached_property (proxy, name);
  if (value && !g_variant_is_of_type (value, type))
    g_clear_pointer (&value, g_variant_unref);

  return value;
}

static gboolean
proxy_get_bool (GDBusProxy *proxy,
                const char *name)
{
  g_autoptr (GVariant) value = proxy_get (proxy, name, G_VARIANT_TYPE_BOOLEAN);

  return value && g_variant_get_boolean (value);
}

static void
player_close (ShellMprisPlayer *self)
{
  if (self->mpris_proxy)
    g_signal_handlers_disconnect_by_data (self->mpris_proxy, self);
  if (self->player_proxy)
    g_signal_handlers_disconnect_by_data (self->player_proxy, self);
  g_clear_object (&self->mpris_proxy);
  g_clear_object (&self->player_proxy);
}

static void
player_update_state (ShellMprisPlayer *self)
{
  g_autoptr (GVariant) metadata = proxy_get (self->player_proxy, "Metadata", G_VARIANT_TYPE_VARDICT);
  g_autoptr (GVariant) artists = NULL;
  g_autoptr (GVariant) title = NULL;
  g_autoptr (GVariant) cover = NULL;
  g_autoptr (GVariant) desktop_entry = NULL;
  g_autoptr (GVariant) identity = NULL;
  gboolean can_play;

  if (metadata)
    {
      artists = g_variant_lookup_value (metadata, "xesam:artist", NULL);
      title = g_variant_lookup_value (metadata, "xesam:title", NULL);
      cover = g_variant_lookup_value (metadata, "mpris:artUrl", NULL);
    }

  /* Validate per the spec; some players send broken metadata */
  g_strfreev (self->track_artists);
  if (artists && g_variant_is_of_type (artists, G_VARIANT_TYPE_STRING_ARRAY))
    {
      self->track_artists = g_variant_dup_strv (artists, NULL);
    }
  else
    {
      const char *unknown[] = { _("Unknown artist"), NULL };

      if (artists)
        g_message ("Received faulty track artist metadata from %s; expected an array of strings",
                   self->bus_name);
      self->track_artists = g_strdupv ((GStrv) unknown);
    }

  g_free (self->track_title);
  if (title && g_variant_is_of_type (title, G_VARIANT_TYPE_STRING))
    {
      self->track_title = g_variant_dup_string (title, NULL);
    }
  else
    {
      if (title)
        g_message ("Received faulty track title metadata from %s; expected a string",
                   self->bus_name);
      self->track_title = g_strdup (_("Unknown title"));
    }

  g_free (self->track_cover_url);
  if (cover && g_variant_is_of_type (cover, G_VARIANT_TYPE_STRING))
    {
      self->track_cover_url = g_variant_dup_string (cover, NULL);
    }
  else
    {
      if (cover)
        g_message ("Received faulty track cover art metadata from %s; expected a string",
                   self->bus_name);
      self->track_cover_url = g_strdup ("");
    }

  desktop_entry = proxy_get (self->mpris_proxy, "DesktopEntry", G_VARIANT_TYPE_STRING);
  g_clear_object (&self->app);
  if (desktop_entry && *g_variant_get_string (desktop_entry, NULL))
    {
      g_autofree char *desktop_id = g_strconcat (g_variant_get_string (desktop_entry, NULL),
                                                 ".desktop", NULL);
      ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (), desktop_id);

      g_set_object (&self->app, app);
    }

  identity = proxy_get (self->mpris_proxy, "Identity", G_VARIANT_TYPE_STRING);
  g_object_set (self->source,
                "title", self->app ? shell_app_get_name (self->app)
                         : identity ? g_variant_get_string (identity, NULL) : NULL,
                "icon", self->app ? shell_app_get_icon (self->app) : NULL,
                NULL);

  can_play = proxy_get_bool (self->player_proxy, "CanPlay");
  if (self->can_play != can_play)
    {
      self->can_play = can_play;
      g_object_notify_by_pspec (G_OBJECT (self), player_props[PLAYER_PROP_CAN_PLAY]);
    }

  g_signal_emit (self, player_signals[PLAYER_CHANGED], 0);
}

static void
on_mpris_name_owner (ShellMprisPlayer *self)
{
  g_autofree char *owner = self->mpris_proxy ? g_dbus_proxy_get_name_owner (self->mpris_proxy) : NULL;

  if (!owner)
    player_close (self);
}

static void
on_mpris_proxy (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  ShellMprisPlayer *self;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_MPRIS_PLAYER (user_data);
  if (!proxy)
    return;

  self->mpris_proxy = proxy;
  g_signal_connect_swapped (proxy, "notify::g-name-owner",
                            G_CALLBACK (on_mpris_name_owner), self);
  /* The name may have gone already */
  on_mpris_name_owner (self);
}

static void
on_player_proxy (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  ShellMprisPlayer *self;

  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  self = SHELL_MPRIS_PLAYER (user_data);
  if (!proxy)
    return;

  self->player_proxy = proxy;
  g_signal_connect_swapped (proxy, "g-properties-changed",
                            G_CALLBACK (player_update_state), self);
  player_update_state (self);
}

static void
shell_mpris_player_dispose (GObject *object)
{
  ShellMprisPlayer *self = SHELL_MPRIS_PLAYER (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  player_close (self);
  g_clear_object (&self->app);
  g_clear_object (&self->source);

  G_OBJECT_CLASS (shell_mpris_player_parent_class)->dispose (object);
}

static void
shell_mpris_player_finalize (GObject *object)
{
  ShellMprisPlayer *self = SHELL_MPRIS_PLAYER (object);

  g_free (self->bus_name);
  g_strfreev (self->track_artists);
  g_free (self->track_title);
  g_free (self->track_cover_url);

  G_OBJECT_CLASS (shell_mpris_player_parent_class)->finalize (object);
}

static void
shell_mpris_player_get_property (GObject    *object,
                                 guint       prop_id,
                                 GValue     *value,
                                 GParamSpec *pspec)
{
  ShellMprisPlayer *self = SHELL_MPRIS_PLAYER (object);

  switch (prop_id)
    {
    case PLAYER_PROP_CAN_PLAY:
      g_value_set_boolean (value, self->can_play);
      break;
    case PLAYER_PROP_STATUS:
      g_value_set_string (value, shell_mpris_player_get_status (self));
      break;
    case PLAYER_PROP_TRACK_ARTISTS:
      g_value_set_boxed (value, self->track_artists);
      break;
    case PLAYER_PROP_TRACK_TITLE:
      g_value_set_string (value, self->track_title);
      break;
    case PLAYER_PROP_TRACK_COVER_URL:
      g_value_set_string (value, self->track_cover_url);
      break;
    case PLAYER_PROP_CAN_GO_NEXT:
      g_value_set_boolean (value, shell_mpris_player_get_can_go_next (self));
      break;
    case PLAYER_PROP_CAN_GO_PREVIOUS:
      g_value_set_boolean (value, shell_mpris_player_get_can_go_previous (self));
      break;
    case PLAYER_PROP_APP:
      g_value_set_object (value, self->app);
      break;
    case PLAYER_PROP_SOURCE:
      g_value_set_object (value, self->source);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_mpris_player_class_init (ShellMprisPlayerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags flags = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS;

  object_class->dispose = shell_mpris_player_dispose;
  object_class->finalize = shell_mpris_player_finalize;
  object_class->get_property = shell_mpris_player_get_property;

  player_props[PLAYER_PROP_CAN_PLAY] = g_param_spec_boolean ("can-play", NULL, NULL, FALSE, flags);
  player_props[PLAYER_PROP_STATUS] = g_param_spec_string ("status", NULL, NULL, NULL, flags);
  player_props[PLAYER_PROP_TRACK_ARTISTS] =
    g_param_spec_boxed ("track-artists", NULL, NULL, G_TYPE_STRV, flags);
  player_props[PLAYER_PROP_TRACK_TITLE] = g_param_spec_string ("track-title", NULL, NULL, NULL, flags);
  player_props[PLAYER_PROP_TRACK_COVER_URL] =
    g_param_spec_string ("track-cover-url", NULL, NULL, NULL, flags);
  player_props[PLAYER_PROP_CAN_GO_NEXT] =
    g_param_spec_boolean ("can-go-next", NULL, NULL, FALSE, flags);
  player_props[PLAYER_PROP_CAN_GO_PREVIOUS] =
    g_param_spec_boolean ("can-go-previous", NULL, NULL, FALSE, flags);
  player_props[PLAYER_PROP_APP] = g_param_spec_object ("app", NULL, NULL, SHELL_TYPE_APP, flags);
  player_props[PLAYER_PROP_SOURCE] =
    g_param_spec_object ("source", NULL, NULL, SHELL_TYPE_MESSAGE_SOURCE, flags);

  g_object_class_install_properties (object_class, PLAYER_N_PROPS, player_props);

  player_signals[PLAYER_CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_mpris_player_init (ShellMprisPlayer *self)
{
  const char *unknown[] = { NULL };

  self->cancellable = g_cancellable_new ();
  self->source = shell_message_source_new ();
  self->track_artists = g_strdupv ((GStrv) unknown);
  self->track_title = g_strdup ("");
  self->track_cover_url = g_strdup ("");
}

static ShellMprisPlayer *
shell_mpris_player_new (const char *bus_name)
{
  ShellMprisPlayer *self = g_object_new (SHELL_TYPE_MPRIS_PLAYER, NULL);

  self->bus_name = g_strdup (bus_name);
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            bus_name, MPRIS_PATH, MPRIS_IFACE,
                            self->cancellable, on_mpris_proxy, self);
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL,
                            bus_name, MPRIS_PATH, MPRIS_PLAYER_IFACE,
                            self->cancellable, on_player_proxy, self);
  return self;
}

gboolean
shell_mpris_player_get_can_play (ShellMprisPlayer *player)
{
  return player->can_play;
}

/**
 * shell_mpris_player_get_status:
 * @player: a #ShellMprisPlayer
 *
 * Returns: (nullable): the playback status, like "Playing"
 */
const char *
shell_mpris_player_get_status (ShellMprisPlayer *player)
{
  g_autoptr (GVariant) value = proxy_get (player->player_proxy, "PlaybackStatus",
                                          G_VARIANT_TYPE_STRING);

  /* The proxy keeps the cached value alive */
  return value ? g_variant_get_string (value, NULL) : NULL;
}

/**
 * shell_mpris_player_get_track_artists:
 * @player: a #ShellMprisPlayer
 *
 * Returns: (transfer none): the artists of the current track
 */
const char * const *
shell_mpris_player_get_track_artists (ShellMprisPlayer *player)
{
  return (const char * const *) player->track_artists;
}

const char *
shell_mpris_player_get_track_title (ShellMprisPlayer *player)
{
  return player->track_title;
}

const char *
shell_mpris_player_get_track_cover_url (ShellMprisPlayer *player)
{
  return player->track_cover_url;
}

gboolean
shell_mpris_player_get_can_go_next (ShellMprisPlayer *player)
{
  return proxy_get_bool (player->player_proxy, "CanGoNext");
}

gboolean
shell_mpris_player_get_can_go_previous (ShellMprisPlayer *player)
{
  return proxy_get_bool (player->player_proxy, "CanGoPrevious");
}

/**
 * shell_mpris_player_get_app:
 * @player: a #ShellMprisPlayer
 *
 * Returns: (transfer none) (nullable): the player's app
 */
ShellApp *
shell_mpris_player_get_app (ShellMprisPlayer *player)
{
  return player->app;
}

/**
 * shell_mpris_player_get_source:
 * @player: a #ShellMprisPlayer
 *
 * Returns: (transfer none): the source for the player's message
 */
ShellMessageSource *
shell_mpris_player_get_source (ShellMprisPlayer *player)
{
  return player->source;
}

static void
on_player_call (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);

  if (!ret && !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("%s", error->message);
}

static void
player_call (GDBusProxy *proxy,
             const char *method)
{
  if (proxy)
    g_dbus_proxy_call (proxy, method, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_player_call, NULL);
}

void
shell_mpris_player_play_pause (ShellMprisPlayer *player)
{
  player_call (player->player_proxy, "PlayPause");
}

void
shell_mpris_player_next (ShellMprisPlayer *player)
{
  player_call (player->player_proxy, "Next");
}

void
shell_mpris_player_previous (ShellMprisPlayer *player)
{
  player_call (player->player_proxy, "Previous");
}

void
shell_mpris_player_raise (ShellMprisPlayer *player)
{
  /* Raise() may run into focus stealing prevention, so prefer activating
   * the app */
  if (player->app)
    shell_app_activate (player->app);
  else if (proxy_get_bool (player->mpris_proxy, "CanRaise"))
    player_call (player->mpris_proxy, "Raise");
}

/* ShellMprisSource */

struct _ShellMprisSource
{
  GObject parent_instance;

  GHashTable *players; /* bus name → ShellMprisPlayer */
  GPtrArray *order;    /* players in the order they appeared */
  GDBusConnection *connection;
  guint name_owner_changed_id;
  GCancellable *cancellable;
};

G_DEFINE_FINAL_TYPE (ShellMprisSource, shell_mpris_source, G_TYPE_OBJECT)

enum
{
  SOURCE_PLAYER_ADDED,
  SOURCE_PLAYER_REMOVED,
  SOURCE_N_SIGNALS
};

static guint source_signals[SOURCE_N_SIGNALS];

static void
on_can_play (ShellMprisPlayer *player,
             GParamSpec       *pspec,
             ShellMprisSource *self)
{
  g_signal_emit (self,
                 source_signals[player->can_play ? SOURCE_PLAYER_ADDED : SOURCE_PLAYER_REMOVED],
                 0, player);
}

static void
source_add_player (ShellMprisSource *self,
                   const char       *bus_name)
{
  ShellMprisPlayer *player;

  if (g_hash_table_contains (self->players, bus_name))
    return;

  player = shell_mpris_player_new (bus_name);
  g_hash_table_insert (self->players, g_strdup (bus_name), player);
  g_ptr_array_add (self->order, player);
  g_signal_connect (player, "notify::can-play", G_CALLBACK (on_can_play), self);
}

static void
on_name_owner_changed (GDBusConnection *connection,
                       const char      *sender_name,
                       const char      *object_path,
                       const char      *interface_name,
                       const char      *signal_name,
                       GVariant        *parameters,
                       gpointer         user_data)
{
  ShellMprisSource *self = user_data;
  const char *name, *old_owner, *new_owner;

  g_variant_get (parameters, "(&s&s&s)", &name, &old_owner, &new_owner);
  if (!g_str_has_prefix (name, MPRIS_PLAYER_PREFIX))
    return;

  if (*old_owner)
    {
      ShellMprisPlayer *player = g_hash_table_lookup (self->players, name);

      if (player)
        {
          g_object_ref (player);
          g_signal_handlers_disconnect_by_data (player, self);
          g_ptr_array_remove (self->order, player);
          g_hash_table_remove (self->players, name);

          /* A player that can't play was never listed */
          if (player->can_play)
            g_signal_emit (self, source_signals[SOURCE_PLAYER_REMOVED], 0, player);
          g_object_unref (player);
        }
    }

  if (*new_owner)
    source_add_player (self, name);
}

static void
on_list_names (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) ret = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  g_autofree const char **names = NULL;
  ShellMprisSource *self;
  guint i;

  if (!ret)
    return;

  self = SHELL_MPRIS_SOURCE (user_data);
  g_variant_get (ret, "(^a&s)", &names);
  for (i = 0; names[i]; i++)
    {
      if (g_str_has_prefix (names[i], MPRIS_PLAYER_PREFIX))
        source_add_player (self, names[i]);
    }

  self->name_owner_changed_id =
    g_dbus_connection_signal_subscribe (self->connection, "org.freedesktop.DBus",
                                        "org.freedesktop.DBus", "NameOwnerChanged",
                                        "/org/freedesktop/DBus", "org.mpris.MediaPlayer2",
                                        G_DBUS_SIGNAL_FLAGS_MATCH_ARG0_NAMESPACE,
                                        on_name_owner_changed, self, NULL);
}

static void
on_bus (GObject      *source,
        GAsyncResult *result,
        gpointer      user_data)
{
  g_autoptr (GError) error = NULL;
  GDBusConnection *connection = g_bus_get_finish (result, &error);
  ShellMprisSource *self;

  if (!connection)
    return;

  self = SHELL_MPRIS_SOURCE (user_data);
  self->connection = connection;
  g_dbus_connection_call (connection, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                          "org.freedesktop.DBus", "ListNames", NULL, G_VARIANT_TYPE ("(as)"),
                          G_DBUS_CALL_FLAGS_NONE, -1, self->cancellable, on_list_names, self);
}

static void
shell_mpris_source_dispose (GObject *object)
{
  ShellMprisSource *self = SHELL_MPRIS_SOURCE (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);

  if (self->name_owner_changed_id)
    g_dbus_connection_signal_unsubscribe (self->connection, self->name_owner_changed_id);
  self->name_owner_changed_id = 0;
  g_clear_object (&self->connection);

  if (self->players)
    {
      GHashTableIter iter;
      gpointer player;

      g_hash_table_iter_init (&iter, self->players);
      while (g_hash_table_iter_next (&iter, NULL, &player))
        g_signal_handlers_disconnect_by_data (player, self);
    }
  g_clear_pointer (&self->order, g_ptr_array_unref);
  g_clear_pointer (&self->players, g_hash_table_unref);

  G_OBJECT_CLASS (shell_mpris_source_parent_class)->dispose (object);
}

static void
shell_mpris_source_class_init (ShellMprisSourceClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_mpris_source_dispose;

  source_signals[SOURCE_PLAYER_ADDED] =
    g_signal_new ("player-added", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_MPRIS_PLAYER);
  source_signals[SOURCE_PLAYER_REMOVED] =
    g_signal_new ("player-removed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, SHELL_TYPE_MPRIS_PLAYER);
}

static void
shell_mpris_source_init (ShellMprisSource *self)
{
  self->players = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_object_unref);
  self->order = g_ptr_array_new ();
  self->cancellable = g_cancellable_new ();

  g_bus_get (G_BUS_TYPE_SESSION, self->cancellable, on_bus, self);
}

/**
 * shell_mpris_source_new:
 *
 * Returns: (transfer full): a new source of media players
 */
ShellMprisSource *
shell_mpris_source_new (void)
{
  return g_object_new (SHELL_TYPE_MPRIS_SOURCE, NULL);
}

/**
 * shell_mpris_source_get_players:
 * @source: a #ShellMprisSource
 *
 * Returns: (transfer container) (element-type ShellMprisPlayer): the players
 *   that can play
 */
GList *
shell_mpris_source_get_players (ShellMprisSource *source)
{
  GList *players = NULL;
  guint i;

  for (i = source->order->len; i > 0; i--)
    {
      ShellMprisPlayer *player = source->order->pdata[i - 1];

      if (player->can_play)
        players = g_list_prepend (players, player);
    }

  return players;
}
