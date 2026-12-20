/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Sound output and input: the volume and microphone sliders in Quick
 * Settings with their device menus, and the top bar icons (scrolling on them
 * changes the volume). The microphone shows only while an app records.
 * Replaces js/ui/status/volume.js.
 */

#include "config.h"

#include <math.h>
#include <string.h>

#include <glib/gi18n-lib.h>
#include <gvc-mixer-control.h>
#include <meta/display.h>
#include <meta/meta-sound-player.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-volume.h"

#define ALLOW_AMPLIFIED_VOLUME_KEY "allow-volume-above-100-percent"
#define UNMUTE_DEFAULT_VOLUME 0.25
#define VOLUME_NOTIFY_DELAY_MS 30

/* Each mixer control is a connection to the sound server: share one */
static GvcMixerControl *
get_mixer_control (void)
{
  static GvcMixerControl *control = NULL;

  if (!control)
    {
      control = gvc_mixer_control_new ("Nitronic Shell Volume Control");
      gvc_mixer_control_open (control);
    }

  return control;
}

static const char * const output_icons[] = {
  "audio-volume-muted-symbolic",
  "audio-volume-low-symbolic",
  "audio-volume-medium-symbolic",
  "audio-volume-high-symbolic",
  "audio-volume-overamplified-symbolic",
};

static const char * const input_icons[] = {
  "microphone-sensitivity-muted-symbolic",
  "microphone-sensitivity-low-symbolic",
  "microphone-sensitivity-medium-symbolic",
  "microphone-sensitivity-high-symbolic",
};

/* Apps that show the input level, so look like they're recording */
static const char * const skipped_input_apps[] = {
  "io.github.bagel55.Nitronic.VolumeControl",
  "org.PulseAudio.pavucontrol",
  NULL,
};

/* Stream slider */

#define SHELL_TYPE_STREAM_SLIDER (shell_stream_slider_get_type ())
G_DECLARE_FINAL_TYPE (ShellStreamSlider, shell_stream_slider, SHELL, STREAM_SLIDER, ShellQuickSlider)

struct _ShellStreamSlider
{
  ShellQuickSlider parent_instance;

  gboolean is_input;
  GvcMixerControl *control;
  GvcMixerStream *stream;
  ShellOsdWindowManager *osd;
  GSettings *sound_settings;
  ShellPopupMenuSection *device_section;
  GHashTable *device_items; /* id -> ShellPopupImageMenuItem */
  gboolean allow_amplified;
  gboolean in_drag;
  guint notify_volume_id;
  GCancellable *volume_cancellable;
  gulong slider_changed_id;
  int has_headphones; /* -1 until known */
  gboolean show_input;
};

enum
{
  STREAM_UPDATED,
  N_SLIDER_SIGNALS
};

static guint slider_signals[N_SLIDER_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellStreamSlider, shell_stream_slider, SHELL_TYPE_QUICK_SLIDER)

static ShellSlider *
get_slider (ShellStreamSlider *self)
{
  return shell_quick_slider_get_slider (SHELL_QUICK_SLIDER (self));
}

static double
max_norm (ShellStreamSlider *self)
{
  return gvc_mixer_control_get_vol_max_norm (self->control);
}

static const char *
stream_slider_get_icon (ShellStreamSlider *self)
{
  const char * const *icons = self->is_input ? input_icons : output_icons;
  int n_icons = self->is_input ? G_N_ELEMENTS (input_icons) : G_N_ELEMENTS (output_icons);
  double volume;
  int n;

  if (!self->stream)
    return NULL;

  volume = gvc_mixer_stream_get_volume (self->stream);
  if (gvc_mixer_stream_get_is_muted (self->stream) || volume <= 0)
    n = 0;
  else
    n = CLAMP ((int) ceil (3 * volume / max_norm (self)), 1, n_icons - 1);

  return icons[n];
}

static double
stream_slider_get_max_level (ShellStreamSlider *self)
{
  double max = self->allow_amplified ? gvc_mixer_control_get_vol_max_amplified (self->control)
                                     : max_norm (self);

  return max / max_norm (self);
}

static void
stream_slider_show_osd (ShellStreamSlider *self)
{
  g_autoptr (GIcon) icon = NULL;
  double level = self->stream ? gvc_mixer_stream_get_volume (self->stream) / max_norm (self) : -1;

  if (!self->osd)
    return;

  icon = g_themed_icon_new (stream_slider_get_icon (self));
  shell_osd_window_manager_show_all (self->osd, icon, NULL, level, stream_slider_get_max_level (self));
}

static void
stream_slider_update_icon (ShellStreamSlider *self)
{
  const char *icon;

  /* Muted, low, medium, high, for the microphone too */
  icon = !self->is_input && self->has_headphones == TRUE ? "audio-headphones-symbolic"
                                                         : stream_slider_get_icon (self);
  g_object_set (self, "icon-name", icon, NULL);
}

static void
stream_slider_sync (ShellStreamSlider *self)
{
  gboolean visible = self->stream != NULL;

  if (self->is_input)
    visible = visible && self->show_input;

  shell_actor_set_visible (CLUTTER_ACTOR (self), visible);
  g_object_set (self, "menu-enabled", g_hash_table_size (self->device_items) > 1, NULL);
}

static void
change_slider (ShellStreamSlider *self,
               double             value)
{
  ShellSlider *slider = get_slider (self);

  g_signal_handler_block (slider, self->slider_changed_id);
  g_object_set (slider, "value", value, NULL);
  g_signal_handler_unblock (slider, self->slider_changed_id);
}

static void
update_volume (ShellStreamSlider *self)
{
  gboolean muted = gvc_mixer_stream_get_is_muted (self->stream);

  change_slider (self, muted ? 0 : gvc_mixer_stream_get_volume (self->stream) / max_norm (self));
  g_object_set (self, "icon-label", muted ? _("Unmute") : _("Mute"), NULL);
  stream_slider_update_icon (self);
  g_signal_emit (self, slider_signals[STREAM_UPDATED], 0);
}

static void
notify_volume_change (ShellStreamSlider *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autofree char *path = NULL;
  g_autoptr (GFile) file = NULL;

  g_cancellable_cancel (self->volume_cancellable);
  g_clear_object (&self->volume_cancellable);

  /* No feedback needed while it plays */
  if (!self->stream || gvc_mixer_stream_get_state (self->stream) == GVC_STREAM_STATE_RUNNING)
    return;

  self->volume_cancellable = g_cancellable_new ();
  path = g_build_filename (shell_global_get_datadir (shell_global_get ()),
                           "sounds", "audio-volume-change.oga", NULL);
  file = g_file_new_for_path (path);
  meta_sound_player_play_from_file (meta_display_get_sound_player (display), file,
                                    _("Volume changed"), self->volume_cancellable);
}

static void
on_notify_volume_timeout (gpointer user_data)
{
  ShellStreamSlider *self = user_data;

  self->notify_volume_id = 0;
  notify_volume_change (self);
}

static void
on_slider_changed (ShellStreamSlider *self)
{
  double value, volume;
  gboolean prev_muted, changed;

  if (!self->stream)
    return;

  g_object_get (get_slider (self), "value", &value, NULL);
  volume = value * max_norm (self);
  prev_muted = gvc_mixer_stream_get_is_muted (self->stream);

  if (volume < 1)
    {
      changed = gvc_mixer_stream_set_volume (self->stream, 0);
      if (!prev_muted)
        gvc_mixer_stream_change_is_muted (self->stream, TRUE);
    }
  else
    {
      changed = gvc_mixer_stream_set_volume (self->stream, (pa_volume_t) volume);
      if (prev_muted)
        gvc_mixer_stream_change_is_muted (self->stream, FALSE);
    }

  if (changed)
    gvc_mixer_stream_push_volume (self->stream);

  if (changed && !self->notify_volume_id && !self->in_drag)
    {
      self->notify_volume_id = g_timeout_add_once (VOLUME_NOTIFY_DELAY_MS,
                                                   on_notify_volume_timeout, self);
      g_source_set_name_by_id (self->notify_volume_id, "[nitronic-shell] notify_volume_change");
    }
}

static void
on_drag_begin (ShellStreamSlider *self)
{
  self->in_drag = TRUE;
}

static void
on_drag_end (ShellStreamSlider *self)
{
  self->in_drag = FALSE;
  notify_volume_change (self);
}

static void
on_icon_clicked (ShellStreamSlider *self)
{
  gboolean muted;

  if (!self->stream)
    return;

  muted = gvc_mixer_stream_get_is_muted (self->stream);
  if (muted && gvc_mixer_stream_get_volume (self->stream) == 0)
    {
      gvc_mixer_stream_set_volume (self->stream,
                                   (pa_volume_t) (UNMUTE_DEFAULT_VOLUME * max_norm (self)));
      gvc_mixer_stream_push_volume (self->stream);
    }
  gvc_mixer_stream_change_is_muted (self->stream, !muted);
}

static void
amplify_settings_changed (ShellStreamSlider *self)
{
  ShellSlider *slider = get_slider (self);

  self->allow_amplified = g_settings_get_boolean (self->sound_settings, ALLOW_AMPLIFIED_VOLUME_KEY);
  g_object_set (slider, "maximum-value",
                self->allow_amplified ? stream_slider_get_max_level (self) : 1.0, NULL);

  shell_slider_clear_marks (slider);
  if (self->allow_amplified)
    shell_slider_add_mark (slider, 1.0);

  if (self->stream)
    update_volume (self);
}

/* Headphones (output) */

static gboolean
find_headphones (GvcMixerStream *sink)
{
  const char *form_factor = gvc_mixer_stream_get_form_factor (sink);
  const GvcMixerStreamPort *port;
  g_autofree char *lower = NULL;

  /* This only works for external headphones (e.g. Bluetooth) */
  if (g_strcmp0 (form_factor, "headset") == 0 || g_strcmp0 (form_factor, "headphone") == 0)
    return TRUE;

  /* ALSA and PulseAudio have several names for headphone ports */
  if (!gvc_mixer_stream_get_ports (sink))
    return FALSE;

  port = gvc_mixer_stream_get_port (sink);
  if (!port || !port->port)
    return FALSE;

  lower = g_ascii_strdown (port->port, -1);
  return strstr (lower, "headphone") != NULL;
}

static void
on_port_changed (ShellStreamSlider *self)
{
  gboolean has_headphones = find_headphones (self->stream);
  gboolean initializing = self->has_headphones < 0;

  if (has_headphones == self->has_headphones)
    return;

  self->has_headphones = has_headphones;
  stream_slider_update_icon (self);
  if (!initializing)
    stream_slider_show_osd (self);
}

/* Recording apps (input) */

static gboolean
is_skipped_app (const char *app_id)
{
  return app_id && g_strv_contains (skipped_input_apps, app_id);
}

static void
maybe_show_input (ShellStreamSlider *self)
{
  gboolean show = FALSE;

  if (self->stream)
    {
      g_autoptr (GSList) sources = gvc_mixer_control_get_sources (self->control);
      g_autoptr (GSList) outputs = gvc_mixer_control_get_source_outputs (self->control);
      gboolean running = FALSE, recording = FALSE;

      for (GSList *l = sources; l && !running; l = l->next)
        running = gvc_mixer_stream_get_state (l->data) == GVC_STREAM_STATE_RUNNING;

      for (GSList *l = outputs; l && !recording; l = l->next)
        recording = !is_skipped_app (gvc_mixer_stream_get_application_id (l->data));

      show = running && recording;
    }

  self->show_input = show;
  stream_slider_sync (self);
}

/* Devices */

static GvcMixerUIDevice *
lookup_device (ShellStreamSlider *self,
               guint              id)
{
  return self->is_input ? gvc_mixer_control_lookup_input_id (self->control, id)
                        : gvc_mixer_control_lookup_output_id (self->control, id);
}

static void
on_device_activate (ShellPopupBaseMenuItem *item,
                    ClutterEvent           *event,
                    ShellStreamSlider      *self)
{
  guint id = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (item), "shell-device-id"));
  GvcMixerUIDevice *device = lookup_device (self, id);

  if (!device)
    {
      g_warning ("Volume: trying to activate invalid device %u", id);
      return;
    }

  if (self->is_input)
    gvc_mixer_control_change_input (self->control, device);
  else
    gvc_mixer_control_change_output (self->control, device);
}

static void
on_device_added (GvcMixerControl   *control,
                 guint              id,
                 ShellStreamSlider *self)
{
  GvcMixerUIDevice *device;
  ShellPopupImageMenuItem *item;
  const char *description, *origin;
  g_autofree char *name = NULL;

  if (g_hash_table_contains (self->device_items, GUINT_TO_POINTER (id)))
    return;

  device = lookup_device (self, id);
  if (!device)
    return;

  description = gvc_mixer_ui_device_get_description (device);
  origin = gvc_mixer_ui_device_get_origin (device);
  name = origin && *origin ? g_strdup_printf ("%s – %s", description, origin)
                           : g_strdup (description);

  item = shell_popup_image_menu_item_new_with_gicon (name, gvc_mixer_ui_device_get_gicon (device));
  g_object_set_data (G_OBJECT (item), "shell-device-id", GUINT_TO_POINTER (id));
  g_signal_connect_object (item, "activate", G_CALLBACK (on_device_activate), self, 0);

  shell_popup_menu_base_add_menu_item (SHELL_POPUP_MENU_BASE (self->device_section), G_OBJECT (item), -1);
  g_hash_table_insert (self->device_items, GUINT_TO_POINTER (id), item);

  stream_slider_sync (self);
}

static void
on_device_removed (GvcMixerControl   *control,
                   guint              id,
                   ShellStreamSlider *self)
{
  ClutterActor *item = g_hash_table_lookup (self->device_items, GUINT_TO_POINTER (id));

  if (!item)
    return;

  g_hash_table_remove (self->device_items, GUINT_TO_POINTER (id));
  clutter_actor_destroy (item);
  stream_slider_sync (self);
}

static void
on_active_device (GvcMixerControl   *control,
                  guint              active_id,
                  ShellStreamSlider *self)
{
  GHashTableIter iter;
  gpointer key, item;

  g_hash_table_iter_init (&iter, self->device_items);
  while (g_hash_table_iter_next (&iter, &key, &item))
    g_object_set (item, "ornament",
                  GPOINTER_TO_UINT (key) == active_id ? SHELL_POPUP_ORNAMENT_CHECK
                                                       : SHELL_POPUP_ORNAMENT_NONE,
                  NULL);
}

static void
stream_slider_set_stream (ShellStreamSlider *self,
                          GvcMixerStream    *stream)
{
  if (self->stream)
    g_signal_handlers_disconnect_by_data (self->stream, self);
  g_set_object (&self->stream, stream);

  if (self->stream)
    {
      g_signal_connect_object (stream, "notify::is-muted", G_CALLBACK (update_volume),
                               self, G_CONNECT_SWAPPED);
      g_signal_connect_object (stream, "notify::volume", G_CALLBACK (update_volume),
                               self, G_CONNECT_SWAPPED);
      if (self->is_input)
        {
          maybe_show_input (self);
        }
      else
        {
          g_signal_connect_object (stream, "notify::port", G_CALLBACK (on_port_changed),
                                   self, G_CONNECT_SWAPPED);
          on_port_changed (self);
        }
      update_volume (self);
    }
  else
    {
      g_signal_emit (self, slider_signals[STREAM_UPDATED], 0);
    }

  stream_slider_sync (self);
}

static void
shell_stream_slider_dispose (GObject *object)
{
  ShellStreamSlider *self = SHELL_STREAM_SLIDER (object);

  g_clear_handle_id (&self->notify_volume_id, g_source_remove);
  g_cancellable_cancel (self->volume_cancellable);
  g_clear_object (&self->volume_cancellable);
  if (self->stream)
    g_signal_handlers_disconnect_by_data (self->stream, self);
  g_clear_object (&self->stream);
  g_clear_object (&self->sound_settings);
  g_clear_object (&self->osd);
  g_clear_pointer (&self->device_items, g_hash_table_unref);

  G_OBJECT_CLASS (shell_stream_slider_parent_class)->dispose (object);
}

static void
shell_stream_slider_class_init (ShellStreamSliderClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_stream_slider_dispose;

  slider_signals[STREAM_UPDATED] =
    g_signal_new ("stream-updated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_stream_slider_init (ShellStreamSlider *self)
{
  self->has_headphones = -1;
  self->device_items = g_hash_table_new (NULL, NULL);
}

static ShellStreamSlider *
stream_slider_new (gboolean               is_input,
                   ShellOsdWindowManager *osd)
{
  ShellStreamSlider *self = g_object_new (SHELL_TYPE_STREAM_SLIDER, "icon-reactive", TRUE, NULL);
  ShellPopupMenuBase *menu = shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self));
  ShellSlider *slider = get_slider (self);

  self->is_input = is_input;
  self->control = get_mixer_control ();
  self->osd = osd ? g_object_ref (osd) : NULL;

  self->sound_settings = g_settings_new ("org.gnome.desktop.sound");
  g_signal_connect_object (self->sound_settings, "changed::" ALLOW_AMPLIFIED_VOLUME_KEY,
                           G_CALLBACK (amplify_settings_changed), self, G_CONNECT_SWAPPED);
  amplify_settings_changed (self);

  self->slider_changed_id = g_signal_connect_object (slider, "notify::value",
                                                     G_CALLBACK (on_slider_changed),
                                                     self, G_CONNECT_SWAPPED);
  g_signal_connect_object (slider, "drag-begin", G_CALLBACK (on_drag_begin), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (slider, "drag-end", G_CALLBACK (on_drag_end), self, G_CONNECT_SWAPPED);
  g_signal_connect (self, "icon-clicked", G_CALLBACK (on_icon_clicked), NULL);

  self->device_section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->device_section), -1);
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (shell_popup_separator_menu_item_new (NULL)), -1);
  shell_popup_menu_base_add_settings_action (menu, _("Sound Settings"), "nitronic-sound-panel.desktop");

  if (is_input)
    {
      clutter_actor_set_accessible_name (CLUTTER_ACTOR (slider), _("Microphone"));
      g_signal_connect_object (self->control, "input-added", G_CALLBACK (on_device_added), self, 0);
      g_signal_connect_object (self->control, "input-removed", G_CALLBACK (on_device_removed), self, 0);
      g_signal_connect_object (self->control, "active-input-update", G_CALLBACK (on_active_device), self, 0);
      g_signal_connect_object (self->control, "stream-added", G_CALLBACK (maybe_show_input),
                               self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->control, "stream-removed", G_CALLBACK (maybe_show_input),
                               self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->control, "stream-changed", G_CALLBACK (maybe_show_input),
                               self, G_CONNECT_SWAPPED);
      g_object_set (self, "icon-name", "audio-input-microphone-symbolic", NULL);
      shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu), "audio-input-microphone-symbolic",
                                          _("Sound Input"), NULL);
      g_object_set (self, "menu-button-accessible-name", _("Open sound input menu"), NULL);
    }
  else
    {
      clutter_actor_set_accessible_name (CLUTTER_ACTOR (slider), _("Volume"));
      g_signal_connect_object (self->control, "output-added", G_CALLBACK (on_device_added), self, 0);
      g_signal_connect_object (self->control, "output-removed", G_CALLBACK (on_device_removed), self, 0);
      g_signal_connect_object (self->control, "active-output-update", G_CALLBACK (on_active_device), self, 0);
      shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu), "audio-headphones-symbolic",
                                          _("Sound Output"), NULL);
      g_object_set (self, "menu-button-accessible-name", _("Open sound output menu"), NULL);
    }

  stream_slider_sync (self);

  return self;
}

/* Indicators */

typedef struct
{
  StIcon *indicator;
  ShellStreamSlider *slider;
  GvcMixerControl *control;
} VolumeIndicator;

static void
handle_scroll (VolumeIndicator *vi,
               double           dy)
{
  ShellStreamSlider *slider = vi->slider;

  if (clutter_actor_is_mapped (CLUTTER_ACTOR (slider)) ||
      shell_slider_step (get_slider (slider), -dy))
    stream_slider_show_osd (slider);
}

static void
volume_indicator_init (ShellSystemIndicator *indicator,
                       VolumeIndicator      *vi,
                       GCallback             on_scroll)
{
  ClutterAction *scroll;

  vi->indicator = shell_system_indicator_add_indicator (indicator);
  clutter_actor_set_reactive (CLUTTER_ACTOR (vi->indicator), TRUE);

  scroll = clutter_scroll_controller_new (CLUTTER_SCROLL_CONTROLLER_FLAG_SCROLL_VERTICAL |
                                          CLUTTER_SCROLL_CONTROLLER_FLAG_PHYSICAL_DIRECTION);
  g_signal_connect_object (scroll, "scroll", on_scroll, indicator, 0);
  clutter_actor_add_action (CLUTTER_ACTOR (vi->indicator), scroll);

  vi->control = get_mixer_control ();
}

/* Output */

struct _ShellVolumeOutputIndicator
{
  ShellSystemIndicator parent_instance;

  VolumeIndicator vi;
};

G_DEFINE_FINAL_TYPE (ShellVolumeOutputIndicator, shell_volume_output_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
output_on_scroll (ClutterScrollController    *controller,
                  ClutterSprite              *sprite,
                  ClutterScrollSource         source,
                  double                      dx,
                  double                      dy,
                  ShellVolumeOutputIndicator *self)
{
  handle_scroll (&self->vi, dy);
}

static void
output_read (ShellVolumeOutputIndicator *self)
{
  stream_slider_set_stream (self->vi.slider, gvc_mixer_control_get_default_sink (self->vi.control));
}

static void
output_state_changed (ShellVolumeOutputIndicator *self)
{
  if (gvc_mixer_control_get_state (self->vi.control) == GVC_STATE_READY)
    output_read (self);
  else
    clutter_actor_hide (CLUTTER_ACTOR (self->vi.indicator));
}

static void
output_stream_updated (ShellVolumeOutputIndicator *self)
{
  const char *icon = stream_slider_get_icon (self->vi.slider);

  if (icon)
    st_icon_set_icon_name (self->vi.indicator, icon);
  shell_actor_set_visible (CLUTTER_ACTOR (self->vi.indicator), icon != NULL);
}

static void
shell_volume_output_indicator_class_init (ShellVolumeOutputIndicatorClass *klass)
{
}

static void
shell_volume_output_indicator_init (ShellVolumeOutputIndicator *self)
{
}

/**
 * shell_volume_output_indicator_new:
 * @osd: (nullable): the OSD manager for volume changes
 *
 * Returns: the sound output indicator and its volume slider
 */
ShellVolumeOutputIndicator *
shell_volume_output_indicator_new (ShellOsdWindowManager *osd)
{
  ShellVolumeOutputIndicator *self = g_object_new (SHELL_TYPE_VOLUME_OUTPUT_INDICATOR, NULL);

  volume_indicator_init (SHELL_SYSTEM_INDICATOR (self), &self->vi, G_CALLBACK (output_on_scroll));

  g_signal_connect_object (self->vi.control, "state-changed", G_CALLBACK (output_state_changed),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->vi.control, "default-sink-changed", G_CALLBACK (output_read),
                           self, G_CONNECT_SWAPPED);

  self->vi.slider = stream_slider_new (FALSE, osd);
  g_signal_connect_object (self->vi.slider, "stream-updated", G_CALLBACK (output_stream_updated),
                           self, G_CONNECT_SWAPPED);
  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self),
                                                  CLUTTER_ACTOR (self->vi.slider));

  output_state_changed (self);

  return self;
}

/* Input */

struct _ShellVolumeInputIndicator
{
  ShellSystemIndicator parent_instance;

  VolumeIndicator vi;
};

G_DEFINE_FINAL_TYPE (ShellVolumeInputIndicator, shell_volume_input_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
input_on_scroll (ClutterScrollController   *controller,
                 ClutterSprite             *sprite,
                 ClutterScrollSource        source,
                 double                     dx,
                 double                     dy,
                 ShellVolumeInputIndicator *self)
{
  handle_scroll (&self->vi, dy);
}

static void
input_read (ShellVolumeInputIndicator *self)
{
  stream_slider_set_stream (self->vi.slider, gvc_mixer_control_get_default_source (self->vi.control));
}

static void
input_state_changed (ShellVolumeInputIndicator *self)
{
  if (gvc_mixer_control_get_state (self->vi.control) == GVC_STATE_READY)
    input_read (self);
}

static void
input_stream_updated (ShellVolumeInputIndicator *self)
{
  const char *icon = stream_slider_get_icon (self->vi.slider);
  GvcMixerStream *stream = self->vi.slider->stream;

  if (icon)
    st_icon_set_icon_name (self->vi.indicator, icon);

  if (!stream)
    return;

  /* A muted microphone is no privacy concern */
  if (gvc_mixer_stream_get_is_muted (stream))
    st_widget_remove_style_class_name (ST_WIDGET (self->vi.indicator), "privacy-indicator");
  else
    st_widget_add_style_class_name (ST_WIDGET (self->vi.indicator), "privacy-indicator");
}

static void
shell_volume_input_indicator_class_init (ShellVolumeInputIndicatorClass *klass)
{
}

static void
shell_volume_input_indicator_init (ShellVolumeInputIndicator *self)
{
}

/**
 * shell_volume_input_indicator_new:
 * @osd: (nullable): the OSD manager for volume changes
 *
 * Returns: the microphone indicator and its slider
 */
ShellVolumeInputIndicator *
shell_volume_input_indicator_new (ShellOsdWindowManager *osd)
{
  ShellVolumeInputIndicator *self = g_object_new (SHELL_TYPE_VOLUME_INPUT_INDICATOR, NULL);

  volume_indicator_init (SHELL_SYSTEM_INDICATOR (self), &self->vi, G_CALLBACK (input_on_scroll));

  g_signal_connect_object (self->vi.control, "state-changed", G_CALLBACK (input_state_changed),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->vi.control, "default-source-changed", G_CALLBACK (input_read),
                           self, G_CONNECT_SWAPPED);

  self->vi.slider = stream_slider_new (TRUE, osd);
  g_signal_connect_object (self->vi.slider, "stream-updated", G_CALLBACK (input_stream_updated),
                           self, G_CONNECT_SWAPPED);
  g_object_bind_property (self->vi.slider, "visible", self->vi.indicator, "visible",
                          G_BINDING_SYNC_CREATE);
  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self),
                                                  CLUTTER_ACTOR (self->vi.slider));

  input_state_changed (self);

  return self;
}
