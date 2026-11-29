/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <shell/cc-panel.h>

G_BEGIN_DECLS

#define CC_TYPE_WINDOW_MANAGEMENT_PANEL (cc_window_management_panel_get_type ())
G_DECLARE_FINAL_TYPE (CcWindowManagementPanel, cc_window_management_panel, CC, WINDOW_MANAGEMENT_PANEL, CcPanel)

G_END_DECLS
