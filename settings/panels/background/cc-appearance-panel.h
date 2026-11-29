/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <shell/cc-panel.h>

G_BEGIN_DECLS

#define CC_TYPE_APPEARANCE_PANEL (cc_appearance_panel_get_type ())
G_DECLARE_FINAL_TYPE (CcAppearancePanel, cc_appearance_panel, CC, APPEARANCE_PANEL, CcPanel)

G_END_DECLS
