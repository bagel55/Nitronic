/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_TRAY_AREA (shell_tray_area_get_type ())
G_DECLARE_FINAL_TYPE (ShellTrayArea, shell_tray_area, SHELL, TRAY_AREA, StBoxLayout)

ShellTrayArea *shell_tray_area_new (ClutterActor *ui_group);

G_END_DECLS
