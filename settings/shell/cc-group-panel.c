/*
 * The page a Settings group opens into, as in COSMIC Settings: one row per member
 * panel (icon, title, one-line description), each opening that panel on top.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <glib/gi18n.h>

#include "cc-group-panel.h"
#include "cc-shell-model.h"
#include "cc-window.h"

struct _CcGroupPanel {
    CcPanel parent_instance;

    const CcGroup *group;
};

G_DEFINE_FINAL_TYPE (CcGroupPanel, cc_group_panel, CC_TYPE_PANEL)

static gboolean
find_member (GtkTreeModel *model, const gchar *id, GtkTreeIter *iter)
{
    gboolean valid = gtk_tree_model_get_iter_first (model, iter);

    while (valid) {
        g_autofree gchar *row_id = NULL;

        gtk_tree_model_get (model, iter, COL_ID, &row_id, -1);
        if (g_strcmp0 (row_id, id) == 0)
            return TRUE;
        valid = gtk_tree_model_iter_next (model, iter);
    }
    return FALSE;
}

guint
cc_group_count_available (const CcGroup *group, GtkTreeModel *model, gchar **only_member)
{
    guint n = 0;

    for (guint i = 0; group->members[i]; i++) {
        GtkTreeIter iter;
        CcPanelVisibility visibility;

        if (!find_member (model, group->members[i], &iter))
            continue;
        gtk_tree_model_get (model, &iter, COL_VISIBILITY, &visibility, -1);
        if (visibility == CC_PANEL_HIDDEN)
            continue;
        if (n == 0 && only_member)
            *only_member = g_strdup (group->members[i]);
        n++;
    }
    return n;
}

static void
on_member_activated (AdwActionRow *row, CcGroupPanel *self)
{
    const gchar *id = g_object_get_data (G_OBJECT (row), "panel-id");
    CcWindow *window = cc_panel_get_toplevel (CC_PANEL (self));
    g_autoptr(GError) error = NULL;

    if (window && !cc_window_set_active_panel_from_id (window, id, NULL, &error))
        g_warning ("Could not open %s: %s", id, error ? error->message : "unknown");
}

static void
cc_group_panel_class_init (CcGroupPanelClass *klass)
{
}

static void
cc_group_panel_init (CcGroupPanel *self)
{
}

CcGroupPanel *
cc_group_panel_new (CcWindow *window, const CcGroup *group, GtkTreeModel *model)
{
    CcGroupPanel *self;
    GtkWidget *toolbar, *page, *pref_group;

    self = g_object_new (CC_TYPE_GROUP_PANEL, "window", window, "title", _(group->title), "tag", group->id, NULL);
    self->group = group;

    toolbar = adw_toolbar_view_new ();
    adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());

    page = adw_preferences_page_new ();
    pref_group = adw_preferences_group_new ();
    adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), ADW_PREFERENCES_GROUP (pref_group));

    for (guint i = 0; group->members[i]; i++) {
        GtkTreeIter iter;
        CcPanelVisibility visibility;
        g_autofree gchar *name = NULL;
        g_autofree gchar *description = NULL;
        g_autoptr(GIcon) gicon = NULL;
        GtkWidget *row, *image;

        if (!find_member (model, group->members[i], &iter))
            continue;
        gtk_tree_model_get (model, &iter, COL_NAME, &name, COL_DESCRIPTION, &description,
                            COL_GICON, &gicon, COL_VISIBILITY, &visibility, -1);
        if (visibility == CC_PANEL_HIDDEN)
            continue;

        row = adw_action_row_new ();
        /* panel names are plain text ("Privacy & Security") */
        adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
        adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), name);
        if (description)
            adw_action_row_set_subtitle (ADW_ACTION_ROW (row), description);
        gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), TRUE);

        image = gtk_image_new_from_gicon (gicon);
        gtk_accessible_update_property (GTK_ACCESSIBLE (image), GTK_ACCESSIBLE_PROPERTY_LABEL, "", -1);
        adw_action_row_add_prefix (ADW_ACTION_ROW (row), image);
        adw_action_row_add_suffix (ADW_ACTION_ROW (row), gtk_image_new_from_icon_name ("go-next-symbolic"));

        g_object_set_data_full (G_OBJECT (row), "panel-id", g_strdup (group->members[i]), g_free);
        g_signal_connect (row, "activated", G_CALLBACK (on_member_activated), self);
        adw_preferences_group_add (ADW_PREFERENCES_GROUP (pref_group), row);
    }

    adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), page);
    adw_navigation_page_set_child (ADW_NAVIGATION_PAGE (self), toolbar);

    return self;
}

const CcGroup *
cc_group_panel_get_group (CcGroupPanel *self)
{
    return self->group;
}
