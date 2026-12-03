/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The org.gnome.Shell.Screencast error domain: registers its D-Bus error
 * names once per process. Built into both the shell and the screencast
 * service.
 */

#include "config.h"

#include "shell-screencast-error.h"

GQuark
shell_screencast_error_quark (void)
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
