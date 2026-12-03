/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The screenshot UI (Print Screen): pick an area, a window or a screen and
 * take a screenshot or record it. Also the org.gnome.Shell.Screenshot
 * service, with the area picker, the color picker and the flash it offers.
 */

#include "config.h"

#include <math.h>
#include <glib/gi18n-lib.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-sound-player.h>
#include <meta/meta-window-actor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-screenshot-ui.h"
#include "shell-action-modes.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-lightbox.h"
#include "shell-monitor-constraint.h"
#include "shell-notification.h"
#include "shell-screenshot.h"
#include "shell-sender-checker.h"
#include "shell-session-mode.h"
#include "shell-util.h"
#include "shell-wm.h"
#include "shell-window-layout-strategy.h"
#include "shell-schemas.h"

#define SCREENCAST_BUS_NAME    "io.github.bagel55.Nitronic.Shell.Screencast"
#define SCREENCAST_OBJECT_PATH "/io/github/bagel55/Nitronic/Shell/Screencast"

#define SCREENSHOT_BUS_NAME    "org.gnome.Shell.Screenshot"
#define SCREENSHOT_OBJECT_PATH "/org/gnome/Shell/Screenshot"

#define CTRL_SELECTION_KEYBOARD_INCREMENT 1
#define SELECTION_KEYBOARD_INCREMENT 5

#define FLASHSPOT_ANIMATION_OUT_TIME 500

/* The error domain the screencast service answers with, as registered by
 * org.gnome.Shell.Screencast.Error. */
typedef enum
{
  SCREENCAST_ERROR_ALL_PIPELINES_FAILED,
  SCREENCAST_ERROR_PIPELINE_ERROR,
  SCREENCAST_ERROR_SAVE_TO_DISK_DISABLED,
  SCREENCAST_ERROR_ALREADY_RECORDING,
  SCREENCAST_ERROR_RECORDER_ERROR,
  SCREENCAST_ERROR_SERVICE_CRASH,
  SCREENCAST_ERROR_OUT_OF_DISK_SPACE,
} ScreencastError;

static const GDBusErrorEntry screencast_error_entries[] = {
  { SCREENCAST_ERROR_ALL_PIPELINES_FAILED, "org.gnome.Shell.Screencast.Error.AllPipelinesFailed" },
  { SCREENCAST_ERROR_PIPELINE_ERROR, "org.gnome.Shell.Screencast.Error.PipelineError" },
  { SCREENCAST_ERROR_SAVE_TO_DISK_DISABLED, "org.gnome.Shell.Screencast.Error.SaveToDiskDisabled" },
  { SCREENCAST_ERROR_ALREADY_RECORDING, "org.gnome.Shell.Screencast.Error.AlreadyRecording" },
  { SCREENCAST_ERROR_RECORDER_ERROR, "org.gnome.Shell.Screencast.Error.RecorderError" },
  { SCREENCAST_ERROR_SERVICE_CRASH, "org.gnome.Shell.Screencast.Error.ServiceCrash" },
  { SCREENCAST_ERROR_OUT_OF_DISK_SPACE, "org.gnome.Shell.Screencast.Error.OutOfDiskSpace" },
};

static GQuark
screencast_error_quark (void)
{
  static gsize quark = 0;

  g_dbus_error_register_error_domain ("shell-screencast-error", &quark,
                                      screencast_error_entries,
                                      G_N_ELEMENTS (screencast_error_entries));
  return (GQuark) quark;
}

#define SCREENCAST_ERROR (screencast_error_quark ())

static MetaDisplay *
display (void)
{
  return shell_global_get_display (shell_global_get ());
}

static ClutterBackend *
stage_backend (void)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));

  return clutter_context_get_backend (clutter_actor_get_context (stage));
}

static ClutterSeat *
default_seat (void)
{
  return clutter_backend_get_default_seat (stage_backend ());
}

static void
play_capture_sound (void)
{
  g_autofree char *path =
    g_build_filename (shell_global_get_datadir (shell_global_get ()), "sounds", "screen-capture.oga", NULL);
  g_autoptr (GFile) file = g_file_new_for_path (path);

  meta_sound_player_play_from_file (meta_display_get_sound_player (display ()),
                                    file, _("Screenshot taken"), NULL);
}

static void
launch_default_for_file (GFile      *file,
                         const char *what)
{
  g_autoptr (GAppLaunchContext) context =
    shell_global_create_app_launch_context (shell_global_get (), 0, -1);
  g_autofree char *uri = g_file_get_uri (file);
  g_autoptr (GError) error = NULL;

  if (!g_app_info_launch_default_for_uri (uri, context, &error))
    g_warning ("Error opening %s: %s", what, error->message);
}

static void
show_in_files (GFile *file)
{
  g_autoptr (GAppInfo) app = g_app_info_get_default_for_type ("inode/directory", FALSE);
  g_autoptr (GAppLaunchContext) context = NULL;
  g_autoptr (GError) error = NULL;
  GList files = { file, NULL, NULL };

  if (!app)
    {
      /* It may be missing e.g. in a toolbox without a file manager. */
      g_message ("Error showing in files: no default app set for inode/directory");
      return;
    }

  context = shell_global_create_app_launch_context (shell_global_get (), 0, -1);
  if (!g_app_info_launch (app, &files, context, &error))
    g_warning ("Error showing in files: %s", error->message);
}

static void
close_menus_for_launch (void)
{
  /* Hide the overview and close the calendar for the app that opens. */
  shell_global_launching_from_menu (shell_global_get ());
}

/* ---------------------------------------------------------------------- */
/* The notification source for screenshots and recordings                 */

static ShellNotificationSource *screenshot_source = NULL;

static void
on_screenshot_source_destroy (ShellNotificationSource *source)
{
  g_clear_object (&screenshot_source);
}

static ShellNotificationSource *
get_screenshot_notification_source (void)
{
  if (!screenshot_source)
    {
      /* Translators: notification source name for screenshots and recordings. */
      screenshot_source = shell_notification_source_new (_("Screen Capture"),
                                                         "screenshooter-symbolic");
      g_signal_connect (screenshot_source, "destroy",
                        G_CALLBACK (on_screenshot_source_destroy), NULL);
      shell_notification_manager_add (shell_notification_manager_get_default (),
                                      screenshot_source);
    }

  return screenshot_source;
}

static void
on_show_file_in_files (gpointer user_data)
{
  show_in_files (G_FILE (user_data));
}

/* ---------------------------------------------------------------------- */
/* Storing a screenshot                                                   */

static void
save_recent_file (GFile *file)
{
  g_autofree char *recent_file =
    g_build_filename (g_get_user_data_dir (), "recently-used.xbel", NULL);
  g_autofree char *uri = g_file_get_uri (file);
  g_autoptr (GBookmarkFile) bookmarks = g_bookmark_file_new ();
  g_autoptr (GError) error = NULL;

  if (!g_bookmark_file_load_from_file (bookmarks, recent_file, &error))
    {
      if (!g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
        {
          g_message ("Could not open recent file %s: %s", uri, error->message);
          return;
        }
      g_clear_error (&error);
    }

  g_bookmark_file_add_application (bookmarks, uri, g_get_prgname (), "gio open %u");
  if (!g_bookmark_file_to_file (bookmarks, recent_file, &error))
    g_message ("Could not save recent file %s: %s", uri, error->message);
}

static void
on_screenshot_notification_activated (ShellNotification *notification,
                                      GFile             *file)
{
  launch_default_for_file (file, "screenshot");
  close_menus_for_launch ();
}

/* Stores a PNG-encoded screenshot into the clipboard and a file, and shows a
 * notification. Returns the file, if it was saved to one. */
static GFile *
store_screenshot (GBytes     *bytes,
                  GdkPixbuf  *pixbuf,
                  GError    **error)
{
  g_autoptr (GSettings) lockdown = g_settings_new (LOCKDOWN_SCHEMA);
  g_autoptr (GDateTime) time = g_date_time_new_now_local ();
  g_autoptr (GFile) file = NULL;
  ShellNotificationSource *source;
  ShellNotification *notification;
  ClutterContent *content;
  CoglContext *cogl_context;
  gboolean disable_save_to_disk;

  /* Store to the clipboard first in case storing to file fails. */
  st_clipboard_set_content (st_clipboard_get_default (), ST_CLIPBOARD_TYPE_CLIPBOARD,
                            "image/png", bytes);

  disable_save_to_disk = g_settings_get_boolean (lockdown, "disable-save-to-disk");

  if (!disable_save_to_disk)
    {
      const char *pictures = g_get_user_special_dir (G_USER_DIRECTORY_PICTURES);
      /* Translators: name of the folder under ~/Pictures for screenshots. */
      g_autofree char *dir_path = g_build_filename (pictures ? pictures : g_get_home_dir (),
                                                    _("Screenshots"), NULL);
      g_autoptr (GFile) dir = g_file_new_for_path (dir_path);
      g_autofree char *timestamp = g_date_time_format (time, "%Y-%m-%d %H-%M-%S");
      g_autofree char *name = NULL;
      g_autoptr (GError) local_error = NULL;

      if (!g_file_make_directory_with_parents (dir, NULL, &local_error) &&
          !g_error_matches (local_error, G_IO_ERROR, G_IO_ERROR_EXISTS))
        {
          g_propagate_error (error, g_steal_pointer (&local_error));
          return NULL;
        }
      g_clear_error (&local_error);

      /* Translators: this is the name of the file that the screenshot is
       * saved to. The placeholder is a timestamp, e.g. "2017-05-21 12-24-03". */
      name = g_strdup_printf (_("Screenshot From %s"), timestamp);

      /* If the target file already exists, try appending a suffix with an
       * increasing number to it. */
      for (int i = 0; ; i++)
        {
          g_autofree char *basename = i == 0 ? g_strdup_printf ("%s.png", name)
                                             : g_strdup_printf ("%s-%d.png", name, i);
          g_autofree char *path = g_build_filename (dir_path, basename, NULL);
          g_autoptr (GFileOutputStream) stream = NULL;

          g_set_object (&file, g_file_new_for_path (path));
          g_object_unref (file);

          stream = g_file_create (file, G_FILE_CREATE_NONE, NULL, &local_error);
          if (stream)
            {
              if (!g_output_stream_write_bytes (G_OUTPUT_STREAM (stream), bytes, NULL, error))
                return NULL;
              break;
            }

          if (!g_error_matches (local_error, G_IO_ERROR, G_IO_ERROR_EXISTS))
            {
              g_propagate_error (error, g_steal_pointer (&local_error));
              return NULL;
            }
          g_clear_error (&local_error);
        }

      /* Add it to recent files. */
      save_recent_file (file);
    }

  /* St.ImageContent keeps the aspect ratio when shown in a notification. */
  cogl_context = clutter_backend_get_cogl_context (stage_backend ());
  content = st_image_content_new_with_preferred_size (gdk_pixbuf_get_width (pixbuf),
                                                      gdk_pixbuf_get_height (pixbuf));
  {
    g_autoptr (GBytes) pixels = gdk_pixbuf_read_pixel_bytes (pixbuf);

    st_image_content_set_bytes (ST_IMAGE_CONTENT (content), cogl_context, pixels,
                                COGL_PIXEL_FORMAT_RGBA_8888,
                                gdk_pixbuf_get_width (pixbuf),
                                gdk_pixbuf_get_height (pixbuf),
                                gdk_pixbuf_get_rowstride (pixbuf),
                                NULL);
  }

  source = get_screenshot_notification_source ();
  notification = shell_notification_new (source);
  g_object_set (notification,
                /* Translators: notification title. */
                "title", _("Screenshot Captured"),
                /* Translators: notification body when a screenshot was captured. */
                "body", _("You can paste the image from the clipboard"),
                "datetime", time,
                "gicon", content,
                "is-transient", TRUE,
                NULL);
  g_object_unref (content);

  if (!disable_save_to_disk)
    {
      /* Translators: button on the screenshot notification. */
      shell_notification_add_action (notification, _("Show in Files"),
                                     on_show_file_in_files,
                                     g_object_ref (file), g_object_unref);
      g_signal_connect_data (notification, "activated",
                             G_CALLBACK (on_screenshot_notification_activated),
                             g_object_ref (file), (GClosureNotify) g_object_unref, 0);
    }

  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);

  return g_steal_pointer (&file);
}

typedef struct
{
  GOutputStream *stream;
} CaptureData;

static void
capture_data_free (CaptureData *data)
{
  g_clear_object (&data->stream);
  g_free (data);
}

static void
on_composited (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  g_autoptr (GTask) task = user_data;
  CaptureData *data = g_task_get_task_data (task);
  g_autoptr (GdkPixbuf) pixbuf = NULL;
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (GError) error = NULL;
  GFile *file;

  pixbuf = shell_screenshot_composite_to_stream_finish (result, &error);
  if (!pixbuf)
    {
      g_task_return_error (task, g_steal_pointer (&error));
      return;
    }

  g_output_stream_close (data->stream, NULL, NULL);
  bytes = g_memory_output_stream_steal_as_bytes (G_MEMORY_OUTPUT_STREAM (data->stream));

  file = store_screenshot (bytes, pixbuf, &error);
  if (error)
    g_task_return_error (task, g_steal_pointer (&error));
  else
    g_task_return_pointer (task, file, g_object_unref);
}

/* Captures a screenshot from @texture, given a region (width -1 for all of
 * it), the texture's scale and an optional cursor. */
static void
capture_screenshot (CoglTexture         *texture,
                    int                  x,
                    int                  y,
                    int                  width,
                    int                  height,
                    float                scale,
                    CoglTexture         *cursor,
                    int                  cursor_x,
                    int                  cursor_y,
                    float                cursor_scale,
                    GAsyncReadyCallback  callback,
                    gpointer             user_data)
{
  GTask *task = g_task_new (NULL, NULL, callback, user_data);
  CaptureData *data = g_new0 (CaptureData, 1);

  data->stream = g_memory_output_stream_new_resizable ();
  g_task_set_task_data (task, data, (GDestroyNotify) capture_data_free);

  play_capture_sound ();

  shell_screenshot_composite_to_stream (texture, x, y, width, height, scale,
                                        cursor, cursor_x, cursor_y, cursor_scale,
                                        data->stream, on_composited, task);
}

static GFile *
capture_screenshot_finish (GAsyncResult  *result,
                           GError       **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

static void
on_texture_captured (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  g_autoptr (GFile) file = NULL;
  g_autoptr (GError) error = NULL;

  file = capture_screenshot_finish (result, &error);
  if (error)
    g_warning ("Error capturing screenshot: %s", error->message);
}

/**
 * shell_screenshot_ui_capture_texture:
 * @texture: the image to store
 *
 * Stores @texture as a screenshot: into the clipboard, into the Screenshots
 * folder, and with a notification.
 */
void
shell_screenshot_ui_capture_texture (CoglTexture *texture)
{
  g_return_if_fail (COGL_IS_TEXTURE (texture));

  capture_screenshot (texture, 0, 0, -1, -1, 1, NULL, 0, 0, 1,
                      on_texture_captured, NULL);
}

/* ---------------------------------------------------------------------- */
/* Tooltip                                                                */

#define SHELL_TYPE_SCREENSHOT_TOOLTIP (screenshot_tooltip_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotTooltip, screenshot_tooltip, SHELL, SCREENSHOT_TOOLTIP, StLabel)

struct _ShellScreenshotTooltip
{
  StLabel parent_instance;

  StWidget *widget;
  guint timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotTooltip, screenshot_tooltip, ST_TYPE_LABEL)

static gboolean
tooltip_show_timeout (gpointer user_data)
{
  ShellScreenshotTooltip *self = user_data;
  ClutterActor *actor = CLUTTER_ACTOR (self);
  graphene_rect_t extents;
  StThemeNode *node;
  float x, y, x_offset, stage_width;

  self->timeout_id = 0;

  clutter_actor_set_opacity (actor, 0);
  clutter_actor_show (actor);

  clutter_actor_get_transformed_extents (CLUTTER_ACTOR (self->widget), &extents);
  stage_width = clutter_actor_get_width (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ())));

  x_offset = floorf ((extents.size.width - clutter_actor_get_width (actor)) / 2);
  x = CLAMP (extents.origin.x + x_offset, 0, stage_width - clutter_actor_get_width (actor));

  node = st_widget_get_theme_node (ST_WIDGET (self));
  y = extents.origin.y - clutter_actor_get_height (actor) -
      st_theme_node_get_length (node, "-y-offset");

  clutter_actor_set_position (actor, x, y);
  shell_ease_opacity (actor, 255, 150, CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  return G_SOURCE_REMOVE;
}

static void
tooltip_open (ShellScreenshotTooltip *self)
{
  if (self->timeout_id)
    return;

  self->timeout_id = g_timeout_add (300, tooltip_show_timeout, self);
  g_source_set_name_by_id (self->timeout_id, "[nitronic-shell] tooltip.open");
}

static void
tooltip_close (ShellScreenshotTooltip *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (self->timeout_id)
    {
      g_clear_handle_id (&self->timeout_id, g_source_remove);
      return;
    }

  if (!clutter_actor_is_visible (actor))
    return;

  clutter_actor_remove_all_transitions (actor);
  shell_ease_opacity (actor, 0, 100, CLUTTER_EASE_OUT_QUAD, shell_ease_hide_actor, NULL);
}

static void
on_tooltip_widget_hover (ShellScreenshotTooltip *self)
{
  if (st_widget_get_hover (self->widget))
    tooltip_open (self);
  else
    tooltip_close (self);
}

static void
screenshot_tooltip_destroy (ClutterActor *actor)
{
  ShellScreenshotTooltip *self = SHELL_SCREENSHOT_TOOLTIP (actor);

  g_clear_handle_id (&self->timeout_id, g_source_remove);
  if (self->widget)
    {
      g_signal_handlers_disconnect_by_func (self->widget, on_tooltip_widget_hover, self);
      g_clear_weak_pointer (&self->widget);
    }

  CLUTTER_ACTOR_CLASS (screenshot_tooltip_parent_class)->destroy (actor);
}

static void
screenshot_tooltip_class_init (ShellScreenshotTooltipClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = screenshot_tooltip_destroy;
}

static void
screenshot_tooltip_init (ShellScreenshotTooltip *self)
{
}

static ClutterActor *
screenshot_tooltip_new (StWidget   *widget,
                        const char *text)
{
  ShellScreenshotTooltip *self = g_object_new (SHELL_TYPE_SCREENSHOT_TOOLTIP,
                                          "text", text,
                                          "style-class", "screenshot-ui-tooltip",
                                          "visible", FALSE,
                                          NULL);

  g_set_weak_pointer (&self->widget, widget);
  g_signal_connect_object (widget, "notify::hover",
                           G_CALLBACK (on_tooltip_widget_hover), self, G_CONNECT_SWAPPED);

  if (!st_widget_get_label_actor (widget))
    st_widget_set_label_actor (widget, CLUTTER_ACTOR (self));

  return CLUTTER_ACTOR (self);
}

/* ---------------------------------------------------------------------- */
/* A button with an icon over a label                                     */

static StButton *
icon_label_button_new (const char *icon_name,
                       const char *label,
                       gboolean    checked,
                       gboolean    toggle_mode)
{
  StButton *button = g_object_new (ST_TYPE_BUTTON,
                                   "style-class", "screenshot-ui-type-button",
                                   "checked", checked,
                                   "toggle-mode", toggle_mode,
                                   "x-expand", TRUE,
                                   NULL);
  ClutterActor *container, *label_actor;

  container = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "orientation", CLUTTER_ORIENTATION_VERTICAL,
                            "style-class", "icon-label-button-container",
                            NULL);
  st_bin_set_child (ST_BIN (button), container);

  clutter_actor_add_child (container, g_object_new (ST_TYPE_ICON, "icon-name", icon_name, NULL));
  label_actor = g_object_new (ST_TYPE_LABEL,
                              "text", label,
                              "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                              NULL);
  st_widget_set_label_actor (ST_WIDGET (button), label_actor);
  clutter_actor_add_child (container, label_actor);

  return button;
}

/* ---------------------------------------------------------------------- */
/* AreaIndicator: shades everything but the selection                     */

#define SHELL_TYPE_AREA_INDICATOR (area_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotAreaIndicator, area_indicator, SHELL, AREA_INDICATOR, StWidget)

struct _ShellScreenshotAreaIndicator
{
  StWidget parent_instance;

  ClutterActor *selection_rect;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotAreaIndicator, area_indicator, ST_TYPE_WIDGET)

static void
add_snap (ClutterActor *actor,
          ClutterActor *source,
          ClutterSnapEdge from_edge,
          ClutterSnapEdge to_edge)
{
  clutter_actor_add_constraint (actor, clutter_snap_constraint_new (source, from_edge, to_edge, 0));
}

static ClutterActor *
new_shade (void)
{
  return g_object_new (ST_TYPE_WIDGET, "style-class", "screenshot-ui-area-indicator-shade", NULL);
}

static void
area_indicator_set_selection_rect (ShellScreenshotAreaIndicator *self,
                                   float                        x,
                                   float                        y,
                                   float                        width,
                                   float                        height)
{
  clutter_actor_set_position (self->selection_rect, x, y);
  clutter_actor_set_size (self->selection_rect, width, height);
}

static void
area_indicator_class_init (ShellScreenshotAreaIndicatorClass *klass)
{
}

static void
area_indicator_init (ShellScreenshotAreaIndicator *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *top, *bottom, *left, *right;

  top = new_shade ();
  clutter_actor_add_constraint (top, clutter_bind_constraint_new (actor, CLUTTER_BIND_WIDTH, 0));
  add_snap (top, actor, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_TOP);
  add_snap (top, actor, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_LEFT);
  clutter_actor_add_child (actor, top);

  bottom = new_shade ();
  clutter_actor_add_constraint (bottom, clutter_bind_constraint_new (actor, CLUTTER_BIND_WIDTH, 0));
  add_snap (bottom, actor, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (bottom, actor, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_LEFT);
  clutter_actor_add_child (actor, bottom);

  left = new_shade ();
  add_snap (left, actor, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_LEFT);
  add_snap (left, top, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (left, bottom, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_TOP);
  clutter_actor_add_child (actor, left);

  right = new_shade ();
  add_snap (right, actor, CLUTTER_SNAP_EDGE_RIGHT, CLUTTER_SNAP_EDGE_RIGHT);
  add_snap (right, top, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (right, bottom, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_TOP);
  clutter_actor_add_child (actor, right);

  self->selection_rect = g_object_new (ST_TYPE_WIDGET,
                                       "style-class", "screenshot-ui-area-indicator-selection",
                                       NULL);
  clutter_actor_add_child (actor, self->selection_rect);

  add_snap (top, self->selection_rect, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_TOP);
  add_snap (bottom, self->selection_rect, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (left, self->selection_rect, CLUTTER_SNAP_EDGE_RIGHT, CLUTTER_SNAP_EDGE_LEFT);
  add_snap (right, self->selection_rect, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_RIGHT);
}

/* ---------------------------------------------------------------------- */
/* AreaSelector: the movable, resizable selection                         */

#define SHELL_TYPE_AREA_SELECTOR (area_selector_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotAreaSelector, area_selector, SHELL, AREA_SELECTOR, StWidget)

struct _ShellScreenshotAreaSelector
{
  StWidget parent_instance;

  ShellScreenshotAreaIndicator *area_indicator;
  ClutterActor *top_left_handle;
  ClutterActor *top_right_handle;
  ClutterActor *bottom_left_handle;
  ClutterActor *bottom_right_handle;
  float handle_size;

  ClutterAction *pan_gesture;

  int start_x, start_y;
  int last_x, last_y;
  float drag_start_x, drag_start_y;
  ClutterCursorType drag_cursor;
  ClutterGrab *drag_grab;

  StDirectionType current_side;
  StDirectionType last_resize_direction;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotAreaSelector, area_selector, ST_TYPE_WIDGET)

enum { DRAG_STARTED, DRAG_ENDED, N_SELECTOR_SIGNALS };
static guint selector_signals[N_SELECTOR_SIGNALS];

static void
area_selector_get_geometry (ShellScreenshotAreaSelector *self,
                            int                         *x,
                            int                         *y,
                            int                         *width,
                            int                         *height)
{
  int left_x = MIN (self->start_x, self->last_x);
  int top_y = MIN (self->start_y, self->last_y);
  int right_x = MAX (self->start_x, self->last_x);
  int bottom_y = MAX (self->start_y, self->last_y);

  *x = left_x;
  *y = top_y;
  *width = right_x - left_x + 1;
  *height = bottom_y - top_y + 1;
}

static int
selector_width (ShellScreenshotAreaSelector *self)
{
  return (int) clutter_actor_get_width (CLUTTER_ACTOR (self));
}

static int
selector_height (ShellScreenshotAreaSelector *self)
{
  return (int) clutter_actor_get_height (CLUTTER_ACTOR (self));
}

static void
area_selector_update_selection_rect (ShellScreenshotAreaSelector *self)
{
  int x, y, w, h;
  float offset = self->handle_size / 2;

  area_selector_get_geometry (self, &x, &y, &w, &h);
  area_indicator_set_selection_rect (self->area_indicator, x, y, w, h);

  clutter_actor_set_position (self->top_left_handle, x - offset, y - offset);
  clutter_actor_set_position (self->top_right_handle, x + w - 1 - offset, y - offset);
  clutter_actor_set_position (self->bottom_left_handle, x - offset, y + h - 1 - offset);
  clutter_actor_set_position (self->bottom_right_handle, x + w - 1 - offset, y + h - 1 - offset);
}

static ClutterCursorType
area_selector_compute_cursor_type (ShellScreenshotAreaSelector *self,
                                   float                       x,
                                   float                       y)
{
  int left_x, top_y, width, height, right_x, bottom_y;
  float limit, threshold;

  area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
  right_x = left_x + width - 1;
  bottom_y = top_y + height - 1;

  /* Check if the cursor overlaps the handles first. */
  limit = (self->handle_size / 2) * (self->handle_size / 2);
  if ((left_x - x) * (left_x - x) + (top_y - y) * (top_y - y) <= limit)
    return CLUTTER_CURSOR_NW_RESIZE;
  else if ((right_x - x) * (right_x - x) + (top_y - y) * (top_y - y) <= limit)
    return CLUTTER_CURSOR_NE_RESIZE;
  else if ((left_x - x) * (left_x - x) + (bottom_y - y) * (bottom_y - y) <= limit)
    return CLUTTER_CURSOR_SW_RESIZE;
  else if ((right_x - x) * (right_x - x) + (bottom_y - y) * (bottom_y - y) <= limit)
    return CLUTTER_CURSOR_SE_RESIZE;

  /* Now check the rest of the rectangle. */
  threshold = 10 * shell_global_get_scale_factor (shell_global_get ());

  if (left_x - x >= 0 && left_x - x <= threshold)
    {
      if (top_y - y >= 0 && top_y - y <= threshold)
        return CLUTTER_CURSOR_NW_RESIZE;
      else if (y - bottom_y >= 0 && y - bottom_y <= threshold)
        return CLUTTER_CURSOR_SW_RESIZE;
      else if (top_y - y < 0 && y - bottom_y < 0)
        return CLUTTER_CURSOR_W_RESIZE;
    }
  else if (x - right_x >= 0 && x - right_x <= threshold)
    {
      if (top_y - y >= 0 && top_y - y <= threshold)
        return CLUTTER_CURSOR_NE_RESIZE;
      else if (y - bottom_y >= 0 && y - bottom_y <= threshold)
        return CLUTTER_CURSOR_SE_RESIZE;
      else if (top_y - y < 0 && y - bottom_y < 0)
        return CLUTTER_CURSOR_E_RESIZE;
    }
  else if (left_x - x < 0 && x - right_x < 0)
    {
      if (top_y - y >= 0 && top_y - y <= threshold)
        return CLUTTER_CURSOR_N_RESIZE;
      else if (y - bottom_y >= 0 && y - bottom_y <= threshold)
        return CLUTTER_CURSOR_S_RESIZE;
      else if (top_y - y < 0 && y - bottom_y < 0)
        return CLUTTER_CURSOR_MOVE;
    }

  return CLUTTER_CURSOR_CROSSHAIR;
}

static void
area_selector_update_cursor (ShellScreenshotAreaSelector *self,
                             float                       x,
                             float                       y)
{
  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self),
                                 area_selector_compute_cursor_type (self, x, y));
}

static void
area_selector_reset_area (ShellScreenshotAreaSelector *self)
{
  int primary = meta_display_get_primary_monitor (display ());

  /* This can be called when running headless without any monitors. */
  if (primary >= 0 && primary < meta_display_get_n_monitors (display ()))
    {
      MtkRectangle monitor;

      meta_display_get_monitor_geometry (display (), primary, &monitor);
      self->start_x = monitor.x + monitor.width * 3 / 8;
      self->start_y = monitor.y + monitor.height * 3 / 8;
      self->last_x = monitor.x + monitor.width * 5 / 8 - 1;
      self->last_y = monitor.y + monitor.height * 5 / 8 - 1;
    }

  area_selector_update_selection_rect (self);
}

static void
area_selector_stop_drag (ShellScreenshotAreaSelector *self)
{
  if (self->drag_grab)
    {
      clutter_grab_dismiss (self->drag_grab);
      g_clear_object (&self->drag_grab);
    }

  if (self->drag_cursor == CLUTTER_CURSOR_CROSSHAIR &&
      self->last_x == self->start_x && self->last_y == self->start_y)
    {
      /* The user clicked without dragging. Make up a larger selection
       * to reduce confusion. */
      int offset = 20 * shell_global_get_scale_factor (shell_global_get ());
      int width = selector_width (self), height = selector_height (self);

      self->start_x -= offset;
      self->start_y -= offset;
      self->last_x += offset;
      self->last_y += offset;

      /* Keep the coordinates inside the stage. */
      if (self->start_x < 0)
        {
          self->last_x -= self->start_x;
          self->start_x = 0;
        }
      else if (self->last_x >= width)
        {
          self->start_x -= self->last_x - width + 1;
          self->last_x = width - 1;
        }

      if (self->start_y < 0)
        {
          self->last_y -= self->start_y;
          self->start_y = 0;
        }
      else if (self->last_y >= height)
        {
          self->start_y -= self->last_y - height + 1;
          self->last_y = height - 1;
        }

      area_selector_update_selection_rect (self);
    }

  g_signal_emit (self, selector_signals[DRAG_ENDED], 0);
}

static void
area_selector_reset (ShellScreenshotAreaSelector *self)
{
  int x, y, w, h;

  area_selector_stop_drag (self);
  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_INHERIT);

  self->current_side = ST_DIR_LEFT;
  self->last_resize_direction = ST_DIR_LEFT;

  /* Preserve area selection if possible. If the area goes out of bounds,
   * the monitors might have changed, so reset the area. */
  area_selector_get_geometry (self, &x, &y, &w, &h);
  if (x < 0 || y < 0 || x + w > selector_width (self) || y + h > selector_height (self))
    {
      /* Initialize area to out of bounds so if there's no monitor,
       * the area will be reset once a monitor does appear. */
      self->start_x = -1;
      self->start_y = 0;
      self->last_x = 0;
      self->last_y = 0;

      area_selector_reset_area (self);
    }
}

static gboolean
is_vertical (StDirectionType direction)
{
  return direction == ST_DIR_UP || direction == ST_DIR_DOWN;
}

static gboolean
area_selector_maybe_change_resize_direction (ShellScreenshotAreaSelector *self,
                                             StDirectionType             direction)
{
  if (is_vertical (direction) == is_vertical (self->last_resize_direction))
    return FALSE;

  self->last_resize_direction = direction;
  self->current_side = direction;
  return TRUE;
}

static void
area_selector_warp (ShellScreenshotAreaSelector *self,
                    float                       x,
                    float                       y)
{
  clutter_seat_warp_pointer (default_seat (), x, y);
  area_selector_update_cursor (self, x, y);
}

static void
area_selector_center_cursor (ShellScreenshotAreaSelector *self)
{
  int left_x, top_y, width, height;
  float right_x, bottom_y;

  area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
  right_x = left_x + width - 1;
  bottom_y = top_y + height - 1;

  area_selector_warp (self, (right_x - left_x) / 2 + left_x, (top_y - bottom_y) / 2 + bottom_y);
}

static void
area_selector_move_cursor_to_side (ShellScreenshotAreaSelector *self,
                                   StDirectionType             direction)
{
  int left_x, top_y, width, height;
  float right_x, bottom_y, cursor_x = 0, cursor_y = 0;

  area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
  right_x = left_x + width - 1;
  bottom_y = top_y + height - 1;

  switch (direction)
    {
    case ST_DIR_LEFT:
      cursor_x = self->start_x < self->last_x ? left_x : right_x;
      cursor_y = (top_y - bottom_y) / 2 + bottom_y;
      break;
    case ST_DIR_RIGHT:
      cursor_x = self->start_x < self->last_x ? right_x : left_x;
      cursor_y = (top_y - bottom_y) / 2 + bottom_y;
      break;
    case ST_DIR_UP:
      cursor_x = (right_x - left_x) / 2 + left_x;
      cursor_y = self->start_y < self->last_y ? top_y : bottom_y;
      break;
    case ST_DIR_DOWN:
      cursor_x = (right_x - left_x) / 2 + left_x;
      cursor_y = self->start_y < self->last_y ? bottom_y : top_y;
      break;
    default:
      return;
    }

  area_selector_warp (self, cursor_x, cursor_y);
}

static void
area_selector_move_in_direction (ShellScreenshotAreaSelector *self,
                                 StDirectionType             direction,
                                 int                         increment)
{
  int x, y, sel_width, sel_height;
  int new_start_x = self->start_x, new_start_y = self->start_y;
  int new_last_x = self->last_x, new_last_y = self->last_y;
  int width = selector_width (self), height = selector_height (self);

  area_selector_get_geometry (self, &x, &y, &sel_width, &sel_height);

  switch (direction)
    {
    case ST_DIR_LEFT:
      new_start_x -= increment;
      new_last_x -= increment;
      break;
    case ST_DIR_RIGHT:
      new_start_x += increment;
      new_last_x += increment;
      break;
    case ST_DIR_UP:
      new_start_y -= increment;
      new_last_y -= increment;
      break;
    case ST_DIR_DOWN:
      new_start_y += increment;
      new_last_y += increment;
      break;
    default:
      break;
    }

  /* Ensure area does not move off the stage edge. */
  if (new_start_x < 0 || new_last_x < 0)
    {
      new_start_x = 0;
      new_last_x = new_start_x + (sel_width - 1);
    }
  else if (new_last_x > width - 1)
    {
      new_last_x = width - 1;
      new_start_x = new_last_x - (sel_width - 1);
    }

  if (new_start_y < 0 || new_last_y < 0)
    {
      new_start_y = 0;
      new_last_y = new_start_y + (sel_height - 1);
    }
  else if (new_last_y > height - 1)
    {
      new_last_y = height - 1;
      new_start_y = new_last_y - (sel_height - 1);
    }

  self->start_x = new_start_x;
  self->start_y = new_start_y;
  self->last_x = new_last_x;
  self->last_y = new_last_y;

  area_selector_update_selection_rect (self);

  /* Update cursor to center of the selection rectangle */
  area_selector_center_cursor (self);
}

static void
area_selector_resize_in_direction (ShellScreenshotAreaSelector *self,
                                   StDirectionType             direction,
                                   int                         increment)
{
  int new_start_x = self->start_x, new_start_y = self->start_y;
  int new_last_x = self->last_x, new_last_y = self->last_y;
  int width = selector_width (self), height = selector_height (self);

  /* Only move the current side if the key is on the same axis, otherwise
   * change cursor direction and exit early. */
  if (area_selector_maybe_change_resize_direction (self, direction))
    {
      area_selector_move_cursor_to_side (self, direction);
      return;
    }

  switch (direction)
    {
    case ST_DIR_LEFT:
      if (self->current_side == ST_DIR_LEFT)
        new_start_x -= increment;
      else if (self->current_side == ST_DIR_RIGHT)
        new_last_x -= increment;
      break;
    case ST_DIR_RIGHT:
      if (self->current_side == ST_DIR_LEFT)
        new_start_x += increment;
      else if (self->current_side == ST_DIR_RIGHT)
        new_last_x += increment;
      break;
    case ST_DIR_UP:
      if (self->current_side == ST_DIR_UP)
        new_start_y -= increment;
      else if (self->current_side == ST_DIR_DOWN)
        new_last_y -= increment;
      break;
    case ST_DIR_DOWN:
      if (self->current_side == ST_DIR_UP)
        new_start_y += increment;
      else if (self->current_side == ST_DIR_DOWN)
        new_last_y += increment;
      break;
    default:
      break;
    }

  /* Ensure new resized area does not go off the stage edge. */
  self->start_x = CLAMP (new_start_x, 0, width - 1);
  self->last_x = CLAMP (new_last_x, 0, width - 1);
  self->start_y = CLAMP (new_start_y, 0, height - 1);
  self->last_y = CLAMP (new_last_y, 0, height - 1);
  self->last_resize_direction = direction;

  area_selector_update_selection_rect (self);

  area_selector_move_cursor_to_side (self, self->current_side);
}

static void
on_pan_begin (ShellScreenshotAreaSelector *self)
{
  ClutterPanGesture *pan = CLUTTER_PAN_GESTURE (self->pan_gesture);
  graphene_point_t centroid;
  ClutterCursorType cursor;

  clutter_pan_gesture_get_centroid_abs (pan, &centroid);
  cursor = area_selector_compute_cursor_type (self, centroid.x, centroid.y);

  /* Clicking outside of the selection, or using the right mouse button,
   * or with Ctrl results in dragging a new selection from scratch. */
  if (cursor == CLUTTER_CURSOR_CROSSHAIR ||
      clutter_pan_gesture_get_button (pan) == CLUTTER_BUTTON_SECONDARY ||
      (clutter_pan_gesture_get_state (pan) & CLUTTER_CONTROL_MASK))
    {
      self->drag_cursor = CLUTTER_CURSOR_CROSSHAIR;
      clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), self->drag_cursor);

      self->last_x = self->start_x = floorf (centroid.x);
      self->last_y = self->start_y = floorf (centroid.y);

      area_selector_update_selection_rect (self);
    }
  else
    {
      /* This is a move or resize operation. */
      int left_x, top_y, width, height, right_x, bottom_y;
      float snap_x = centroid.x, snap_y = centroid.y;

      self->drag_cursor = cursor;

      area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
      right_x = left_x + width - 1;
      bottom_y = top_y + height - 1;

      switch (cursor)
        {
        case CLUTTER_CURSOR_NW_RESIZE:
          snap_x = left_x;
          snap_y = top_y;
          break;
        case CLUTTER_CURSOR_NE_RESIZE:
          snap_x = right_x;
          snap_y = top_y;
          break;
        case CLUTTER_CURSOR_SW_RESIZE:
          snap_x = left_x;
          snap_y = bottom_y;
          break;
        case CLUTTER_CURSOR_SE_RESIZE:
          snap_x = right_x;
          snap_y = bottom_y;
          break;
        case CLUTTER_CURSOR_N_RESIZE:
          snap_y = top_y;
          break;
        case CLUTTER_CURSOR_S_RESIZE:
          snap_y = bottom_y;
          break;
        case CLUTTER_CURSOR_W_RESIZE:
          snap_x = left_x;
          break;
        case CLUTTER_CURSOR_E_RESIZE:
          snap_x = right_x;
          break;
        default:
          break;
        }

      clutter_seat_warp_pointer (default_seat (), snap_x, snap_y);
      self->drag_start_x = snap_x;
      self->drag_start_y = snap_y;

      /* For moving, start X and Y are the top left corner, while
       * last X and Y are the bottom right corner. */
      if (cursor == CLUTTER_CURSOR_MOVE)
        {
          self->start_x = left_x;
          self->start_y = top_y;
          self->last_x = right_x;
          self->last_y = bottom_y;
        }

      /* Start X and Y are set to the stationary sides, while last X
       * and Y are set to the moving sides. */
      if (cursor == CLUTTER_CURSOR_NW_RESIZE || cursor == CLUTTER_CURSOR_W_RESIZE ||
          cursor == CLUTTER_CURSOR_SW_RESIZE)
        {
          self->start_x = right_x;
          self->last_x = left_x;
        }
      if (cursor == CLUTTER_CURSOR_NE_RESIZE || cursor == CLUTTER_CURSOR_E_RESIZE ||
          cursor == CLUTTER_CURSOR_SE_RESIZE)
        {
          self->start_x = left_x;
          self->last_x = right_x;
        }
      if (cursor == CLUTTER_CURSOR_NW_RESIZE || cursor == CLUTTER_CURSOR_N_RESIZE ||
          cursor == CLUTTER_CURSOR_NE_RESIZE)
        {
          self->start_y = bottom_y;
          self->last_y = top_y;
        }
      if (cursor == CLUTTER_CURSOR_SW_RESIZE || cursor == CLUTTER_CURSOR_S_RESIZE ||
          cursor == CLUTTER_CURSOR_SE_RESIZE)
        {
          self->start_y = top_y;
          self->last_y = bottom_y;
        }
    }

  g_clear_object (&self->drag_grab);
  self->drag_grab = clutter_stage_grab (shell_global_get_stage (shell_global_get ()), CLUTTER_ACTOR (self));
  g_signal_emit (self, selector_signals[DRAG_STARTED], 0);
}

static void
on_pan_end (ShellScreenshotAreaSelector *self)
{
  graphene_point_t centroid;

  area_selector_stop_drag (self);

  /* We might have finished creating a new selection, so we need to
   * update the cursor. */
  clutter_pan_gesture_get_centroid_abs (CLUTTER_PAN_GESTURE (self->pan_gesture), &centroid);
  area_selector_update_cursor (self, centroid.x, centroid.y);
}

static ClutterCursorType
swap_cursor (ClutterCursorType cursor,
             ClutterCursorType from_a, ClutterCursorType to_a,
             ClutterCursorType from_b, ClutterCursorType to_b,
             ClutterCursorType from_c, ClutterCursorType to_c)
{
  if (cursor == from_a)
    return to_a;
  if (cursor == from_b)
    return to_b;
  if (cursor == from_c)
    return to_c;
  return cursor;
}

static void
on_pan_update (ShellScreenshotAreaSelector *self)
{
  graphene_point_t centroid;
  int width = selector_width (self), height = selector_height (self);

  clutter_pan_gesture_get_centroid_abs (CLUTTER_PAN_GESTURE (self->pan_gesture), &centroid);

  if (self->drag_cursor == CLUTTER_CURSOR_CROSSHAIR)
    {
      self->last_x = floorf (centroid.x);
      self->last_y = floorf (centroid.y);
    }
  else
    {
      int dx = roundf (centroid.x - self->drag_start_x);
      int dy = roundf (centroid.y - self->drag_start_y);

      if (self->drag_cursor == CLUTTER_CURSOR_MOVE)
        {
          int x, y, sel_width, sel_height;
          int new_start_x = self->start_x + dx, new_start_y = self->start_y + dy;
          int new_last_x = self->last_x + dx, new_last_y = self->last_y + dy;
          int overshoot_x = 0, overshoot_y = 0;

          area_selector_get_geometry (self, &x, &y, &sel_width, &sel_height);

          /* Keep the size intact if we bumped into the stage edge. */
          if (new_start_x < 0)
            {
              overshoot_x = 0 - new_start_x;
              new_start_x = 0;
              new_last_x = new_start_x + (sel_width - 1);
            }
          else if (new_last_x > width - 1)
            {
              overshoot_x = (width - 1) - new_last_x;
              new_last_x = width - 1;
              new_start_x = new_last_x - (sel_width - 1);
            }

          if (new_start_y < 0)
            {
              overshoot_y = 0 - new_start_y;
              new_start_y = 0;
              new_last_y = new_start_y + (sel_height - 1);
            }
          else if (new_last_y > height - 1)
            {
              overshoot_y = (height - 1) - new_last_y;
              new_last_y = height - 1;
              new_start_y = new_last_y - (sel_height - 1);
            }

          /* Add the overshoot to the delta to create a "rubberbanding"
           * behavior of the pointer when dragging. */
          dx += overshoot_x;
          dy += overshoot_y;

          self->start_x = new_start_x;
          self->start_y = new_start_y;
          self->last_x = new_last_x;
          self->last_y = new_last_y;
        }
      else
        {
          if (self->drag_cursor == CLUTTER_CURSOR_W_RESIZE ||
              self->drag_cursor == CLUTTER_CURSOR_E_RESIZE)
            dy = 0;
          if (self->drag_cursor == CLUTTER_CURSOR_N_RESIZE ||
              self->drag_cursor == CLUTTER_CURSOR_S_RESIZE)
            dx = 0;

          /* Make sure last X and Y are clamped between 0 and size - 1,
           * while always preserving the cursor dragging position relative
           * to the selection rectangle. */
          self->last_x += dx;
          if (self->last_x >= width)
            {
              dx -= self->last_x - width + 1;
              self->last_x = width - 1;
            }
          else if (self->last_x < 0)
            {
              dx -= self->last_x;
              self->last_x = 0;
            }

          self->last_y += dy;
          if (self->last_y >= height)
            {
              dy -= self->last_y - height + 1;
              self->last_y = height - 1;
            }
          else if (self->last_y < 0)
            {
              dy -= self->last_y;
              self->last_y = 0;
            }

          /* If we drag the handle past a selection side, update which
           * handles are which. */
          if (self->last_x > self->start_x)
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_NW_RESIZE, CLUTTER_CURSOR_NE_RESIZE,
                                             CLUTTER_CURSOR_SW_RESIZE, CLUTTER_CURSOR_SE_RESIZE,
                                             CLUTTER_CURSOR_W_RESIZE, CLUTTER_CURSOR_E_RESIZE);
          else
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_NE_RESIZE, CLUTTER_CURSOR_NW_RESIZE,
                                             CLUTTER_CURSOR_SE_RESIZE, CLUTTER_CURSOR_SW_RESIZE,
                                             CLUTTER_CURSOR_E_RESIZE, CLUTTER_CURSOR_W_RESIZE);

          if (self->last_y > self->start_y)
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_NW_RESIZE, CLUTTER_CURSOR_SW_RESIZE,
                                             CLUTTER_CURSOR_NE_RESIZE, CLUTTER_CURSOR_SE_RESIZE,
                                             CLUTTER_CURSOR_N_RESIZE, CLUTTER_CURSOR_S_RESIZE);
          else
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_SW_RESIZE, CLUTTER_CURSOR_NW_RESIZE,
                                             CLUTTER_CURSOR_SE_RESIZE, CLUTTER_CURSOR_NE_RESIZE,
                                             CLUTTER_CURSOR_S_RESIZE, CLUTTER_CURSOR_N_RESIZE);

          clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), self->drag_cursor);
        }

      self->drag_start_x += dx;
      self->drag_start_y += dy;
    }

  area_selector_update_selection_rect (self);
}

static void
on_selector_motion (ClutterAction               *controller,
                    ClutterSprite               *sprite,
                    float                       x,
                    float                       y,
                    ShellScreenshotAreaSelector *self)
{
  if (clutter_gesture_get_state (CLUTTER_GESTURE (self->pan_gesture)) == CLUTTER_GESTURE_STATE_WAITING)
    area_selector_update_cursor (self, x, y);
}

static void
on_selector_leave (ShellScreenshotAreaSelector *self)
{
  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_INHERIT);
}

static void
on_handle_style_changed (StWidget                    *widget,
                         ShellScreenshotAreaSelector *self)
{
  self->handle_size = st_theme_node_get_width (st_widget_get_theme_node (widget));
  area_selector_update_selection_rect (self);
}

static void
on_selector_mapped (ShellScreenshotAreaSelector *self)
{
  int x, y;

  if (!clutter_actor_is_mapped (CLUTTER_ACTOR (self)))
    return;

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  area_selector_update_cursor (self, x, y);
}

static void
area_selector_destroy (ClutterActor *actor)
{
  ShellScreenshotAreaSelector *self = SHELL_AREA_SELECTOR (actor);

  if (self->drag_grab)
    {
      clutter_grab_dismiss (self->drag_grab);
      g_clear_object (&self->drag_grab);
    }

  CLUTTER_ACTOR_CLASS (area_selector_parent_class)->destroy (actor);
}

static void
area_selector_class_init (ShellScreenshotAreaSelectorClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = area_selector_destroy;

  selector_signals[DRAG_STARTED] =
    g_signal_new ("drag-started", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  selector_signals[DRAG_ENDED] =
    g_signal_new ("drag-ended", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static ClutterActor *
new_handle (ShellScreenshotAreaSelector *self)
{
  ClutterActor *handle = g_object_new (ST_TYPE_WIDGET,
                                       "style-class", "screenshot-ui-area-selector-handle",
                                       NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), handle);
  return handle;
}

static void
area_selector_init (ShellScreenshotAreaSelector *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterAction *motion;

  self->area_indicator = g_object_new (SHELL_TYPE_AREA_INDICATOR, NULL);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->area_indicator),
                                clutter_bind_constraint_new (actor, CLUTTER_BIND_ALL, 0));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->area_indicator));

  self->top_left_handle = new_handle (self);
  self->top_right_handle = new_handle (self);
  self->bottom_left_handle = new_handle (self);
  self->bottom_right_handle = new_handle (self);

  /* This will be updated before the first drawn frame. */
  self->handle_size = 0;
  g_signal_connect (self->top_left_handle, "style-changed",
                    G_CALLBACK (on_handle_style_changed), self);

  g_signal_connect (self, "notify::mapped", G_CALLBACK (on_selector_mapped), NULL);

  self->pan_gesture = clutter_pan_gesture_new ();
  clutter_pan_gesture_set_begin_threshold (CLUTTER_PAN_GESTURE (self->pan_gesture), 0);
  clutter_pan_gesture_set_required_button (CLUTTER_PAN_GESTURE (self->pan_gesture), 0);
  g_signal_connect_swapped (self->pan_gesture, "recognize", G_CALLBACK (on_pan_begin), self);
  g_signal_connect_swapped (self->pan_gesture, "pan-update", G_CALLBACK (on_pan_update), self);
  g_signal_connect_swapped (self->pan_gesture, "end", G_CALLBACK (on_pan_end), self);
  clutter_actor_add_action (actor, self->pan_gesture);

  motion = clutter_motion_controller_new ();
  g_signal_connect (motion, "motion", G_CALLBACK (on_selector_motion), self);
  g_signal_connect_swapped (motion, "leave", G_CALLBACK (on_selector_leave), self);
  clutter_actor_add_action (actor, motion);

  /* Initialize area to out of bounds so reset() below resets it. */
  self->start_x = -1;
  self->start_y = 0;
  self->last_x = 0;
  self->last_y = 0;

  area_selector_reset (self);
}

/* ---------------------------------------------------------------------- */
/* WindowContent: a window's picture with a border and maybe the pointer  */

#define SHELL_TYPE_WINDOW_CONTENT (window_content_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotWindowContent, window_content, SHELL, WINDOW_CONTENT, ClutterActor)

struct _ShellScreenshotWindowContent
{
  ClutterActor parent_instance;

  MtkRectangle bounding_box;
  MtkRectangle buffer_rect;
  float buffer_scale;

  ClutterActor *actor;
  ClutterActor *border;
  float border_size;

  ClutterActor *cursor;
  graphene_point_t cursor_point;
  float cursor_scale;
  gboolean should_show_cursor;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotWindowContent, window_content, CLUTTER_TYPE_ACTOR)

static void
window_content_allocate (ClutterActor          *actor,
                         const ClutterActorBox *box)
{
  ShellScreenshotWindowContent *self = SHELL_WINDOW_CONTENT (actor);
  ClutterActorBox border_box, actor_box, cursor_box;
  float x_scale, y_scale, window_w = 0, window_h = 0;

  clutter_actor_set_allocation (actor, box);

  /* Border goes around the window. */
  border_box.x1 = -self->border_size;
  border_box.y1 = -self->border_size;
  border_box.x2 = clutter_actor_box_get_width (box) + self->border_size;
  border_box.y2 = clutter_actor_box_get_height (box) + self->border_size;
  clutter_actor_allocate (self->border, &border_box);

  /* box should contain bounding_box worth of window. Compute origin and
   * size for the actor box to satisfy that. */
  x_scale = clutter_actor_box_get_width (box) / self->bounding_box.width;
  y_scale = clutter_actor_box_get_height (box) / self->bounding_box.height;

  if (clutter_actor_get_content (self->actor))
    clutter_content_get_preferred_size (clutter_actor_get_content (self->actor),
                                        &window_w, &window_h);

  actor_box.x1 = (self->buffer_rect.x - self->bounding_box.x) * x_scale;
  actor_box.y1 = (self->buffer_rect.y - self->bounding_box.y) * y_scale;
  actor_box.x2 = actor_box.x1 + window_w * x_scale / self->buffer_scale;
  actor_box.y2 = actor_box.y1 + window_h * y_scale / self->buffer_scale;
  clutter_actor_allocate (self->actor, &actor_box);

  /* Allocate the cursor if we have one. */
  if (self->cursor)
    {
      float w, h;

      clutter_actor_get_preferred_size (self->cursor, NULL, NULL, &w, &h);
      w *= self->cursor_scale;
      h *= self->cursor_scale;

      cursor_box.x1 = self->cursor_point.x * x_scale;
      cursor_box.y1 = self->cursor_point.y * y_scale;
      cursor_box.x2 = (self->cursor_point.x + w) * x_scale;
      cursor_box.y2 = (self->cursor_point.y + h) * y_scale;
      clutter_actor_allocate (self->cursor, &cursor_box);
    }
}

static void
on_border_style_changed (StWidget                     *border,
                         ShellScreenshotWindowContent *self)
{
  self->border_size = st_theme_node_get_border_width (st_widget_get_theme_node (border),
                                                      ST_SIDE_TOP);
}

static void
window_content_destroy (ClutterActor *actor)
{
  ShellScreenshotWindowContent *self = SHELL_WINDOW_CONTENT (actor);

  g_clear_pointer (&self->actor, clutter_actor_destroy);
  g_clear_pointer (&self->border, clutter_actor_destroy);
  g_clear_pointer (&self->cursor, clutter_actor_destroy);

  CLUTTER_ACTOR_CLASS (window_content_parent_class)->destroy (actor);
}

static void
window_content_class_init (ShellScreenshotWindowContentClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->allocate = window_content_allocate;
  actor_class->destroy = window_content_destroy;
}

static void
window_content_init (ShellScreenshotWindowContent *self)
{
}

static ShellScreenshotWindowContent *
window_content_new (MetaWindowActor *window_actor)
{
  ShellScreenshotWindowContent *self = g_object_new (SHELL_TYPE_WINDOW_CONTENT,
                                      "x-expand", TRUE,
                                      "y-expand", TRUE,
                                      NULL);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  g_autoptr (ClutterContent) content = NULL;
  g_autoptr (GError) error = NULL;
  ClutterActor *check;

  meta_window_get_frame_rect (window, &self->bounding_box);
  meta_window_get_buffer_rect (window, &self->buffer_rect);
  self->buffer_scale = clutter_actor_get_resource_scale (CLUTTER_ACTOR (window_actor));

  content = meta_window_actor_paint_to_content (window_actor, NULL, &error);
  if (!content)
    g_warning ("Could not paint window for the screenshot UI: %s", error->message);
  self->actor = g_object_new (CLUTTER_TYPE_ACTOR, "content", content, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->actor);

  check = g_object_new (ST_TYPE_ICON,
                        "icon-name", "object-select-symbolic",
                        "style-class", "screenshot-ui-window-selector-check",
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  self->border = g_object_new (ST_TYPE_BIN,
                               "style-class", "screenshot-ui-window-selector-window-border",
                               "child", check,
                               NULL);
  g_signal_connect (self->border, "style-changed", G_CALLBACK (on_border_style_changed), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->border);

  self->should_show_cursor = meta_window_has_pointer (window);

  return self;
}

static void
window_content_add_cursor_texture (ShellScreenshotWindowContent *self,
                                   ClutterContent               *content,
                                   const graphene_point_t       *point,
                                   float                        scale)
{
  if (!self->should_show_cursor)
    return;

  self->cursor = g_object_new (ST_TYPE_WIDGET,
                               "content", content,
                               "request-mode", CLUTTER_REQUEST_CONTENT_SIZE,
                               NULL);
  self->cursor_point.x = point->x - self->bounding_box.x;
  self->cursor_point.y = point->y - self->bounding_box.y;
  self->cursor_scale = scale;

  clutter_actor_insert_child_below (CLUTTER_ACTOR (self), self->cursor, self->border);
}

/* ---------------------------------------------------------------------- */
/* WindowSelectorLayout: the overview's window grid, for one monitor      */

#define SHELL_TYPE_WINDOW_SELECTOR_LAYOUT (window_selector_layout_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotWindowSelectorLayout, window_selector_layout,
                      SHELL, WINDOW_SELECTOR_LAYOUT, ClutterLayoutManager)

struct _ShellScreenshotWindowSelectorLayout
{
  ClutterLayoutManager parent_instance;

  int monitor_index;
  float spacing;
  ClutterActor *container;
  GPtrArray *windows;         /* StButton, children of container */

  MtkRectangle workarea;
  gulong workareas_changed_id;

  ShellWindowLayout *layout;
  GArray *window_slots;       /* ShellLayoutSlot */
  gboolean have_last_box;
  ClutterActorBox last_box;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotWindowSelectorLayout, window_selector_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void
window_selector_layout_update_workarea (ShellScreenshotWindowSelectorLayout *self)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *workspace = meta_workspace_manager_get_active_workspace (manager);

  if (self->monitor_index < meta_display_get_n_monitors (display ()))
    meta_workspace_get_work_area_for_monitor (workspace, self->monitor_index, &self->workarea);
}

static void
on_workareas_changed (ShellScreenshotWindowSelectorLayout *self)
{
  window_selector_layout_update_workarea (self);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
window_selector_layout_set_container (ClutterLayoutManager *manager,
                                      ClutterActor         *container)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);

  self->container = container;

  if (container && !self->workareas_changed_id)
    {
      window_selector_layout_update_workarea (self);
      self->workareas_changed_id =
        g_signal_connect_swapped (display (), "workareas-changed",
                                  G_CALLBACK (on_workareas_changed), self);
    }
  else if (!container && self->workareas_changed_id)
    {
      g_clear_signal_handler (&self->workareas_changed_id, display ());
    }

  CLUTTER_LAYOUT_MANAGER_CLASS (window_selector_layout_parent_class)->set_container (manager,
                                                                                    container);
}

static void
get_adjusted_workarea (ShellScreenshotWindowSelectorLayout *self,
                       ClutterActor                        *container,
                       float                               *width,
                       float                               *height)
{
  *width = self->workarea.width;
  *height = self->workarea.height;

  if (ST_IS_WIDGET (container))
    {
      StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (container));

      *width -= st_theme_node_get_horizontal_padding (node);
      *height -= st_theme_node_get_vertical_padding (node);
    }
}

static void
window_selector_layout_get_preferred_width (ClutterLayoutManager *manager,
                                            ClutterActor         *container,
                                            float                 for_height,
                                            float                *min_width,
                                            float                *nat_width)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);
  float width, height;

  get_adjusted_workarea (self, container, &width, &height);

  *min_width = 0;
  if (for_height < 0 || height <= 0)
    *nat_width = width;
  else
    *nat_width = for_height * (width / height);
}

static void
window_selector_layout_get_preferred_height (ClutterLayoutManager *manager,
                                             ClutterActor         *container,
                                             float                 for_width,
                                             float                *min_height,
                                             float                *nat_height)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);
  float width, height;

  get_adjusted_workarea (self, container, &width, &height);

  *min_height = 0;
  if (for_width < 0 || width <= 0)
    *nat_height = height;
  else
    *nat_height = for_width / (width / height);
}

static ShellScreenshotWindowContent *
selector_window_get_content (ClutterActor *window)
{
  return SHELL_WINDOW_CONTENT (st_bin_get_child (ST_BIN (window)));
}

static void
window_selector_layout_create_best_layout (ShellScreenshotWindowSelectorLayout *self)
{
  g_autofree ShellLayoutWindow *windows = g_new0 (ShellLayoutWindow, self->windows->len);
  graphene_rect_t area = GRAPHENE_RECT_INIT (self->workarea.x, self->workarea.y,
                                             self->workarea.width, self->workarea.height);
  MtkRectangle monitor = { 0 };

  if (self->monitor_index < meta_display_get_n_monitors (display ()))
    meta_display_get_monitor_geometry (display (), self->monitor_index, &monitor);

  for (guint i = 0; i < self->windows->len; i++)
    {
      ClutterActor *window = g_ptr_array_index (self->windows, i);
      ShellScreenshotWindowContent *content = selector_window_get_content (window);

      windows[i].bounding_box = GRAPHENE_RECT_INIT (content->bounding_box.x,
                                                    content->bounding_box.y,
                                                    content->bounding_box.width,
                                                    content->bounding_box.height);
      windows[i].data = window;
    }

  g_clear_pointer (&self->layout, shell_window_layout_free);
  self->layout = shell_window_layout_new_best (windows, self->windows->len,
                                               MAX (monitor.height, 1),
                                               self->spacing, self->spacing, &area);
}

static void
window_selector_layout_allocate (ClutterLayoutManager  *manager,
                                 ClutterActor          *container,
                                 const ClutterActorBox *box)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);
  ClutterActorBox container_box;
  gboolean layout_changed = FALSE, allocation_changed;

  clutter_actor_get_allocation_box (container, &container_box);
  allocation_changed = !self->have_last_box ||
                       !clutter_actor_box_equal (&self->last_box, &container_box);
  self->last_box = container_box;
  self->have_last_box = TRUE;

  if (!self->layout && self->windows->len > 0)
    {
      window_selector_layout_create_best_layout (self);
      layout_changed = TRUE;
    }

  if (self->layout && (layout_changed || allocation_changed))
    {
      ClutterActorBox avail = *box;
      MtkRectangle monitor;
      graphene_rect_t area;

      /* Keep the bottom inside the monitor. */
      if (self->monitor_index < meta_display_get_n_monitors (display ()))
        {
          graphene_point3d_t bottom = GRAPHENE_POINT3D_INIT (0, avail.y2, 0), transformed;
          float bottom_free_space;

          meta_display_get_monitor_geometry (display (), self->monitor_index, &monitor);
          clutter_actor_apply_transform_to_point (container, &bottom, &transformed);
          bottom_free_space = (monitor.y + monitor.height) - transformed.y;
          if (bottom_free_space < 0)
            avail.y2 += bottom_free_space;
        }

      area = GRAPHENE_RECT_INIT ((int) avail.x1, (int) avail.y1,
                                 (int) clutter_actor_box_get_width (&avail),
                                 (int) clutter_actor_box_get_height (&avail));
      g_clear_pointer (&self->window_slots, g_array_unref);
      self->window_slots = shell_window_layout_get_slots (self->layout, &area);
    }

  for (guint i = 0; self->window_slots && i < self->window_slots->len; i++)
    {
      ShellLayoutSlot *slot = &g_array_index (self->window_slots, ShellLayoutSlot, i);
      ClutterActorBox child_box = { slot->x, slot->y, slot->x + slot->width, slot->y + slot->height };

      clutter_actor_allocate (slot->data, &child_box);
    }
}

static void
window_selector_layout_add_window (ShellScreenshotWindowSelectorLayout *self,
                                   ClutterActor                        *window)
{
  if (g_ptr_array_find (self->windows, window, NULL))
    return;

  g_ptr_array_add (self->windows, window);
  clutter_actor_add_child (self->container, window);

  g_clear_pointer (&self->layout, shell_window_layout_free);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
window_selector_layout_reset (ShellScreenshotWindowSelectorLayout *self)
{
  g_autoptr (GPtrArray) windows = g_steal_pointer (&self->windows);

  self->windows = g_ptr_array_new ();
  for (guint i = 0; i < windows->len; i++)
    clutter_actor_destroy (g_ptr_array_index (windows, i));

  g_clear_pointer (&self->window_slots, g_array_unref);
  g_clear_pointer (&self->layout, shell_window_layout_free);
}

static void
window_selector_layout_finalize (GObject *object)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (object);

  if (self->workareas_changed_id)
    g_clear_signal_handler (&self->workareas_changed_id, display ());
  g_ptr_array_unref (self->windows);
  g_clear_pointer (&self->window_slots, g_array_unref);
  g_clear_pointer (&self->layout, shell_window_layout_free);

  G_OBJECT_CLASS (window_selector_layout_parent_class)->finalize (object);
}

static void
window_selector_layout_class_init (ShellScreenshotWindowSelectorLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = window_selector_layout_finalize;
  layout_class->set_container = window_selector_layout_set_container;
  layout_class->get_preferred_width = window_selector_layout_get_preferred_width;
  layout_class->get_preferred_height = window_selector_layout_get_preferred_height;
  layout_class->allocate = window_selector_layout_allocate;
}

static void
window_selector_layout_init (ShellScreenshotWindowSelectorLayout *self)
{
  self->windows = g_ptr_array_new ();
  self->spacing = 20;
}

/* ---------------------------------------------------------------------- */
/* WindowSelector: the windows of one monitor to pick from                */

#define SHELL_TYPE_WINDOW_SELECTOR (window_selector_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotWindowSelector, window_selector, SHELL, WINDOW_SELECTOR, StWidget)

struct _ShellScreenshotWindowSelector
{
  StWidget parent_instance;

  int monitor_index;
  ShellScreenshotWindowSelectorLayout *layout;
  ClutterActor *container;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotWindowSelector, window_selector, ST_TYPE_WIDGET)

static void
window_selector_class_init (ShellScreenshotWindowSelectorClass *klass)
{
}

static void
window_selector_init (ShellScreenshotWindowSelector *self)
{
}

static void
on_window_key_focus_in (StButton *window)
{
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (shell_screenshot_ui_get_default ()));
  st_button_set_checked (window, TRUE);
}

static ShellScreenshotWindowSelector *
window_selector_new (int      monitor_index,
                     gboolean visible)
{
  ShellScreenshotWindowSelector *self = g_object_new (SHELL_TYPE_WINDOW_SELECTOR,
                                       "style-class", "screenshot-ui-window-selector",
                                       "x-expand", TRUE,
                                       "y-expand", TRUE,
                                       "visible", visible,
                                       "layout-manager", clutter_bin_layout_new (),
                                       NULL);

  self->monitor_index = monitor_index;
  self->layout = g_object_new (SHELL_TYPE_WINDOW_SELECTOR_LAYOUT, NULL);
  self->layout->monitor_index = monitor_index;

  /* Window screenshots */
  self->container = g_object_new (ST_TYPE_WIDGET,
                                  "style-class", "screenshot-ui-window-selector-window-container",
                                  "x-expand", TRUE,
                                  "y-expand", TRUE,
                                  "layout-manager", self->layout,
                                  NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->container);

  return self;
}

static void
window_selector_capture (ShellScreenshotWindowSelector *self)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *active = meta_workspace_manager_get_active_workspace (manager);
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindowActor *actor = l->data;
      MetaWindow *window = meta_window_actor_get_meta_window (actor);
      StButton *widget;

      if (meta_window_is_override_redirect (window) ||
          !meta_window_located_on_workspace (window, active) ||
          meta_window_get_monitor (window) != self->monitor_index)
        continue;

      widget = g_object_new (ST_TYPE_BUTTON,
                             "style-class", "screenshot-ui-window-selector-window",
                             "reactive", TRUE,
                             "can-focus", TRUE,
                             "toggle-mode", TRUE,
                             "child", window_content_new (actor),
                             NULL);
      g_signal_connect (widget, "key-focus-in", G_CALLBACK (on_window_key_focus_in), NULL);

      if (meta_window_has_focus (window))
        {
          st_button_set_checked (widget, TRUE);
          st_button_set_toggle_mode (widget, FALSE);
        }

      window_selector_layout_add_window (self->layout, CLUTTER_ACTOR (widget));
    }
}

static void
window_selector_reset (ShellScreenshotWindowSelector *self)
{
  window_selector_layout_reset (self->layout);
}

static GPtrArray *
window_selector_get_windows (ShellScreenshotWindowSelector *self)
{
  return self->layout->windows;
}

/* ---------------------------------------------------------------------- */
/* ShellScreenshotUI                                                      */

typedef enum
{
  SCREENCAST_PHASE_STARTUP,
  SCREENCAST_PHASE_RECORDING,
} ScreencastPhase;

struct _ShellScreenshotUI
{
  StWidget parent_instance;

  ClutterActor *screenshot_ui_group;

  gboolean screencast_in_progress;
  gboolean screencast_supported;
  gboolean screencast_starting;
  char *screencast_path;
  ShellScreenshotUIMode current_mode;
  GDBusProxy *screencast_proxy;
  GCancellable *cancellable;

  ClutterActor *stage_screenshot_container;
  ShellScreenshotAreaIndicator *screencast_area_indicator;
  ClutterActor *stage_screenshot;
  ClutterActor *cursor;
  float scale;
  float cursor_scale;

  gboolean opening_in_progress;
  ClutterGrab *grab;
  ShellScreenshot *shooter;

  ShellScreenshotAreaSelector *area_selector;
  ClutterActor *primary_monitor_bin;
  ClutterActor *panel;
  StButton *close_button;
  ClutterConstraint *close_button_x_align;

  StButton *selection_button;
  StButton *screen_button;
  StButton *window_button;
  StButton *shot_button;
  StButton *cast_button;
  StButton *capture_button;
  StButton *show_pointer_button;

  GPtrArray *monitor_bins;
  GPtrArray *window_selectors;
  GPtrArray *screen_selectors;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotUI, shell_screenshot_ui, ST_TYPE_WIDGET)

enum { PROP_0, PROP_SCREENCAST_IN_PROGRESS, N_UI_PROPS };
static GParamSpec *ui_props[N_UI_PROPS];

enum { SCREENSHOT_TAKEN, CLOSED, N_UI_SIGNALS };
static guint ui_signals[N_UI_SIGNALS];

static ShellScreenshotUI *default_ui = NULL;

static void screenshot_ui_start_screencast (ShellScreenshotUI *self, int n_retries);

static GPtrArray *
screenshot_ui_all_windows (ShellScreenshotUI *self)
{
  GPtrArray *windows = g_ptr_array_new ();

  for (guint i = 0; i < self->window_selectors->len; i++)
    {
      GPtrArray *selector_windows =
        window_selector_get_windows (g_ptr_array_index (self->window_selectors, i));

      g_ptr_array_extend (windows, selector_windows, NULL, NULL);
    }

  return windows;
}

static StButton *
screenshot_ui_checked_window (ShellScreenshotUI *self)
{
  g_autoptr (GPtrArray) windows = screenshot_ui_all_windows (self);

  for (guint i = 0; i < windows->len; i++)
    {
      if (st_button_get_checked (g_ptr_array_index (windows, i)))
        return g_ptr_array_index (windows, i);
    }

  return NULL;
}

static int
screenshot_ui_checked_screen_index (ShellScreenshotUI *self)
{
  for (guint i = 0; i < self->screen_selectors->len; i++)
    {
      if (st_button_get_checked (g_ptr_array_index (self->screen_selectors, i)))
        return i;
    }

  return -1;
}

static void
screenshot_ui_set_screencast_in_progress (ShellScreenshotUI *self,
                                          gboolean           in_progress)
{
  if (self->screencast_in_progress == in_progress)
    return;

  self->screencast_in_progress = in_progress;
  g_object_notify_by_pspec (G_OBJECT (self), ui_props[PROP_SCREENCAST_IN_PROGRESS]);
}

static void
screenshot_ui_sync_cast_button (ShellScreenshotUI *self)
{
  gboolean visible = self->screencast_supported;
  gboolean reactive = visible &&
                      self->current_mode != SHELL_SCREENSHOT_UI_MODE_SCREENSHOT_ONLY &&
                      shell_session_mode_get_allow_screencast (shell_session_mode_get_default ());

  shell_actor_set_visible (CLUTTER_ACTOR (self->cast_button), visible);
  clutter_actor_set_reactive (CLUTTER_ACTOR (self->cast_button), reactive);
}

static void
screenshot_ui_sync_window_button_sensitivity (ShellScreenshotUI *self)
{
  g_autoptr (GPtrArray) windows = screenshot_ui_all_windows (self);

  clutter_actor_set_reactive (CLUTTER_ACTOR (self->window_button),
                              shell_session_mode_get_has_windows (shell_session_mode_get_default ()) &&
                              windows->len > 0 &&
                              !st_button_get_checked (self->cast_button));
}

static void
screenshot_ui_refresh_button_layout (ShellScreenshotUI *self)
{
  MetaButtonLayout layout;
  gboolean close_on_left = FALSE;

  meta_prefs_get_button_layout (&layout);
  for (int i = 0; i < MAX_BUTTONS_PER_CORNER; i++)
    {
      if (layout.left_buttons[i] == META_BUTTON_FUNCTION_LAST)
        break;
      if (layout.left_buttons[i] == META_BUTTON_FUNCTION_CLOSE)
        close_on_left = TRUE;
    }

  st_widget_remove_style_class_name (ST_WIDGET (self->close_button), "left");
  st_widget_remove_style_class_name (ST_WIDGET (self->close_button), "right");

  if (close_on_left)
    {
      st_widget_add_style_class_name (ST_WIDGET (self->close_button), "left");
      clutter_align_constraint_set_factor (CLUTTER_ALIGN_CONSTRAINT (self->close_button_x_align), 0);
    }
  else
    {
      st_widget_add_style_class_name (ST_WIDGET (self->close_button), "right");
      clutter_align_constraint_set_factor (CLUTTER_ALIGN_CONSTRAINT (self->close_button_x_align), 1);
    }
}

static void
on_screen_key_focus_in (StButton          *selector,
                        ShellScreenshotUI *self)
{
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (self));
  st_button_set_checked (selector, TRUE);
}

static void
radio_checked (StButton  *button,
               GPtrArray *group)
{
  if (!st_button_get_checked (button))
    return;

  st_button_set_toggle_mode (button, FALSE);

  for (guint i = 0; i < group->len; i++)
    {
      StButton *other = g_ptr_array_index (group, i);

      if (other == button)
        continue;

      st_button_set_toggle_mode (other, TRUE);
      st_button_set_checked (other, FALSE);
    }
}

static void
on_screen_selector_checked (StButton          *selector,
                            GParamSpec        *pspec,
                            ShellScreenshotUI *self)
{
  radio_checked (selector, self->screen_selectors);
}

static void
screenshot_ui_rebuild_monitor_bins (ShellScreenshotUI *self)
{
  int n_monitors = meta_display_get_n_monitors (display ());
  int primary = meta_display_get_primary_monitor (display ());

  for (guint i = 0; i < self->monitor_bins->len; i++)
    clutter_actor_destroy (g_ptr_array_index (self->monitor_bins, i));

  g_ptr_array_set_size (self->monitor_bins, 0);
  g_ptr_array_set_size (self->window_selectors, 0);
  g_ptr_array_set_size (self->screen_selectors, 0);

  for (int i = 0; i < n_monitors; i++)
    {
      ClutterActor *bin;
      ClutterConstraint *constraint;
      ShellScreenshotWindowSelector *window_selector;
      StButton *screen_selector;

      bin = g_object_new (ST_TYPE_WIDGET, "layout-manager", clutter_bin_layout_new (), NULL);
      constraint = shell_monitor_constraint_new ();
      g_object_set (constraint, "index", i, NULL);
      clutter_actor_add_constraint (bin, constraint);
      clutter_actor_insert_child_below (CLUTTER_ACTOR (self), bin, self->primary_monitor_bin);
      g_ptr_array_add (self->monitor_bins, bin);

      window_selector = window_selector_new (i, st_button_get_checked (self->window_button));
      if (i == primary)
        st_widget_add_style_pseudo_class (ST_WIDGET (window_selector), "primary-monitor");
      clutter_actor_add_child (bin, CLUTTER_ACTOR (window_selector));
      g_ptr_array_add (self->window_selectors, window_selector);

      screen_selector = g_object_new (ST_TYPE_BUTTON,
                                      "style-class", "screenshot-ui-screen-selector",
                                      "x-expand", TRUE,
                                      "y-expand", TRUE,
                                      "visible", st_button_get_checked (self->screen_button),
                                      "reactive", TRUE,
                                      "can-focus", TRUE,
                                      "toggle-mode", TRUE,
                                      NULL);
      g_signal_connect_object (screen_selector, "key-focus-in",
                               G_CALLBACK (on_screen_key_focus_in), self, 0);
      g_signal_connect_object (screen_selector, "notify::checked",
                               G_CALLBACK (on_screen_selector_checked), self, 0);
      clutter_actor_add_child (bin, CLUTTER_ACTOR (screen_selector));
      g_ptr_array_add (self->screen_selectors, screen_selector);
    }

  if (primary >= 0 && primary < (int) self->screen_selectors->len)
    st_button_set_checked (g_ptr_array_index (self->screen_selectors, primary), TRUE);
}

static void
ease_in (ClutterActor *actor)
{
  clutter_actor_show (actor);
  clutter_actor_remove_all_transitions (actor);
  shell_ease_opacity (actor, 255, 200, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
ease_out (ClutterActor *actor)
{
  clutter_actor_remove_all_transitions (actor);
  shell_ease_opacity (actor, 0, 200, CLUTTER_EASE_OUT_QUAD, shell_ease_hide_actor, NULL);
}

static void
on_opened (ClutterActor *actor,
           gboolean      finished,
           gpointer      user_data)
{
  ShellScreenshotUI *self = SHELL_SCREENSHOT_UI (actor);
  ClutterActor *container = self->stage_screenshot_container;

  if (!finished)
    return;

  g_object_ref (container);
  clutter_actor_remove_child (clutter_actor_get_parent (container), container);
  clutter_actor_insert_child_at_index (actor, container, 0);
  g_object_unref (container);
}

static void
screenshot_ui_finish_closing (ShellScreenshotUI *self)
{
  ClutterActor *container = self->stage_screenshot_container;

  clutter_actor_hide (CLUTTER_ACTOR (self));

  g_clear_object (&self->shooter);

  /* Switch back to screenshot mode. */
  st_button_set_checked (self->shot_button, TRUE);

  g_object_ref (container);
  clutter_actor_remove_child (clutter_actor_get_parent (container), container);
  clutter_actor_insert_child_at_index (self->screenshot_ui_group, container, 0);
  g_object_unref (container);
  clutter_actor_hide (container);

  clutter_actor_set_content (self->stage_screenshot, NULL);
  clutter_actor_set_content (self->cursor, NULL);

  area_selector_reset (self->area_selector);
  for (guint i = 0; i < self->window_selectors->len; i++)
    window_selector_reset (g_ptr_array_index (self->window_selectors, i));

  g_signal_emit (self, ui_signals[CLOSED], 0);
}

static void
on_closed (ClutterActor *actor,
           gboolean      finished,
           gpointer      user_data)
{
  if (finished)
    screenshot_ui_finish_closing (SHELL_SCREENSHOT_UI (actor));
}

/**
 * shell_screenshot_ui_close:
 * @self: a #ShellScreenshotUI
 * @instantly: whether to skip the fade-out
 */
void
shell_screenshot_ui_close (ShellScreenshotUI *self,
                           gboolean           instantly)
{
  g_return_if_fail (SHELL_IS_SCREENSHOT_UI (self));

  if (self->grab)
    {
      shell_global_pop_modal (shell_global_get (), self->grab);
      self->grab = NULL;
    }

  if (instantly)
    {
      screenshot_ui_finish_closing (self);
      return;
    }

  clutter_actor_remove_all_transitions (CLUTTER_ACTOR (self));
  shell_ease_opacity (CLUTTER_ACTOR (self), 0, 200, CLUTTER_EASE_OUT_QUAD, on_closed, NULL);
}

static void
screenshot_ui_open_finish (ShellScreenshotUI *self)
{
  ClutterActor *group = self->screenshot_ui_group;

  /* Get rid of any popup menus; they are captured on the screenshot
   * anyway. This needs to happen before the grab as closing menus pops
   * their grabs. */
  g_signal_emit_by_name (shell_global_get (), "system-modal-opened");

  clutter_actor_set_child_above_sibling (clutter_actor_get_parent (group), group, NULL);

  if (!self->grab)
    self->grab = shell_global_push_modal (shell_global_get (), CLUTTER_ACTOR (self), SHELL_ACTION_MODE_POPUP);

  screenshot_ui_refresh_button_layout (self);

  clutter_actor_remove_all_transitions (CLUTTER_ACTOR (self));
  clutter_actor_show (CLUTTER_ACTOR (self));
  shell_ease_opacity (CLUTTER_ACTOR (self), 255, 200, CLUTTER_EASE_OUT_QUAD, on_opened, NULL);
}

static void
on_window_checked (StButton          *window,
                   GParamSpec        *pspec,
                   ShellScreenshotUI *self)
{
  g_autoptr (GPtrArray) windows = screenshot_ui_all_windows (self);

  radio_checked (window, windows);
}

static void
on_stage_captured (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  g_autoptr (ShellScreenshotUI) self = user_data;
  g_autoptr (ClutterContent) content = NULL;
  g_autoptr (ClutterContent) cursor_content = NULL;
  g_autoptr (GError) error = NULL;
  graphene_point_t cursor_point;
  float scale, cursor_scale;

  self->opening_in_progress = FALSE;

  content = shell_screenshot_screenshot_stage_to_content_finish (SHELL_SCREENSHOT (source), result,
                                                                 &scale, &cursor_content,
                                                                 &cursor_point, &cursor_scale,
                                                                 &error);
  if (!content)
    {
      g_message ("Error capturing screenshot: %s", error->message);
    }
  else
    {
      clutter_actor_set_content (self->stage_screenshot, content);
      self->scale = scale;

      if (cursor_content)
        {
          g_autoptr (GPtrArray) windows = screenshot_ui_all_windows (self);
          float w = 0, h = 0;

          clutter_actor_set_content (self->cursor, cursor_content);
          clutter_actor_set_position (self->cursor, cursor_point.x, cursor_point.y);
          clutter_content_get_preferred_size (cursor_content, &w, &h);
          clutter_actor_set_size (self->cursor, w * cursor_scale, h * cursor_scale);
          self->cursor_scale = cursor_scale;

          for (guint i = 0; i < windows->len; i++)
            {
              ShellScreenshotWindowContent *window = selector_window_get_content (g_ptr_array_index (windows, i));

              window_content_add_cursor_texture (window, cursor_content, &cursor_point, cursor_scale);
              if (window->cursor)
                shell_actor_set_visible (window->cursor,
                                           st_button_get_checked (self->show_pointer_button));
            }
        }

      clutter_actor_show (self->stage_screenshot_container);
    }

  screenshot_ui_open_finish (self);
}

/**
 * shell_screenshot_ui_open:
 * @self: a #ShellScreenshotUI
 * @mode: what to start on
 */
void
shell_screenshot_ui_open (ShellScreenshotUI     *self,
                          ShellScreenshotUIMode  mode)
{
  g_return_if_fail (SHELL_IS_SCREENSHOT_UI (self));

  if (self->opening_in_progress || self->screencast_in_progress)
    return;

  if (mode == SHELL_SCREENSHOT_UI_MODE_SCREENCAST && !self->screencast_supported)
    return;

  self->current_mode = mode;
  st_button_set_checked (self->cast_button, mode == SHELL_SCREENSHOT_UI_MODE_SCREENCAST);
  screenshot_ui_sync_cast_button (self);

  if (!clutter_actor_is_visible (CLUTTER_ACTOR (self)))
    {
      g_autoptr (GPtrArray) windows = NULL;

      /* Opening from completely closed (rather than back from closing). */
      for (guint i = 0; i < self->window_selectors->len; i++)
        window_selector_capture (g_ptr_array_index (self->window_selectors, i));

      windows = screenshot_ui_all_windows (self);
      for (guint i = 0; i < windows->len; i++)
        g_signal_connect_object (g_ptr_array_index (windows, i), "notify::checked",
                                 G_CALLBACK (on_window_checked), self, 0);

      screenshot_ui_sync_window_button_sensitivity (self);
      if (!clutter_actor_get_reactive (CLUTTER_ACTOR (self->window_button)))
        st_button_set_checked (self->selection_button, TRUE);

      g_set_object (&self->shooter, shell_screenshot_new ());
      g_object_unref (self->shooter);

      self->opening_in_progress = TRUE;
      shell_screenshot_screenshot_stage_to_content (self->shooter, on_stage_captured,
                                                    g_object_ref (self));
      return;
    }

  screenshot_ui_open_finish (self);
}

static void
on_selection_button_toggled (ShellScreenshotUI *self)
{
  ClutterActor *selector = CLUTTER_ACTOR (self->area_selector);

  if (st_button_get_checked (self->selection_button))
    {
      st_button_set_toggle_mode (self->selection_button, FALSE);
      st_button_set_checked (self->window_button, FALSE);
      st_button_set_checked (self->screen_button, FALSE);

      clutter_actor_set_reactive (selector, TRUE);
      ease_in (selector);
    }
  else
    {
      st_button_set_toggle_mode (self->selection_button, TRUE);

      area_selector_stop_drag (self->area_selector);
      clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_INHERIT);

      clutter_actor_set_reactive (selector, FALSE);
      ease_out (selector);
    }
}

static void
ease_group (GPtrArray *group,
            gboolean   in)
{
  for (guint i = 0; i < group->len; i++)
    {
      if (in)
        ease_in (g_ptr_array_index (group, i));
      else
        ease_out (g_ptr_array_index (group, i));
    }
}

static void
on_screen_button_toggled (ShellScreenshotUI *self)
{
  if (st_button_get_checked (self->screen_button))
    {
      st_button_set_toggle_mode (self->screen_button, FALSE);
      st_button_set_checked (self->selection_button, FALSE);
      st_button_set_checked (self->window_button, FALSE);
      ease_group (self->screen_selectors, TRUE);
    }
  else
    {
      st_button_set_toggle_mode (self->screen_button, TRUE);
      ease_group (self->screen_selectors, FALSE);
    }
}

static void
on_window_button_toggled (ShellScreenshotUI *self)
{
  if (st_button_get_checked (self->window_button))
    {
      st_button_set_toggle_mode (self->window_button, FALSE);
      st_button_set_checked (self->selection_button, FALSE);
      st_button_set_checked (self->screen_button, FALSE);
      ease_group (self->window_selectors, TRUE);
    }
  else
    {
      st_button_set_toggle_mode (self->window_button, TRUE);
      ease_group (self->window_selectors, FALSE);
    }
}

static void
on_shot_button_toggled (ShellScreenshotUI *self)
{
  if (st_button_get_checked (self->shot_button))
    {
      st_button_set_toggle_mode (self->shot_button, FALSE);
      ease_in (self->stage_screenshot_container);
    }
  else
    {
      st_button_set_toggle_mode (self->shot_button, TRUE);
    }
}

static void
on_cast_button_toggled (ShellScreenshotUI *self)
{
  if (st_button_get_checked (self->cast_button))
    {
      st_button_set_toggle_mode (self->cast_button, FALSE);
      st_widget_add_style_pseudo_class (ST_WIDGET (self->capture_button), "cast");
      ease_out (self->stage_screenshot_container);

      /* Screen recording doesn't support window selection yet. */
      if (st_button_get_checked (self->window_button))
        st_button_set_checked (self->selection_button, TRUE);

      clutter_actor_set_reactive (CLUTTER_ACTOR (self->window_button), FALSE);
    }
  else
    {
      st_button_set_toggle_mode (self->cast_button, TRUE);
      st_widget_remove_style_pseudo_class (ST_WIDGET (self->capture_button), "cast");
      screenshot_ui_sync_window_button_sensitivity (self);
    }
}

static void
on_show_pointer_toggled (ShellScreenshotUI *self)
{
  gboolean state = st_button_get_checked (self->show_pointer_button);
  g_autoptr (GPtrArray) windows = screenshot_ui_all_windows (self);

  shell_actor_set_visible (self->cursor, state);

  for (guint i = 0; i < windows->len; i++)
    {
      ShellScreenshotWindowContent *window = selector_window_get_content (g_ptr_array_index (windows, i));

      if (window->cursor)
        shell_actor_set_visible (window->cursor, state);
    }
}

static void
screenshot_ui_get_selected_geometry (ShellScreenshotUI *self,
                                     gboolean           rescale,
                                     int               *x,
                                     int               *y,
                                     int               *w,
                                     int               *h)
{
  *x = *y = 0;
  *w = *h = -1;

  if (st_button_get_checked (self->selection_button))
    {
      area_selector_get_geometry (self->area_selector, x, y, w, h);
    }
  else if (st_button_get_checked (self->screen_button))
    {
      int index = screenshot_ui_checked_screen_index (self);
      MtkRectangle monitor;

      if (index < 0)
        return;

      meta_display_get_monitor_geometry (display (), index, &monitor);
      *x = monitor.x;
      *y = monitor.y;
      *w = monitor.width;
      *h = monitor.height;
    }

  if (rescale)
    {
      *x *= self->scale;
      *y *= self->scale;
      *w *= self->scale;
      *h *= self->scale;
    }
}

static void
on_screenshot_saved (GObject      *source,
                     GAsyncResult *result,
                     gpointer      user_data)
{
  g_autoptr (ShellScreenshotUI) self = user_data;
  g_autoptr (GFile) file = NULL;
  g_autoptr (GError) error = NULL;

  file = capture_screenshot_finish (result, &error);
  if (error)
    g_warning ("Error capturing screenshot: %s", error->message);

  if (file)
    g_signal_emit (self, ui_signals[SCREENSHOT_TAKEN], 0, file);

  shell_screenshot_ui_close (self, FALSE);
}

static CoglTexture *
content_texture (ClutterContent *content)
{
  if (!content || !CLUTTER_IS_TEXTURE_CONTENT (content))
    return NULL;

  return clutter_texture_content_get_texture (CLUTTER_TEXTURE_CONTENT (content));
}

static void
screenshot_ui_save_screenshot (ShellScreenshotUI *self)
{
  if (st_button_get_checked (self->selection_button) ||
      st_button_get_checked (self->screen_button))
    {
      CoglTexture *texture = content_texture (clutter_actor_get_content (self->stage_screenshot));
      CoglTexture *cursor_texture = NULL;
      int x, y, w, h;

      if (!texture)
        goto failed;  /* Failed to capture the screenshot for some reason. */

      screenshot_ui_get_selected_geometry (self, TRUE, &x, &y, &w, &h);

      if (clutter_actor_is_visible (self->cursor))
        cursor_texture = content_texture (clutter_actor_get_content (self->cursor));

      capture_screenshot (texture, x, y, w, h, self->scale, cursor_texture,
                          clutter_actor_get_x (self->cursor) * self->scale,
                          clutter_actor_get_y (self->cursor) * self->scale,
                          self->cursor_scale, on_screenshot_saved, g_object_ref (self));
      return;
    }
  else if (st_button_get_checked (self->window_button))
    {
      StButton *button = screenshot_ui_checked_window (self);
      ShellScreenshotWindowContent *window;
      CoglTexture *texture, *cursor_texture = NULL;
      float cursor_x, cursor_y;

      if (!button)
        goto failed;

      window = selector_window_get_content (CLUTTER_ACTOR (button));
      texture = content_texture (clutter_actor_get_content (window->actor));
      if (!texture)
        goto failed;

      if (clutter_actor_is_visible (self->cursor) && window->cursor)
        cursor_texture = content_texture (clutter_actor_get_content (window->cursor));

      cursor_x = window->cursor_point.x + window->bounding_box.x - window->buffer_rect.x;
      cursor_y = window->cursor_point.y + window->bounding_box.y - window->buffer_rect.y;

      capture_screenshot (texture, 0, 0, -1, -1, window->buffer_scale, cursor_texture,
                          cursor_x * window->buffer_scale, cursor_y * window->buffer_scale,
                          self->cursor_scale, on_screenshot_saved, g_object_ref (self));
      return;
    }

failed:
  shell_screenshot_ui_close (self, FALSE);
}

static void
screenshot_ui_activate (ShellScreenshotUI *self)
{
  if (st_button_get_checked (self->shot_button))
    screenshot_ui_save_screenshot (self);   /* closes the UI when done */
  else
    screenshot_ui_start_screencast (self, 0);  /* closes the UI on its own */
}

/* Screencasts */

static void
on_screencast_notification_activated (ShellNotification *notification,
                                      GFile             *file)
{
  launch_default_for_file (file, "screencast");
}

static void
screenshot_ui_show_notification (ShellScreenshotUI *self,
                                 const char        *title)
{
  ShellNotificationSource *source = get_screenshot_notification_source ();
  ShellNotification *notification = shell_notification_new (source);

  g_object_set (notification,
                "title", title,
                /* Translators: notification body when a screencast was recorded. */
                "body", self->screencast_path ? _("Click here to view the video") : "",
                "is-transient", TRUE,
                NULL);

  if (self->screencast_path)
    {
      GFile *file = g_file_new_for_path (self->screencast_path);

      /* Translators: button on the screencast notification. */
      shell_notification_add_action (notification, _("Show in Files"),
                                     on_show_file_in_files,
                                     g_object_ref (file), g_object_unref);
      g_signal_connect_data (notification, "activated",
                             G_CALLBACK (on_screencast_notification_activated),
                             file, (GClosureNotify) g_object_unref, 0);

      close_menus_for_launch ();
    }

  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);
}

static void
screenshot_ui_screencast_failed (ShellScreenshotUI *self,
                                 ScreencastPhase    phase,
                                 const GError      *error)
{
  g_warning ("Screencast failed during phase %s: %s",
             phase == SCREENCAST_PHASE_STARTUP ? "STARTUP" : "RECORDING", error->message);

  screenshot_ui_set_screencast_in_progress (self, FALSE);

  switch (phase)
    {
    case SCREENCAST_PHASE_STARTUP:
      g_clear_pointer (&self->screencast_path, g_free);
      /* Translators: notification title. */
      screenshot_ui_show_notification (self, _("Screencast Failed to Start"));
      break;

    case SCREENCAST_PHASE_RECORDING:
      if (g_error_matches (error, SCREENCAST_ERROR, SCREENCAST_ERROR_OUT_OF_DISK_SPACE))
        /* Translators: notification title. */
        screenshot_ui_show_notification (self, _("Screencast Failed: Out of Disk Space"));
      else if (g_error_matches (error, SCREENCAST_ERROR, SCREENCAST_ERROR_SERVICE_CRASH))
        /* The recorder blocklists the pipeline that crashed, so trying
         * again can work. Translators: notification title. */
        screenshot_ui_show_notification (self, _("Screencast Failed, Please Try Again"));
      else
        /* Translators: notification title. */
        screenshot_ui_show_notification (self, _("Screencast Failed"));
      break;
    }
}

typedef struct
{
  ShellScreenshotUI *self;
  int n_retries;
} ScreencastStart;

static void
on_screencast_started (GObject      *source,
                       GAsyncResult *result,
                       gpointer      user_data)
{
  ScreencastStart *start = user_data;
  g_autoptr (ShellScreenshotUI) self = start->self;
  int n_retries = start->n_retries;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;

  g_free (start);

  reply = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  self->screencast_starting = FALSE;

  if (reply)
    {
      g_clear_pointer (&self->screencast_path, g_free);
      g_variant_get (reply, "(bs)", NULL, &self->screencast_path);
      return;
    }

  /* Recorder service disconnected without reply -> service crash. That
   * should have blocklisted the pipeline that caused the crash, so try
   * again. */
  if (g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY) && n_retries < 2)
    {
      g_message ("Screencast service crashed during startup, trying again");
      screenshot_ui_set_screencast_in_progress (self, FALSE);
      screenshot_ui_start_screencast (self, n_retries + 1);
      return;
    }

  screenshot_ui_screencast_failed (self, SCREENCAST_PHASE_STARTUP, error);
}

static void
screenshot_ui_start_screencast (ShellScreenshotUI *self,
                                int                n_retries)
{
  g_autofree char *file_template = NULL;
  GVariantBuilder options;
  ScreencastStart *start;
  gboolean draw_cursor;
  int x, y, w, h;

  if (st_button_get_checked (self->window_button))
    return; /* Not supported yet */

  if (!self->screencast_proxy)
    return;

  screenshot_ui_get_selected_geometry (self, FALSE, &x, &y, &w, &h);
  draw_cursor = clutter_actor_is_visible (self->cursor);

  /* Set up the screencast indicator rect. */
  if (st_button_get_checked (self->selection_button) || st_button_get_checked (self->screen_button))
    area_indicator_set_selection_rect (self->screencast_area_indicator, x, y, w, h);

  /* Close instantly so the fade-out doesn't get recorded. */
  shell_screenshot_ui_close (self, TRUE);

  /* Translators: this is the folder where recorded screencasts are stored,
   * and a filename used for screencast recording, where "%d" and "%t" are
   * date and time, e.g. "Screencast From 07-17-2013 10:00:46 PM" */
  file_template = g_build_filename (_("Screencasts"), _("Screencast From %d %t"), NULL);

  g_variant_builder_init (&options, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&options, "{sv}", "draw-cursor", g_variant_new_boolean (draw_cursor));

  /* Set this before calling the method as the screen recording indicator
   * checks it before the reply. */
  screenshot_ui_set_screencast_in_progress (self, TRUE);
  self->screencast_starting = TRUE;

  start = g_new0 (ScreencastStart, 1);
  start->self = g_object_ref (self);
  start->n_retries = n_retries;

  if (w != -1)
    g_dbus_proxy_call (self->screencast_proxy, "ScreencastArea",
                       g_variant_new ("(iiiisa{sv})", x, y, w, h, file_template, &options),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_screencast_started, start);
  else
    g_dbus_proxy_call (self->screencast_proxy, "Screencast",
                       g_variant_new ("(sa{sv})", file_template, &options),
                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, on_screencast_started, start);
}

static void
on_screencast_stopped (GObject      *source,
                       GAsyncResult *result,
                       gpointer      user_data)
{
  g_autoptr (ShellScreenshotUI) self = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;
  gboolean success = FALSE;

  reply = g_dbus_proxy_call_finish (G_DBUS_PROXY (source), result, &error);
  if (reply)
    g_variant_get (reply, "(b)", &success);

  if (!success)
    {
      g_message ("Error stopping screencast%s%s", error ? ": " : "",
                 error ? error->message : "");
      return;
    }

  /* Translators: notification title. */
  screenshot_ui_show_notification (self, _("Screencast Recorded"));
}

/**
 * shell_screenshot_ui_stop_screencast:
 * @self: a #ShellScreenshotUI
 */
void
shell_screenshot_ui_stop_screencast (ShellScreenshotUI *self)
{
  g_return_if_fail (SHELL_IS_SCREENSHOT_UI (self));

  if (!self->screencast_in_progress || !self->screencast_proxy)
    return;

  /* Set this before calling the method as the screen recording indicator
   * checks it before the reply. */
  screenshot_ui_set_screencast_in_progress (self, FALSE);

  g_dbus_proxy_call (self->screencast_proxy, "StopScreencast", NULL,
                     G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                     on_screencast_stopped, g_object_ref (self));
}

static void
on_screencast_signal (GDBusProxy        *proxy,
                      const char        *sender,
                      const char        *signal_name,
                      GVariant          *parameters,
                      ShellScreenshotUI *self)
{
  const char *error_name, *message;
  g_autoptr (GError) error = NULL;

  if (g_strcmp0 (signal_name, "Error") != 0)
    return;

  screencast_error_quark ();
  g_variant_get (parameters, "(&s&s)", &error_name, &message);
  error = g_dbus_error_new_for_dbus_error (error_name, message);
  screenshot_ui_screencast_failed (self, SCREENCAST_PHASE_RECORDING, error);
}

static void
on_screencast_name_owner (GDBusProxy        *proxy,
                          GParamSpec        *pspec,
                          ShellScreenshotUI *self)
{
  g_autofree char *owner = g_dbus_proxy_get_name_owner (proxy);
  g_autoptr (GError) error = NULL;

  if (owner || !self->screencast_in_progress)
    return;

  /* If the recorder crashed while starting, the reply handler deals
   * with it. */
  if (self->screencast_starting)
    return;

  error = g_error_new_literal (SCREENCAST_ERROR, SCREENCAST_ERROR_SERVICE_CRASH, "Service crashed");
  screenshot_ui_screencast_failed (self, SCREENCAST_PHASE_RECORDING, error);
}

static void
on_screencast_proxy_ready (GObject      *source,
                           GAsyncResult *result,
                           gpointer      user_data)
{
  ShellScreenshotUI *self;
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy;

  proxy = g_dbus_proxy_new_for_bus_finish (result, &error);
  if (!proxy)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_message ("Error connecting to the screencast service");
      return;
    }

  self = user_data;
  self->screencast_proxy = proxy;

  g_signal_connect_object (proxy, "g-signal", G_CALLBACK (on_screencast_signal), self, 0);
  g_signal_connect_object (proxy, "notify::g-name-owner",
                           G_CALLBACK (on_screencast_name_owner), self, 0);

  self->screencast_supported = shell_util_dbus_proxy_get_boolean (proxy, "ScreencastSupported");
  screenshot_ui_sync_cast_button (self);
}

/* Keyboard */

static int
screenshot_ui_get_increment (StDirectionType     direction,
                             ClutterModifierType modifier)
{
  int primary = meta_display_get_primary_monitor (display ());
  MtkRectangle monitor = { 0 };

  if (modifier & CLUTTER_CONTROL_MASK)
    return CTRL_SELECTION_KEYBOARD_INCREMENT;

  if (modifier & CLUTTER_SHIFT_MASK)
    {
      if (primary >= 0)
        meta_display_get_monitor_geometry (display (), primary, &monitor);
      return is_vertical (direction) ? monitor.height : monitor.width;
    }

  return SELECTION_KEYBOARD_INCREMENT;
}

static void
screenshot_ui_move_selection (ShellScreenshotUI   *self,
                              StDirectionType      direction,
                              ClutterModifierType  modifier)
{
  if (st_button_get_checked (self->selection_button))
    area_selector_move_in_direction (self->area_selector, direction,
                                     screenshot_ui_get_increment (direction, modifier));
}

static void
screenshot_ui_resize_selection (ShellScreenshotUI   *self,
                                StDirectionType      direction,
                                ClutterModifierType  modifier)
{
  if (st_button_get_checked (self->selection_button))
    area_selector_resize_in_direction (self->area_selector, direction,
                                       screenshot_ui_get_increment (direction, modifier));
}

static void
screenshot_ui_move_focus (ShellScreenshotUI *self,
                          StDirectionType    direction)
{
  if (st_button_get_checked (self->window_button))
    {
      st_widget_navigate_focus (ST_WIDGET (self),
                                CLUTTER_ACTOR (screenshot_ui_checked_window (self)),
                                direction, FALSE);
    }
  else if (st_button_get_checked (self->screen_button))
    {
      int index = screenshot_ui_checked_screen_index (self);

      st_widget_navigate_focus (ST_WIDGET (self),
                                index >= 0 ? g_ptr_array_index (self->screen_selectors, index) : NULL,
                                direction, FALSE);
    }
  else
    {
      screenshot_ui_resize_selection (self, direction, 0);
    }
}

typedef enum
{
  KEY_ACTIVATE,
  KEY_SELECTION,
  KEY_SCREEN,
  KEY_WINDOW,
  KEY_SCREENCAST,
  KEY_POINTER,
  KEY_MOVE_FOCUS,
  KEY_RESIZE,
  KEY_MOVE,
  KEY_MOVE_FINE,
  KEY_RESET,
} KeyAction;

static gboolean
on_binding (GObject             *object,
            const char          *action_name,
            guint                key_val,
            ClutterModifierType  modifiers,
            gpointer             user_data)
{
  ShellScreenshotUI *self = SHELL_SCREENSHOT_UI (object);
  KeyAction action = GPOINTER_TO_INT (user_data);
  StDirectionType direction;

  switch (key_val)
    {
    case CLUTTER_KEY_Left: direction = ST_DIR_LEFT; break;
    case CLUTTER_KEY_Right: direction = ST_DIR_RIGHT; break;
    case CLUTTER_KEY_Up: direction = ST_DIR_UP; break;
    default: direction = ST_DIR_DOWN; break;
    }

  switch (action)
    {
    case KEY_ACTIVATE:
      screenshot_ui_activate (self);
      break;
    case KEY_SELECTION:
      st_button_set_checked (self->selection_button, TRUE);
      break;
    case KEY_SCREEN:
      st_button_set_checked (self->screen_button, TRUE);
      break;
    case KEY_WINDOW:
      if (clutter_actor_get_reactive (CLUTTER_ACTOR (self->window_button)))
        st_button_set_checked (self->window_button, TRUE);
      break;
    case KEY_SCREENCAST:
      if (clutter_actor_get_reactive (CLUTTER_ACTOR (self->cast_button)))
        st_button_set_checked (self->cast_button, !st_button_get_checked (self->cast_button));
      break;
    case KEY_POINTER:
      st_button_set_checked (self->show_pointer_button,
                             !st_button_get_checked (self->show_pointer_button));
      break;
    case KEY_MOVE_FOCUS:
      screenshot_ui_move_focus (self, direction);
      break;
    case KEY_RESIZE:
      screenshot_ui_resize_selection (self, direction, modifiers);
      break;
    case KEY_MOVE:
      screenshot_ui_move_selection (self, direction, modifiers);
      break;
    case KEY_MOVE_FINE:
      area_selector_move_in_direction (self->area_selector, direction,
                                       screenshot_ui_get_increment (direction, modifiers));
      break;
    case KEY_RESET:
      area_selector_reset_area (self->area_selector);
      break;
    }

  return CLUTTER_EVENT_STOP;
}

static void
install_binding (ClutterBindingPool  *pool,
                 const char          *name,
                 guint                key,
                 ClutterModifierType  mods,
                 KeyAction            action)
{
  clutter_binding_pool_install_action (pool, name, key, mods, G_CALLBACK (on_binding),
                                       GINT_TO_POINTER (action), NULL);
}

static gboolean
shell_screenshot_ui_captured_event (ClutterActor *actor,
                                    ClutterEvent *event)
{
  ShellScreenshotUI *self = SHELL_SCREENSHOT_UI (actor);

  if (self->grab && clutter_event_type (event) == CLUTTER_KEY_PRESS &&
      clutter_event_get_key_symbol (event) == CLUTTER_KEY_Escape)
    {
      shell_screenshot_ui_close (self, FALSE);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

/* Global shortcuts */

static void
show_screenshot_ui (MetaDisplay        *display,
                    MetaWindow         *window,
                    const ClutterEvent *event,
                    MetaKeyBinding     *binding,
                    gpointer            user_data)
{
  shell_screenshot_ui_open (user_data, SHELL_SCREENSHOT_UI_MODE_SCREENSHOT);
}

static void
show_screen_recording_ui (MetaDisplay        *display,
                          MetaWindow         *window,
                          const ClutterEvent *event,
                          MetaKeyBinding     *binding,
                          gpointer            user_data)
{
  ShellScreenshotUI *self = user_data;

  if (self->screencast_in_progress)
    shell_screenshot_ui_stop_screencast (self);
  else
    shell_screenshot_ui_open (self, SHELL_SCREENSHOT_UI_MODE_SCREENCAST);
}

static void
screenshot_window (MetaDisplay        *display,
                   MetaWindow         *window,
                   const ClutterEvent *event,
                   MetaKeyBinding     *binding,
                   gpointer            user_data)
{
  MetaWindowActor *actor;
  g_autoptr (ClutterContent) content = NULL;
  g_autoptr (GError) error = NULL;
  CoglTexture *texture;

  if (!window)
    return;

  actor = META_WINDOW_ACTOR (meta_window_get_compositor_private (window));
  content = meta_window_actor_paint_to_content (actor, NULL, &error);
  texture = content_texture (content);
  if (!texture)
    {
      g_warning ("Error capturing screenshot: %s", error ? error->message : "no content");
      return;
    }

  shell_screenshot_ui_capture_texture (texture);
}

static void
on_stage_shot_for_binding (GObject      *source,
                           GAsyncResult *result,
                           gpointer      user_data)
{
  g_autoptr (ClutterContent) content = NULL;
  g_autoptr (GError) error = NULL;
  CoglTexture *texture;

  content = shell_screenshot_screenshot_stage_to_content_finish (SHELL_SCREENSHOT (source), result,
                                                                 NULL, NULL, NULL, NULL, &error);
  texture = content_texture (content);
  if (texture)
    shell_screenshot_ui_capture_texture (texture);
  else
    g_warning ("Error capturing screenshot: %s", error ? error->message : "no content");

  g_object_unref (source);
}

static void
screenshot_screen (MetaDisplay        *display,
                   MetaWindow         *window,
                   const ClutterEvent *event,
                   MetaKeyBinding     *binding,
                   gpointer            user_data)
{
  shell_screenshot_screenshot_stage_to_content (shell_screenshot_new (),
                                                on_stage_shot_for_binding, NULL);
}

static void
on_monitors_changed (ShellScreenshotUI *self)
{
  /* Nope, not dealing with monitor changes. */
  shell_screenshot_ui_close (self, TRUE);
  screenshot_ui_rebuild_monitor_bins (self);
}

static void
on_session_updated (ShellScreenshotUI *self)
{
  shell_screenshot_ui_close (self, TRUE);
}

static void
on_drag_started (ShellScreenshotUI *self)
{
  shell_ease_opacity (self->panel, 100, 200, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_opacity (CLUTTER_ACTOR (self->close_button), 100, 200, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_drag_ended (ShellScreenshotUI *self)
{
  shell_ease_opacity (self->panel, 255, 200, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
  shell_ease_opacity (CLUTTER_ACTOR (self->close_button), 255, 200, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
on_close_clicked (ShellScreenshotUI *self)
{
  shell_screenshot_ui_close (self, FALSE);
}

static void
shell_screenshot_ui_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ShellScreenshotUI *self = SHELL_SCREENSHOT_UI (object);

  switch (prop_id)
    {
    case PROP_SCREENCAST_IN_PROGRESS:
      g_value_set_boolean (value, self->screencast_in_progress);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_screenshot_ui_dispose (GObject *object)
{
  ShellScreenshotUI *self = SHELL_SCREENSHOT_UI (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->screencast_proxy);
  g_clear_object (&self->shooter);

  G_OBJECT_CLASS (shell_screenshot_ui_parent_class)->dispose (object);
}

static void
shell_screenshot_ui_finalize (GObject *object)
{
  ShellScreenshotUI *self = SHELL_SCREENSHOT_UI (object);

  g_free (self->screencast_path);
  g_ptr_array_unref (self->monitor_bins);
  g_ptr_array_unref (self->window_selectors);
  g_ptr_array_unref (self->screen_selectors);

  if (default_ui == self)
    default_ui = NULL;

  G_OBJECT_CLASS (shell_screenshot_ui_parent_class)->finalize (object);
}

static void
shell_screenshot_ui_class_init (ShellScreenshotUIClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  ClutterBindingPool *pool;
  static const struct
  {
    guint key;
    StDirectionType dir;
    const char *name;
  } arrows[] = {
    { CLUTTER_KEY_Left, ST_DIR_LEFT, "left" },
    { CLUTTER_KEY_Right, ST_DIR_RIGHT, "right" },
    { CLUTTER_KEY_Up, ST_DIR_UP, "up" },
    { CLUTTER_KEY_Down, ST_DIR_DOWN, "down" },
  };

  object_class->get_property = shell_screenshot_ui_get_property;
  object_class->dispose = shell_screenshot_ui_dispose;
  object_class->finalize = shell_screenshot_ui_finalize;
  actor_class->captured_event = shell_screenshot_ui_captured_event;

  ui_props[PROP_SCREENCAST_IN_PROGRESS] =
    g_param_spec_boolean ("screencast-in-progress", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_UI_PROPS, ui_props);

  /**
   * ShellScreenshotUI::screenshot-taken:
   * @self: the #ShellScreenshotUI
   * @file: where the screenshot was saved
   */
  ui_signals[SCREENSHOT_TAKEN] =
    g_signal_new ("screenshot-taken", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_FILE);

  /**
   * ShellScreenshotUI::closed:
   * @self: the #ShellScreenshotUI
   */
  ui_signals[CLOSED] =
    g_signal_new ("closed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);

  pool = clutter_binding_pool_get_for_class (klass);
  install_binding (pool, "activate", CLUTTER_KEY_Return, 0, KEY_ACTIVATE);
  install_binding (pool, "activate-space", CLUTTER_KEY_space, 0, KEY_ACTIVATE);
  install_binding (pool, "activate-ctrl-c", CLUTTER_KEY_c, CLUTTER_CONTROL_MASK, KEY_ACTIVATE);
  install_binding (pool, "selection", CLUTTER_KEY_s, 0, KEY_SELECTION);
  install_binding (pool, "screen", CLUTTER_KEY_c, 0, KEY_SCREEN);
  install_binding (pool, "window", CLUTTER_KEY_w, 0, KEY_WINDOW);
  install_binding (pool, "screencast", CLUTTER_KEY_v, 0, KEY_SCREENCAST);
  install_binding (pool, "pointer", CLUTTER_KEY_p, 0, KEY_POINTER);
  install_binding (pool, "reset", CLUTTER_KEY_r, 0, KEY_RESET);

  for (guint i = 0; i < G_N_ELEMENTS (arrows); i++)
    {
      g_autofree char *move = g_strdup_printf ("move-%s", arrows[i].name);
      g_autofree char *resize_ctrl = g_strdup_printf ("resize-selection-%s-control", arrows[i].name);
      g_autofree char *resize_shift = g_strdup_printf ("resize-selection-%s-shift", arrows[i].name);
      g_autofree char *move_sel = g_strdup_printf ("move-selection-%s", arrows[i].name);
      g_autofree char *move_ctrl = g_strdup_printf ("move-selection-%s-control", arrows[i].name);
      g_autofree char *move_shift = g_strdup_printf ("move-selection-%s-shift", arrows[i].name);

      install_binding (pool, move, arrows[i].key, 0, KEY_MOVE_FOCUS);
      install_binding (pool, resize_ctrl, arrows[i].key, CLUTTER_CONTROL_MASK, KEY_RESIZE);
      install_binding (pool, resize_shift, arrows[i].key, CLUTTER_SHIFT_MASK, KEY_RESIZE);
      install_binding (pool, move_sel, arrows[i].key, CLUTTER_MOD1_MASK, KEY_MOVE);
      install_binding (pool, move_ctrl, arrows[i].key,
                       CLUTTER_MOD1_MASK | CLUTTER_CONTROL_MASK, KEY_MOVE_FINE);
      install_binding (pool, move_shift, arrows[i].key,
                       CLUTTER_MOD1_MASK | CLUTTER_SHIFT_MASK, KEY_MOVE);
    }
}

static void
shell_screenshot_ui_init (ShellScreenshotUI *self)
{
  self->monitor_bins = g_ptr_array_new ();
  self->window_selectors = g_ptr_array_new ();
  self->screen_selectors = g_ptr_array_new ();
  self->scale = 1;
  self->cursor_scale = 1;
}

static void
add_tooltip (ShellScreenshotUI *self,
             StButton          *button,
             const char        *text)
{
  clutter_actor_add_child (CLUTTER_ACTOR (self), screenshot_tooltip_new (ST_WIDGET (button), text));
}

static StButton *
shot_cast_button_new (const char *icon_name,
                      gboolean    checked,
                      gboolean    toggle_mode,
                      gboolean    visible)
{
  return g_object_new (ST_TYPE_BUTTON,
                       "style-class", "screenshot-ui-shot-cast-button",
                       "icon-name", icon_name,
                       "checked", checked,
                       "toggle-mode", toggle_mode,
                       "visible", visible,
                       NULL);
}

/**
 * shell_screenshot_ui_new:
 * @screenshot_ui_group: the top chrome group to show the UI in
 *
 * Creates the screenshot UI and its shortcuts. There is one per shell.
 *
 * Returns: (transfer none): the screenshot UI, owned by @screenshot_ui_group
 */
ShellScreenshotUI *
shell_screenshot_ui_new (ClutterActor *screenshot_ui_group)
{
  ShellGlobal *g = shell_global_get ();
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (g));
  ShellWM *wm = shell_global_get_window_manager (g);
  ShellScreenshotUI *self;
  ClutterActor *actor;
  ClutterConstraint *constraint;
  ClutterActor *type_button_container, *bottom_row, *shot_cast, *pointer_container;
  g_autoptr (GSettings) keybindings = NULL;
  guint ui_modes, restricted_modes;

  g_return_val_if_fail (default_ui == NULL, default_ui);

  self = g_object_new (SHELL_TYPE_SCREENSHOT_UI,
                       "name", "screenshot-ui",
                       "layout-manager", clutter_bin_layout_new (),
                       "opacity", 0,
                       "visible", FALSE,
                       "reactive", TRUE,
                       NULL);
  actor = CLUTTER_ACTOR (self);
  default_ui = self;
  self->screenshot_ui_group = screenshot_ui_group;
  clutter_actor_add_constraint (actor, clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));

  self->cancellable = g_cancellable_new ();
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE,
                            shell_util_lookup_dbus_interface (SCREENCAST_BUS_NAME),
                            SCREENCAST_BUS_NAME, SCREENCAST_OBJECT_PATH, SCREENCAST_BUS_NAME,
                            self->cancellable, on_screencast_proxy_ready, self);

  /* The full-screen screenshot has a separate container so that we can
   * show it without the screenshot UI fade-in for a nicer animation. */
  self->stage_screenshot_container = g_object_new (ST_TYPE_WIDGET, "visible", FALSE, NULL);
  clutter_actor_add_constraint (self->stage_screenshot_container,
                                clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));
  clutter_actor_add_child (screenshot_ui_group, self->stage_screenshot_container);

  self->screencast_area_indicator = g_object_new (SHELL_TYPE_AREA_INDICATOR,
                                                  "style-class", "screenshot-ui-screencast-area-indicator",
                                                  "visible", FALSE,
                                                  NULL);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->screencast_area_indicator),
                                clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));
  g_object_bind_property (self, "screencast-in-progress",
                          self->screencast_area_indicator, "visible", G_BINDING_DEFAULT);
  /* Add it directly to the stage so that it's above popup menus. */
  clutter_actor_add_child (stage, CLUTTER_ACTOR (self->screencast_area_indicator));
  shell_util_set_hidden_from_pick (CLUTTER_ACTOR (self->screencast_area_indicator), TRUE);

  clutter_actor_add_child (screenshot_ui_group, actor);

  self->stage_screenshot = g_object_new (ST_TYPE_WIDGET,
                                         "style-class", "screenshot-ui-screen-screenshot",
                                         NULL);
  clutter_actor_add_constraint (self->stage_screenshot,
                                clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));
  clutter_actor_add_child (self->stage_screenshot_container, self->stage_screenshot);

  self->cursor = g_object_new (ST_TYPE_WIDGET, NULL);
  clutter_actor_add_child (self->stage_screenshot_container, self->cursor);

  self->area_selector = g_object_new (SHELL_TYPE_AREA_SELECTOR,
                                      "style-class", "screenshot-ui-area-selector",
                                      "x-expand", TRUE,
                                      "y-expand", TRUE,
                                      "reactive", TRUE,
                                      NULL);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->area_selector));

  self->primary_monitor_bin = g_object_new (ST_TYPE_WIDGET,
                                            "layout-manager", clutter_bin_layout_new (),
                                            NULL);
  constraint = shell_monitor_constraint_new ();
  g_object_set (constraint, "primary", TRUE, NULL);
  clutter_actor_add_constraint (self->primary_monitor_bin, constraint);
  clutter_actor_add_child (actor, self->primary_monitor_bin);

  self->panel = g_object_new (ST_TYPE_BOX_LAYOUT,
                              "style-class", "screenshot-ui-panel",
                              "y-align", CLUTTER_ACTOR_ALIGN_END,
                              "y-expand", TRUE,
                              "orientation", CLUTTER_ORIENTATION_VERTICAL,
                              "offscreen-redirect", CLUTTER_OFFSCREEN_REDIRECT_AUTOMATIC_FOR_OPACITY,
                              NULL);
  clutter_actor_add_child (self->primary_monitor_bin, self->panel);

  self->close_button = g_object_new (ST_TYPE_BUTTON,
                                     "style-class", "screenshot-ui-close-button",
                                     "icon-name", "preview-close-symbolic",
                                     NULL);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->close_button),
                                clutter_bind_constraint_new (self->panel, CLUTTER_BIND_POSITION, 0));
  constraint = clutter_align_constraint_new (self->panel, CLUTTER_ALIGN_Y_AXIS, 0);
  clutter_align_constraint_set_pivot_point (CLUTTER_ALIGN_CONSTRAINT (constraint),
                                            &GRAPHENE_POINT_INIT (-1, 0.5));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->close_button), constraint);
  self->close_button_x_align = clutter_align_constraint_new (self->panel, CLUTTER_ALIGN_X_AXIS, 0);
  clutter_align_constraint_set_pivot_point (CLUTTER_ALIGN_CONSTRAINT (self->close_button_x_align),
                                            &GRAPHENE_POINT_INIT (0.5, -1));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->close_button), self->close_button_x_align);
  g_signal_connect_swapped (self->close_button, "clicked", G_CALLBACK (on_close_clicked), self);
  clutter_actor_add_child (self->primary_monitor_bin, CLUTTER_ACTOR (self->close_button));

  g_signal_connect_swapped (self->area_selector, "drag-started", G_CALLBACK (on_drag_started), self);
  g_signal_connect_swapped (self->area_selector, "drag-ended", G_CALLBACK (on_drag_ended), self);

  type_button_container = g_object_new (ST_TYPE_WIDGET,
                                        "style-class", "screenshot-ui-type-button-container",
                                        "layout-manager", g_object_new (CLUTTER_TYPE_BOX_LAYOUT,
                                                                        "spacing", 12,
                                                                        "homogeneous", TRUE,
                                                                        NULL),
                                        NULL);
  clutter_actor_add_child (self->panel, type_button_container);

  self->selection_button = icon_label_button_new ("screenshot-ui-area-symbolic", _("Selection"),
                                                  TRUE, FALSE);
  g_signal_connect_swapped (self->selection_button, "notify::checked",
                            G_CALLBACK (on_selection_button_toggled), self);
  clutter_actor_add_child (type_button_container, CLUTTER_ACTOR (self->selection_button));
  add_tooltip (self, self->selection_button, _("Area Selection"));

  self->screen_button = icon_label_button_new ("screenshot-ui-display-symbolic", _("Screen"),
                                               FALSE, TRUE);
  g_signal_connect_swapped (self->screen_button, "notify::checked",
                            G_CALLBACK (on_screen_button_toggled), self);
  clutter_actor_add_child (type_button_container, CLUTTER_ACTOR (self->screen_button));
  add_tooltip (self, self->screen_button, _("Screen Selection"));

  self->window_button = icon_label_button_new ("screenshot-ui-window-symbolic", _("Window"),
                                               FALSE, TRUE);
  g_signal_connect_swapped (self->window_button, "notify::checked",
                            G_CALLBACK (on_window_button_toggled), self);
  clutter_actor_add_child (type_button_container, CLUTTER_ACTOR (self->window_button));
  add_tooltip (self, self->window_button, _("Window Selection"));

  bottom_row = g_object_new (ST_TYPE_WIDGET, "layout-manager", clutter_bin_layout_new (), NULL);
  clutter_actor_add_child (self->panel, bottom_row);

  shot_cast = g_object_new (ST_TYPE_BOX_LAYOUT,
                            "style-class", "screenshot-ui-shot-cast-container",
                            "x-align", CLUTTER_ACTOR_ALIGN_START,
                            "x-expand", TRUE,
                            NULL);
  clutter_actor_add_child (bottom_row, shot_cast);

  self->shot_button = shot_cast_button_new ("camera-photo-symbolic", TRUE, FALSE, TRUE);
  g_signal_connect_swapped (self->shot_button, "notify::checked",
                            G_CALLBACK (on_shot_button_toggled), self);
  clutter_actor_add_child (shot_cast, CLUTTER_ACTOR (self->shot_button));
  add_tooltip (self, self->shot_button, _("Take Screenshot"));

  self->cast_button = shot_cast_button_new ("camera-web-symbolic", FALSE, TRUE, FALSE);
  g_signal_connect_swapped (self->cast_button, "notify::checked",
                            G_CALLBACK (on_cast_button_toggled), self);
  clutter_actor_add_child (shot_cast, CLUTTER_ACTOR (self->cast_button));
  add_tooltip (self, self->cast_button, _("Record Screen"));

  g_object_bind_property (self->shot_button, "checked", self->cast_button, "checked",
                          G_BINDING_BIDIRECTIONAL | G_BINDING_INVERT_BOOLEAN);

  self->capture_button = g_object_new (ST_TYPE_BUTTON,
                                       "style-class", "screenshot-ui-capture-button",
                                       "child", g_object_new (ST_TYPE_WIDGET,
                                                              "style-class", "screenshot-ui-capture-button-circle",
                                                              "x-expand", TRUE,
                                                              "y-expand", TRUE,
                                                              NULL),
                                       NULL);
  /* Translators: since this string refers to an action,
   * it needs to be phrased as a verb. */
  add_tooltip (self, self->capture_button, _("Capture"));
  g_signal_connect_swapped (self->capture_button, "clicked",
                            G_CALLBACK (screenshot_ui_activate), self);
  clutter_actor_add_child (bottom_row, CLUTTER_ACTOR (self->capture_button));

  pointer_container = g_object_new (ST_TYPE_BOX_LAYOUT,
                                    "x-align", CLUTTER_ACTOR_ALIGN_END,
                                    "x-expand", TRUE,
                                    NULL);
  clutter_actor_add_child (bottom_row, pointer_container);

  self->show_pointer_button = g_object_new (ST_TYPE_BUTTON,
                                            "style-class", "screenshot-ui-show-pointer-button",
                                            "icon-name", "screenshot-ui-show-pointer-symbolic",
                                            "toggle-mode", TRUE,
                                            NULL);
  clutter_actor_add_child (pointer_container, CLUTTER_ACTOR (self->show_pointer_button));
  add_tooltip (self, self->show_pointer_button, _("Show Pointer"));
  g_signal_connect_swapped (self->show_pointer_button, "notify::checked",
                            G_CALLBACK (on_show_pointer_toggled), self);
  clutter_actor_hide (self->cursor);

  screenshot_ui_rebuild_monitor_bins (self);

  g_signal_connect_object (meta_backend_get_monitor_manager (shell_global_get_backend (g)),
                           "monitors-changed", G_CALLBACK (on_monitors_changed), self,
                           G_CONNECT_SWAPPED);

  ui_modes = SHELL_ACTION_MODE_ALL & ~SHELL_ACTION_MODE_LOGIN_SCREEN;
  restricted_modes = ui_modes & ~(SHELL_ACTION_MODE_LOCK_SCREEN | SHELL_ACTION_MODE_UNLOCK_SCREEN);

  keybindings = g_settings_new (SHELL_KEYBINDINGS_SCHEMA);
  shell_wm_add_keybinding (wm, "show-screenshot-ui", keybindings,
                           META_KEY_BINDING_IGNORE_AUTOREPEAT, ui_modes,
                           show_screenshot_ui, self, NULL);
  shell_wm_add_keybinding (wm, "show-screen-recording-ui", keybindings,
                           META_KEY_BINDING_IGNORE_AUTOREPEAT, restricted_modes,
                           show_screen_recording_ui, self, NULL);
  shell_wm_add_keybinding (wm, "screenshot-window", keybindings,
                           META_KEY_BINDING_IGNORE_AUTOREPEAT | META_KEY_BINDING_PER_WINDOW,
                           restricted_modes, screenshot_window, self, NULL);
  shell_wm_add_keybinding (wm, "screenshot", keybindings,
                           META_KEY_BINDING_IGNORE_AUTOREPEAT, ui_modes,
                           screenshot_screen, self, NULL);

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (on_session_updated), self, G_CONNECT_SWAPPED);
  on_session_updated (self);

  return self;
}

/**
 * shell_screenshot_ui_get_default:
 *
 * Returns: (transfer none) (nullable): the screenshot UI, once created
 */
ShellScreenshotUI *
shell_screenshot_ui_get_default (void)
{
  return default_ui;
}

/* ---------------------------------------------------------------------- */
/* Modal helpers for the service's pickers                                */

typedef void (*PickerDone) (gpointer user_data);

typedef struct
{
  ClutterActor *actor;
  ClutterGrab *grab;
  PickerDone done;
  gpointer user_data;
} PickerGrab;

static void
picker_grab_release (PickerGrab *grab)
{
  if (grab->grab)
    {
      shell_global_pop_modal (shell_global_get (), grab->grab);
      grab->grab = NULL;
    }
}

static gboolean
destroy_idle (gpointer data)
{
  clutter_actor_destroy (data);
  return G_SOURCE_REMOVE;
}

/* Ungrabs, then finishes; the actor goes away on idle. */
static void
picker_grab_finish (PickerGrab *grab)
{
  PickerDone done = grab->done;

  if (!done)
    return;

  grab->done = NULL;
  picker_grab_release (grab);
  done (grab->user_data);
  g_idle_add_full (G_PRIORITY_DEFAULT, destroy_idle, g_object_ref (grab->actor), g_object_unref);
}

static gboolean
picker_captured_event (ClutterActor *actor,
                       ClutterEvent *event,
                       PickerGrab   *grab)
{
  if (clutter_event_type (event) == CLUTTER_KEY_PRESS &&
      clutter_event_get_key_symbol (event) == CLUTTER_KEY_Escape)
    {
      picker_grab_finish (grab);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static void
picker_grab_start (PickerGrab   *grab,
                   ClutterActor *actor,
                   PickerDone    done,
                   gpointer      user_data)
{
  ClutterActor *ui_group = shell_global_get_ui_group (shell_global_get ());

  grab->actor = actor;
  grab->done = done;
  grab->user_data = user_data;

  clutter_actor_set_child_above_sibling (ui_group, actor, NULL);
  clutter_actor_show (actor);
  g_signal_connect (actor, "captured-event", G_CALLBACK (picker_captured_event), grab);
  grab->grab = shell_global_push_modal (shell_global_get (), actor, SHELL_ACTION_MODE_NONE);
}

/* ---------------------------------------------------------------------- */
/* SelectArea: drag out a rectangle                                       */

typedef void (*SelectAreaDone) (gboolean            selected,
                                const MtkRectangle *area,
                                gpointer            user_data);

#define SHELL_TYPE_SELECT_AREA (select_area_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotSelectArea, select_area, SHELL, SELECT_AREA, StWidget)

struct _ShellScreenshotSelectArea
{
  StWidget parent_instance;

  int start_x, start_y, last_x, last_y;
  gboolean have_result;
  MtkRectangle result;

  ClutterActor *rubberband;
  ClutterAction *pan_gesture;
  PickerGrab grab;

  SelectAreaDone callback;
  gpointer callback_data;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotSelectArea, select_area, ST_TYPE_WIDGET)

static MtkRectangle
select_area_get_geometry (ShellScreenshotSelectArea *self)
{
  return (MtkRectangle) {
    MIN (self->start_x, self->last_x),
    MIN (self->start_y, self->last_y),
    ABS (self->start_x - self->last_x) + 1,
    ABS (self->start_y - self->last_y) + 1,
  };
}

static void
on_select_pan_update (ShellScreenshotSelectArea *self)
{
  graphene_point_t coords;
  MtkRectangle geometry;

  if (self->have_result)
    return;

  clutter_pan_gesture_get_centroid_abs (CLUTTER_PAN_GESTURE (self->pan_gesture), &coords);
  self->last_x = floorf (coords.x);
  self->last_y = floorf (coords.y);
  geometry = select_area_get_geometry (self);

  clutter_actor_set_position (self->rubberband, geometry.x, geometry.y);
  clutter_actor_set_size (self->rubberband, geometry.width, geometry.height);
  clutter_actor_show (self->rubberband);
}

static void
on_select_pan_begin (ShellScreenshotSelectArea *self)
{
  graphene_point_t coords;

  if (self->have_result)
    return;

  clutter_pan_gesture_get_centroid_abs (CLUTTER_PAN_GESTURE (self->pan_gesture), &coords);
  self->start_x = floorf (coords.x);
  self->start_y = floorf (coords.y);
  clutter_actor_set_position (self->rubberband, self->start_x, self->start_y);
}

static void
on_select_faded (ClutterActor *actor,
                 gboolean      finished,
                 gpointer      user_data)
{
  picker_grab_finish (&SHELL_SELECT_AREA (actor)->grab);
}

static void
on_select_pan_end (ShellScreenshotSelectArea *self)
{
  if (self->have_result)
    return;

  self->result = select_area_get_geometry (self);
  self->have_result = TRUE;
  shell_ease_opacity (CLUTTER_ACTOR (self), 0, 200, CLUTTER_EASE_OUT_QUAD, on_select_faded, NULL);
}

static void
select_area_done (gpointer user_data)
{
  ShellScreenshotSelectArea *self = user_data;

  self->callback (self->have_result, &self->result, self->callback_data);
}

static void
select_area_destroy (ClutterActor *actor)
{
  picker_grab_release (&SHELL_SELECT_AREA (actor)->grab);

  CLUTTER_ACTOR_CLASS (select_area_parent_class)->destroy (actor);
}

static void
select_area_class_init (ShellScreenshotSelectAreaClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = select_area_destroy;
}

static void
select_area_init (ShellScreenshotSelectArea *self)
{
  self->start_x = self->start_y = -1;
}

static void
select_area_select (SelectAreaDone callback,
                    gpointer       user_data)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ShellScreenshotSelectArea *self = g_object_new (SHELL_TYPE_SELECT_AREA,
                                   "visible", FALSE,
                                   "reactive", TRUE,
                                   "x", 0.f,
                                   "y", 0.f,
                                   NULL);

  self->callback = callback;
  self->callback_data = user_data;

  clutter_actor_add_child (shell_global_get_ui_group (shell_global_get ()), CLUTTER_ACTOR (self));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self),
                                clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));

  self->rubberband = g_object_new (ST_TYPE_WIDGET,
                                   "style-class", "select-area-rubberband",
                                   "visible", FALSE,
                                   NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->rubberband);

  self->pan_gesture = clutter_pan_gesture_new ();
  clutter_pan_gesture_set_begin_threshold (CLUTTER_PAN_GESTURE (self->pan_gesture), 0);
  g_signal_connect_swapped (self->pan_gesture, "recognize", G_CALLBACK (on_select_pan_begin), self);
  g_signal_connect_swapped (self->pan_gesture, "pan-update", G_CALLBACK (on_select_pan_update), self);
  g_signal_connect_swapped (self->pan_gesture, "end", G_CALLBACK (on_select_pan_end), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), self->pan_gesture);

  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_CROSSHAIR);

  picker_grab_start (&self->grab, CLUTTER_ACTOR (self), select_area_done, self);
}

/* ---------------------------------------------------------------------- */
/* RecolorEffect: tints the color-pick cursor with the color under it     */

#define SHELL_TYPE_RECOLOR_EFFECT (recolor_effect_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotRecolorEffect, recolor_effect, SHELL, RECOLOR_EFFECT, ClutterShaderEffect)

struct _ShellScreenshotRecolorEffect
{
  ClutterShaderEffect parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotRecolorEffect, recolor_effect, CLUTTER_TYPE_SHADER_EFFECT)

/* Conversion parameters from https://en.wikipedia.org/wiki/YCbCr */
static const char recolor_decl[] =
  "vec3 rgb2yCrCb(vec3 c) {\n"
  "  float y = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;\n"
  "  float cr = 0.7133 * (c.r - y);\n"
  "  float cb = 0.5643 * (c.b - y);\n"
  "  return vec3(y, cr, cb);\n"
  "}\n"
  "uniform vec3 chroma_color;\n"
  "uniform vec3 recolor_color;\n"
  "uniform float threshold;\n"
  "uniform float smoothing;\n";

static const char recolor_src[] =
  "vec3 mask = rgb2yCrCb(chroma_color.rgb);\n"
  "vec3 yCrCb = rgb2yCrCb(cogl_color_out.rgb);\n"
  "float blend = smoothstep(threshold, threshold + smoothing,\n"
  "                         distance(yCrCb.gb, mask.gb));\n"
  "cogl_color_out.rgb = mix(recolor_color, cogl_color_out.rgb, blend);\n";

static CoglSnippet *
recolor_effect_get_static_snippet (ClutterShaderEffect *effect)
{
  return cogl_snippet_new (COGL_SNIPPET_HOOK_FRAGMENT, recolor_decl, recolor_src);
}

static void
recolor_effect_set_color_uniform (ShellScreenshotRecolorEffect *self,
                                  const char                   *name,
                                  const CoglColor              *color)
{
  float values[3] = { color->red / 255.f, color->green / 255.f, color->blue / 255.f };

  clutter_shader_effect_set_uniform_float (CLUTTER_SHADER_EFFECT (self), name, 3, 1, values);
  clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
}

static void
recolor_effect_set_float_uniform (ShellScreenshotRecolorEffect *self,
                                  const char                   *name,
                                  float                        value)
{
  clutter_shader_effect_set_uniform_float (CLUTTER_SHADER_EFFECT (self), name, 1, 1, &value);
  clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
}

static void
recolor_effect_class_init (ShellScreenshotRecolorEffectClass *klass)
{
  CLUTTER_SHADER_EFFECT_CLASS (klass)->get_static_snippet = recolor_effect_get_static_snippet;
}

static void
recolor_effect_init (ShellScreenshotRecolorEffect *self)
{
}

static ShellScreenshotRecolorEffect *
recolor_effect_new (void)
{
  ShellScreenshotRecolorEffect *self = g_object_new (SHELL_TYPE_RECOLOR_EFFECT, NULL);
  CoglColor chroma = { 80, 219, 181, 255 };
  CoglColor none = { 0, 0, 0, 255 };

  recolor_effect_set_color_uniform (self, "recolor_color", &none);
  recolor_effect_set_color_uniform (self, "chroma_color", &chroma);
  recolor_effect_set_float_uniform (self, "threshold", 0.04f);
  recolor_effect_set_float_uniform (self, "smoothing", 0.07f);

  return self;
}

/* ---------------------------------------------------------------------- */
/* PickPixel: pick a color off the screen                                 */

typedef void (*PickPixelDone) (gboolean         picked,
                               const CoglColor *color,
                               gpointer         user_data);

#define SHELL_TYPE_PICK_PIXEL (pick_pixel_get_type ())
G_DECLARE_FINAL_TYPE (ShellScreenshotPickPixel, pick_pixel, SHELL, PICK_PIXEL, StWidget)

struct _ShellScreenshotPickPixel
{
  StWidget parent_instance;

  ShellScreenshot *screenshot;
  gboolean in_pick;
  gboolean have_color;
  CoglColor color;
  gboolean have_result;
  gboolean finish_after_pick;

  ShellScreenshotRecolorEffect *recolor_effect;
  ClutterActor *preview_cursor;
  PickerGrab grab;

  PickPixelDone callback;
  gpointer callback_data;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotPickPixel, pick_pixel, ST_TYPE_WIDGET)

static void pick_pixel_pick_color (ShellScreenshotPickPixel *self, float x, float y);

static void
on_color_picked (GObject      *source,
                 GAsyncResult *result,
                 gpointer      user_data)
{
  g_autoptr (ShellScreenshotPickPixel) self = user_data;
  CoglColor color;

  self->in_pick = FALSE;

  if (shell_screenshot_pick_color_finish (SHELL_SCREENSHOT (source), result, &color, NULL))
    {
      self->color = color;
      self->have_color = TRUE;

      if (self->preview_cursor)
        {
          recolor_effect_set_color_uniform (self->recolor_effect, "recolor_color", &color);
          clutter_actor_show (self->preview_cursor);
        }
    }

  if (self->finish_after_pick)
    {
      self->have_result = self->have_color;
      picker_grab_finish (&self->grab);
    }
}

static void
pick_pixel_pick_color (ShellScreenshotPickPixel *self,
                       float                    x,
                       float                    y)
{
  if (self->in_pick)
    return;

  self->in_pick = TRUE;
  if (self->preview_cursor)
    clutter_actor_set_position (self->preview_cursor, x, y);
  shell_screenshot_pick_color (self->screenshot, x, y, on_color_picked, g_object_ref (self));
}

static void
on_pick_click (ClutterAction            *gesture,
               ShellScreenshotPickPixel *self)
{
  graphene_point_t coords;

  clutter_press_gesture_get_coords_abs (CLUTTER_PRESS_GESTURE (gesture), &coords);

  /* Finish once the color under the click is known. */
  self->finish_after_pick = TRUE;
  self->in_pick = FALSE;
  pick_pixel_pick_color (self, coords.x, coords.y);
}

static void
on_pick_motion (ClutterAction            *controller,
                ClutterSprite            *sprite,
                float                    x,
                float                    y,
                ShellScreenshotPickPixel *self)
{
  if (!self->finish_after_pick)
    pick_pixel_pick_color (self, x, y);
}

static void
pick_pixel_done (gpointer user_data)
{
  ShellScreenshotPickPixel *self = user_data;

  g_clear_pointer (&self->preview_cursor, clutter_actor_destroy);
  self->callback (self->have_result, &self->color, self->callback_data);
}

static void
pick_pixel_destroy (ClutterActor *actor)
{
  ShellScreenshotPickPixel *self = SHELL_PICK_PIXEL (actor);

  picker_grab_release (&self->grab);
  g_clear_pointer (&self->preview_cursor, clutter_actor_destroy);

  CLUTTER_ACTOR_CLASS (pick_pixel_parent_class)->destroy (actor);
}

static void
pick_pixel_finalize (GObject *object)
{
  g_clear_object (&SHELL_PICK_PIXEL (object)->screenshot);

  G_OBJECT_CLASS (pick_pixel_parent_class)->finalize (object);
}

static void
pick_pixel_class_init (ShellScreenshotPickPixelClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = pick_pixel_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = pick_pixel_destroy;
}

static void
pick_pixel_init (ShellScreenshotPickPixel *self)
{
}

static void
pick_pixel_pick (ShellScreenshot *screenshot,
                 PickPixelDone    callback,
                 gpointer         user_data)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterActor *ui_group = shell_global_get_ui_group (shell_global_get ());
  ShellScreenshotPickPixel *self = g_object_new (SHELL_TYPE_PICK_PIXEL,
                                  "visible", FALSE,
                                  "reactive", TRUE,
                                  NULL);
  ClutterAction *click, *motion;
  int x, y;

  self->screenshot = g_object_ref (screenshot);
  self->callback = callback;
  self->callback_data = user_data;

  clutter_actor_add_child (ui_group, CLUTTER_ACTOR (self));
  clutter_actor_add_constraint (CLUTTER_ACTOR (self),
                                clutter_bind_constraint_new (stage, CLUTTER_BIND_ALL, 0));

  click = clutter_click_gesture_new ();
  g_signal_connect (click, "recognize", G_CALLBACK (on_pick_click), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), click);

  motion = clutter_motion_controller_new ();
  g_signal_connect (motion, "motion", G_CALLBACK (on_pick_motion), self);
  clutter_actor_add_action (CLUTTER_ACTOR (self), motion);

  self->recolor_effect = recolor_effect_new ();
  self->preview_cursor = g_object_new (ST_TYPE_ICON,
                                       "icon-name", "color-pick",
                                       "icon-size", meta_prefs_get_cursor_size (),
                                       "visible", FALSE,
                                       NULL);
  clutter_actor_add_effect (self->preview_cursor, CLUTTER_EFFECT (self->recolor_effect));
  clutter_actor_add_child (ui_group, self->preview_cursor);

  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_NONE);

  picker_grab_start (&self->grab, CLUTTER_ACTOR (self), pick_pixel_done, self);

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  pick_pixel_pick_color (self, x, y);
}

/* ---------------------------------------------------------------------- */
/* Flashspot                                                              */

typedef void (*FlashDone) (gpointer user_data);

typedef struct
{
  FlashDone done;
  gpointer user_data;
} FlashData;

static void
on_flash_done (ClutterActor *actor,
               gboolean      finished,
               gpointer      user_data)
{
  FlashData *data = user_data;

  if (data->done)
    data->done (data->user_data);
  g_free (data);
  shell_ease_destroy_actor (actor, finished, NULL);
}

static void
flashspot_fire (const MtkRectangle *area,
                FlashDone           done,
                gpointer            user_data)
{
  ShellLightbox *flash = shell_lightbox_new (shell_global_get_ui_group (shell_global_get ()), TRUE,
                                             SHELL_LIGHTBOX_DEFAULT_FADE_FACTOR, FALSE);
  FlashData *data = g_new0 (FlashData, 1);

  data->done = done;
  data->user_data = user_data;

  st_widget_set_style_class_name (ST_WIDGET (flash), "flashspot");
  clutter_actor_set_size (CLUTTER_ACTOR (flash), area->width, area->height);
  clutter_actor_set_position (CLUTTER_ACTOR (flash), area->x, area->y);
  clutter_actor_set_reactive (CLUTTER_ACTOR (flash), TRUE);

  clutter_actor_show (CLUTTER_ACTOR (flash));
  clutter_actor_set_opacity (CLUTTER_ACTOR (flash), 255);
  shell_ease_opacity (CLUTTER_ACTOR (flash), 0, FLASHSPOT_ANIMATION_OUT_TIME,
                      CLUTTER_EASE_OUT_QUAD, on_flash_done, data);
}

/* ---------------------------------------------------------------------- */
/* ShellScreenshotService: org.gnome.Shell.Screenshot                     */

struct _ShellScreenshotService
{
  GObject parent_instance;

  GDBusConnection *bus;
  guint registration_id;
  guint owner_id;

  GHashTable *shooters;     /* sender -> watch id */
  ShellSenderChecker *sender_checker;
  GSettings *lockdown_settings;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotService, shell_screenshot_service, G_TYPE_OBJECT)

typedef enum
{
  REQUEST_SCREENSHOT,
  REQUEST_WINDOW,
  REQUEST_AREA,
  REQUEST_INTERACTIVE,
  REQUEST_SELECT_AREA,
  REQUEST_FLASH_AREA,
  REQUEST_PICK_COLOR,
} RequestKind;

typedef struct
{
  ShellScreenshotService *service;
  GDBusMethodInvocation *invocation;
  RequestKind kind;
  char *sender;

  ShellScreenshot *shooter;
  GOutputStream *stream;
  GFile *file;
  gboolean flash;
  gboolean flash_started;
  gboolean flash_done;
  gboolean shot_done;
  gboolean shot_ok;

  int x, y, width, height;
  gboolean include_frame, include_cursor;
  char *filename;

  gulong taken_id, closed_id;
} Request;

static void
request_free (Request *request)
{
  if (request->shooter && request->taken_id)
    g_clear_signal_handler (&request->taken_id, request->shooter);
  g_clear_object (&request->service);
  g_clear_object (&request->invocation);
  g_clear_object (&request->shooter);
  g_clear_object (&request->stream);
  g_clear_object (&request->file);
  g_free (request->sender);
  g_free (request->filename);
  g_free (request);
}

static void
service_remove_shooter (ShellScreenshotService *self,
                        const char             *sender)
{
  g_hash_table_remove (self->shooters, sender);
}

static void
on_name_vanished (GDBusConnection *connection,
                  const char      *name,
                  gpointer         user_data)
{
  service_remove_shooter (SHELL_SCREENSHOT_SERVICE (user_data), name);
}

static void
unwatch_name (gpointer data)
{
  g_bus_unwatch_name (GPOINTER_TO_UINT (data));
}

static gboolean
check_area (int x,
            int y,
            int width,
            int height)
{
  return x >= 0 && y >= 0 && width > 0 && height > 0 &&
         x + width <= shell_global_get_screen_width (shell_global_get ()) &&
         y + height <= shell_global_get_screen_height (shell_global_get ());
}

static void
return_failure (Request *request)
{
  g_dbus_method_invocation_return_value (request->invocation, g_variant_new ("(bs)", FALSE, ""));
}

/* Opens the stream to save to: memory (the clipboard) for no filename, the
 * absolute path, or a free name in Pictures (or home). */
static gboolean
request_create_stream (Request *request)
{
  g_autoptr (GError) error = NULL;
  const char *filename = request->filename;

  if (!filename || !*filename)
    {
      request->stream = g_memory_output_stream_new_resizable ();
      return TRUE;
    }

  if (g_path_is_absolute (filename))
    {
      request->file = g_file_new_for_path (filename);
      request->stream = G_OUTPUT_STREAM (g_file_replace (request->file, NULL, FALSE,
                                                         G_FILE_CREATE_NONE, NULL, &error));
    }
  else
    {
      const char *pictures = g_get_user_special_dir (G_USER_DIRECTORY_PICTURES);
      const char *dir = NULL;
      g_autofree char *base = g_str_has_suffix (filename, ".png")
                              ? g_strndup (filename, strlen (filename) - 4)
                              : g_strdup (filename);

      if (pictures && g_file_test (pictures, G_FILE_TEST_EXISTS))
        dir = pictures;
      else if (g_file_test (g_get_home_dir (), G_FILE_TEST_EXISTS))
        dir = g_get_home_dir ();

      if (!dir)
        error = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No folder to save to");

      for (int idx = 0; dir; idx++)
        {
          g_autofree char *name = idx == 0 ? g_strdup_printf ("%s.png", base)
                                           : g_strdup_printf ("%s-%d.png", base, idx);
          g_autofree char *path = g_build_filename (dir, name, NULL);

          g_clear_error (&error);
          g_set_object (&request->file, g_file_new_for_path (path));
          g_object_unref (request->file);

          request->stream = G_OUTPUT_STREAM (g_file_create (request->file, G_FILE_CREATE_NONE,
                                                            NULL, &error));
          if (request->stream || !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_EXISTS))
            break;
        }
    }

  if (!request->stream)
    {
      g_dbus_method_invocation_return_gerror (request->invocation, error);
      g_clear_object (&request->invocation);
      service_remove_shooter (request->service, request->sender);
      return FALSE;
    }

  return TRUE;
}

static void
request_maybe_complete (Request *request)
{
  const char *filename_used = "";
  g_autofree char *path = NULL;

  if (!request->shot_done || (request->flash && !request->flash_done))
    return;

  if (request->shot_ok)
    {
      g_output_stream_close (request->stream, NULL, NULL);

      if (request->file)
        {
          path = g_file_get_path (request->file);
          filename_used = path;
        }
      else
        {
          g_autoptr (GBytes) bytes =
            g_memory_output_stream_steal_as_bytes (G_MEMORY_OUTPUT_STREAM (request->stream));

          st_clipboard_set_content (st_clipboard_get_default (), ST_CLIPBOARD_TYPE_CLIPBOARD,
                                    "image/png", bytes);
        }

      g_dbus_method_invocation_return_value (request->invocation,
                                             g_variant_new ("(bs)", TRUE, filename_used));
    }
  else
    {
      return_failure (request);
    }

  service_remove_shooter (request->service, request->sender);
  request_free (request);
}

static void
on_request_flashed (gpointer user_data)
{
  Request *request = user_data;

  request->flash_done = TRUE;
  request_maybe_complete (request);
}

static void
on_screenshot_taken (ShellScreenshot    *shooter,
                     const MtkRectangle *area,
                     Request            *request)
{
  request->flash_started = TRUE;
  flashspot_fire (area, on_request_flashed, request);
  play_capture_sound ();
}

static void
on_shot_done (GObject      *source,
              GAsyncResult *result,
              gpointer      user_data)
{
  Request *request = user_data;
  ShellScreenshot *shooter = SHELL_SCREENSHOT (source);

  switch (request->kind)
    {
    case REQUEST_AREA:
      request->shot_ok = shell_screenshot_screenshot_area_finish (shooter, result, NULL, NULL);
      break;
    case REQUEST_WINDOW:
      request->shot_ok = shell_screenshot_screenshot_window_finish (shooter, result, NULL, NULL);
      break;
    default:
      request->shot_ok = shell_screenshot_screenshot_finish (shooter, result, NULL, NULL);
      break;
    }

  request->shot_done = TRUE;
  /* A failed shot never flashes; one that failed after the flash started
   * (writing the PNG) waits for it, since the flash calls back into the
   * request when it ends. */
  if (!request->shot_ok && !request->flash_started)
    request->flash = FALSE;
  request_maybe_complete (request);
}

static void
request_take_shot (Request *request)
{
  if (!request_create_stream (request))
    {
      request_free (request);
      return;
    }

  if (request->flash)
    request->taken_id = g_signal_connect (request->shooter, "screenshot-taken",
                                          G_CALLBACK (on_screenshot_taken), request);

  switch (request->kind)
    {
    case REQUEST_AREA:
      shell_screenshot_screenshot_area (request->shooter, request->x, request->y,
                                        request->width, request->height,
                                        request->stream, on_shot_done, request);
      break;
    case REQUEST_WINDOW:
      shell_screenshot_screenshot_window (request->shooter, request->include_frame,
                                          request->include_cursor, request->stream,
                                          on_shot_done, request);
      break;
    default:
      shell_screenshot_screenshot (request->shooter, request->include_cursor,
                                   request->stream, on_shot_done, request);
      break;
    }
}

static void
on_color_result (gboolean         picked,
                 const CoglColor *color,
                 gpointer         user_data)
{
  Request *request = user_data;

  if (picked)
    {
      GVariantBuilder builder;

      g_variant_builder_init (&builder, G_VARIANT_TYPE_VARDICT);
      g_variant_builder_add (&builder, "{sv}", "color",
                             g_variant_new ("(ddd)", color->red / 255.0,
                                            color->green / 255.0, color->blue / 255.0));
      g_dbus_method_invocation_return_value (request->invocation,
                                             g_variant_new ("(a{sv})", &builder));
    }
  else
    {
      g_dbus_method_invocation_return_error_literal (request->invocation, G_IO_ERROR,
                                                     G_IO_ERROR_CANCELLED,
                                                     "Operation was cancelled");
    }

  service_remove_shooter (request->service, request->sender);
  request_free (request);
}

static void
request_with_shooter (Request *request)
{
  ShellScreenshotService *self = request->service;
  guint watch_id;

  request->shooter = shell_screenshot_new ();
  watch_id = g_bus_watch_name_on_connection (self->bus, request->sender,
                                             G_BUS_NAME_WATCHER_FLAGS_NONE,
                                             NULL, on_name_vanished, self, NULL);
  g_hash_table_insert (self->shooters, g_strdup (request->sender), GUINT_TO_POINTER (watch_id));

  if (request->kind == REQUEST_PICK_COLOR)
    pick_pixel_pick (request->shooter, on_color_result, request);
  else
    request_take_shot (request);
}

static void
on_area_selected (gboolean            selected,
                  const MtkRectangle *area,
                  gpointer            user_data)
{
  Request *request = user_data;

  if (selected)
    {
      float scale = shell_global_get_scale_factor (shell_global_get ());

      g_dbus_method_invocation_return_value (request->invocation,
                                             g_variant_new ("(iiii)",
                                                            (int) (area->x / scale),
                                                            (int) (area->y / scale),
                                                            (int) (area->width / scale),
                                                            (int) (area->height / scale)));
    }
  else
    {
      g_dbus_method_invocation_return_error_literal (request->invocation, G_IO_ERROR,
                                                     G_IO_ERROR_CANCELLED,
                                                     "Operation was cancelled");
    }

  request_free (request);
}

static void
on_interactive_taken (ShellScreenshotUI *ui,
                      GFile             *file,
                      Request           *request)
{
  g_autofree char *uri = g_file_get_uri (file);

  g_clear_signal_handler (&request->taken_id, ui);
  g_clear_signal_handler (&request->closed_id, ui);
  g_dbus_method_invocation_return_value (request->invocation, g_variant_new ("(bs)", TRUE, uri));
  request_free (request);
}

static void
on_interactive_closed (ShellScreenshotUI *ui,
                       Request           *request)
{
  g_clear_signal_handler (&request->taken_id, ui);
  g_clear_signal_handler (&request->closed_id, ui);
  return_failure (request);
  request_free (request);
}

static void
request_run_checked (Request *request)
{
  ShellScreenshotUI *ui;

  switch (request->kind)
    {
    case REQUEST_INTERACTIVE:
      ui = shell_screenshot_ui_get_default ();
      if (!ui)
        {
          return_failure (request);
          request_free (request);
          return;
        }

      /* The UI owns these handlers until one of them runs. */
      request->taken_id = g_signal_connect (ui, "screenshot-taken",
                                            G_CALLBACK (on_interactive_taken), request);
      request->closed_id = g_signal_connect (ui, "closed",
                                             G_CALLBACK (on_interactive_closed), request);
      shell_screenshot_ui_open (ui, SHELL_SCREENSHOT_UI_MODE_SCREENSHOT_ONLY);
      return;

    case REQUEST_SELECT_AREA:
      select_area_select (on_area_selected, request);
      return;

    case REQUEST_FLASH_AREA:
      flashspot_fire (&(MtkRectangle) { request->x, request->y, request->width, request->height },
                      NULL, NULL);
      g_dbus_method_invocation_return_value (request->invocation, NULL);
      request_free (request);
      return;

    default:
      request_with_shooter (request);
      return;
    }
}

static void
on_sender_checked (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  Request *request = user_data;
  g_autoptr (GError) error = NULL;

  if (!shell_sender_checker_check_finish (SHELL_SENDER_CHECKER (source), result, &error))
    {
      g_dbus_method_invocation_return_gerror (request->invocation, error);
      request_free (request);
      return;
    }

  request_run_checked (request);
}

static void
handle_screenshot_method (GDBusConnection       *connection,
                          const char            *sender,
                          const char            *object_path,
                          const char            *interface_name,
                          const char            *method_name,
                          GVariant              *parameters,
                          GDBusMethodInvocation *invocation,
                          gpointer               user_data)
{
  ShellScreenshotService *self = user_data;
  Request *request = g_new0 (Request, 1);
  gboolean needs_shooter = TRUE, needs_disk = TRUE, restrict_callers = TRUE;
  float scale = shell_global_get_scale_factor (shell_global_get ());

  request->service = g_object_ref (self);
  request->invocation = g_object_ref (invocation);
  request->sender = g_strdup (sender);

  if (g_strcmp0 (method_name, "Screenshot") == 0)
    {
      request->kind = REQUEST_SCREENSHOT;
      g_variant_get (parameters, "(bbs)", &request->include_cursor, &request->flash,
                     &request->filename);
    }
  else if (g_strcmp0 (method_name, "ScreenshotWindow") == 0)
    {
      request->kind = REQUEST_WINDOW;
      g_variant_get (parameters, "(bbbs)", &request->include_frame, &request->include_cursor,
                     &request->flash, &request->filename);
    }
  else if (g_strcmp0 (method_name, "ScreenshotArea") == 0 ||
           g_strcmp0 (method_name, "FlashArea") == 0)
    {
      gboolean is_flash = g_strcmp0 (method_name, "FlashArea") == 0;

      if (is_flash)
        {
          request->kind = REQUEST_FLASH_AREA;
          needs_shooter = FALSE;
          g_variant_get (parameters, "(iiii)", &request->x, &request->y,
                         &request->width, &request->height);
        }
      else
        {
          request->kind = REQUEST_AREA;
          g_variant_get (parameters, "(iiiibs)", &request->x, &request->y,
                         &request->width, &request->height, &request->flash,
                         &request->filename);
        }

      request->x *= scale;
      request->y *= scale;
      request->width *= scale;
      request->height *= scale;

      if (!check_area (request->x, request->y, request->width, request->height))
        {
          g_dbus_method_invocation_return_error_literal (invocation, G_IO_ERROR,
                                                         G_IO_ERROR_CANCELLED, "Invalid params");
          request_free (request);
          return;
        }
    }
  else if (g_strcmp0 (method_name, "InteractiveScreenshot") == 0)
    {
      request->kind = REQUEST_INTERACTIVE;
      needs_shooter = FALSE;
    }
  else if (g_strcmp0 (method_name, "SelectArea") == 0)
    {
      request->kind = REQUEST_SELECT_AREA;
      needs_shooter = FALSE;
    }
  else if (g_strcmp0 (method_name, "PickColor") == 0)
    {
      request->kind = REQUEST_PICK_COLOR;
      needs_disk = FALSE;
      restrict_callers = FALSE;
    }
  else
    {
      g_dbus_method_invocation_return_error (invocation, G_DBUS_ERROR,
                                             G_DBUS_ERROR_UNKNOWN_METHOD,
                                             "Unknown method %s", method_name);
      request_free (request);
      return;
    }

  if (needs_shooter)
    {
      if (g_hash_table_contains (self->shooters, sender))
        {
          g_dbus_method_invocation_return_error_literal (invocation, G_IO_ERROR, G_IO_ERROR_BUSY,
                                                         "There is an ongoing operation for this sender");
          request_free (request);
          return;
        }

      if (needs_disk && g_settings_get_boolean (self->lockdown_settings, "disable-save-to-disk"))
        {
          g_dbus_method_invocation_return_error_literal (invocation, G_IO_ERROR,
                                                         G_IO_ERROR_PERMISSION_DENIED,
                                                         "Saving to disk is disabled");
          request_free (request);
          return;
        }
    }

  if (restrict_callers)
    shell_sender_checker_check (self->sender_checker, invocation, on_sender_checked, request);
  else
    request_run_checked (request);
}

static const GDBusInterfaceVTable screenshot_vtable = {
  .method_call = handle_screenshot_method,
};

static void
shell_screenshot_service_dispose (GObject *object)
{
  ShellScreenshotService *self = SHELL_SCREENSHOT_SERVICE (object);

  if (self->registration_id)
    g_dbus_connection_unregister_object (self->bus, self->registration_id);
  self->registration_id = 0;
  g_clear_handle_id (&self->owner_id, g_bus_unown_name);
  g_clear_pointer (&self->shooters, g_hash_table_unref);
  g_clear_object (&self->sender_checker);
  g_clear_object (&self->lockdown_settings);
  g_clear_object (&self->bus);

  G_OBJECT_CLASS (shell_screenshot_service_parent_class)->dispose (object);
}

static void
shell_screenshot_service_class_init (ShellScreenshotServiceClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_screenshot_service_dispose;
}

static void
shell_screenshot_service_init (ShellScreenshotService *self)
{
  static const char * const allowlist[] = {
    "io.github.bagel55.Nitronic.Daemon.MediaKeys",
    "org.freedesktop.impl.portal.desktop.nitronic",
    NULL,
  };
  g_autoptr (GError) error = NULL;

  self->shooters = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, unwatch_name);
  self->sender_checker = shell_sender_checker_new (allowlist);
  self->lockdown_settings = g_settings_new (LOCKDOWN_SCHEMA);

  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->bus)
    {
      g_warning ("Screenshot service: no session bus: %s", error->message);
      return;
    }

  self->registration_id =
    g_dbus_connection_register_object (self->bus, SCREENSHOT_OBJECT_PATH,
                                       shell_util_lookup_dbus_interface (SCREENSHOT_BUS_NAME),
                                       &screenshot_vtable, self, NULL, &error);
  if (!self->registration_id)
    g_warning ("Screenshot service: %s", error->message);

  self->owner_id = g_bus_own_name_on_connection (self->bus, SCREENSHOT_BUS_NAME,
                                                 G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                                 NULL, NULL, NULL, NULL);
}
