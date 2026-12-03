/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_PAD_OSD (shell_pad_osd_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadOsd, shell_pad_osd, SHELL, PAD_OSD, StBoxLayout)

ShellPadOsd *shell_pad_osd_new                (ClutterInputDevice *pad_device,
                                               GSettings          *settings,
                                               const char         *image_path,
                                               gboolean            edition_mode,
                                               int                 monitor_index);
void         shell_pad_osd_set_edition_mode   (ShellPadOsd        *self,
                                               gboolean            edition_mode);

#define SHELL_TYPE_PAD_OSD_SERVICE (shell_pad_osd_service_get_type ())
G_DECLARE_FINAL_TYPE (ShellPadOsdService, shell_pad_osd_service,
                      SHELL, PAD_OSD_SERVICE, GObject)

ShellPadOsdService *shell_pad_osd_service_get_default (void);

G_END_DECLS
