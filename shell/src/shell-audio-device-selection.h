/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_AUDIO_DEVICE_SELECTION (shell_audio_device_selection_get_type ())
G_DECLARE_FINAL_TYPE (ShellAudioDeviceSelection, shell_audio_device_selection,
                      SHELL, AUDIO_DEVICE_SELECTION, GObject)

ShellAudioDeviceSelection *shell_audio_device_selection_new (void);

G_END_DECLS
