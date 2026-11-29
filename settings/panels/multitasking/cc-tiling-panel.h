/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <shell/cc-panel.h>

G_BEGIN_DECLS

#define CC_TYPE_TILING_PANEL (cc_tiling_panel_get_type ())
G_DECLARE_FINAL_TYPE (CcTilingPanel, cc_tiling_panel, CC, TILING_PANEL, CcPanel)

G_END_DECLS
