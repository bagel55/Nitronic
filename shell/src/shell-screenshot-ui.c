/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The screenshot UI (Print Screen): pick an area (shell-screenshot-
 * selectors.c), a window or a screen and take a screenshot or record it.
 * The org.gnome.Shell.Screenshot service is in shell-screenshot-service.c.
 * Replaces js/ui/screenshot.js.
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
#include "shell-screencast-error.h"
#include "shell-screenshot-ui-private.h"

#define SCREENCAST_BUS_NAME    "io.github.bagel55.Nitronic.Shell.Screencast"
#define SCREENCAST_OBJECT_PATH "/io/github/bagel55/Nitronic/Shell/Screencast"

#define CTRL_SELECTION_KEYBOARD_INCREMENT 1
#define SELECTION_KEYBOARD_INCREMENT 5

static ClutterBackend *
stage_backend (void)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));

  return clutter_context_get_backend (clutter_actor_get_context (stage));
}

ClutterSeat *
screenshot_get_default_seat (void)
{
  return clutter_backend_get_default_seat (stage_backend ());
}

void
screenshot_play_capture_sound (void)
{
  g_autofree char *path =
    g_build_filename (shell_global_get_datadir (shell_global_get ()), "sounds", "screen-capture.oga", NULL);
  g_autoptr (GFile) file = g_file_new_for_path (path);

  meta_sound_player_play_from_file (meta_display_get_sound_player (shell_global_get_display (shell_global_get ())),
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
    g_warning ("Screenshot UI: error opening %s: %s", what, error->message);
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
      g_message ("Screenshot UI: error showing in files: no default app set for inode/directory");
      return;
    }

  context = shell_global_create_app_launch_context (shell_global_get (), 0, -1);
  if (!g_app_info_launch (app, &files, context, &error))
    g_warning ("Screenshot UI: error showing in files: %s", error->message);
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
          g_message ("Screenshot UI: could not open recent file %s: %s", uri, error->message);
          return;
        }
      g_clear_error (&error);
    }

  g_bookmark_file_add_application (bookmarks, uri, g_get_prgname (), "gio open %u");
  if (!g_bookmark_file_to_file (bookmarks, recent_file, &error))
    g_message ("Screenshot UI: could not save recent file %s: %s", uri, error->message);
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

  screenshot_play_capture_sound ();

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
    g_warning ("Screenshot UI: error capturing screenshot: %s", error->message);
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
        screenshot_window_selector_get_windows (g_ptr_array_index (self->window_selectors, i));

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
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  int n_monitors = meta_display_get_n_monitors (display);
  int primary = meta_display_get_primary_monitor (display);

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

      window_selector = screenshot_window_selector_new (i, st_button_get_checked (self->window_button));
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

  screenshot_area_selector_reset (self->area_selector);
  for (guint i = 0; i < self->window_selectors->len; i++)
    screenshot_window_selector_reset (g_ptr_array_index (self->window_selectors, i));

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
      g_message ("Screenshot UI: error capturing screenshot: %s", error->message);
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
              ShellScreenshotWindowContent *window = screenshot_selector_window_get_content (g_ptr_array_index (windows, i));

              screenshot_window_content_add_cursor_texture (window, cursor_content, &cursor_point, cursor_scale);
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
        screenshot_window_selector_capture (g_ptr_array_index (self->window_selectors, i));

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

      screenshot_area_selector_stop_drag (self->area_selector);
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
      ShellScreenshotWindowContent *window = screenshot_selector_window_get_content (g_ptr_array_index (windows, i));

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
      screenshot_area_selector_get_geometry (self->area_selector, x, y, w, h);
    }
  else if (st_button_get_checked (self->screen_button))
    {
      int index = screenshot_ui_checked_screen_index (self);
      MtkRectangle monitor;

      if (index < 0)
        return;

      meta_display_get_monitor_geometry (shell_global_get_display (shell_global_get ()), index, &monitor);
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
    g_warning ("Screenshot UI: error capturing screenshot: %s", error->message);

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

      window = screenshot_selector_window_get_content (CLUTTER_ACTOR (button));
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
  g_warning ("Screenshot UI: screencast failed during phase %s: %s",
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
      g_message ("Screenshot UI: screencast service crashed during startup, trying again");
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
    screenshot_area_indicator_set_selection_rect (self->screencast_area_indicator, x, y, w, h);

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
      g_message ("Screenshot UI: error stopping screencast%s%s", error ? ": " : "",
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

  shell_screencast_error_quark ();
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
        g_message ("Screenshot UI: error connecting to the screencast service");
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
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  int primary = meta_display_get_primary_monitor (display);
  MtkRectangle monitor = { 0 };

  if (modifier & CLUTTER_CONTROL_MASK)
    return CTRL_SELECTION_KEYBOARD_INCREMENT;

  if (modifier & CLUTTER_SHIFT_MASK)
    {
      if (primary >= 0)
        meta_display_get_monitor_geometry (display, primary, &monitor);
      return screenshot_direction_is_vertical (direction) ? monitor.height : monitor.width;
    }

  return SELECTION_KEYBOARD_INCREMENT;
}

static void
screenshot_ui_move_selection (ShellScreenshotUI   *self,
                              StDirectionType      direction,
                              ClutterModifierType  modifier)
{
  if (st_button_get_checked (self->selection_button))
    screenshot_area_selector_move_in_direction (self->area_selector, direction,
                                                screenshot_ui_get_increment (direction, modifier));
}

static void
screenshot_ui_resize_selection (ShellScreenshotUI   *self,
                                StDirectionType      direction,
                                ClutterModifierType  modifier)
{
  if (st_button_get_checked (self->selection_button))
    screenshot_area_selector_resize_in_direction (self->area_selector, direction,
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
      screenshot_area_selector_move_in_direction (self->area_selector, direction,
                                                  screenshot_ui_get_increment (direction, modifiers));
      break;
    case KEY_RESET:
      screenshot_area_selector_reset_area (self->area_selector);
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
      g_warning ("Screenshot UI: error capturing screenshot: %s", error ? error->message : "no content");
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
    g_warning ("Screenshot UI: error capturing screenshot: %s", error ? error->message : "no content");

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