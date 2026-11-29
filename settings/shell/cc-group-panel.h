/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <gtk/gtk.h>

#include "cc-groups.h"
#include "cc-panel.h"

G_BEGIN_DECLS

#define CC_TYPE_GROUP_PANEL (cc_group_panel_get_type ())
G_DECLARE_FINAL_TYPE (CcGroupPanel, cc_group_panel, CC, GROUP_PANEL, CcPanel)

/* The page a group opens into: one row per available member panel. */
CcGroupPanel  *cc_group_panel_new       (CcWindow *window, const CcGroup *group, GtkTreeModel *model);
const CcGroup *cc_group_panel_get_group (CcGroupPanel *self);

/* Number of member panels currently available (not hidden) in @model. */
guint          cc_group_count_available (const CcGroup *group, GtkTreeModel *model, gchar **only_member);

G_END_DECLS
