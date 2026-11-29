/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <shell/cc-panel.h>

G_BEGIN_DECLS

#define CC_TYPE_STARTUP_APPS_PANEL (cc_startup_apps_panel_get_type ())
G_DECLARE_FINAL_TYPE (CcStartupAppsPanel, cc_startup_apps_panel, CC, STARTUP_APPS_PANEL, CcPanel)

G_END_DECLS
