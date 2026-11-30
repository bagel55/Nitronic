/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Records the screen or an area of it to a file: asks the compositor for a
 * PipeWire stream of the area and encodes it with GStreamer, trying hardware
 * encoders first and falling back to software ones. A pipeline that crashed
 * the service is remembered for the session and skipped next time. One
 * recording per client; it stops when the client asks or goes away. The
 * service quits once idle.
 */
#include "config.h"

#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>

#define SERVICE_NAME "io.github.bagel55.Nitronic.Shell.Screencast"
#define OBJECT_PATH "/io/github/bagel55/Nitronic/Shell/Screencast"
#define INTERFACE_NAME "io.github.bagel55.Nitronic.Shell.Screencast"
#define SHELL_NAME "org.gnome.Shell"

#define INTROSPECT_NAME "io.github.bagel55.Nitronic.Shell.Introspect"
#define INTROSPECT_PATH "/io/github/bagel55/Nitronic/Shell/Introspect"

#define MUTTER_SCREEN_CAST_NAME "org.gnome.Mutter.ScreenCast"
#define MUTTER_SCREEN_CAST_PATH "/org/gnome/Mutter/ScreenCast"
#define MUTTER_SCREEN_CAST_IFACE "org.gnome.Mutter.ScreenCast"
#define MUTTER_SESSION_IFACE "org.gnome.Mutter.ScreenCast.Session"
#define MUTTER_STREAM_IFACE "org.gnome.Mutter.ScreenCast.Stream"

#define IDLE_SHUTDOWN_TIME 2 /* s */

#define DEFAULT_FRAMERATE 30
#define DEFAULT_DRAW_CURSOR TRUE

#define PIPELINE_BLOCKLIST_FILENAME "nitronic-shell-screencast-pipeline-blocklist"

/* Error names other software (and the shell's screenshot UI) match on. */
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

typedef struct
{
  const char *id;
  const char *file_extension;
  const char *pipeline;
} PipelineConfig;

static const PipelineConfig pipelines[] = {
  {
    "hwenc-dmabuf-h264-vaapi-lp", "mp4",
    "capsfilter caps=video/x-raw(memory:DMABuf),format=DMA_DRM,max-framerate=%F/1 ! "
    "vapostproc ! "
    "vah264lpenc rate-control=vbr bitrate=2048 target-percentage=50 ! "
    "queue ! "
    "h264parse ! "
    "mp4mux fragment-duration=500 fragment-mode=first-moov-then-finalise",
  },
  {
    "hwenc-dmabuf-h264-vaapi", "mp4",
    "capsfilter caps=video/x-raw(memory:DMABuf),format=DMA_DRM,max-framerate=%F/1 ! "
    "vapostproc ! "
    "vah264enc rate-control=vbr bitrate=2048 target-percentage=50 ! "
    "queue ! "
    "h264parse ! "
    "mp4mux fragment-duration=500 fragment-mode=first-moov-then-finalise",
  },
  {
    "swenc-dmabuf-h264-openh264", "mp4",
    "capsfilter caps=video/x-raw(memory:DMABuf),max-framerate=%F/1 ! "
    "glupload ! glcolorconvert ! gldownload ! "
    "queue ! "
    "openh264enc deblocking=off background-detection=false complexity=low adaptive-quantization=false qp-max=26 qp-min=26 multi-thread=%T slice-mode=auto ! "
    "queue ! "
    "h264parse ! "
    "mp4mux fragment-duration=500 fragment-mode=first-moov-then-finalise",
  },
  {
    "swenc-memfd-h264-openh264", "mp4",
    "capsfilter caps=video/x-raw,max-framerate=%F/1 ! "
    "videoconvert chroma-mode=none dither=none matrix-mode=output-only n-threads=%T ! "
    "queue ! "
    "openh264enc deblocking=off background-detection=false complexity=low adaptive-quantization=false qp-max=26 qp-min=26 multi-thread=%T slice-mode=auto ! "
    "queue ! "
    "h264parse ! "
    "mp4mux fragment-duration=500 fragment-mode=first-moov-then-finalise",
  },
  {
    "swenc-dmabuf-vp8-vp8enc", "webm",
    "capsfilter caps=video/x-raw(memory:DMABuf),max-framerate=%F/1 ! "
    "glupload ! glcolorconvert ! gldownload ! "
    "queue ! "
    "vp8enc cpu-used=16 max-quantizer=17 deadline=1 keyframe-mode=disabled threads=%T static-threshold=1000 buffer-size=20000 ! "
    "queue ! "
    "webmmux",
  },
  {
    "swenc-memfd-vp8-vp8enc", "webm",
    "capsfilter caps=video/x-raw,max-framerate=%F/1 ! "
    "videoconvert chroma-mode=none dither=none matrix-mode=output-only n-threads=%T ! "
    "queue ! "
    "vp8enc cpu-used=16 max-quantizer=17 deadline=1 keyframe-mode=disabled threads=%T static-threshold=1000 buffer-size=20000 ! "
    "queue ! "
    "webmmux",
  },
};

#define FALLBACK_PIPELINE (&pipelines[G_N_ELEMENTS (pipelines) - 1])

typedef enum
{
  PIPELINE_STATE_INIT,
  PIPELINE_STATE_STARTING,
  PIPELINE_STATE_PLAYING,
  PIPELINE_STATE_FLUSHING,
  PIPELINE_STATE_STOPPED,
  PIPELINE_STATE_ERROR,
} PipelineState;

static const char * const pipeline_state_names[] = {
  "INIT", "STARTING", "PLAYING", "FLUSHING", "STOPPED", "ERROR",
};

typedef enum
{
  SESSION_STATE_INIT,
  SESSION_STATE_ACTIVE,
  SESSION_STATE_STOPPED,
} SessionState;

typedef struct _Service Service;
typedef struct _Recorder Recorder;

struct _Service
{
  GMainLoop *loop;
  GDBusConnection *connection;
  GDBusInterfaceInfo *interface_info;
  guint object_id;

  gboolean can_screencast;
  GSettings *lockdown_settings;

  char *shell_name;
  guint hold_count;
  guint shutdown_timeout_id;

  /* unique name -> name watch id, of every client that called us */
  GHashTable *senders;
  /* unique name -> Recorder */
  GHashTable *recorders;
};

struct _Recorder
{
  grefcount ref_count;
  Service *service;
  char *sender;

  int x, y, width, height;
  char *file_path_stem;
  char *file_path;

  char *pipeline_string;
  int framerate;
  gboolean draw_cursor;

  GFile *blocklist_file;
  GPtrArray *blocklist_from_previous_crashes;

  guint name_watch_id;

  GCancellable *cancellable;
  char *session_path;
  SessionState session_state;
  guint session_closed_id;
  char *stream_path;
  guint stream_added_id;
  guint32 node_id;

  PipelineState pipeline_state;
  GstElement *pipeline;
  guint bus_watch_id;
  gboolean custom_pipeline_tried;
  guint next_pipeline;

  GDBusMethodInvocation *start_invocation;
  GDBusMethodInvocation *stop_invocation;
  /* once started, errors are reported with the Error signal */
  gboolean started;
};

static void service_hold (Service *service);
static void service_release (Service *service);
static void service_remove_recorder (Service    *service,
                                     const char *sender);
static void recorder_try_next_pipeline (Recorder *recorder);

/* Recorder */

static Recorder *
recorder_ref (Recorder *recorder)
{
  g_ref_count_inc (&recorder->ref_count);
  return recorder;
}

static void
recorder_unref (Recorder *recorder)
{
  if (!g_ref_count_dec (&recorder->ref_count))
    return;

  g_cancellable_cancel (recorder->cancellable);
  g_clear_object (&recorder->cancellable);
  g_clear_handle_id (&recorder->bus_watch_id, g_source_remove);
  if (recorder->pipeline)
    gst_element_set_state (recorder->pipeline, GST_STATE_NULL);
  g_clear_object (&recorder->pipeline);
  g_clear_handle_id (&recorder->name_watch_id, g_bus_unwatch_name);
  if (recorder->session_closed_id)
    g_dbus_connection_signal_unsubscribe (recorder->service->connection,
                                          recorder->session_closed_id);
  if (recorder->stream_added_id)
    g_dbus_connection_signal_unsubscribe (recorder->service->connection,
                                          recorder->stream_added_id);
  g_clear_object (&recorder->start_invocation);
  g_clear_object (&recorder->stop_invocation);
  g_clear_object (&recorder->blocklist_file);
  g_clear_pointer (&recorder->blocklist_from_previous_crashes, g_ptr_array_unref);
  g_free (recorder->sender);
  g_free (recorder->file_path_stem);
  g_free (recorder->file_path);
  g_free (recorder->pipeline_string);
  g_free (recorder->session_path);
  g_free (recorder->stream_path);
  g_free (recorder);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (Recorder, recorder_unref)

static void
recorder_update_crash_blocklist (Recorder   *recorder,
                                 const char *extra_id)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (JsonBuilder) builder = NULL;
  g_autoptr (JsonGenerator) generator = NULL;
  g_autoptr (JsonNode) root = NULL;
  g_autofree char *contents = NULL;
  GPtrArray *previous = recorder->blocklist_from_previous_crashes;

  if (previous->len == 0 && !extra_id)
    {
      if (!g_file_delete (recorder->blocklist_file, NULL, &error) &&
          !g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        g_message ("Failed to update pipeline-blocklist file: %s", error->message);
      return;
    }

  builder = json_builder_new ();
  json_builder_begin_array (builder);
  for (guint i = 0; i < previous->len; i++)
    json_builder_add_string_value (builder, g_ptr_array_index (previous, i));
  if (extra_id)
    json_builder_add_string_value (builder, extra_id);
  json_builder_end_array (builder);

  root = json_builder_get_root (builder);
  generator = json_generator_new ();
  json_generator_set_root (generator, root);
  contents = json_generator_to_data (generator, NULL);

  if (!g_file_replace_contents (recorder->blocklist_file, contents, strlen (contents),
                                NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL, &error))
    g_message ("Failed to update pipeline-blocklist file: %s", error->message);
}

static void
recorder_add_recent_item (Recorder *recorder)
{
  g_autoptr (GFile) file = NULL;
  g_autofree char *uri = NULL;

  if (!gdk_display_get_default ())
    return;

  file = g_file_new_for_path (recorder->file_path);
  uri = g_file_get_uri (file);
  gtk_recent_manager_add_item (gtk_recent_manager_get_default (), uri);
}

static void
recorder_teardown_pipeline (Recorder *recorder)
{
  if (!recorder->pipeline)
    return;

  g_clear_handle_id (&recorder->bus_watch_id, g_source_remove);
  if (gst_element_set_state (recorder->pipeline, GST_STATE_NULL) != GST_STATE_CHANGE_SUCCESS)
    g_warning ("Failed to set pipeline state to NULL");

  recorder->pipeline_state = PIPELINE_STATE_STOPPED;
  g_clear_object (&recorder->pipeline);
}

static void
recorder_unwatch_sender (Recorder *recorder)
{
  g_clear_handle_id (&recorder->name_watch_id, g_bus_unwatch_name);
}

static void
recorder_stop_session (Recorder *recorder)
{
  if (recorder->session_state != SESSION_STATE_ACTIVE)
    return;

  recorder->session_state = SESSION_STATE_STOPPED;
  g_dbus_connection_call (recorder->service->connection, MUTTER_SCREEN_CAST_NAME,
                          recorder->session_path, MUTTER_SESSION_IFACE, "Stop",
                          NULL, NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                          NULL, NULL, NULL);
}

/* The recording ended with an error: clean up and tell whoever is waiting. */
static void
recorder_bail_out (Recorder   *recorder,
                   int         code,
                   const char *message)
{
  g_autoptr (Recorder) self = recorder_ref (recorder);
  g_autoptr (GError) error = g_error_new_literal (SCREENCAST_ERROR, code, message);
  Service *service = recorder->service;

  g_debug ("Bailing out with error %s", message);

  /* A pipeline error leaves the failing pipeline on the blocklist for next
   * time. Other errors don't depend on the pipeline, so let it be tried
   * again. */
  if (code != SCREENCAST_ERROR_PIPELINE_ERROR)
    recorder_update_crash_blocklist (recorder, NULL);

  recorder_teardown_pipeline (recorder);
  recorder_unwatch_sender (recorder);
  recorder_stop_session (recorder);
  g_cancellable_cancel (recorder->cancellable);

  if (recorder->start_invocation)
    {
      g_dbus_method_invocation_return_gerror (g_steal_pointer (&recorder->start_invocation),
                                              error);
      service_remove_recorder (service, recorder->sender);
      return;
    }

  if (recorder->stop_invocation)
    {
      g_warning ("%s: Error while stopping recorder: %s", recorder->sender, message);
      g_dbus_method_invocation_return_value (g_steal_pointer (&recorder->stop_invocation),
                                             g_variant_new ("(b)", TRUE));
    }

  if (recorder->started &&
      g_hash_table_lookup (service->recorders, recorder->sender) == recorder)
    {
      g_autofree char *name = g_dbus_error_encode_gerror (error);

      g_warning ("Fatal error while recording: %s", message);
      service_remove_recorder (service, recorder->sender);
      g_dbus_connection_emit_signal (service->connection, NULL, OBJECT_PATH, INTERFACE_NAME,
                                     "Error", g_variant_new ("(ss)", name, message), NULL);
    }
}

static void
recorder_fatal_pipeline_error (Recorder   *recorder,
                               int         code,
                               const char *message)
{
  recorder->pipeline_state = PIPELINE_STATE_ERROR;
  recorder_bail_out (recorder, code, message);
}

static void
on_sender_vanished (GDBusConnection *connection,
                    const char      *name,
                    gpointer         user_data)
{
  recorder_bail_out (user_data, SCREENCAST_ERROR_RECORDER_ERROR, "Sender has vanished");
}

static void
on_session_closed (GDBusConnection *connection,
                   const char      *sender_name,
                   const char      *object_path,
                   const char      *interface_name,
                   const char      *signal_name,
                   GVariant        *parameters,
                   gpointer         user_data)
{
  Recorder *recorder = user_data;

  if (recorder->session_state == SESSION_STATE_STOPPED)
    return; /* we closed the session ourselves */

  recorder->session_state = SESSION_STATE_STOPPED;
  recorder_bail_out (recorder, SCREENCAST_ERROR_RECORDER_ERROR, "Session closed unexpectedly");
}

static gboolean
on_bus_message (GstBus     *bus,
                GstMessage *message,
                gpointer    user_data)
{
  g_autoptr (Recorder) recorder = recorder_ref (user_data);

  switch (GST_MESSAGE_TYPE (message))
    {
    case GST_MESSAGE_STATE_CHANGED:
      {
        GstState new_state;

        gst_message_parse_state_changed (message, NULL, &new_state, NULL);
        if (recorder->pipeline_state == PIPELINE_STATE_STARTING &&
            GST_MESSAGE_SRC (message) == GST_OBJECT (recorder->pipeline) &&
            new_state == GST_STATE_PLAYING)
          {
            recorder->pipeline_state = PIPELINE_STATE_PLAYING;
            recorder->started = TRUE;
            g_dbus_method_invocation_return_value (g_steal_pointer (&recorder->start_invocation),
                                                   g_variant_new ("(bs)", TRUE,
                                                                  recorder->file_path));
          }
        break;
      }

    case GST_MESSAGE_EOS:
      switch (recorder->pipeline_state)
        {
        case PIPELINE_STATE_STARTING:
          g_debug ("Received EOS message while trying to start pipeline");
          recorder_try_next_pipeline (recorder);
          break;

        case PIPELINE_STATE_PLAYING:
          recorder_add_recent_item (recorder);
          recorder_fatal_pipeline_error (recorder, SCREENCAST_ERROR_PIPELINE_ERROR,
                                         "Unexpected EOS message");
          break;

        case PIPELINE_STATE_FLUSHING:
          /* the pipeline ran and didn't crash; take it off the blocklist */
          recorder_update_crash_blocklist (recorder, NULL);
          recorder_add_recent_item (recorder);

          recorder_teardown_pipeline (recorder);
          recorder_unwatch_sender (recorder);
          recorder_stop_session (recorder);

          g_dbus_method_invocation_return_value (g_steal_pointer (&recorder->stop_invocation),
                                                 g_variant_new ("(b)", TRUE));
          service_remove_recorder (recorder->service, recorder->sender);
          break;

        default:
          /* there is no pipeline in the other states */
          break;
        }
      break;

    case GST_MESSAGE_ERROR:
      {
        g_autoptr (GError) error = NULL;

        gst_message_parse_error (message, &error, NULL);

        switch (recorder->pipeline_state)
          {
          case PIPELINE_STATE_STARTING:
            g_debug ("Received ERROR message while trying to start pipeline: %s",
                     error->message);
            recorder_try_next_pipeline (recorder);
            break;

          case PIPELINE_STATE_PLAYING:
          case PIPELINE_STATE_FLUSHING:
            if (g_error_matches (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_NO_SPACE_LEFT))
              {
                recorder_fatal_pipeline_error (recorder, SCREENCAST_ERROR_OUT_OF_DISK_SPACE,
                                               "Out of disk space");
              }
            else
              {
                g_autofree char *text =
                  g_strdup_printf ("GStreamer error while in state %s: %s",
                                   pipeline_state_names[recorder->pipeline_state],
                                   error->message);

                recorder_fatal_pipeline_error (recorder, SCREENCAST_ERROR_PIPELINE_ERROR, text);
              }
            break;

          default:
            break;
          }
        break;
      }

    default:
      break;
    }

  return G_SOURCE_CONTINUE;
}

static char *
substitute_variables (const char *description,
                      int         framerate)
{
  g_autofree char *threads = g_strdup_printf ("%u", CLAMP (g_get_num_processors (), 1, 64));
  g_autofree char *rate = g_strdup_printf ("%d", framerate);
  GString *string = g_string_new (description);

  g_string_replace (string, "%T", threads, 0);
  g_string_replace (string, "%F", rate, 0);
  return g_string_free (string, FALSE);
}

static GstElement *
recorder_create_pipeline (Recorder    *recorder,
                          const char  *description,
                          const char  *file_extension,
                          GError     **error)
{
  g_autofree char *final = substitute_variables (description, recorder->framerate);
  g_autofree char *full = NULL;
  g_autoptr (GstElement) sink = NULL;
  GstElement *pipeline;

  g_free (recorder->file_path);
  recorder->file_path = file_extension
    ? g_strdup_printf ("%s.%s", recorder->file_path_stem, file_extension)
    : g_strdup (recorder->file_path_stem);

  full = g_strdup_printf ("pipewiresrc path=%u do-timestamp=true keepalive-time=1000 "
                          "resend-last=true ! %s ! filesink name=sink",
                          recorder->node_id, final);

  pipeline = gst_parse_launch_full (full, NULL, GST_PARSE_FLAG_FATAL_ERRORS, error);
  if (!pipeline)
    return NULL;

  /* set apart from the description so any file name works */
  sink = gst_bin_get_by_name (GST_BIN (pipeline), "sink");
  g_object_set (sink, "location", recorder->file_path, NULL);

  return pipeline;
}

static gboolean
recorder_next_config (Recorder              *recorder,
                      const PipelineConfig **config)
{
  if (recorder->pipeline_string)
    {
      static PipelineConfig custom;

      if (recorder->custom_pipeline_tried)
        return FALSE;

      recorder->custom_pipeline_tried = TRUE;
      custom.id = NULL;
      custom.file_extension = NULL;
      custom.pipeline = NULL;
      *config = &custom;
      return TRUE;
    }

  /* the other pipelines need a PipeWire that can fall back from DMA-BUF */
  if (!gst_registry_check_feature_version (gst_registry_get (), "pipewiresrc", 0, 3, 67))
    {
      if (recorder->next_pipeline > 0)
        return FALSE;
      recorder->next_pipeline = G_N_ELEMENTS (pipelines);
      *config = FALLBACK_PIPELINE;
      return TRUE;
    }

  if (recorder->next_pipeline >= G_N_ELEMENTS (pipelines))
    return FALSE;

  *config = &pipelines[recorder->next_pipeline++];
  return TRUE;
}

static gboolean
blocklisted (Recorder   *recorder,
             const char *id)
{
  GPtrArray *blocklist = recorder->blocklist_from_previous_crashes;

  for (guint i = 0; id && i < blocklist->len; i++)
    {
      if (g_str_equal (g_ptr_array_index (blocklist, i), id))
        return TRUE;
    }
  return FALSE;
}

static void
recorder_try_next_pipeline (Recorder *recorder)
{
  const PipelineConfig *config;

  while (TRUE)
    {
      g_autoptr (GError) error = NULL;
      g_autofree char *custom = NULL;
      g_autoptr (GstBus) bus = NULL;
      GstStateChangeReturn ret;

      if (recorder->file_path)
        {
          g_unlink (recorder->file_path);
          g_clear_pointer (&recorder->file_path, g_free);
        }

      if (!recorder_next_config (recorder, &config))
        {
          recorder_fatal_pipeline_error (recorder, SCREENCAST_ERROR_ALL_PIPELINES_FAILED,
                                         "All pipelines failed to start");
          return;
        }

      if (blocklisted (recorder, config->id))
        {
          g_info ("Skipping pipeline '%s' due to pipeline blocklist", config->id);
          continue;
        }

      if (recorder->pipeline)
        {
          g_clear_handle_id (&recorder->bus_watch_id, g_source_remove);
          if (gst_element_set_state (recorder->pipeline, GST_STATE_NULL) != GST_STATE_CHANGE_SUCCESS)
            g_warning ("Failed to set pipeline state to NULL");
          g_clear_object (&recorder->pipeline);
        }

      if (!config->id)
        custom = g_strdup_printf ("capsfilter caps=video/x-raw,max-framerate=%%F/1 ! %s",
                                  recorder->pipeline_string);

      g_debug ("Creating pipeline for config %s", config->id ? config->id : "(custom)");
      recorder->pipeline = recorder_create_pipeline (recorder,
                                                     custom ? custom : config->pipeline,
                                                     config->file_extension, &error);
      if (!recorder->pipeline)
        {
          g_debug ("Failed to create pipeline: %s", error->message);
          continue;
        }
      gst_object_ref_sink (recorder->pipeline);

      /* Put the pipeline on the blocklist, so it's skipped next time if it
       * crashes us; it comes off again on success or on errors that have
       * nothing to do with it. */
      if (config->id)
        recorder_update_crash_blocklist (recorder, config->id);

      bus = gst_element_get_bus (recorder->pipeline);
      recorder->bus_watch_id = gst_bus_add_watch (bus, on_bus_message, recorder);

      ret = gst_element_set_state (recorder->pipeline, GST_STATE_PLAYING);
      if (ret == GST_STATE_CHANGE_SUCCESS || ret == GST_STATE_CHANGE_ASYNC)
        return; /* wait for the state change to PLAYING on the bus */

      g_debug ("Setting PLAYING state on pipeline returned %s",
               gst_element_state_change_return_get_name (ret));
    }
}

static void
on_stream_added (GDBusConnection *connection,
                 const char      *sender_name,
                 const char      *object_path,
                 const char      *interface_name,
                 const char      *signal_name,
                 GVariant        *parameters,
                 gpointer         user_data)
{
  Recorder *recorder = user_data;

  if (!g_variant_is_of_type (parameters, G_VARIANT_TYPE ("(u)")) ||
      recorder->pipeline_state != PIPELINE_STATE_INIT)
    return;

  g_variant_get (parameters, "(u)", &recorder->node_id);
  recorder->pipeline_state = PIPELINE_STATE_STARTING;
  recorder_try_next_pipeline (recorder);
}

static void
on_session_started (GObject      *source,
                    GAsyncResult *result,
                    gpointer      user_data)
{
  g_autoptr (Recorder) recorder = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!reply)
    {
      g_dbus_error_strip_remote_error (error);
      recorder_bail_out (recorder, SCREENCAST_ERROR_RECORDER_ERROR, error->message);
    }
}

static void
on_area_recorded (GObject      *source,
                  GAsyncResult *result,
                  gpointer      user_data)
{
  g_autoptr (Recorder) recorder = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;
  Service *service;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;

  if (!reply)
    {
      g_dbus_error_strip_remote_error (error);
      recorder_bail_out (recorder, SCREENCAST_ERROR_RECORDER_ERROR, error->message);
      return;
    }

  service = recorder->service;
  g_variant_get (reply, "(o)", &recorder->stream_path);
  recorder->stream_added_id =
    g_dbus_connection_signal_subscribe (service->connection, MUTTER_SCREEN_CAST_NAME,
                                        MUTTER_STREAM_IFACE, "PipeWireStreamAdded",
                                        recorder->stream_path, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE,
                                        on_stream_added, recorder, NULL);

  recorder->session_state = SESSION_STATE_ACTIVE;
  g_dbus_connection_call (service->connection, MUTTER_SCREEN_CAST_NAME, recorder->session_path,
                          MUTTER_SESSION_IFACE, "Start", NULL, NULL,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, recorder->cancellable,
                          on_session_started, recorder_ref (recorder));
}

static void
recorder_start (Recorder *recorder)
{
  GVariantBuilder properties;

  g_debug ("Start recording");

  g_variant_builder_init (&properties, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&properties, "{sv}", "is-recording", g_variant_new_boolean (TRUE));
  g_variant_builder_add (&properties, "{sv}", "cursor-mode",
                         g_variant_new_uint32 (recorder->draw_cursor ? 1 : 0));

  g_dbus_connection_call (recorder->service->connection, MUTTER_SCREEN_CAST_NAME,
                          recorder->session_path, MUTTER_SESSION_IFACE, "RecordArea",
                          g_variant_new ("(iiiia{sv})", recorder->x, recorder->y,
                                         recorder->width, recorder->height, &properties),
                          G_VARIANT_TYPE ("(o)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                          recorder->cancellable, on_area_recorded, recorder_ref (recorder));
}

static void
recorder_stop (Recorder              *recorder,
               GDBusMethodInvocation *invocation)
{
  if (recorder->start_invocation || !recorder->pipeline)
    {
      /* GNOME left the recording running with no way to stop it */
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(b)", TRUE));
      recorder_bail_out (recorder, SCREENCAST_ERROR_RECORDER_ERROR,
                         "Recording was stopped while starting");
      return;
    }

  if (recorder->stop_invocation)
    {
      /* already stopping; the first request gets the result */
      g_dbus_method_invocation_return_value (invocation, g_variant_new ("(b)", TRUE));
      return;
    }

  g_debug ("Stop recording");
  recorder->stop_invocation = g_object_ref (invocation);
  recorder->pipeline_state = PIPELINE_STATE_FLUSHING;
  gst_element_send_event (recorder->pipeline, gst_event_new_eos ());
}

static GPtrArray *
load_blocklist (GFile   *file,
                GError **error)
{
  g_autoptr (GPtrArray) blocklist = g_ptr_array_new_with_free_func (g_free);
  g_autoptr (JsonParser) parser = NULL;
  g_autoptr (GError) local_error = NULL;
  g_autofree char *contents = NULL;
  gsize length;
  JsonNode *root;

  if (!g_file_load_contents (file, NULL, &contents, &length, NULL, &local_error))
    {
      if (g_error_matches (local_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        return g_steal_pointer (&blocklist);
      g_propagate_error (error, g_steal_pointer (&local_error));
      return NULL;
    }

  parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, contents, length, error))
    return NULL;

  root = json_parser_get_root (parser);
  if (root && JSON_NODE_HOLDS_ARRAY (root))
    {
      JsonArray *array = json_node_get_array (root);

      for (guint i = 0; i < json_array_get_length (array); i++)
        {
          JsonNode *node = json_array_get_element (array, i);

          if (JSON_NODE_HOLDS_VALUE (node) && json_node_get_value_type (node) == G_TYPE_STRING)
            g_ptr_array_add (blocklist, g_strdup (json_node_get_string (node)));
        }
    }

  return g_steal_pointer (&blocklist);
}

static Recorder *
recorder_new (Service                *service,
              GDBusMethodInvocation  *invocation,
              const char             *session_path,
              int                     x,
              int                     y,
              int                     width,
              int                     height,
              const char             *file_path_stem,
              GVariant               *options,
              GError                **error)
{
  g_autoptr (Recorder) recorder = g_new0 (Recorder, 1);
  g_autoptr (GFile) file = g_file_new_for_path (file_path_stem);
  g_autoptr (GFile) dir = g_file_get_parent (file);
  g_autofree char *blocklist_path = NULL;
  g_autoptr (GError) local_error = NULL;

  g_ref_count_init (&recorder->ref_count);
  recorder->service = service;
  recorder->sender = g_strdup (g_dbus_method_invocation_get_sender (invocation));
  recorder->x = x;
  recorder->y = y;
  recorder->width = width;
  recorder->height = height;
  recorder->file_path_stem = g_strdup (file_path_stem);
  recorder->framerate = DEFAULT_FRAMERATE;
  recorder->draw_cursor = DEFAULT_DRAW_CURSOR;
  recorder->cancellable = g_cancellable_new ();
  recorder->session_path = g_strdup (session_path);

  blocklist_path = g_build_filename (g_get_user_runtime_dir (), PIPELINE_BLOCKLIST_FILENAME, NULL);
  recorder->blocklist_file = g_file_new_for_path (blocklist_path);

  if (dir && !g_file_make_directory_with_parents (dir, NULL, &local_error) &&
      !g_error_matches (local_error, G_IO_ERROR, G_IO_ERROR_EXISTS))
    {
      g_propagate_error (error, g_steal_pointer (&local_error));
      return NULL;
    }

  recorder->blocklist_from_previous_crashes = load_blocklist (recorder->blocklist_file, error);
  if (!recorder->blocklist_from_previous_crashes)
    return NULL;

  g_variant_lookup (options, "pipeline", "s", &recorder->pipeline_string);
  g_variant_lookup (options, "framerate", "i", &recorder->framerate);
  g_variant_lookup (options, "draw-cursor", "b", &recorder->draw_cursor);

  recorder->name_watch_id =
    g_bus_watch_name_on_connection (service->connection, recorder->sender,
                                    G_BUS_NAME_WATCHER_FLAGS_NONE,
                                    NULL, on_sender_vanished, recorder, NULL);

  recorder->session_closed_id =
    g_dbus_connection_signal_subscribe (service->connection, MUTTER_SCREEN_CAST_NAME,
                                        MUTTER_SESSION_IFACE, "Closed", session_path, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE,
                                        on_session_closed, recorder, NULL);

  recorder->start_invocation = g_object_ref (invocation);
  return g_steal_pointer (&recorder);
}

/* Service */

static void
service_maybe_shutdown (Service *service)
{
  if (g_getenv ("SHELL_DBUS_PERSIST"))
    return;

  if (service->shell_name && service->hold_count > 0)
    return;

  g_main_loop_quit (service->loop);
}

static void
on_shutdown_timeout (gpointer user_data)
{
  Service *service = user_data;

  service->shutdown_timeout_id = 0;
  service_maybe_shutdown (service);
}

static void
service_queue_shutdown_check (Service *service)
{
  g_clear_handle_id (&service->shutdown_timeout_id, g_source_remove);
  service->shutdown_timeout_id = g_timeout_add_seconds_once (IDLE_SHUTDOWN_TIME,
                                                             on_shutdown_timeout, service);
}

static void
service_hold (Service *service)
{
  service->hold_count++;
}

static void
service_release (Service *service)
{
  g_return_if_fail (service->hold_count > 0);

  if (--service->hold_count == 0)
    service_queue_shutdown_check (service);
}

static void
on_client_vanished (GDBusConnection *connection,
                    const char      *name,
                    gpointer         user_data)
{
  Service *service = user_data;

  if (g_hash_table_remove (service->senders, name))
    service_release (service);
}

static void
unwatch (gpointer data)
{
  g_bus_unwatch_name (GPOINTER_TO_UINT (data));
}

/* Clients that called us keep the service alive while they run, so the
 * Error signal reaches them. */
static void
service_track_sender (Service    *service,
                      const char *sender)
{
  guint watch_id;

  if (!sender || g_hash_table_contains (service->senders, sender) ||
      g_strcmp0 (sender, service->shell_name) == 0)
    return;

  service_hold (service);
  watch_id = g_bus_watch_name_on_connection (service->connection, sender,
                                             G_BUS_NAME_WATCHER_FLAGS_NONE,
                                             NULL, on_client_vanished, service, NULL);
  g_hash_table_insert (service->senders, g_strdup (sender), GUINT_TO_POINTER (watch_id));
}

static void
service_add_recorder (Service  *service,
                      Recorder *recorder)
{
  g_hash_table_insert (service->recorders, g_strdup (recorder->sender), recorder);
  if (g_hash_table_size (service->recorders) == 1)
    service_hold (service);
}

static void
service_remove_recorder (Service    *service,
                         const char *sender)
{
  if (!g_hash_table_remove (service->recorders, sender))
    return;

  if (g_hash_table_size (service->recorders) == 0)
    service_release (service);
}

static char *
get_absolute_path (const char *filename)
{
  const char *video_dir;

  if (g_path_is_absolute (filename))
    return g_strdup (filename);

  video_dir = g_get_user_special_dir (G_USER_DIRECTORY_VIDEOS);
  if (!video_dir)
    video_dir = g_get_home_dir ();

  return g_build_filename (video_dir, filename, NULL);
}

static char *
generate_file_path (const char *template)
{
  g_autoptr (GString) filename = g_string_new (NULL);
  g_autofree char *stripped = NULL;
  gboolean escape = FALSE;

  /* the extension used to be part of the template */
  if (g_str_has_suffix (template, ".webm"))
    {
      g_message ("'file_template' for screencast includes '.webm' file-extension. Passing the "
                 "file-extension as part of the filename has been deprecated, pass the "
                 "'file_template' without a file-extension instead.");
      stripped = g_strndup (template, strlen (template) - strlen (".webm"));
      template = stripped;
    }

  for (const char *c = template; *c; c++)
    {
      if (escape)
        {
          g_autoptr (GDateTime) now = NULL;
          g_autofree char *text = NULL;

          switch (*c)
            {
            case '%':
              g_string_append_c (filename, '%');
              break;
            case 'd':
              now = g_date_time_new_now_local ();
              text = g_date_time_format (now, "%Y-%m-%d");
              g_string_append (filename, text);
              break;
            case 't':
              now = g_date_time_new_now_local ();
              text = g_date_time_format (now, "%H-%M-%S");
              g_string_append (filename, text);
              break;
            default:
              g_warning ("Unknown escape %c", *c);
            }
          escape = FALSE;
        }
      else if (*c == '%')
        {
          escape = TRUE;
        }
      else
        {
          g_string_append_c (filename, *c);
        }
    }

  if (escape)
    g_string_append_c (filename, '%');

  return get_absolute_path (filename->str);
}

typedef struct
{
  Service *service;
  GDBusMethodInvocation *invocation;
  int x, y, width, height;
  gboolean full_screen;
  char *file_template;
  GVariant *options;
  char *session_path;
} StartRequest;

static void
start_request_free (StartRequest *request)
{
  g_object_unref (request->invocation);
  g_free (request->file_template);
  g_variant_unref (request->options);
  g_free (request->session_path);
  g_free (request);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (StartRequest, start_request_free)

static void
service_return (Service               *service,
                GDBusMethodInvocation *invocation,
                GVariant              *value)
{
  service_track_sender (service, g_dbus_method_invocation_get_sender (invocation));
  service_queue_shutdown_check (service);
  g_dbus_method_invocation_return_value (invocation, value);
}

static void
service_return_error (Service               *service,
                      GDBusMethodInvocation *invocation,
                      int                    code,
                      const char            *message)
{
  service_track_sender (service, g_dbus_method_invocation_get_sender (invocation));
  service_queue_shutdown_check (service);
  g_dbus_method_invocation_return_error_literal (invocation, SCREENCAST_ERROR, code, message);
}

static void
start_request_create_recorder (StartRequest *request)
{
  Service *service = request->service;
  g_autofree char *file_path_stem = generate_file_path (request->file_template);
  g_autoptr (GError) error = NULL;
  Recorder *recorder;

  recorder = recorder_new (service, request->invocation, request->session_path,
                           request->x, request->y, request->width, request->height,
                           file_path_stem, request->options, &error);
  if (!recorder)
    {
      g_warning ("Failed to create recorder: %s", error->message);
      service_return_error (service, request->invocation,
                            SCREENCAST_ERROR_RECORDER_ERROR, error->message);
      return;
    }

  /* the reply to the request comes from the recorder */
  service_track_sender (service, recorder->sender);
  service_queue_shutdown_check (service);
  service_add_recorder (service, recorder);
  recorder_start (recorder);
}

static void
on_screen_size (GObject      *source,
                GAsyncResult *result,
                gpointer      user_data)
{
  g_autoptr (StartRequest) request = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GVariant) size = NULL;
  g_autoptr (GError) error = NULL;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!reply)
    {
      g_dbus_error_strip_remote_error (error);
      service_return_error (request->service, request->invocation,
                            SCREENCAST_ERROR_RECORDER_ERROR, error->message);
      return;
    }

  g_variant_get (reply, "(v)", &size);
  if (!g_variant_is_of_type (size, G_VARIANT_TYPE ("(ii)")))
    {
      service_return_error (request->service, request->invocation,
                            SCREENCAST_ERROR_RECORDER_ERROR, "Invalid screen size");
      return;
    }

  g_variant_get (size, "(ii)", &request->width, &request->height);
  start_request_create_recorder (request);
}

static void
on_session_created (GObject      *source,
                    GAsyncResult *result,
                    gpointer      user_data)
{
  g_autoptr (StartRequest) request = user_data;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GError) error = NULL;
  Service *service = request->service;

  reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), result, &error);
  if (!reply)
    {
      g_dbus_error_strip_remote_error (error);
      service_return_error (service, request->invocation,
                            SCREENCAST_ERROR_RECORDER_ERROR, error->message);
      return;
    }

  /* a second request from the same client may have won the race */
  if (g_hash_table_contains (service->recorders,
                             g_dbus_method_invocation_get_sender (request->invocation)))
    {
      service_return_error (service, request->invocation, SCREENCAST_ERROR_ALREADY_RECORDING,
                            "Service is already recording");
      return;
    }

  g_variant_get (reply, "(o)", &request->session_path);

  if (request->full_screen)
    {
      g_dbus_connection_call (service->connection, INTROSPECT_NAME, INTROSPECT_PATH,
                              "org.freedesktop.DBus.Properties", "Get",
                              g_variant_new ("(ss)", "io.github.bagel55.Nitronic.Shell.Introspect",
                                             "ScreenSize"),
                              G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                              NULL, on_screen_size, g_steal_pointer (&request));
      return;
    }

  start_request_create_recorder (request);
}

static void
handle_screencast (Service               *service,
                   GDBusMethodInvocation *invocation,
                   GVariant              *parameters,
                   gboolean               full_screen)
{
  StartRequest *request;

  if (g_settings_get_boolean (service->lockdown_settings, "disable-save-to-disk"))
    {
      service_return_error (service, invocation, SCREENCAST_ERROR_SAVE_TO_DISK_DISABLED,
                            "Saving to disk is disabled");
      return;
    }

  if (g_hash_table_contains (service->recorders, g_dbus_method_invocation_get_sender (invocation)))
    {
      service_return_error (service, invocation, SCREENCAST_ERROR_ALREADY_RECORDING,
                            "Service is already recording");
      return;
    }

  request = g_new0 (StartRequest, 1);
  request->service = service;
  request->invocation = g_object_ref (invocation);
  request->full_screen = full_screen;
  if (full_screen)
    g_variant_get (parameters, "(s@a{sv})", &request->file_template, &request->options);
  else
    g_variant_get (parameters, "(iiiis@a{sv})", &request->x, &request->y,
                   &request->width, &request->height,
                   &request->file_template, &request->options);

  g_dbus_connection_call (service->connection, MUTTER_SCREEN_CAST_NAME, MUTTER_SCREEN_CAST_PATH,
                          MUTTER_SCREEN_CAST_IFACE, "CreateSession",
                          g_variant_new ("(@a{sv})", g_variant_new_array (G_VARIANT_TYPE ("{sv}"),
                                                                         NULL, 0)),
                          G_VARIANT_TYPE ("(o)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, -1,
                          NULL, on_session_created, request);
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
  Service *service = user_data;

  if (g_str_equal (method_name, "Screencast"))
    {
      handle_screencast (service, invocation, parameters, TRUE);
    }
  else if (g_str_equal (method_name, "ScreencastArea"))
    {
      handle_screencast (service, invocation, parameters, FALSE);
    }
  else if (g_str_equal (method_name, "StopScreencast"))
    {
      Recorder *recorder = g_hash_table_lookup (service->recorders, sender);

      service_track_sender (service, sender);
      service_queue_shutdown_check (service);

      if (!recorder)
        {
          service_return (service, invocation, g_variant_new ("(b)", FALSE));
          return;
        }

      recorder_stop (recorder, invocation);
    }
}

static GVariant *
handle_get_property (GDBusConnection  *connection,
                     const char       *sender,
                     const char       *object_path,
                     const char       *interface_name,
                     const char       *property_name,
                     GError          **error,
                     gpointer          user_data)
{
  Service *service = user_data;

  if (g_str_equal (property_name, "ScreencastSupported"))
    return g_variant_new_boolean (service->can_screencast);

  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
               "Unknown property %s", property_name);
  return NULL;
}

static const GDBusInterfaceVTable interface_vtable = {
  .method_call = handle_method_call,
  .get_property = handle_get_property,
};

static const char introspection_xml[] =
  "<node>"
  "  <interface name='" INTERFACE_NAME "'>"
  "    <property name='ScreencastSupported' type='b' access='read'/>"
  "    <method name='Screencast'>"
  "      <arg type='s' direction='in' name='file_template'/>"
  "      <arg type='a{sv}' direction='in' name='options'/>"
  "      <arg type='b' direction='out' name='success'/>"
  "      <arg type='s' direction='out' name='filename_used'/>"
  "    </method>"
  "    <method name='ScreencastArea'>"
  "      <arg type='i' direction='in' name='x'/>"
  "      <arg type='i' direction='in' name='y'/>"
  "      <arg type='i' direction='in' name='width'/>"
  "      <arg type='i' direction='in' name='height'/>"
  "      <arg type='s' direction='in' name='file_template'/>"
  "      <arg type='a{sv}' direction='in' name='options'/>"
  "      <arg type='b' direction='out' name='success'/>"
  "      <arg type='s' direction='out' name='filename_used'/>"
  "    </method>"
  "    <method name='StopScreencast'>"
  "      <arg type='b' direction='out' name='success'/>"
  "    </method>"
  "    <signal name='Error'>"
  "      <arg type='s' name='name'/>"
  "      <arg type='s' name='message'/>"
  "    </signal>"
  "  </interface>"
  "</node>";

static gboolean
can_screencast (void)
{
  static const char * const required[] = { "pipewiresrc", "filesink" };
  g_auto (GStrv) elements = NULL;

  for (guint i = 0; i < G_N_ELEMENTS (required); i++)
    {
      g_autoptr (GstElementFactory) factory = gst_element_factory_find (required[i]);

      if (!factory)
        return FALSE;
    }

  /* The fallback pipeline must be available; the others depend on hardware
   * encoders and may not work anyway. */
  elements = g_strsplit (FALLBACK_PIPELINE->pipeline, "!", -1);
  for (guint i = 0; elements[i]; i++)
    {
      g_autofree char *name = NULL;
      g_autoptr (GstElementFactory) factory = NULL;
      const char *element = g_strstrip (elements[i]);
      const char *space = strchr (element, ' ');

      name = space ? g_strndup (element, space - element) : g_strdup (element);
      factory = gst_element_factory_find (name);
      if (!factory)
        return FALSE;
    }

  return TRUE;
}

static void
on_name_acquired (GDBusConnection *connection,
                  const char      *name,
                  gpointer         user_data)
{
  Service *service = user_data;
  g_autoptr (GError) error = NULL;

  if (service->object_id)
    return;

  service->object_id = g_dbus_connection_register_object (connection, OBJECT_PATH,
                                                          service->interface_info,
                                                          &interface_vtable,
                                                          service, NULL, &error);
  if (!service->object_id)
    {
      g_warning ("Failed to export %s: %s", OBJECT_PATH, error->message);
      g_main_loop_quit (service->loop);
    }
}

static void
on_name_lost (GDBusConnection *connection,
              const char      *name,
              gpointer         user_data)
{
  Service *service = user_data;

  g_main_loop_quit (service->loop);
}

static void
on_shell_appeared (GDBusConnection *connection,
                   const char      *name,
                   const char      *name_owner,
                   gpointer         user_data)
{
  Service *service = user_data;

  g_free (service->shell_name);
  service->shell_name = g_strdup (name_owner);
}

static void
on_shell_vanished (GDBusConnection *connection,
                   const char      *name,
                   gpointer         user_data)
{
  Service *service = user_data;

  /* give the shell a moment to come back */
  g_clear_pointer (&service->shell_name, g_free);
  service_queue_shutdown_check (service);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (GDBusNodeInfo) node_info = NULL;
  g_autoptr (GError) error = NULL;
  gboolean replace = FALSE;
  GOptionEntry entries[] = {
    { "replace", 0, 0, G_OPTION_ARG_NONE, &replace, "Replace a running instance", NULL },
    { NULL }
  };
  g_autoptr (GOptionContext) context = g_option_context_new (NULL);
  GBusNameOwnerFlags flags = G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT;
  Service service = { 0 };
  guint owner_id, watch_id;

  bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);

  g_option_context_add_main_entries (context, entries, NULL);
  g_option_context_add_group (context, gst_init_get_option_group ());
  if (!g_option_context_parse (context, &argc, &argv, &error))
    {
      g_printerr ("%s\n", error->message);
      return 1;
    }

  if (!gst_init_check (NULL, NULL, NULL))
    return 0;

  service.can_screencast = can_screencast ();
  if (!service.can_screencast)
    return 0;

  /* for the recently used files; recording works without a display */
  gtk_init_check ();

  service.connection = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!service.connection)
    {
      g_printerr ("Failed to connect to the session bus: %s\n", error->message);
      return 1;
    }

  /* make sure the error names are known before anything can fail */
  (void) SCREENCAST_ERROR;

  node_info = g_dbus_node_info_new_for_xml (introspection_xml, &error);
  g_assert_no_error (error);
  service.interface_info = node_info->interfaces[0];
  service.loop = g_main_loop_new (NULL, FALSE);
  service.lockdown_settings = g_settings_new ("org.gnome.desktop.lockdown");
  service.senders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, unwatch);
  service.recorders = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                             (GDestroyNotify) recorder_unref);

  watch_id = g_bus_watch_name_on_connection (service.connection, SHELL_NAME,
                                             G_BUS_NAME_WATCHER_FLAGS_NONE,
                                             on_shell_appeared, on_shell_vanished,
                                             &service, NULL);

  if (replace)
    flags |= G_BUS_NAME_OWNER_FLAGS_REPLACE;
  owner_id = g_bus_own_name_on_connection (service.connection, SERVICE_NAME, flags,
                                           on_name_acquired, on_name_lost, &service, NULL);

  service_queue_shutdown_check (&service);
  g_main_loop_run (service.loop);

  g_bus_unown_name (owner_id);
  g_bus_unwatch_name (watch_id);
  if (service.object_id)
    g_dbus_connection_unregister_object (service.connection, service.object_id);
  g_clear_handle_id (&service.shutdown_timeout_id, g_source_remove);
  g_hash_table_destroy (service.recorders);
  g_hash_table_destroy (service.senders);
  g_dbus_connection_flush_sync (service.connection, NULL, NULL);
  g_clear_object (&service.lockdown_settings);
  g_free (service.shell_name);
  g_clear_object (&service.connection);
  g_main_loop_unref (service.loop);

  return 0;
}
