/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The org.gnome.Shell.Screenshot service: screenshots on request, the
 * area picker, the color picker and the flash. Part of
 * js/ui/screenshot.js's replacement, with shell-screenshot-ui.c.
 */

#include "config.h"

#include "shell-screenshot-ui-private.h"
#include "shell-layout-manager.h"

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
  g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, destroy_idle, g_object_ref (grab->actor), g_object_unref),
                           "[nitronic-shell] screenshot destroy actor");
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
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());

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

G_DEFINE_FINAL_TYPE (ShellScreenshotSelectArea, screenshot_select_area, ST_TYPE_WIDGET)

static MtkRectangle
screenshot_select_area_get_geometry (ShellScreenshotSelectArea *self)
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
  geometry = screenshot_select_area_get_geometry (self);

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

  self->result = screenshot_select_area_get_geometry (self);
  self->have_result = TRUE;
  shell_ease_opacity (CLUTTER_ACTOR (self), 0, 200, CLUTTER_EASE_OUT_QUAD, on_select_faded, NULL);
}

static void
screenshot_select_area_done (gpointer user_data)
{
  ShellScreenshotSelectArea *self = user_data;

  self->callback (self->have_result, &self->result, self->callback_data);
}

static void
screenshot_select_area_destroy (ClutterActor *actor)
{
  picker_grab_release (&SHELL_SELECT_AREA (actor)->grab);

  CLUTTER_ACTOR_CLASS (screenshot_select_area_parent_class)->destroy (actor);
}

static void
screenshot_select_area_class_init (ShellScreenshotSelectAreaClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = screenshot_select_area_destroy;
}

static void
screenshot_select_area_init (ShellScreenshotSelectArea *self)
{
  self->start_x = self->start_y = -1;
}

static void
screenshot_select_area_select (SelectAreaDone callback,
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

  clutter_actor_add_child (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), CLUTTER_ACTOR (self));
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

  picker_grab_start (&self->grab, CLUTTER_ACTOR (self), screenshot_select_area_done, self);
}

/* ---------------------------------------------------------------------- */
/* RecolorEffect: tints the color-pick cursor with the color under it     */

struct _ShellScreenshotRecolorEffect
{
  ClutterShaderEffect parent_instance;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotRecolorEffect, screenshot_recolor_effect, CLUTTER_TYPE_SHADER_EFFECT)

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
screenshot_recolor_effect_get_static_snippet (ClutterShaderEffect *effect)
{
  return cogl_snippet_new (COGL_SNIPPET_HOOK_FRAGMENT, recolor_decl, recolor_src);
}

static void
screenshot_recolor_effect_set_color_uniform (ShellScreenshotRecolorEffect *self,
                                             const char                   *name,
                                             const CoglColor              *color)
{
  float values[3] = { color->red / 255.f, color->green / 255.f, color->blue / 255.f };

  clutter_shader_effect_set_uniform_float (CLUTTER_SHADER_EFFECT (self), name, 3, 1, values);
  clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
}

static void
screenshot_recolor_effect_set_float_uniform (ShellScreenshotRecolorEffect *self,
                                             const char                   *name,
                                             float                        value)
{
  clutter_shader_effect_set_uniform_float (CLUTTER_SHADER_EFFECT (self), name, 1, 1, &value);
  clutter_effect_queue_repaint (CLUTTER_EFFECT (self));
}

static void
screenshot_recolor_effect_class_init (ShellScreenshotRecolorEffectClass *klass)
{
  CLUTTER_SHADER_EFFECT_CLASS (klass)->get_static_snippet = screenshot_recolor_effect_get_static_snippet;
}

static void
screenshot_recolor_effect_init (ShellScreenshotRecolorEffect *self)
{
}

static ShellScreenshotRecolorEffect *
screenshot_recolor_effect_new (void)
{
  ShellScreenshotRecolorEffect *self = g_object_new (SHELL_TYPE_RECOLOR_EFFECT, NULL);
  CoglColor chroma = { 80, 219, 181, 255 };
  CoglColor none = { 0, 0, 0, 255 };

  screenshot_recolor_effect_set_color_uniform (self, "recolor_color", &none);
  screenshot_recolor_effect_set_color_uniform (self, "chroma_color", &chroma);
  screenshot_recolor_effect_set_float_uniform (self, "threshold", 0.04f);
  screenshot_recolor_effect_set_float_uniform (self, "smoothing", 0.07f);

  return self;
}

/* ---------------------------------------------------------------------- */
/* PickPixel: pick a color off the screen                                 */

typedef void (*PickPixelDone) (gboolean         picked,
                               const CoglColor *color,
                               gpointer         user_data);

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

G_DEFINE_FINAL_TYPE (ShellScreenshotPickPixel, screenshot_pick_pixel, ST_TYPE_WIDGET)

static void screenshot_pick_pixel_pick_color (ShellScreenshotPickPixel *self, float x, float y);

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
          screenshot_recolor_effect_set_color_uniform (self->recolor_effect, "recolor_color", &color);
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
screenshot_pick_pixel_pick_color (ShellScreenshotPickPixel *self,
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
  screenshot_pick_pixel_pick_color (self, coords.x, coords.y);
}

static void
on_pick_motion (ClutterAction            *controller,
                ClutterSprite            *sprite,
                float                    x,
                float                    y,
                ShellScreenshotPickPixel *self)
{
  if (!self->finish_after_pick)
    screenshot_pick_pixel_pick_color (self, x, y);
}

static void
screenshot_pick_pixel_done (gpointer user_data)
{
  ShellScreenshotPickPixel *self = user_data;

  g_clear_pointer (&self->preview_cursor, clutter_actor_destroy);
  self->callback (self->have_result, &self->color, self->callback_data);
}

static void
screenshot_pick_pixel_destroy (ClutterActor *actor)
{
  ShellScreenshotPickPixel *self = SHELL_PICK_PIXEL (actor);

  picker_grab_release (&self->grab);
  g_clear_pointer (&self->preview_cursor, clutter_actor_destroy);

  CLUTTER_ACTOR_CLASS (screenshot_pick_pixel_parent_class)->destroy (actor);
}

static void
screenshot_pick_pixel_finalize (GObject *object)
{
  g_clear_object (&SHELL_PICK_PIXEL (object)->screenshot);

  G_OBJECT_CLASS (screenshot_pick_pixel_parent_class)->finalize (object);
}

static void
screenshot_pick_pixel_class_init (ShellScreenshotPickPixelClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = screenshot_pick_pixel_finalize;
  CLUTTER_ACTOR_CLASS (klass)->destroy = screenshot_pick_pixel_destroy;
}

static void
screenshot_pick_pixel_init (ShellScreenshotPickPixel *self)
{
}

static void
screenshot_pick_pixel_pick (ShellScreenshot *screenshot,
                            PickPixelDone    callback,
                            gpointer         user_data)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (shell_layout_manager_get_default ());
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

  self->recolor_effect = screenshot_recolor_effect_new ();
  self->preview_cursor = g_object_new (ST_TYPE_ICON,
                                       "icon-name", "color-pick",
                                       "icon-size", meta_prefs_get_cursor_size (),
                                       "visible", FALSE,
                                       NULL);
  clutter_actor_add_effect (self->preview_cursor, CLUTTER_EFFECT (self->recolor_effect));
  clutter_actor_add_child (ui_group, self->preview_cursor);

  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_NONE);

  picker_grab_start (&self->grab, CLUTTER_ACTOR (self), screenshot_pick_pixel_done, self);

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  screenshot_pick_pixel_pick_color (self, x, y);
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
  ShellLightbox *flash = shell_lightbox_new (shell_layout_manager_get_ui_group (shell_layout_manager_get_default ()), TRUE,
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
  screenshot_play_capture_sound ();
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
    screenshot_pick_pixel_pick (request->shooter, on_color_result, request);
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
      screenshot_select_area_select (on_area_selected, request);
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
