/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-modal-dialog.h"
#include "shell-wm.h"

G_BEGIN_DECLS

#define SHELL_TYPE_DISPLAY_CHANGE_DIALOG (shell_display_change_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellDisplayChangeDialog, shell_display_change_dialog,
                      SHELL, DISPLAY_CHANGE_DIALOG, ShellModalDialog)

ShellDisplayChangeDialog *shell_display_change_dialog_new (ShellWM *wm);

#define SHELL_TYPE_GEOLOCATION_DIALOG (shell_geolocation_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellGeolocationDialog, shell_geolocation_dialog,
                      SHELL, GEOLOCATION_DIALOG, ShellModalDialog)

ShellGeolocationDialog *shell_geolocation_dialog_new (const char *app_name,
                                                      const char *reason,
                                                      guint       accuracy_level);

#define SHELL_TYPE_ACCESS_PORTAL (shell_access_portal_get_type ())
G_DECLARE_FINAL_TYPE (ShellAccessPortal, shell_access_portal, SHELL, ACCESS_PORTAL, GObject)

ShellAccessPortal *shell_access_portal_new (void);

G_END_DECLS
