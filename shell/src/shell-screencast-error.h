/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The org.gnome.Shell.Screencast error domain, shared by the screencast
 * service that answers with it and the screenshot UI that matches on it.
 * The error names are what other software matches on too.
 */

#pragma once

#include <gio/gio.h>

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

static inline GQuark
screencast_error_quark (void)
{
  static const GDBusErrorEntry entries[] = {
    { SCREENCAST_ERROR_ALL_PIPELINES_FAILED, "org.gnome.Shell.Screencast.Error.AllPipelinesFailed" },
    { SCREENCAST_ERROR_PIPELINE_ERROR, "org.gnome.Shell.Screencast.Error.PipelineError" },
    { SCREENCAST_ERROR_SAVE_TO_DISK_DISABLED, "org.gnome.Shell.Screencast.Error.SaveToDiskDisabled" },
    { SCREENCAST_ERROR_ALREADY_RECORDING, "org.gnome.Shell.Screencast.Error.AlreadyRecording" },
    { SCREENCAST_ERROR_RECORDER_ERROR, "org.gnome.Shell.Screencast.Error.RecorderError" },
    { SCREENCAST_ERROR_SERVICE_CRASH, "org.gnome.Shell.Screencast.Error.ServiceCrash" },
    { SCREENCAST_ERROR_OUT_OF_DISK_SPACE, "org.gnome.Shell.Screencast.Error.OutOfDiskSpace" },
  };
  static gsize quark = 0;

  g_dbus_error_register_error_domain ("shell-screencast-error", &quark, entries, G_N_ELEMENTS (entries));
  return (GQuark) quark;
}

#define SCREENCAST_ERROR (screencast_error_quark ())
