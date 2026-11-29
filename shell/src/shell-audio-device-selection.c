/*
 * "Select Audio Device": asked over D-Bus by the media keys daemon when a
 * combo jack can't tell headphones from a headset or microphone. Owns
 * io.github.bagel55.Nitronic.Shell.AudioDeviceSelection. Replaces
 * js/ui/audioDeviceSelection.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <glib/gi18n.h>
#include <clutter/clutter-pango.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-app-system.h"
#include "shell-audio-device-selection.h"
#include "shell-global.h"
#include "shell-modal-dialog.h"

#define BUS_NAME "io.github.bagel55.Nitronic.Shell.AudioDeviceSelection"
#define OBJECT_PATH "/io/github/bagel55/Nitronic/Shell/AudioDeviceSelection"

static const char iface_xml[] =
  "<node>"
  " <interface name='" BUS_NAME "'>"
  "  <method name='Open'><arg name='devices' direction='in' type='as'/></method>"
  "  <method name='Close'/>"
  "  <signal name='DeviceSelected'><arg name='device' type='s'/></signal>"
  " </interface>"
  "</node>";

static const struct
{
  const char *name;
  const char *label;
  const char *icon;
} devices[] = {
  { "headphones", N_("Headphones"), "audio-headphones-symbolic" },
  { "headset", N_("Headset"), "audio-headset-symbolic" },
  { "microphone", N_("Microphone"), "audio-input-microphone-symbolic" },
};

struct _ShellAudioDeviceSelection
{
  GObject parent_instance;
  GDBusNodeInfo *info;
  GDBusConnection *bus;
  guint registration_id;
  guint owner_id;
  gboolean allow_settings;

  ShellModalDialog *dialog;
  char *sender;
};

G_DEFINE_FINAL_TYPE (ShellAudioDeviceSelection, shell_audio_device_selection, G_TYPE_OBJECT)

enum { PROP_0, PROP_ALLOW_SETTINGS, N_PROPS };
static GParamSpec *props[N_PROPS];

enum { ACTIVATED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void
on_dialog_closed (ShellModalDialog *dialog, ShellAudioDeviceSelection *self)
{
  if (self->dialog == dialog)
    {
      self->dialog = NULL;
      g_clear_pointer (&self->sender, g_free);
    }
}

typedef struct
{
  ShellAudioDeviceSelection *self;
  const char *device;
} DeviceChoice;

static void
on_device_clicked (StButton *button, int mouse_button, DeviceChoice *c)
{
  ShellAudioDeviceSelection *self = c->self;

  if (self->sender)
    g_dbus_connection_emit_signal (self->bus, self->sender, OBJECT_PATH, BUS_NAME, "DeviceSelected",
                                   g_variant_new ("(s)", c->device), NULL);
  shell_modal_dialog_close (self->dialog);
  g_signal_emit (self, signals[ACTIVATED], 0);
}

static gboolean
make_square (gpointer data)
{
  ClutterActor *box = data;
  clutter_actor_set_width (box, clutter_actor_get_height (box));
  g_object_unref (box);
  return G_SOURCE_REMOVE;
}

static void
on_box_height (ClutterActor *box, GParamSpec *pspec, gpointer data)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  meta_laters_add (meta_compositor_get_laters (meta_display_get_compositor (display)),
                   META_LATER_BEFORE_REDRAW, make_square, g_object_ref (box), NULL);
}

static void
add_device (ShellAudioDeviceSelection *self, ClutterActor *selection_box, guint i)
{
  ClutterActor *box, *button;
  DeviceChoice *c;

  box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "audio-selection-device-box",
                      "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  g_signal_connect (box, "notify::height", G_CALLBACK (on_box_height), NULL);
  clutter_actor_add_child (box, g_object_new (ST_TYPE_ICON, "style-class", "audio-selection-device-icon",
                                              "icon-name", devices[i].icon, NULL));
  clutter_actor_add_child (box, g_object_new (ST_TYPE_LABEL, "style-class", "audio-selection-device-label",
                                              "text", _(devices[i].label),
                                              "x-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL));

  button = g_object_new (ST_TYPE_BUTTON, "style-class", "audio-selection-device",
                         "can-focus", TRUE, "child", box, NULL);
  clutter_actor_add_child (selection_box, button);

  c = g_new0 (DeviceChoice, 1);
  c->self = self;
  c->device = devices[i].name;
  g_signal_connect_data (button, "clicked", G_CALLBACK (on_device_clicked), c,
                         (GClosureNotify) (void (*) (void)) g_free, 0);
}

static void
on_cancel (gpointer data)
{
  ShellAudioDeviceSelection *self = data;
  shell_modal_dialog_close (self->dialog);
}

static void
on_open_settings (gpointer data)
{
  ShellAudioDeviceSelection *self = data;
  ShellApp *app = shell_app_system_lookup_app (shell_app_system_get_default (), "gnome-sound-panel.desktop");

  if (!app)
    {
      g_warning ("Settings panel for desktop file gnome-sound-panel.desktop could not be loaded!");
      return;
    }
  shell_modal_dialog_close (self->dialog);
  g_signal_emit (self, signals[ACTIVATED], 0);
  shell_app_activate (app);
}

static void
open_dialog (ShellAudioDeviceSelection *self, const char * const *names, const char *sender)
{
  ShellModalDialog *dialog;
  ClutterActor *content, *selection_box;
  guint n = 0;

  dialog = g_object_new (SHELL_TYPE_MODAL_DIALOG, "dialog-style-class", "audio-device-selection-dialog", NULL);
  content = g_object_new (SHELL_TYPE_MESSAGE_DIALOG_CONTENT, "title", _("Select Audio Device"), NULL);
  selection_box = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "audio-selection-box",
                                "x-align", CLUTTER_ACTOR_ALIGN_CENTER, "x-expand", TRUE, NULL);
  clutter_actor_add_child (content, selection_box);
  clutter_actor_add_child (CLUTTER_ACTOR (shell_modal_dialog_get_content_layout (dialog)), content);

  for (guint i = 0; i < G_N_ELEMENTS (devices); i++)
    if (g_strv_contains (names, devices[i].name))
      {
        add_device (self, selection_box, i);
        n++;
      }

  if (n < 2)
    {
      /* Too few devices for a selection */
      clutter_actor_destroy (CLUTTER_ACTOR (dialog));
      return;
    }

  shell_modal_dialog_add_button (dialog, _("Cancel"), on_cancel, self, NULL, CLUTTER_KEY_Escape, FALSE);
  if (self->allow_settings)
    shell_modal_dialog_add_button (dialog, _("Sound Settings"), on_open_settings, self, NULL, 0, FALSE);

  self->dialog = dialog;
  self->sender = g_strdup (sender);
  g_signal_connect_object (dialog, "closed", G_CALLBACK (on_dialog_closed), self, 0);
  shell_modal_dialog_open (dialog);
}

static void
method_call (GDBusConnection *connection, const char *sender, const char *path,
             const char *iface, const char *method, GVariant *params,
             GDBusMethodInvocation *invocation, gpointer data)
{
  ShellAudioDeviceSelection *self = data;

  if (g_str_equal (method, "Open"))
    {
      g_autofree const char **names = NULL;

      if (!self->dialog)
        {
          g_variant_get (params, "(^a&s)", &names);
          {
            g_auto (GStrv) lower = g_new0 (char *, g_strv_length ((char **) names) + 1);
            for (guint i = 0; names[i]; i++)
              lower[i] = g_ascii_strdown (names[i], -1);
            open_dialog (self, (const char * const *) lower, sender);
          }
        }
    }
  else if (g_str_equal (method, "Close"))
    {
      if (self->dialog && g_strcmp0 (self->sender, sender) == 0)
        shell_modal_dialog_close (self->dialog);
    }
  g_dbus_method_invocation_return_value (invocation, NULL);
}

static const GDBusInterfaceVTable vtable = { method_call, NULL, NULL };

static void
shell_audio_device_selection_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  if (prop_id == PROP_ALLOW_SETTINGS)
    SHELL_AUDIO_DEVICE_SELECTION (object)->allow_settings = g_value_get_boolean (value);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_audio_device_selection_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  if (prop_id == PROP_ALLOW_SETTINGS)
    g_value_set_boolean (value, SHELL_AUDIO_DEVICE_SELECTION (object)->allow_settings);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
}

static void
shell_audio_device_selection_dispose (GObject *object)
{
  ShellAudioDeviceSelection *self = SHELL_AUDIO_DEVICE_SELECTION (object);

  if (self->registration_id)
    g_dbus_connection_unregister_object (self->bus, self->registration_id);
  self->registration_id = 0;
  g_clear_handle_id (&self->owner_id, g_bus_unown_name);
  g_clear_object (&self->bus);
  g_clear_pointer (&self->info, g_dbus_node_info_unref);
  g_clear_pointer (&self->sender, g_free);
  G_OBJECT_CLASS (shell_audio_device_selection_parent_class)->dispose (object);
}

static void
shell_audio_device_selection_class_init (ShellAudioDeviceSelectionClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_audio_device_selection_set_property;
  object_class->get_property = shell_audio_device_selection_get_property;
  object_class->dispose = shell_audio_device_selection_dispose;

  /**
   * ShellAudioDeviceSelection:allow-settings:
   *
   * Whether to offer a Sound Settings button (session mode allows Settings).
   */
  props[PROP_ALLOW_SETTINGS] = g_param_spec_boolean ("allow-settings", NULL, NULL, FALSE,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);

  /**
   * ShellAudioDeviceSelection::activated:
   *
   * The user picked a device or opened Settings; the overview should close.
   */
  signals[ACTIVATED] = g_signal_new ("activated", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                     0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_audio_device_selection_init (ShellAudioDeviceSelection *self)
{
  g_autoptr (GError) error = NULL;

  self->info = g_dbus_node_info_new_for_xml (iface_xml, NULL);
  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->bus)
    {
      g_warning ("Audio device selection: no session bus: %s", error->message);
      return;
    }
  self->registration_id = g_dbus_connection_register_object (self->bus, OBJECT_PATH, self->info->interfaces[0],
                                                             &vtable, self, NULL, &error);
  if (!self->registration_id)
    g_warning ("Audio device selection: %s", error->message);
  self->owner_id = g_bus_own_name_on_connection (self->bus, BUS_NAME, G_BUS_NAME_OWNER_FLAGS_REPLACE,
                                                 NULL, NULL, NULL, NULL);
}

/**
 * shell_audio_device_selection_new:
 *
 * Returns: (transfer full): the D-Bus service showing the audio device
 *   selection dialog
 */
ShellAudioDeviceSelection *
shell_audio_device_selection_new (void)
{
  return g_object_new (SHELL_TYPE_AUDIO_DEVICE_SELECTION, NULL);
}
