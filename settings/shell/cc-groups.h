/*
 * Nitronic Settings groups: the sidebar shows these instead of every panel, the way
 * COSMIC Settings does. A group with more than one available panel opens into a page
 * listing them; a panel opened from it sits on top of that page.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
    const gchar *id;            /* "group-..." */
    const gchar *title;         /* untranslated; use _() */
    const gchar *icon_panel;    /* the group row uses this member's icon */
    const gchar *const *members; /* panel ids, in page order */
} CcGroup;

gboolean       cc_groups_is_group_id  (const gchar *id);
const CcGroup *cc_groups_find         (const gchar *group_id);
const CcGroup *cc_groups_for_panel    (const gchar *panel_id);
const CcGroup *cc_groups_get_all      (guint *n_groups);

G_END_DECLS
