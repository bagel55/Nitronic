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

GQuark shell_screencast_error_quark (void);

#define SCREENCAST_ERROR (shell_screencast_error_quark ())
