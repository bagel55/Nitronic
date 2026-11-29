/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <glib/gi18n.h>
#include <string.h>

#include "cc-groups.h"

/* COSMIC's groups, in its order. GNOME panels COSMIC has no counterpart for sit in the
 * closest group, so every setting stays reachable. */
static const gchar *const network_members[] = { "wifi", "network", "wwan", "mobile-broadband", NULL };
static const gchar *const desktop_members[] = { "background", "appearance", "window-management", "tiling", "multitasking", "notifications", "search", NULL };
static const gchar *const displays_members[] = { "display", "color", NULL };
static const gchar *const input_members[] = { "keyboard", "mouse", "wacom", "touchpad", NULL };
static const gchar *const apps_members[] = { "default-apps", "startup-apps", "applications", NULL };
static const gchar *const time_members[] = { "datetime", "region", NULL };
static const gchar *const system_members[] = { "users", "about", "online-accounts", "sharing", "privacy", "wellbeing", "system", NULL };

static const CcGroup groups[] = {
    { "group-network", N_("Network & Wireless"), "wifi", network_members },
    { "group-desktop", N_("Desktop"), "appearance", desktop_members },
    { "group-displays", N_("Displays"), "display", displays_members },
    { "group-input", N_("Input Devices"), "keyboard", input_members },
    { "group-apps", N_("Applications"), "applications", apps_members },
    { "group-time", N_("Time & Language"), "datetime", time_members },
    { "group-system", N_("System & Accounts"), "system", system_members },
};

gboolean
cc_groups_is_group_id (const gchar *id)
{
    return id != NULL && g_str_has_prefix (id, "group-");
}

const CcGroup *
cc_groups_find (const gchar *group_id)
{
    for (guint i = 0; i < G_N_ELEMENTS (groups); i++)
        if (g_strcmp0 (groups[i].id, group_id) == 0)
            return &groups[i];
    return NULL;
}

const CcGroup *
cc_groups_for_panel (const gchar *panel_id)
{
    if (panel_id == NULL)
        return NULL;
    for (guint i = 0; i < G_N_ELEMENTS (groups); i++)
        if (g_strv_contains (groups[i].members, panel_id))
            return &groups[i];
    return NULL;
}

const CcGroup *
cc_groups_get_all (guint *n_groups)
{
    *n_groups = G_N_ELEMENTS (groups);
    return groups;
}
