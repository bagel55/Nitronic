/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Locate pointer: ripples around the pointer when Ctrl is pressed on its own,
 * if org.gnome.desktop.interface locate-pointer is on. Shown on the
 * compositor's locate-pointer signal. Replaces js/ui/locatePointer.js.
 */

#include "config.h"

#include <gio/gio.h>

#include "shell-global.h"
#include "shell-locate-pointer.h"
#include "shell-ripples.h"
#include "shell-schemas.h"

struct _ShellLocatePointer
{
  GObject parent_instance;

  ClutterActor *ui_group;
  GSettings *settings;
  ShellRipples *ripples;
};

G_DEFINE_FINAL_TYPE (ShellLocatePointer, shell_locate_pointer, G_TYPE_OBJECT)

static void
sync_enabled (ShellLocatePointer *self)
{
  gboolean enabled = g_settings_get_boolean (self->settings, "locate-pointer");

  if (enabled == (self->ripples != NULL))
    return;

  if (enabled)
    {
      self->ripples = shell_ripples_new (0.5, 0.5, "ripple-pointer-location", TRUE);
      shell_ripples_add_to (self->ripples, self->ui_group);
    }
  else
    {
      shell_ripples_destroy (self->ripples);
      g_clear_object (&self->ripples);
    }
}

void
shell_locate_pointer_show (ShellLocatePointer *self)
{
  ClutterModifierType mods;
  int x, y;

  if (!self->ripples)
    return;

  shell_global_get_pointer (shell_global_get (), &x, &y, &mods);
  shell_ripples_play_animation (self->ripples, x, y);
}

static void
shell_locate_pointer_dispose (GObject *object)
{
  ShellLocatePointer *self = SHELL_LOCATE_POINTER (object);

  g_clear_object (&self->settings);
  g_clear_object (&self->ripples);

  G_OBJECT_CLASS (shell_locate_pointer_parent_class)->dispose (object);
}

static void
shell_locate_pointer_class_init (ShellLocatePointerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_locate_pointer_dispose;
}

static void
shell_locate_pointer_init (ShellLocatePointer *self)
{
}

/**
 * shell_locate_pointer_new:
 * @ui_group: where the ripples go
 *
 * Returns: (transfer full): the locate-pointer handler, connected to the
 *   compositor's locate-pointer signal
 */
ShellLocatePointer *
shell_locate_pointer_new (ClutterActor *ui_group)
{
  ShellLocatePointer *self = g_object_new (SHELL_TYPE_LOCATE_POINTER, NULL);

  self->ui_group = ui_group;
  self->settings = g_settings_new (INTERFACE_SCHEMA);
  g_signal_connect_object (self->settings, "changed::locate-pointer",
                           G_CALLBACK (sync_enabled), self, G_CONNECT_SWAPPED);
  sync_enabled (self);

  g_signal_connect_object (shell_global_get (), "locate-pointer",
                           G_CALLBACK (shell_locate_pointer_show), self, G_CONNECT_SWAPPED);

  return self;
}
