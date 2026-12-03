/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Backgrounds. Other parts of the shell only deal with
 * ShellBackgroundManager: it creates background actors in a container and,
 * when the user changes the background, fades the old actor out over the
 * new one.
 *
 * Behind it:
 *  - a texture cache, from file to CoglTexture, loading images with glycin;
 *  - a background source per settings schema (the desktop's and the lock
 *    screen's), holding the shared Background objects;
 *  - Background, which ties a MetaBackground (a color, gradient, or one or
 *    two blended textures) to the settings, and loads its images;
 *  - Animation, for slideshow XML files, which can name different images
 *    per monitor size, so animated backgrounds are per monitor while static
 *    ones are shared by all monitors;
 *  - a cache of sources and animations, which also shares file monitors.
 * Replaces js/ui/background.js.
 */

#include "config.h"

#define GNOME_DESKTOP_USE_UNSTABLE_API
#include <gnome-bg/gnome-bg-slide-show.h>
#include <libgnome-desktop/gnome-wall-clock.h>

#include <glib/gi18n-lib.h>
#include <glycin.h>
#include <gsettings-desktop-schemas/gdesktop-enums.h>
#include <meta/display.h>
#include <meta/meta-background.h>
#include <meta/meta-background-actor.h>
#include <meta/meta-background-content.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>

#include "shell-background.h"
#include "shell-action-modes.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-popup-menu.h"
#include "shell-screen-transition.h"
#include "shell-schemas.h"

#define BACKGROUND_SCHEMA "org.gnome.desktop.background"

#define FADE_ANIMATION_TIME 1000

/* How different (percent crossfaded) a slideshow has to look before
 * redrawing, and the shortest time (in seconds) we wake up after. */
#define ANIMATION_OPACITY_STEP_INCREMENT 4.0
#define ANIMATION_MIN_WAKEUP_INTERVAL 1.0

static ClutterContext *
clutter_context (void)
{
  return clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));
}

/* ---------------------------------------------------------------------- */
/* Texture cache                                                          */

typedef struct
{
  CoglTexture *texture;
  ClutterColorState *color_state;
} TextureEntry;

static void
texture_entry_free (TextureEntry *entry)
{
  g_clear_object (&entry->texture);
  g_clear_object (&entry->color_state);
  g_free (entry);
}

static GHashTable *
texture_cache (void)
{
  static GHashTable *cache = NULL;

  if (!cache)
    cache = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                   (GDestroyNotify) texture_entry_free);
  return cache;
}

static void
texture_cache_purge (GFile *file)
{
  g_autofree char *uri = g_file_get_uri (file);

  g_hash_table_remove (texture_cache (), uri);
}

static gboolean
gly_format_to_cogl (GlyMemoryFormat  format,
                    CoglPixelFormat *out)
{
  switch (format)
    {
    case GLY_MEMORY_B8G8R8A8_PREMULTIPLIED: *out = COGL_PIXEL_FORMAT_BGRA_8888_PRE; return TRUE;
    case GLY_MEMORY_A8R8G8B8_PREMULTIPLIED: *out = COGL_PIXEL_FORMAT_ARGB_8888_PRE; return TRUE;
    case GLY_MEMORY_R8G8B8A8_PREMULTIPLIED: *out = COGL_PIXEL_FORMAT_RGBA_8888_PRE; return TRUE;
    case GLY_MEMORY_B8G8R8A8: *out = COGL_PIXEL_FORMAT_BGRA_8888; return TRUE;
    case GLY_MEMORY_A8R8G8B8: *out = COGL_PIXEL_FORMAT_ARGB_8888; return TRUE;
    case GLY_MEMORY_R8G8B8A8: *out = COGL_PIXEL_FORMAT_RGBA_8888; return TRUE;
    case GLY_MEMORY_A8B8G8R8: *out = COGL_PIXEL_FORMAT_ABGR_8888; return TRUE;
    case GLY_MEMORY_R8G8B8: *out = COGL_PIXEL_FORMAT_RGB_888; return TRUE;
    case GLY_MEMORY_B8G8R8: *out = COGL_PIXEL_FORMAT_BGR_888; return TRUE;
    case GLY_MEMORY_R16G16B16A16_PREMULTIPLIED: *out = COGL_PIXEL_FORMAT_RGBA_16161616_PRE; return TRUE;
    case GLY_MEMORY_R16G16B16A16: *out = COGL_PIXEL_FORMAT_RGBA_16161616; return TRUE;
    case GLY_MEMORY_R16G16B16A16_FLOAT: *out = COGL_PIXEL_FORMAT_RGBA_FP_16161616; return TRUE;
    case GLY_MEMORY_R32G32B32A32_FLOAT_PREMULTIPLIED: *out = COGL_PIXEL_FORMAT_RGBA_FP_32323232_PRE; return TRUE;
    case GLY_MEMORY_R32G32B32A32_FLOAT: *out = COGL_PIXEL_FORMAT_RGBA_FP_32323232; return TRUE;
    default: return FALSE;
    }
}

static TextureEntry *
texture_entry_from_frame (GlyFrame  *frame,
                          GError   **error)
{
  ClutterBackend *backend = clutter_context_get_backend (clutter_context ());
  CoglContext *ctx = clutter_backend_get_cogl_context (backend);
  GlyMemoryFormat format = gly_frame_get_memory_format (frame);
  guint width = gly_frame_get_width (frame);
  guint height = gly_frame_get_height (frame);
  guint stride = gly_frame_get_stride (frame);
  GBytes *bytes = gly_frame_get_buf_bytes (frame);
  CoglTextureComponents components;
  CoglPixelFormat cogl_format;
  g_autoptr (GlyCicp) cicp = NULL;
  g_autoptr (CoglTexture) texture = NULL;
  g_autoptr (GError) local_error = NULL;
  TextureEntry *entry;

  if (!gly_format_to_cogl (format, &cogl_format))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                   "Unsupported glycin memory format: %d", format);
      return NULL;
    }

  components = gly_memory_format_has_alpha (format) ? COGL_TEXTURE_COMPONENTS_RGBA
                                                    : COGL_TEXTURE_COMPONENTS_RGB;

  texture = cogl_texture_2d_new_with_size (ctx, width, height);
  cogl_texture_set_components (texture, components);

  /* A texture too large for one piece gets sliced */
  if (!cogl_texture_allocate (texture, NULL))
    {
      g_clear_object (&texture);
      texture = cogl_texture_2d_sliced_new_with_size (ctx, width, height, COGL_TEXTURE_MAX_WASTE);
      cogl_texture_set_components (texture, components);
    }

  if (!cogl_texture_set_data (texture, cogl_format, stride,
                              g_bytes_get_data (bytes, NULL), 0, &local_error))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Failed to set texture data: %s",
                   local_error ? local_error->message : "unknown error");
      return NULL;
    }

  entry = g_new0 (TextureEntry, 1);
  entry->texture = g_steal_pointer (&texture);

  cicp = gly_frame_get_color_cicp (frame);
  if (cicp)
    {
      ClutterCicp clutter_cicp = {
        .primaries = cicp->color_primaries,
        .transfer = cicp->transfer_characteristics,
        .matrix_coefficients = cicp->matrix_coefficients,
        .video_full_range_flag = cicp->video_full_range_flag,
      };

      entry->color_state =
        clutter_color_state_params_new_from_cicp (clutter_context (), &clutter_cicp, &local_error);
      if (!entry->color_state)
        g_warning ("Background: failed to create color state from CICP: %s", local_error->message);
    }

  return entry;
}

typedef struct
{
  GFile *file;
  char *uri;
  GlyLoader *loader;
} TextureLoad;

static void
texture_load_free (TextureLoad *load)
{
  g_clear_object (&load->file);
  g_clear_object (&load->loader);
  g_free (load->uri);
  g_free (load);
}

static void
on_frame_loaded (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  TextureLoad *load = g_task_get_task_data (task);
  g_autoptr (GlyFrame) frame = NULL;
  GError *error = NULL;
  TextureEntry *entry;

  frame = gly_image_next_frame_finish (GLY_IMAGE (source), result, &error);
  if (!frame)
    {
      g_task_return_error (task, error);
      return;
    }

  entry = texture_entry_from_frame (frame, &error);
  if (!entry)
    {
      g_task_return_error (task, error);
      return;
    }

  g_hash_table_replace (texture_cache (), g_strdup (load->uri), entry);
  g_task_return_pointer (task, entry, NULL);
}

static void
on_image_loaded (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  g_autoptr (GlyImage) image = NULL;
  GCancellable *cancellable;
  GError *error = NULL;

  image = gly_loader_load_finish (GLY_LOADER (source), result, &error);
  if (!image)
    {
      g_task_return_error (task, error);
      return;
    }

  cancellable = g_task_get_cancellable (task);
  gly_image_next_frame_async (image, cancellable, on_frame_loaded, g_steal_pointer (&task));
}

static void
on_stream_read (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  TextureLoad *load = g_task_get_task_data (task);
  g_autoptr (GFileInputStream) stream = NULL;
  GCancellable *cancellable;
  GError *error = NULL;

  stream = g_file_read_finish (G_FILE (source), result, &error);
  if (!stream)
    {
      g_task_return_error (task, error);
      return;
    }

  load->loader = gly_loader_new_for_stream (G_INPUT_STREAM (stream));
  gly_loader_set_accepted_memory_formats (load->loader,
                                          GLY_MEMORY_SELECTION_B8G8R8A8_PREMULTIPLIED |
                                          GLY_MEMORY_SELECTION_A8R8G8B8_PREMULTIPLIED |
                                          GLY_MEMORY_SELECTION_R8G8B8A8_PREMULTIPLIED |
                                          GLY_MEMORY_SELECTION_B8G8R8A8 |
                                          GLY_MEMORY_SELECTION_A8R8G8B8 |
                                          GLY_MEMORY_SELECTION_R8G8B8A8 |
                                          GLY_MEMORY_SELECTION_A8B8G8R8 |
                                          GLY_MEMORY_SELECTION_R8G8B8 |
                                          GLY_MEMORY_SELECTION_B8G8R8 |
                                          GLY_MEMORY_SELECTION_R16G16B16A16_PREMULTIPLIED |
                                          GLY_MEMORY_SELECTION_R16G16B16A16 |
                                          GLY_MEMORY_SELECTION_R16G16B16A16_FLOAT |
                                          GLY_MEMORY_SELECTION_R32G32B32A32_FLOAT_PREMULTIPLIED |
                                          GLY_MEMORY_SELECTION_R32G32B32A32_FLOAT);
  cancellable = g_task_get_cancellable (task);
  gly_loader_load_async (load->loader, cancellable, on_image_loaded, g_steal_pointer (&task));
}

/* Loads @file into a texture, or gives the cached one. */
static void
texture_cache_load (GFile               *file,
                    GCancellable        *cancellable,
                    GAsyncReadyCallback  callback,
                    gpointer             user_data)
{
  GTask *task = g_task_new (NULL, cancellable, callback, user_data);
  TextureLoad *load = g_new0 (TextureLoad, 1);
  TextureEntry *entry;

  load->file = g_object_ref (file);
  load->uri = g_file_get_uri (file);
  g_task_set_task_data (task, load, (GDestroyNotify) texture_load_free);

  entry = g_hash_table_lookup (texture_cache (), load->uri);
  if (entry)
    {
      g_task_return_pointer (task, entry, NULL);
      g_object_unref (task);
      return;
    }

  g_file_read_async (file, G_PRIORITY_DEFAULT, cancellable, on_stream_read, task);
}

static TextureEntry *
texture_cache_load_finish (GAsyncResult  *result,
                           GError       **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* ---------------------------------------------------------------------- */
/* Background cache: file monitors, sources, animations                   */

#define SHELL_TYPE_BACKGROUND_CACHE (background_cache_get_type ())
G_DECLARE_FINAL_TYPE (ShellBackgroundCache, background_cache, SHELL, BACKGROUND_CACHE, GObject)

typedef struct _BackgroundSource BackgroundSource;
typedef struct _Animation Animation;

struct _ShellBackgroundCache
{
  GObject parent_instance;

  GHashTable *file_monitors;  /* GFile -> GFileMonitor */
  GHashTable *sources;        /* schema -> BackgroundSource */
  GHashTable *animations;     /* schema -> Animation */

  GDBusConnection *system_bus;
  guint sleep_subscription;
};

G_DEFINE_FINAL_TYPE (ShellBackgroundCache, background_cache, G_TYPE_OBJECT)

enum { FILE_CHANGED, RESUMED, N_CACHE_SIGNALS };
static guint cache_signals[N_CACHE_SIGNALS];

static void background_source_free (BackgroundSource *source);

/* Refcounted: the cache holds one ref and each Background its own, so a
 * newer load replacing the cache entry doesn't free one still shown on
 * another monitor */
struct _Animation
{
  grefcount ref_count;
  GFile *file;
  GnomeBGSlideShow *show;
  GPtrArray *key_frame_files;  /* GFile */
  double transition_progress;
  double transition_duration;
};

static Animation *
animation_ref (Animation *animation)
{
  g_ref_count_inc (&animation->ref_count);
  return animation;
}

static void
animation_unref (Animation *animation)
{
  if (!g_ref_count_dec (&animation->ref_count))
    return;

  g_clear_object (&animation->file);
  g_clear_object (&animation->show);
  g_clear_pointer (&animation->key_frame_files, g_ptr_array_unref);
  g_free (animation);
}

static void
animation_update (Animation *animation,
                  int        monitor_index)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  MtkRectangle monitor = { 0, 0, 1, 1 };
  const char *file1 = NULL, *file2 = NULL;
  double progress = 0, duration = 0;
  gboolean is_fixed;

  g_ptr_array_set_size (animation->key_frame_files, 0);

  if (gnome_bg_slide_show_get_num_slides (animation->show) < 1)
    return;

  if (monitor_index < meta_display_get_n_monitors (display))
    meta_display_get_monitor_geometry (display, monitor_index, &monitor);

  gnome_bg_slide_show_get_current_slide (animation->show, monitor.width, monitor.height,
                                         &progress, &duration, &is_fixed, &file1, &file2);

  animation->transition_duration = duration;
  animation->transition_progress = progress;

  if (file1)
    g_ptr_array_add (animation->key_frame_files, g_file_new_for_path (file1));
  if (file2)
    g_ptr_array_add (animation->key_frame_files, g_file_new_for_path (file2));
}

static void
on_monitor_changed (GFileMonitor         *monitor,
                    GFile                *file,
                    GFile                *other_file,
                    GFileMonitorEvent    event_type,
                    ShellBackgroundCache *self)
{
  /* CHANGED and CREATED are followed by CHANGES_DONE_HINT when done. */
  if (event_type != G_FILE_MONITOR_EVENT_CHANGED &&
      event_type != G_FILE_MONITOR_EVENT_CREATED)
    {
      GFile *watched = g_object_get_data (G_OBJECT (monitor), "watched-file");

      g_signal_emit (self, cache_signals[FILE_CHANGED], 0, watched);
    }
}

static void
background_cache_monitor_file (ShellBackgroundCache *self,
                               GFile                *file)
{
  GFileMonitor *monitor;

  if (g_hash_table_contains (self->file_monitors, file))
    return;

  monitor = g_file_monitor (file, G_FILE_MONITOR_NONE, NULL, NULL);
  if (!monitor)
    return;

  g_object_set_data_full (G_OBJECT (monitor), "watched-file", g_object_ref (file), g_object_unref);
  g_signal_connect (monitor, "changed", G_CALLBACK (on_monitor_changed), self);
  g_hash_table_insert (self->file_monitors, g_object_ref (file), monitor);
}

static void
on_prepare_for_sleep (GDBusConnection *connection,
                      const char      *sender,
                      const char      *path,
                      const char      *iface,
                      const char      *signal,
                      GVariant        *parameters,
                      gpointer         user_data)
{
  gboolean about_to_suspend;

  g_variant_get (parameters, "(b)", &about_to_suspend);
  if (!about_to_suspend)
    g_signal_emit (user_data, cache_signals[RESUMED], 0);
}

static void
background_cache_class_init (ShellBackgroundCacheClass *klass)
{
  cache_signals[FILE_CHANGED] =
    g_signal_new ("file-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_FILE);
  cache_signals[RESUMED] =
    g_signal_new ("resumed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
background_cache_init (ShellBackgroundCache *self)
{
  self->file_monitors = g_hash_table_new_full (g_file_hash, (GEqualFunc) g_file_equal,
                                               g_object_unref, g_object_unref);
  self->sources = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                         (GDestroyNotify) background_source_free);
  self->animations = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                            (GDestroyNotify) animation_unref);

  /* Slideshows pick the slide for the time of day again after resuming. */
  self->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
  if (self->system_bus)
    self->sleep_subscription =
      g_dbus_connection_signal_subscribe (self->system_bus, "org.freedesktop.login1",
                                          "org.freedesktop.login1.Manager", "PrepareForSleep",
                                          "/org/freedesktop/login1", NULL,
                                          G_DBUS_SIGNAL_FLAGS_NONE,
                                          on_prepare_for_sleep, self, NULL);
}

static ShellBackgroundCache *
background_cache_get (void)
{
  static ShellBackgroundCache *cache = NULL;

  if (!cache)
    cache = g_object_new (SHELL_TYPE_BACKGROUND_CACHE, NULL);

  return cache;
}

typedef void (*AnimationLoaded) (Animation *animation,
                                 gpointer   user_data);

typedef struct
{
  char *schema;
  Animation *animation;
  AnimationLoaded callback;
  gpointer user_data;
  GDestroyNotify destroy;
} AnimationRequest;

static void
animation_request_free (AnimationRequest *request)
{
  if (request->destroy)
    request->destroy (request->user_data);
  g_clear_pointer (&request->animation, animation_unref);
  g_free (request->schema);
  g_free (request);
}

static gboolean
animation_loaded_idle (gpointer data)
{
  AnimationRequest *request = data;
  Animation *animation = g_hash_table_lookup (background_cache_get ()->animations, request->schema);

  request->callback (animation, request->user_data);
  return G_SOURCE_REMOVE;
}

static void
on_slide_show_loaded (GObject      *source,
                      GAsyncResult *result,
                      gpointer      user_data)
{
  AnimationRequest *request = user_data;
  guint id;

  gnome_bg_slide_show_load_finish (GNOME_BG_SLIDE_SHOW (source), result, NULL);

  g_hash_table_replace (background_cache_get ()->animations, g_strdup (request->schema),
                        request->animation);
  request->animation = NULL;

  id = g_idle_add_full (G_PRIORITY_DEFAULT, animation_loaded_idle, request,
                        (GDestroyNotify) animation_request_free);
  g_source_set_name_by_id (id, "[nitronic-shell] animation loaded");
}

static void
background_cache_get_animation (GFile           *file,
                                const char      *schema,
                                AnimationLoaded  callback,
                                gpointer         user_data,
                                GDestroyNotify   destroy)
{
  ShellBackgroundCache *self = background_cache_get ();
  Animation *animation = g_hash_table_lookup (self->animations, schema);
  AnimationRequest *request = g_new0 (AnimationRequest, 1);
  g_autofree char *path = NULL;

  request->schema = g_strdup (schema);
  request->callback = callback;
  request->user_data = user_data;
  request->destroy = destroy;

  if (animation && g_file_equal (animation->file, file))
    {
      guint id = g_idle_add_full (G_PRIORITY_DEFAULT, animation_loaded_idle, request,
                                  (GDestroyNotify) animation_request_free);
      g_source_set_name_by_id (id, "[nitronic-shell] animation loaded");
      return;
    }

  path = g_file_get_path (file);
  animation = g_new0 (Animation, 1);
  g_ref_count_init (&animation->ref_count);
  animation->file = g_object_ref (file);
  animation->show = gnome_bg_slide_show_new (path);
  animation->key_frame_files = g_ptr_array_new_with_free_func (g_object_unref);
  request->animation = animation;

  gnome_bg_slide_show_load_async (animation->show, NULL, on_slide_show_loaded, request);
}

/* ---------------------------------------------------------------------- */
/* Background                                                             */

#define SHELL_TYPE_BACKGROUND (background_get_type ())
G_DECLARE_FINAL_TYPE (ShellBackground, background, SHELL, BACKGROUND, GObject)

struct _ShellBackground
{
  GObject parent_instance;

  MetaBackground *meta_background;
  GSettings *settings;
  GFile *file;
  GDesktopBackgroundStyle style;
  int monitor_index;

  GHashTable *file_watches;   /* GFile -> handler id on the cache */
  GCancellable *cancellable;
  gboolean is_loaded;

  GSettings *interface_settings;
  GnomeWallClock *clock;
  Animation *animation;
  guint update_animation_timeout_id;
  guint changed_idle_id;
};

G_DEFINE_FINAL_TYPE (ShellBackground, background, G_TYPE_OBJECT)

enum { BG_LOADED, BG_CHANGED, N_BG_SIGNALS };
static guint bg_signals[N_BG_SIGNALS];

static void background_update_animation (ShellBackground *self);
static void background_load_animation (ShellBackground *self, GFile *file);

static gboolean
emit_changed_idle (gpointer user_data)
{
  ShellBackground *self = user_data;

  self->changed_idle_id = 0;
  g_signal_emit (self, bg_signals[BG_CHANGED], 0);
  return G_SOURCE_REMOVE;
}

static void
background_emit_changed (ShellBackground *self)
{
  if (self->changed_idle_id)
    return;

  self->changed_idle_id = g_idle_add (emit_changed_idle, self);
  g_source_set_name_by_id (self->changed_idle_id, "[nitronic-shell] Background changed");
}

static void
background_remove_animation_timeout (ShellBackground *self)
{
  g_clear_handle_id (&self->update_animation_timeout_id, g_source_remove);
}

static void
background_refresh_animation (ShellBackground *self)
{
  if (!self->animation)
    return;

  background_remove_animation_timeout (self);
  background_update_animation (self);
}

static gboolean
emit_loaded_idle (gpointer user_data)
{
  g_signal_emit (user_data, bg_signals[BG_LOADED], 0);
  return G_SOURCE_REMOVE;
}

static void
background_set_loaded (ShellBackground *self)
{
  guint id;

  if (self->is_loaded)
    return;

  self->is_loaded = TRUE;
  if (g_cancellable_is_cancelled (self->cancellable))
    return;

  id = g_idle_add_full (G_PRIORITY_DEFAULT, emit_loaded_idle, g_object_ref (self), g_object_unref);
  g_source_set_name_by_id (id, "[nitronic-shell] Background loaded");
}

static void
background_load_pattern (ShellBackground *self)
{
  g_autofree char *primary = g_settings_get_string (self->settings, "primary-color");
  g_autofree char *secondary = g_settings_get_string (self->settings, "secondary-color");
  GDesktopBackgroundShading shading = g_settings_get_enum (self->settings, "color-shading-type");
  CoglColor color = { 0, 0, 0, 255 }, second_color = { 0, 0, 0, 255 };

  cogl_color_from_string (&color, primary);
  cogl_color_from_string (&second_color, secondary);

  if (shading == G_DESKTOP_BACKGROUND_SHADING_SOLID)
    meta_background_set_color (self->meta_background, &color);
  else
    meta_background_set_gradient (self->meta_background, shading, &color, &second_color);
}

static void
on_cache_file_changed (ShellBackgroundCache *cache,
                       GFile                *changed,
                       ShellBackground      *self)
{
  if (!g_hash_table_contains (self->file_watches, changed))
    return;

  texture_cache_purge (changed);
  background_emit_changed (self);
}

static void
background_watch_file (ShellBackground *self,
                       GFile           *file)
{
  if (g_hash_table_contains (self->file_watches, file))
    return;

  background_cache_monitor_file (background_cache_get (), file);
  g_hash_table_add (self->file_watches, g_object_ref (file));
}

static gboolean
update_animation_timeout (gpointer user_data)
{
  ShellBackground *self = user_data;

  self->update_animation_timeout_id = 0;
  background_update_animation (self);
  return G_SOURCE_REMOVE;
}

static void
background_queue_update_animation (ShellBackground *self)
{
  double n_steps, time_per_step, interval;

  if (self->update_animation_timeout_id)
    return;

  if (g_cancellable_is_cancelled (self->cancellable))
    return;

  if (!self->animation || !self->animation->transition_duration)
    return;

  n_steps = 255 / ANIMATION_OPACITY_STEP_INCREMENT;
  time_per_step = (self->animation->transition_duration * 1000) / n_steps;
  interval = MAX (ANIMATION_MIN_WAKEUP_INTERVAL * 1000, time_per_step);

  if (interval > G_MAXUINT32)
    return;

  self->update_animation_timeout_id = g_timeout_add (interval, update_animation_timeout, self);
  g_source_set_name_by_id (self->update_animation_timeout_id,
                           "[nitronic-shell] Background animation");
}

typedef struct
{
  ShellBackground *self;
  guint pending;
  gboolean failed;
} AnimationLoad;

static void
on_animation_texture (GObject      *source,
                      GAsyncResult *result,
                      gpointer      user_data)
{
  AnimationLoad *load = user_data;
  g_autoptr (GError) error = NULL;
  TextureEntry *entry = texture_cache_load_finish (result, &error);
  ShellBackground *self = load->self;

  if (!entry)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Background: failed to load animation: %s", error->message);
      load->failed = TRUE;
    }

  if (--load->pending > 0)
    return;

  if (!load->failed && !g_cancellable_is_cancelled (self->cancellable))
    {
      /* The slides, in their order */
      TextureEntry *first = NULL, *second = NULL;
      GPtrArray *files = self->animation->key_frame_files;

      if (files->len > 0)
        {
          g_autofree char *uri = g_file_get_uri (g_ptr_array_index (files, 0));
          first = g_hash_table_lookup (texture_cache (), uri);
        }
      if (files->len > 1)
        {
          g_autofree char *uri = g_file_get_uri (g_ptr_array_index (files, 1));
          second = g_hash_table_lookup (texture_cache (), uri);
        }

      if (first && second)
        meta_background_set_blend_textures (self->meta_background, first->texture,
                                            second->texture,
                                            self->animation->transition_progress,
                                            self->style, first->color_state);
      else if (first)
        meta_background_set_texture (self->meta_background, first->texture, self->style,
                                     first->color_state);

      background_set_loaded (self);
      background_queue_update_animation (self);
    }
  else
    {
      background_set_loaded (self);
    }

  g_object_unref (self);
  g_free (load);
}

static void
background_update_animation (ShellBackground *self)
{
  GPtrArray *files;
  AnimationLoad *load;

  self->update_animation_timeout_id = 0;

  animation_update (self->animation, self->monitor_index);
  files = self->animation->key_frame_files;

  if (files->len == 0)
    {
      background_set_loaded (self);
      background_queue_update_animation (self);
      return;
    }

  load = g_new0 (AnimationLoad, 1);
  load->self = g_object_ref (self);
  load->pending = files->len;

  for (guint i = 0; i < files->len; i++)
    {
      GFile *file = g_ptr_array_index (files, i);

      background_watch_file (self, file);
      texture_cache_load (file, self->cancellable, on_animation_texture, load);
    }
}

static void
on_animation_loaded (Animation *animation,
                     gpointer   user_data)
{
  ShellBackground *self = user_data;

  if (g_cancellable_is_cancelled (self->cancellable))
    return;

  g_clear_pointer (&self->animation, animation_unref);
  self->animation = animation ? animation_ref (animation) : NULL;

  if (!animation)
    {
      background_set_loaded (self);
      return;
    }

  background_update_animation (self);
  background_watch_file (self, animation->file);
}

static void
background_load_animation (ShellBackground *self,
                           GFile           *file)
{
  g_autofree char *schema = NULL;

  g_object_get (self->settings, "schema-id", &schema, NULL);
  background_cache_get_animation (file, schema, on_animation_loaded,
                                  g_object_ref (self), g_object_unref);
}

static void
on_image_texture (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (ShellBackground) self = user_data;
  g_autoptr (GError) error = NULL;
  TextureEntry *entry = texture_cache_load_finish (result, &error);

  if (entry)
    meta_background_set_texture (self->meta_background, entry->texture, self->style,
                                 entry->color_state);
  else if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("Background: failed to load background: %s", error->message);

  background_set_loaded (self);
}

static void
on_file_info (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  g_autoptr (ShellBackground) self = user_data;
  g_autoptr (GFileInfo) info = NULL;
  GFile *file = G_FILE (source);

  info = g_file_query_info_finish (file, result, NULL);
  if (!info)
    {
      background_set_loaded (self);
      return;
    }

  if (g_strcmp0 (g_file_info_get_content_type (info), "application/xml") == 0)
    {
      background_load_animation (self, file);
    }
  else
    {
      background_watch_file (self, file);
      texture_cache_load (file, self->cancellable, on_image_texture, g_object_ref (self));
    }
}

static void
on_timezone_changed (ShellBackground *self)
{
  if (self->animation)
    background_load_animation (self, self->animation->file);
}

static void
background_destroy (ShellBackground *self)
{
  g_cancellable_cancel (self->cancellable);
  background_remove_animation_timeout (self);
  g_clear_handle_id (&self->changed_idle_id, g_source_remove);

  g_signal_handlers_disconnect_by_data (background_cache_get (), self);
  if (self->clock)
    g_signal_handlers_disconnect_by_data (self->clock, self);
  g_signal_handlers_disconnect_by_data (self->settings, self);
  g_signal_handlers_disconnect_by_data (self->interface_settings, self);
}

static void
background_finalize (GObject *object)
{
  ShellBackground *self = SHELL_BACKGROUND (object);

  g_clear_pointer (&self->animation, animation_unref);
  g_clear_object (&self->meta_background);
  g_clear_object (&self->settings);
  g_clear_object (&self->file);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->interface_settings);
  g_clear_object (&self->clock);
  g_hash_table_unref (self->file_watches);

  G_OBJECT_CLASS (background_parent_class)->finalize (object);
}

static void
background_class_init (ShellBackgroundClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = background_finalize;

  bg_signals[BG_LOADED] =
    g_signal_new ("loaded", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  bg_signals[BG_CHANGED] =
    g_signal_new ("bg-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
background_init (ShellBackground *self)
{
  self->file_watches = g_hash_table_new_full (g_file_hash, (GEqualFunc) g_file_equal,
                                              g_object_unref, NULL);
  self->cancellable = g_cancellable_new ();
}

static ShellBackground *
background_new (int                      monitor_index,
                GSettings               *settings,
                GFile                   *file,
                GDesktopBackgroundStyle  style)
{
  ShellBackground *self = g_object_new (SHELL_TYPE_BACKGROUND, NULL);
  ShellBackgroundCache *cache = background_cache_get ();

  self->meta_background = meta_background_new (shell_global_get_display (shell_global_get ()));
  self->settings = g_object_ref (settings);
  self->file = file ? g_object_ref (file) : NULL;
  self->style = style;
  self->monitor_index = monitor_index;
  self->interface_settings = g_settings_new (INTERFACE_SCHEMA);

  self->clock = g_object_new (GNOME_TYPE_WALL_CLOCK, NULL);
  g_signal_connect_swapped (self->clock, "notify::timezone",
                            G_CALLBACK (on_timezone_changed), self);

  g_signal_connect_swapped (cache, "resumed", G_CALLBACK (background_refresh_animation), self);
  g_signal_connect (cache, "file-changed", G_CALLBACK (on_cache_file_changed), self);

  g_signal_connect_swapped (self->settings, "changed",
                            G_CALLBACK (background_emit_changed), self);
  g_signal_connect_swapped (self->interface_settings, "changed::color-scheme",
                            G_CALLBACK (background_emit_changed), self);

  background_load_pattern (self);

  if (!self->file)
    background_set_loaded (self);
  else
    g_file_query_info_async (self->file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE,
                             G_FILE_QUERY_INFO_NONE, G_PRIORITY_DEFAULT, self->cancellable,
                             on_file_info, g_object_ref (self));

  return self;
}

static void
background_update_resolution (ShellBackground *self)
{
  if (self->animation)
    background_refresh_animation (self);
}

/* ---------------------------------------------------------------------- */
/* Background source: the Background objects of one settings schema       */

struct _BackgroundSource
{
  char *schema;
  int use_count;
  char *override_image;
  GSettings *settings;
  GSettings *interface_settings;
  GHashTable *backgrounds;    /* monitor index -> Background */
  gulong monitors_changed_id;
};

static void on_background_changed (ShellBackground *background,
                                   gpointer         user_data);

static void
drop_background (gpointer data)
{
  ShellBackground *background = data;

  g_signal_handlers_disconnect_matched (background, G_SIGNAL_MATCH_FUNC, 0, 0, NULL,
                                        on_background_changed, NULL);
  background_destroy (background);
  g_object_unref (background);
}

static void
on_source_monitors_changed (BackgroundSource *source)
{
  GHashTableIter iter;
  gpointer key, value;
  int n_monitors = meta_display_get_n_monitors (shell_global_get_display (shell_global_get ()));

  g_hash_table_iter_init (&iter, source->backgrounds);
  while (g_hash_table_iter_next (&iter, &key, &value))
    {
      if (GPOINTER_TO_INT (key) < n_monitors)
        background_update_resolution (value);
      else
        g_hash_table_iter_remove (&iter);
    }
}

static BackgroundSource *
background_source_new (const char *schema)
{
  BackgroundSource *source = g_new0 (BackgroundSource, 1);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));

  source->schema = g_strdup (schema);
  /* Allows overriding the background image for performance testing */
  source->override_image = g_strdup (g_getenv ("SHELL_BACKGROUND_IMAGE"));
  source->settings = g_settings_new (schema);
  source->interface_settings = g_settings_new (INTERFACE_SCHEMA);
  source->backgrounds = g_hash_table_new_full (NULL, NULL, NULL, drop_background);
  source->monitors_changed_id =
    g_signal_connect_swapped (monitor_manager, "monitors-changed",
                              G_CALLBACK (on_source_monitors_changed), source);

  return source;
}

static void
background_source_free (BackgroundSource *source)
{
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));

  g_clear_signal_handler (&source->monitors_changed_id, monitor_manager);
  g_hash_table_unref (source->backgrounds);
  g_clear_object (&source->settings);
  g_clear_object (&source->interface_settings);
  g_free (source->override_image);
  g_free (source->schema);
  g_free (source);
}

static void
on_background_changed (ShellBackground *background,
                       gpointer        user_data)
{
  BackgroundSource *source = user_data;

  /* The next request makes a new one with the new settings */
  g_hash_table_remove (source->backgrounds, GINT_TO_POINTER (background->monitor_index));
}

static ShellBackground *
background_source_get_background (BackgroundSource *source,
                                  int               monitor_index)
{
  g_autoptr (GFile) file = NULL;
  GDesktopBackgroundStyle style;
  ShellBackground *background;
  g_autofree char *basename = NULL;

  /* Settings changes aren't watched here: Background watches them and
   * emits bg-changed at the right time. */
  if (source->override_image)
    {
      file = g_file_new_for_path (source->override_image);
      style = G_DESKTOP_BACKGROUND_STYLE_ZOOM;
    }
  else
    {
      style = g_settings_get_enum (source->settings, "picture-options");
      if (style != G_DESKTOP_BACKGROUND_STYLE_NONE)
        {
          gboolean dark = g_settings_get_enum (source->interface_settings, "color-scheme") ==
                          G_DESKTOP_COLOR_SCHEME_PREFER_DARK;
          g_autofree char *uri =
            g_settings_get_string (source->settings, dark ? "picture-uri-dark" : "picture-uri");

          /* An empty URI means no picture, only the colour (nixpkgs' schema
           * default): parsed as a path it would name the working directory. */
          if (*uri)
            file = g_file_new_for_commandline_arg (uri);
        }
    }

  /* Animated backgrounds can have variants for the monitor's size and
   * aspect ratio, so they are per monitor; others are shared. */
  if (file)
    basename = g_file_get_basename (file);
  if (!basename || !g_str_has_suffix (basename, ".xml"))
    monitor_index = 0;

  background = g_hash_table_lookup (source->backgrounds, GINT_TO_POINTER (monitor_index));
  if (!background)
    {
      background = background_new (monitor_index, source->settings, file, style);
      g_signal_connect (background, "bg-changed", G_CALLBACK (on_background_changed), source);
      g_hash_table_insert (source->backgrounds, GINT_TO_POINTER (monitor_index), background);
    }

  return background;
}

static BackgroundSource *
background_cache_get_source (const char *schema)
{
  ShellBackgroundCache *cache = background_cache_get ();
  BackgroundSource *source = g_hash_table_lookup (cache->sources, schema);

  if (!source)
    {
      source = background_source_new (schema);
      g_hash_table_insert (cache->sources, g_strdup (schema), source);
    }

  source->use_count++;
  return source;
}

static void
background_cache_release_source (const char *schema)
{
  ShellBackgroundCache *cache = background_cache_get ();
  BackgroundSource *source = g_hash_table_lookup (cache->sources, schema);

  if (source && --source->use_count == 0)
    g_hash_table_remove (cache->sources, schema);
}

/* ---------------------------------------------------------------------- */
/* ShellBackgroundManager                                                 */

struct _ShellBackgroundManager
{
  GObject parent_instance;

  ClutterActor *container;
  int monitor_index;
  gboolean vignette;
  gboolean control_position;
  char *settings_schema;
  gboolean use_content_size;

  BackgroundSource *source;
  ClutterActor *background_actor;
  ClutterActor *new_background_actor;
};

G_DEFINE_FINAL_TYPE (ShellBackgroundManager, shell_background_manager, G_TYPE_OBJECT)

enum
{
  PROP_0,
  PROP_CONTAINER,
  PROP_MONITOR_INDEX,
  PROP_VIGNETTE,
  PROP_CONTROL_POSITION,
  PROP_SETTINGS_SCHEMA,
  PROP_USE_CONTENT_SIZE,
  N_PROPS
};
static GParamSpec *props[N_PROPS];

enum { CHANGED, LOADED, N_SIGNALS };
static guint signals[N_SIGNALS];

static ClutterActor *create_background_actor (ShellBackgroundManager *self);

static ShellBackground *
actor_background (ClutterActor *actor)
{
  return g_object_get_data (G_OBJECT (actor), "shell-background");
}

static void
swap_background_actor (ShellBackgroundManager *self)
{
  ClutterActor *old_actor = self->background_actor;

  self->background_actor = g_steal_pointer (&self->new_background_actor);
  g_signal_emit (self, signals[CHANGED], 0);

  if (clutter_actor_is_visible (CLUTTER_ACTOR (shell_screen_transition_get_default ())))
    {
      clutter_actor_destroy (old_actor);
      return;
    }

  shell_ease_opacity (old_actor, 0, FADE_ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD,
                      shell_ease_destroy_actor, NULL);
}

static void
on_new_background_loaded (ShellBackground        *background,
                          ShellBackgroundManager *self)
{
  g_signal_handlers_disconnect_by_func (background, on_new_background_loaded, self);
  if (self->new_background_actor)
    swap_background_actor (self);
}

static void
update_background_actor (ShellBackgroundManager *self)
{
  ClutterActor *new_actor;
  MetaBackgroundContent *old_content, *new_content;
  double sharpness, brightness;
  ShellBackground *background;

  /* Skip displaying an existing background queued for load, and stop
   * waiting for it: its Background may be shared and load later (GNOME
   * disconnected in the queued actor's destroy) */
  if (self->new_background_actor)
    {
      ShellBackground *queued = actor_background (self->new_background_actor);

      if (queued)
        g_signal_handlers_disconnect_by_func (queued, on_new_background_loaded, self);
      g_clear_pointer (&self->new_background_actor, clutter_actor_destroy);
    }

  new_actor = create_background_actor (self);

  old_content = META_BACKGROUND_CONTENT (clutter_actor_get_content (self->background_actor));
  new_content = META_BACKGROUND_CONTENT (clutter_actor_get_content (new_actor));
  g_object_get (old_content, "vignette-sharpness", &sharpness, "brightness", &brightness, NULL);
  g_object_set (new_content, "vignette-sharpness", sharpness, "brightness", brightness, NULL);

  shell_actor_set_visible (new_actor, clutter_actor_is_visible (self->background_actor));

  self->new_background_actor = new_actor;

  background = actor_background (new_actor);
  if (background->is_loaded)
    swap_background_actor (self);
  else
    g_signal_connect_object (background, "loaded",
                             G_CALLBACK (on_new_background_loaded), self, 0);
}

static void
on_actor_background_changed (ShellBackground *background,
                             ClutterActor    *actor)
{
  ShellBackgroundManager *self = g_object_get_data (G_OBJECT (actor), "shell-background-manager");

  g_signal_handlers_disconnect_by_func (background, on_actor_background_changed, actor);
  if (self)
    update_background_actor (self);
}

static gboolean
emit_manager_loaded (gpointer user_data)
{
  g_signal_emit (user_data, signals[LOADED], 0);
  return G_SOURCE_REMOVE;
}

static void
on_actor_background_loaded (ShellBackground *background,
                            ClutterActor    *actor)
{
  ShellBackgroundManager *self = g_object_get_data (G_OBJECT (actor), "shell-background-manager");

  g_signal_handlers_disconnect_by_func (background, on_actor_background_loaded, actor);
  if (self)
    g_signal_emit (self, signals[LOADED], 0);
}

static void
on_background_actor_destroy (ClutterActor *actor)
{
  ShellBackground *background = actor_background (actor);

  g_signal_handlers_disconnect_by_data (background, actor);
}

static ClutterActor *
create_background_actor (ShellBackgroundManager *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  ShellBackground *background = background_source_get_background (self->source, self->monitor_index);
  ClutterActor *actor;
  ClutterContent *content;

  actor = meta_background_actor_new (display, self->monitor_index);
  g_object_set (actor,
                "request-mode", self->use_content_size ? CLUTTER_REQUEST_CONTENT_SIZE
                                                       : CLUTTER_REQUEST_HEIGHT_FOR_WIDTH,
                "x-expand", !self->use_content_size,
                "y-expand", !self->use_content_size,
                NULL);
  content = clutter_actor_get_content (actor);
  g_object_set (content,
                "background", background->meta_background,
                "vignette", self->vignette,
                "vignette-sharpness", 0.5,
                "brightness", 0.5,
                NULL);

  g_object_set_data_full (G_OBJECT (actor), "shell-background", g_object_ref (background),
                          g_object_unref);
  g_object_set_data (G_OBJECT (actor), "shell-background-manager", self);

  clutter_actor_add_child (self->container, actor);

  if (self->control_position && self->monitor_index < meta_display_get_n_monitors (display))
    {
      MtkRectangle monitor;

      meta_display_get_monitor_geometry (display, self->monitor_index, &monitor);
      clutter_actor_set_position (actor, monitor.x, monitor.y);
      clutter_actor_set_child_below_sibling (self->container, actor, NULL);
    }

  g_signal_connect (background, "bg-changed", G_CALLBACK (on_actor_background_changed), actor);

  if (background->is_loaded)
    g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, emit_manager_loaded, g_object_ref (self), g_object_unref),
                             "[nitronic-shell] background manager loaded");
  else
    g_signal_connect (background, "loaded", G_CALLBACK (on_actor_background_loaded), actor);

  g_signal_connect (actor, "destroy", G_CALLBACK (on_background_actor_destroy), NULL);

  return actor;
}

/**
 * shell_background_manager_destroy:
 * @self: a #ShellBackgroundManager
 *
 * Removes the background actors and releases the background.
 */
void
shell_background_manager_destroy (ShellBackgroundManager *self)
{
  g_return_if_fail (SHELL_IS_BACKGROUND_MANAGER (self));

  if (self->source)
    {
      background_cache_release_source (self->settings_schema);
      self->source = NULL;
    }

  if (self->new_background_actor)
    {
      g_object_set_data (G_OBJECT (self->new_background_actor), "shell-background-manager", NULL);
      g_clear_pointer (&self->new_background_actor, clutter_actor_destroy);
    }

  if (self->background_actor)
    {
      g_object_set_data (G_OBJECT (self->background_actor), "shell-background-manager", NULL);
      g_clear_pointer (&self->background_actor, clutter_actor_destroy);
    }
}

/**
 * shell_background_manager_get_background_actor:
 * @self: a #ShellBackgroundManager
 *
 * Returns: (transfer none) (nullable): the #MetaBackgroundActor shown now
 */
ClutterActor *
shell_background_manager_get_background_actor (ShellBackgroundManager *self)
{
  g_return_val_if_fail (SHELL_IS_BACKGROUND_MANAGER (self), NULL);

  return self->background_actor;
}

static void
shell_background_manager_constructed (GObject *object)
{
  ShellBackgroundManager *self = SHELL_BACKGROUND_MANAGER (object);

  G_OBJECT_CLASS (shell_background_manager_parent_class)->constructed (object);

  if (!self->settings_schema)
    self->settings_schema = g_strdup (BACKGROUND_SCHEMA);

  self->source = background_cache_get_source (self->settings_schema);
  self->background_actor = create_background_actor (self);
}

static void
shell_background_manager_set_property (GObject      *object,
                                       guint         prop_id,
                                       const GValue *value,
                                       GParamSpec   *pspec)
{
  ShellBackgroundManager *self = SHELL_BACKGROUND_MANAGER (object);

  switch (prop_id)
    {
    case PROP_CONTAINER:
      self->container = g_value_get_object (value);
      break;
    case PROP_MONITOR_INDEX:
      self->monitor_index = g_value_get_int (value);
      break;
    case PROP_VIGNETTE:
      self->vignette = g_value_get_boolean (value);
      break;
    case PROP_CONTROL_POSITION:
      self->control_position = g_value_get_boolean (value);
      break;
    case PROP_SETTINGS_SCHEMA:
      g_free (self->settings_schema);
      self->settings_schema = g_value_dup_string (value);
      break;
    case PROP_USE_CONTENT_SIZE:
      self->use_content_size = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_background_manager_get_property (GObject    *object,
                                       guint       prop_id,
                                       GValue     *value,
                                       GParamSpec *pspec)
{
  ShellBackgroundManager *self = SHELL_BACKGROUND_MANAGER (object);

  switch (prop_id)
    {
    case PROP_CONTAINER:
      g_value_set_object (value, self->container);
      break;
    case PROP_MONITOR_INDEX:
      g_value_set_int (value, self->monitor_index);
      break;
    case PROP_VIGNETTE:
      g_value_set_boolean (value, self->vignette);
      break;
    case PROP_CONTROL_POSITION:
      g_value_set_boolean (value, self->control_position);
      break;
    case PROP_SETTINGS_SCHEMA:
      g_value_set_string (value, self->settings_schema);
      break;
    case PROP_USE_CONTENT_SIZE:
      g_value_set_boolean (value, self->use_content_size);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_background_manager_finalize (GObject *object)
{
  ShellBackgroundManager *self = SHELL_BACKGROUND_MANAGER (object);

  shell_background_manager_destroy (self);
  g_free (self->settings_schema);

  G_OBJECT_CLASS (shell_background_manager_parent_class)->finalize (object);
}

static void
shell_background_manager_class_init (ShellBackgroundManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GParamFlags construct = G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS;

  object_class->constructed = shell_background_manager_constructed;
  object_class->set_property = shell_background_manager_set_property;
  object_class->get_property = shell_background_manager_get_property;
  object_class->finalize = shell_background_manager_finalize;

  props[PROP_CONTAINER] =
    g_param_spec_object ("container", NULL, NULL, CLUTTER_TYPE_ACTOR, construct);
  props[PROP_MONITOR_INDEX] =
    g_param_spec_int ("monitor-index", NULL, NULL, 0, G_MAXINT, 0, construct);
  props[PROP_VIGNETTE] =
    g_param_spec_boolean ("vignette", NULL, NULL, FALSE, construct);
  props[PROP_CONTROL_POSITION] =
    g_param_spec_boolean ("control-position", NULL, NULL, TRUE, construct);
  props[PROP_SETTINGS_SCHEMA] =
    g_param_spec_string ("settings-schema", NULL, NULL, BACKGROUND_SCHEMA, construct);
  props[PROP_USE_CONTENT_SIZE] =
    g_param_spec_boolean ("use-content-size", NULL, NULL, TRUE, construct);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellBackgroundManager::changed:
   * @self: the #ShellBackgroundManager
   *
   * A new background actor replaced the old one, which fades out.
   */
  signals[CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  /**
   * ShellBackgroundManager::loaded:
   * @self: the #ShellBackgroundManager
   */
  signals[LOADED] =
    g_signal_new ("loaded", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_background_manager_init (ShellBackgroundManager *self)
{
  self->control_position = TRUE;
  self->use_content_size = TRUE;
}

/**
 * shell_background_manager_new:
 * @container: the actor to put the background actors in
 * @monitor_index: the monitor whose background to show
 *
 * Returns: (transfer full): a background manager placing its actors at the
 *   monitor's position
 */
ShellBackgroundManager *
shell_background_manager_new (ClutterActor *container,
                              int           monitor_index)
{
  return g_object_new (SHELL_TYPE_BACKGROUND_MANAGER,
                       "container", container,
                       "monitor-index", monitor_index,
                       NULL);
}

/* ---------------------------------------------------------------------- */
/* The plain background shown while starting up                           */

/**
 * shell_system_background_new: (skip)
 *
 * Returns: a background actor in the default dark gray
 */
ClutterActor *
shell_system_background_new (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  static MetaBackground *system_background = NULL;
  ClutterActor *actor;

  if (!system_background)
    {
      CoglColor color = { 40, 40, 40, 255 };

      system_background = meta_background_new (display);
      meta_background_set_color (system_background, &color);
    }

  actor = meta_background_actor_new (display, 0);
  g_object_set (clutter_actor_get_content (actor), "background", system_background, NULL);

  return actor;
}

/* ---------------------------------------------------------------------- */
/* The menu on the desktop: right click or long press                     */

typedef struct
{
  ShellPopupMenu *menu;
  ShellPopupMenuManager *manager;
  ClutterActor *dummy_cursor;
} BackgroundMenu;

static void
background_menu_free (BackgroundMenu *menu)
{
  shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE (menu->menu));
  g_clear_object (&menu->menu);
  g_clear_object (&menu->manager);
  g_free (menu);
}

static void
background_menu_open (BackgroundMenu *menu,
                      float           x,
                      float           y)
{
  clutter_actor_set_position (menu->dummy_cursor, roundf (x), roundf (y));
  clutter_actor_set_size (menu->dummy_cursor, 0, 0);
  shell_popup_menu_base_open (SHELL_POPUP_MENU_BASE (menu->menu), SHELL_POPUP_ANIMATION_FULL);
}

static void
on_background_long_press (ClutterAction  *gesture,
                          BackgroundMenu *menu)
{
  graphene_point_t coords;

  if (shell_popup_menu_base_get_is_open (SHELL_POPUP_MENU_BASE (menu->menu)))
    return;

  clutter_press_gesture_get_coords_abs (CLUTTER_PRESS_GESTURE (gesture), &coords);
  background_menu_open (menu, coords.x, coords.y);
}

static void
on_background_secondary_click (ClutterAction  *gesture,
                               BackgroundMenu *menu)
{
  graphene_point_t coords;

  clutter_press_gesture_get_coords_abs (CLUTTER_PRESS_GESTURE (gesture), &coords);
  background_menu_open (menu, coords.x, coords.y);
}

/**
 * shell_background_menu_add:
 * @background_actor: a background actor
 * @dummy_cursor: the actor menus pop up from
 *
 * Gives @background_actor the desktop menu (Change Background, Display
 * Settings, Settings), opened by a right click or a long press.
 */
void
shell_background_menu_add (ClutterActor *background_actor,
                           ClutterActor *dummy_cursor)
{
  BackgroundMenu *menu = g_new0 (BackgroundMenu, 1);
  ShellPopupMenuBase *base;
  ClutterActor *menu_actor;
  ClutterAction *long_press, *click;

  clutter_actor_set_reactive (background_actor, TRUE);

  menu->dummy_cursor = dummy_cursor;
  menu->menu = g_object_ref_sink (shell_popup_menu_new (dummy_cursor, 0, ST_SIDE_TOP));
  base = SHELL_POPUP_MENU_BASE (menu->menu);
  shell_popup_menu_base_add_settings_action (base, _("Change Background…"),
                                             "gnome-background-panel.desktop");
  shell_popup_menu_base_add_menu_item (base, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  shell_popup_menu_base_add_settings_action (base, _("Display Settings"),
                                             "gnome-display-panel.desktop");
  shell_popup_menu_base_add_settings_action (base, _("Settings"), "org.gnome.Settings.desktop");

  menu_actor = shell_popup_menu_base_get_actor (base);
  st_widget_add_style_class_name (ST_WIDGET (menu_actor), "background-menu");
  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), menu_actor);
  clutter_actor_hide (menu_actor);

  menu->manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);
  shell_popup_menu_manager_add_menu (menu->manager, base, -1);

  long_press = g_object_new (CLUTTER_TYPE_LONG_PRESS_GESTURE,
                             "required-button", CLUTTER_BUTTON_PRIMARY,
                             NULL);
  g_signal_connect (long_press, "recognize", G_CALLBACK (on_background_long_press), menu);
  clutter_actor_add_action (background_actor, long_press);

  click = g_object_new (CLUTTER_TYPE_CLICK_GESTURE,
                        "required-button", CLUTTER_BUTTON_SECONDARY,
                        "recognize-on-press", TRUE,
                        NULL);
  g_signal_connect (click, "recognize", G_CALLBACK (on_background_secondary_click), menu);
  clutter_actor_add_action (background_actor, click);

  g_object_set_data_full (G_OBJECT (background_actor), "shell-background-menu", menu,
                          (GDestroyNotify) background_menu_free);
}
