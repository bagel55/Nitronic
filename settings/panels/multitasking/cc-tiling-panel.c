/*
 * Tiling: the shell's built-in window tiling. The layout each display uses,
 * the layouts themselves with an editor, gaps, and how windows get tiled
 * (activation key, spanning, screen edges, snap assistant, keyboard,
 * restoring size, resizing neighbours together).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <config.h>

#include <glib/gi18n-lib.h>

#include "cc-multitasking-resources.h"
#include "cc-tiling-layout-editor.h"
#include "cc-tiling-panel.h"

#define TILING_SCHEMA "io.github.bagel55.Nitronic.Shell.tiling"

typedef struct {
    char *name;
    GArray *tiles; /* CcTile */
} Layout;

struct _CcTilingPanel {
    CcPanel parent_instance;

    GSettings *settings;
    GPtrArray *layouts; /* Layout */
    GListModel *monitors;
    GPtrArray *monitor_rows;
    gboolean updating;

    AdwSwitchRow *enabled_row;
    AdwPreferencesGroup *monitors_group;
    AdwPreferencesGroup *layouts_group;
    GtkButton *add_button;
    GtkFlowBox *layouts_box;
    AdwSpinRow *inner_gap_row;
    AdwSpinRow *outer_gap_row;
    AdwComboRow *activation_key_row;
    AdwSwitchRow *span_row;
    AdwSwitchRow *screen_edges_row;
    AdwSwitchRow *snap_assistant_row;
    AdwSwitchRow *keyboard_row;
    AdwSwitchRow *restore_size_row;
    AdwSwitchRow *resize_neighbours_row;

    /* The layout being edited */
    int editing;
    CcTilingLayoutEditor *editor;
    AdwEntryRow *name_row;
    GtkWidget *undo_button;
    GtkWidget *redo_button;
    AdwDialog *edit_dialog;
    char *edit_name;
};

CC_PANEL_REGISTER (CcTilingPanel, cc_tiling_panel)

static void rebuild (CcTilingPanel *self);

static void
layout_free (gpointer data)
{
    Layout *layout = data;

    g_free (layout->name);
    g_array_unref (layout->tiles);
    g_free (layout);
}

static void
load_layouts (CcTilingPanel *self)
{
    g_autoptr(GVariant) value = g_settings_get_value (self->settings, "layouts");
    GVariantIter iter;
    GVariantIter *tiles;
    const char *name;

    g_ptr_array_set_size (self->layouts, 0);
    g_variant_iter_init (&iter, value);
    while (g_variant_iter_next (&iter, "(&sa(dddd))", &name, &tiles)) {
        Layout *layout = g_new0 (Layout, 1);
        CcTile tile;

        layout->name = g_strdup (name);
        layout->tiles = g_array_new (FALSE, FALSE, sizeof (CcTile));
        while (g_variant_iter_next (tiles, "(dddd)", &tile.x, &tile.y, &tile.width, &tile.height))
            g_array_append_val (layout->tiles, tile);
        g_variant_iter_free (tiles);
        g_ptr_array_add (self->layouts, layout);
    }
}

static void
save_layouts (CcTilingPanel *self)
{
    GVariantBuilder builder;

    g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(sa(dddd))"));
    for (guint i = 0; i < self->layouts->len; i++) {
        Layout *layout = g_ptr_array_index (self->layouts, i);
        GVariantBuilder tiles;

        g_variant_builder_init (&tiles, G_VARIANT_TYPE ("a(dddd)"));
        for (guint t = 0; t < layout->tiles->len; t++) {
            CcTile *tile = &g_array_index (layout->tiles, CcTile, t);

            g_variant_builder_add (&tiles, "(dddd)", tile->x, tile->y, tile->width, tile->height);
        }
        g_variant_builder_add (&builder, "(sa(dddd))", layout->name, &tiles);
    }

    self->updating = TRUE;
    g_settings_set_value (self->settings, "layouts", g_variant_builder_end (&builder));
    self->updating = FALSE;
}

static gboolean
name_taken (CcTilingPanel *self, const char *name, int except)
{
    for (guint i = 0; i < self->layouts->len; i++)
        if ((int) i != except && g_strcmp0 (((Layout *) g_ptr_array_index (self->layouts, i))->name, name) == 0)
            return TRUE;
    return FALSE;
}

/* Renaming or removing a layout keeps the displays that used it in step */
static void
replace_selected (CcTilingPanel *self, const char *old_name, const char *new_name)
{
    g_auto(GStrv) selected = g_settings_get_strv (self->settings, "selected-layouts");
    gboolean changed = FALSE;

    for (guint i = 0; selected[i]; i++) {
        if (g_strcmp0 (selected[i], old_name) == 0) {
            g_free (selected[i]);
            selected[i] = g_strdup (new_name ? new_name : "");
            changed = TRUE;
        }
    }
    if (changed)
        g_settings_set_strv (self->settings, "selected-layouts", (const char *const *) selected);
}

/* Layout per display */

static void
on_monitor_layout_selected (AdwComboRow *row, GParamSpec *pspec, CcTilingPanel *self)
{
    guint index = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (row), "monitor-index"));
    guint selected = adw_combo_row_get_selected (row);
    g_auto(GStrv) current = NULL;
    g_autoptr(GStrvBuilder) builder = g_strv_builder_new ();
    g_auto(GStrv) strv = NULL;
    guint n;

    if (self->updating || selected == GTK_INVALID_LIST_POSITION || selected >= self->layouts->len)
        return;

    current = g_settings_get_strv (self->settings, "selected-layouts");
    n = MAX (g_strv_length (current), index + 1);
    for (guint i = 0; i < n; i++) {
        if (i == index)
            g_strv_builder_add (builder, ((Layout *) g_ptr_array_index (self->layouts, selected))->name);
        else
            g_strv_builder_add (builder, i < g_strv_length (current) ? current[i]
                                         : ((Layout *) g_ptr_array_index (self->layouts, 0))->name);
    }
    strv = g_strv_builder_end (builder);

    self->updating = TRUE;
    g_settings_set_strv (self->settings, "selected-layouts", (const char *const *) strv);
    self->updating = FALSE;
}

static void
rebuild_monitors (CcTilingPanel *self)
{
    g_auto(GStrv) selected = g_settings_get_strv (self->settings, "selected-layouts");
    g_autoptr(GtkStringList) names = gtk_string_list_new (NULL);
    guint n_monitors = self->monitors ? g_list_model_get_n_items (self->monitors) : 0;

    for (guint i = 0; i < self->monitor_rows->len; i++)
        adw_preferences_group_remove (self->monitors_group, g_ptr_array_index (self->monitor_rows, i));
    g_ptr_array_set_size (self->monitor_rows, 0);

    for (guint i = 0; i < self->layouts->len; i++)
        gtk_string_list_append (names, ((Layout *) g_ptr_array_index (self->layouts, i))->name);

    self->updating = TRUE;
    for (guint m = 0; m < MAX (n_monitors, 1); m++) {
        g_autoptr(GdkMonitor) monitor = n_monitors ? g_list_model_get_item (self->monitors, m) : NULL;
        const char *title = monitor ? gdk_monitor_get_description (monitor) : NULL;
        GtkWidget *row = adw_combo_row_new ();
        guint chosen = 0;

        if (!title && monitor)
            title = gdk_monitor_get_connector (monitor);
        adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title ? title : _("Display"));
        adw_combo_row_set_model (ADW_COMBO_ROW (row), G_LIST_MODEL (names));

        if (m < g_strv_length (selected))
            for (guint i = 0; i < self->layouts->len; i++)
                if (g_strcmp0 (((Layout *) g_ptr_array_index (self->layouts, i))->name, selected[m]) == 0)
                    chosen = i;
        adw_combo_row_set_selected (ADW_COMBO_ROW (row), chosen);

        g_object_set_data (G_OBJECT (row), "monitor-index", GUINT_TO_POINTER (m));
        g_signal_connect_object (row, "notify::selected", G_CALLBACK (on_monitor_layout_selected), self, 0);
        adw_preferences_group_add (self->monitors_group, row);
        g_ptr_array_add (self->monitor_rows, row);
    }
    self->updating = FALSE;
}

/* Editing a layout */

static void
on_editor_closed (AdwDialog *dialog, CcTilingPanel *self)
{
    self->editing = -1;
    self->editor = NULL;
    self->name_row = NULL;
    self->undo_button = NULL;
    self->redo_button = NULL;
    self->edit_dialog = NULL;
    g_clear_pointer (&self->edit_name, g_free);
}

static char *
new_layout_name (CcTilingPanel *self)
{
    for (int n = self->layouts->len + 1;; n++) {
        g_autofree char *name = g_strdup_printf (_("Layout %d"), n);

        if (!name_taken (self, name, -1))
            return g_steal_pointer (&name);
    }
}

/* Unsaved changes: the tiles were edited or the name changed */
static void
update_dirty (CcTilingPanel *self)
{
    gboolean dirty;

    if (!self->editor)
        return;
    dirty = cc_tiling_layout_editor_can_undo (self->editor) ||
            g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (self->name_row)), self->edit_name) != 0;
    adw_dialog_set_can_close (self->edit_dialog, !dirty);
}

static void
on_save_clicked (CcTilingPanel *self)
{
    GArray *tiles = cc_tiling_layout_editor_get_tiles (self->editor);
    g_autofree char *name = g_strstrip (g_strdup (gtk_editable_get_text (GTK_EDITABLE (self->name_row))));
    gboolean is_new = (guint) self->editing >= self->layouts->len;
    Layout *layout;

    if (is_new) {
        layout = g_new0 (Layout, 1);
        layout->name = *name && !name_taken (self, name, -1) ? g_steal_pointer (&name) : new_layout_name (self);
        layout->tiles = g_array_new (FALSE, FALSE, sizeof (CcTile));
        g_ptr_array_add (self->layouts, layout);
    } else {
        layout = g_ptr_array_index (self->layouts, self->editing);
        if (*name && g_strcmp0 (name, layout->name) != 0 && !name_taken (self, name, self->editing)) {
            replace_selected (self, layout->name, name);
            g_free (layout->name);
            layout->name = g_steal_pointer (&name);
        }
    }

    g_array_set_size (layout->tiles, 0);
    g_array_append_vals (layout->tiles, tiles->data, tiles->len);

    adw_dialog_force_close (self->edit_dialog);
    save_layouts (self);
    rebuild (self);
}

static void
on_discard_response (AdwAlertDialog *alert, const char *response, CcTilingPanel *self)
{
    if (g_strcmp0 (response, "discard") == 0 && self->edit_dialog)
        adw_dialog_force_close (self->edit_dialog);
}

static void
on_close_attempt (AdwDialog *dialog, CcTilingPanel *self)
{
    AdwDialog *alert = adw_alert_dialog_new (_("Discard Changes?"), _("The changes to this layout will be lost."));

    adw_alert_dialog_add_responses (ADW_ALERT_DIALOG (alert),
                                    "cancel", _("_Keep Editing"),
                                    "discard", _("_Discard"),
                                    NULL);
    adw_alert_dialog_set_response_appearance (ADW_ALERT_DIALOG (alert), "discard", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response (ADW_ALERT_DIALOG (alert), "cancel");
    g_signal_connect_object (alert, "response", G_CALLBACK (on_discard_response), self, 0);
    adw_dialog_present (alert, GTK_WIDGET (dialog));
}

static void
delete_layout (CcTilingPanel *self, int index)
{
    Layout *layout;

    if (index < 0 || (guint) index >= self->layouts->len || self->layouts->len <= 1)
        return;

    layout = g_ptr_array_index (self->layouts, index);
    replace_selected (self, layout->name, NULL);
    g_ptr_array_remove_index (self->layouts, index);
    save_layouts (self);
    rebuild (self);
}

static void
on_delete_clicked (GtkButton *button, CcTilingPanel *self)
{
    AdwDialog *dialog = ADW_DIALOG (gtk_widget_get_ancestor (GTK_WIDGET (button), ADW_TYPE_DIALOG));
    int index = self->editing;

    if (index < 0 || self->layouts->len <= 1)
        return;

    adw_dialog_force_close (dialog);
    delete_layout (self, index);
}

static void
on_delete_confirmed (AdwAlertDialog *dialog, const char *response, CcTilingPanel *self)
{
    if (g_strcmp0 (response, "delete") == 0)
        delete_layout (self, GPOINTER_TO_INT (g_object_get_data (G_OBJECT (dialog), "layout-index")));
}

static void
on_card_delete_clicked (GtkButton *button, CcTilingPanel *self)
{
    int index = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (button), "layout-index"));
    Layout *layout = g_ptr_array_index (self->layouts, index);
    AdwDialog *dialog = adw_alert_dialog_new (_("Delete Layout?"), NULL);

    adw_alert_dialog_format_body (ADW_ALERT_DIALOG (dialog), _("“%s” will be removed."), layout->name);
    adw_alert_dialog_add_responses (ADW_ALERT_DIALOG (dialog),
                                    "cancel", _("_Cancel"),
                                    "delete", _("_Delete"),
                                    NULL);
    adw_alert_dialog_set_response_appearance (ADW_ALERT_DIALOG (dialog), "delete", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response (ADW_ALERT_DIALOG (dialog), "cancel");
    g_object_set_data (G_OBJECT (dialog), "layout-index", GINT_TO_POINTER (index));
    g_signal_connect_object (dialog, "response", G_CALLBACK (on_delete_confirmed), self, 0);
    adw_dialog_present (dialog, GTK_WIDGET (self));
}

static void
update_history (CcTilingPanel *self)
{
    if (!self->editor)
        return;
    gtk_widget_set_sensitive (self->undo_button, cc_tiling_layout_editor_can_undo (self->editor));
    gtk_widget_set_sensitive (self->redo_button, cc_tiling_layout_editor_can_redo (self->editor));
    update_dirty (self);
}

static void
on_undo (CcTilingPanel *self)
{
    if (self->editor)
        cc_tiling_layout_editor_undo (self->editor);
}

static void
on_redo (CcTilingPanel *self)
{
    if (self->editor)
        cc_tiling_layout_editor_redo (self->editor);
}

static gboolean
undo_shortcut (GtkWidget *widget, GVariant *args, gpointer data)
{
    CcTilingPanel *self = data;
    gboolean redo = g_variant_get_boolean (args);

    if (!self->editor || !(redo ? cc_tiling_layout_editor_can_redo (self->editor)
                                : cc_tiling_layout_editor_can_undo (self->editor)))
        return FALSE;
    redo ? on_redo (self) : on_undo (self);
    return TRUE;
}

static void
on_split_mode (AdwToggleGroup *group, GParamSpec *pspec, CcTilingPanel *self)
{
    if (self->editor)
        cc_tiling_layout_editor_set_stacked (self->editor,
                                             g_strcmp0 (adw_toggle_group_get_active_name (group), "stacked") == 0);
}

/* Edit layout index, or a new one (index = number of layouts) given its
 * name and tiles; nothing changes until Save */
static void
edit_layout (CcTilingPanel *self, int index, const char *name, GArray *tiles)
{
    gboolean is_new = (guint) index >= self->layouts->len;
    AdwDialog *dialog = adw_dialog_new ();
    GtkWidget *cancel, *save;
    GtkWidget *view = adw_toolbar_view_new ();
    GtkWidget *header = adw_header_bar_new ();
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 18);
    GtkWidget *list = gtk_list_box_new ();
    GtkWidget *help, *delete, *modes;
    GtkEventController *shortcuts;
    AdwToggle *toggle;
    const char *keys[] = { "<Control>z", "<Control><Shift>z", "<Control>y" };

    self->editing = index;
    self->edit_dialog = dialog;
    g_free (self->edit_name);
    self->edit_name = g_strdup (name);

    adw_dialog_set_title (dialog, is_new ? _("New Layout") : _("Edit Layout"));
    adw_dialog_set_content_width (dialog, 720);
    adw_header_bar_set_show_start_title_buttons (ADW_HEADER_BAR (header), FALSE);
    adw_header_bar_set_show_end_title_buttons (ADW_HEADER_BAR (header), FALSE);
    adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (view), header);

    cancel = gtk_button_new_with_mnemonic (_("_Cancel"));
    g_signal_connect_object (cancel, "clicked", G_CALLBACK (adw_dialog_close), dialog, G_CONNECT_SWAPPED);
    adw_header_bar_pack_start (ADW_HEADER_BAR (header), cancel);

    save = gtk_button_new_with_mnemonic (_("_Save"));
    gtk_widget_add_css_class (save, "suggested-action");
    g_signal_connect_object (save, "clicked", G_CALLBACK (on_save_clicked), self, G_CONNECT_SWAPPED);
    adw_header_bar_pack_end (ADW_HEADER_BAR (header), save);

    self->redo_button = gtk_button_new_from_icon_name ("edit-redo-symbolic");
    gtk_widget_set_tooltip_text (self->redo_button, _("Redo"));
    g_signal_connect_object (self->redo_button, "clicked", G_CALLBACK (on_redo), self, G_CONNECT_SWAPPED);
    adw_header_bar_pack_end (ADW_HEADER_BAR (header), self->redo_button);
    self->undo_button = gtk_button_new_from_icon_name ("edit-undo-symbolic");
    gtk_widget_set_tooltip_text (self->undo_button, _("Undo"));
    g_signal_connect_object (self->undo_button, "clicked", G_CALLBACK (on_undo), self, G_CONNECT_SWAPPED);
    adw_header_bar_pack_end (ADW_HEADER_BAR (header), self->undo_button);

    shortcuts = gtk_shortcut_controller_new ();
    for (guint k = 0; k < G_N_ELEMENTS (keys); k++)
        gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (shortcuts),
                                              gtk_shortcut_new_with_arguments (gtk_shortcut_trigger_parse_string (keys[k]),
                                                                               gtk_callback_action_new (undo_shortcut, self, NULL),
                                                                               "b", k > 0));
    gtk_widget_add_controller (view, shortcuts);

    gtk_widget_set_margin_start (box, 18);
    gtk_widget_set_margin_end (box, 18);
    gtk_widget_set_margin_top (box, 6);
    gtk_widget_set_margin_bottom (box, 18);

    gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class (list, "boxed-list");
    self->name_row = ADW_ENTRY_ROW (adw_entry_row_new ());
    adw_preferences_row_set_title (ADW_PREFERENCES_ROW (self->name_row), _("Name"));
    gtk_editable_set_text (GTK_EDITABLE (self->name_row), name);
    g_signal_connect_object (self->name_row, "changed", G_CALLBACK (update_dirty), self, G_CONNECT_SWAPPED);
    gtk_list_box_append (GTK_LIST_BOX (list), GTK_WIDGET (self->name_row));
    gtk_box_append (GTK_BOX (box), list);

    modes = adw_toggle_group_new ();
    gtk_widget_set_halign (modes, GTK_ALIGN_CENTER);
    toggle = adw_toggle_new ();
    adw_toggle_set_name (toggle, "side-by-side");
    adw_toggle_set_label (toggle, _("Split Side by Side"));
    adw_toggle_group_add (ADW_TOGGLE_GROUP (modes), toggle);
    toggle = adw_toggle_new ();
    adw_toggle_set_name (toggle, "stacked");
    adw_toggle_set_label (toggle, _("Split Top and Bottom"));
    adw_toggle_group_add (ADW_TOGGLE_GROUP (modes), toggle);
    adw_toggle_group_set_active_name (ADW_TOGGLE_GROUP (modes), "side-by-side");
    gtk_box_append (GTK_BOX (box), modes);

    self->editor = CC_TILING_LAYOUT_EDITOR (cc_tiling_layout_editor_new (TRUE));
    cc_tiling_layout_editor_set_tiles (self->editor, tiles);
    gtk_widget_set_vexpand (GTK_WIDGET (self->editor), TRUE);
    g_signal_connect_object (self->editor, "changed", G_CALLBACK (update_history), self, G_CONNECT_SWAPPED);
    gtk_box_append (GTK_BOX (box), GTK_WIDGET (self->editor));
    g_signal_connect_object (modes, "notify::active-name", G_CALLBACK (on_split_mode), self, 0);
    update_history (self);

    help = gtk_label_new (_("Click a tile to split it; hold Shift to split the other way. "
                            "Drag the line between tiles to resize them. Right-click a tile to remove it. "
                            "Sizes are shares of the screen's width and height."));
    gtk_label_set_wrap (GTK_LABEL (help), TRUE);
    gtk_label_set_justify (GTK_LABEL (help), GTK_JUSTIFY_CENTER);
    gtk_widget_add_css_class (help, "dim-label");
    gtk_box_append (GTK_BOX (box), help);

    delete = gtk_button_new_with_mnemonic (_("_Delete Layout"));
    gtk_widget_add_css_class (delete, "destructive-action");
    gtk_widget_add_css_class (delete, "pill");
    gtk_widget_set_halign (delete, GTK_ALIGN_CENTER);
    gtk_widget_set_sensitive (delete, self->layouts->len > 1);
    gtk_widget_set_visible (delete, !is_new);
    g_signal_connect_object (delete, "clicked", G_CALLBACK (on_delete_clicked), self, 0);
    gtk_box_append (GTK_BOX (box), delete);

    adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (view), box);
    adw_dialog_set_child (dialog, view);
    g_signal_connect_object (dialog, "closed", G_CALLBACK (on_editor_closed), self, 0);
    g_signal_connect_object (dialog, "close-attempt", G_CALLBACK (on_close_attempt), self, 0);
    adw_dialog_set_default_widget (dialog, save);
    adw_dialog_present (dialog, GTK_WIDGET (self));
}

static void
on_layout_clicked (GtkButton *button, CcTilingPanel *self)
{
    int index = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (button), "layout-index"));
    Layout *layout = g_ptr_array_index (self->layouts, index);

    edit_layout (self, index, layout->name, layout->tiles);
}

static void
on_add_clicked (CcTilingPanel *self)
{
    g_autoptr(GArray) tiles = g_array_new (FALSE, FALSE, sizeof (CcTile));
    g_autofree char *name = new_layout_name (self);
    CcTile whole = { 0, 0, 1, 1 };

    g_array_append_val (tiles, whole);
    edit_layout (self, self->layouts->len, name, tiles);
}

static void
rebuild_layouts (CcTilingPanel *self)
{
    gtk_flow_box_remove_all (self->layouts_box);

    for (guint i = 0; i < self->layouts->len; i++) {
        Layout *layout = g_ptr_array_index (self->layouts, i);
        GtkWidget *button = gtk_button_new ();
        GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
        GtkWidget *preview = cc_tiling_layout_editor_new (FALSE);
        GtkWidget *label = gtk_label_new (layout->name);
        GtkWidget *overlay = gtk_overlay_new ();
        GtkWidget *remove = gtk_button_new_from_icon_name ("user-trash-symbolic");

        cc_tiling_layout_editor_set_tiles (CC_TILING_LAYOUT_EDITOR (preview), layout->tiles);
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
        gtk_box_append (GTK_BOX (box), preview);
        gtk_box_append (GTK_BOX (box), label);
        gtk_button_set_child (GTK_BUTTON (button), box);
        gtk_widget_add_css_class (button, "flat");
        gtk_widget_set_tooltip_text (button, _("Edit Layout"));
        g_object_set_data (G_OBJECT (button), "layout-index", GINT_TO_POINTER (i));
        g_signal_connect_object (button, "clicked", G_CALLBACK (on_layout_clicked), self, 0);
        gtk_overlay_set_child (GTK_OVERLAY (overlay), button);

        gtk_widget_add_css_class (remove, "circular");
        gtk_widget_add_css_class (remove, "osd");
        gtk_widget_set_halign (remove, GTK_ALIGN_END);
        gtk_widget_set_valign (remove, GTK_ALIGN_START);
        gtk_widget_set_margin_top (remove, 2);
        gtk_widget_set_margin_end (remove, 2);
        gtk_widget_set_tooltip_text (remove, _("Delete Layout"));
        gtk_widget_set_visible (remove, self->layouts->len > 1);
        g_object_set_data (G_OBJECT (remove), "layout-index", GINT_TO_POINTER (i));
        g_signal_connect_object (remove, "clicked", G_CALLBACK (on_card_delete_clicked), self, 0);
        gtk_overlay_add_overlay (GTK_OVERLAY (overlay), remove);

        gtk_flow_box_append (self->layouts_box, overlay);
    }
}

static void
rebuild (CcTilingPanel *self)
{
    rebuild_layouts (self);
    rebuild_monitors (self);
}

static void
on_settings_changed (CcTilingPanel *self, const char *key)
{
    if (self->updating || self->editing >= 0)
        return;

    if (g_strcmp0 (key, "layouts") == 0)
        load_layouts (self);
    if (g_strcmp0 (key, "layouts") == 0 || g_strcmp0 (key, "selected-layouts") == 0)
        rebuild (self);
}

/* Activation key: "ctrl", "alt" or "super", in the combo's order */

static const char *activation_keys[] = { "ctrl", "alt", "super" };

static void
sync_activation_key (CcTilingPanel *self)
{
    g_autofree char *key = g_settings_get_string (self->settings, "activation-key");

    for (guint i = 0; i < G_N_ELEMENTS (activation_keys); i++)
        if (g_strcmp0 (key, activation_keys[i]) == 0)
            adw_combo_row_set_selected (self->activation_key_row, i);
}

static void
on_activation_key_selected (CcTilingPanel *self)
{
    guint selected = adw_combo_row_get_selected (self->activation_key_row);

    if (selected < G_N_ELEMENTS (activation_keys))
        g_settings_set_string (self->settings, "activation-key", activation_keys[selected]);
}

static void
cc_tiling_panel_dispose (GObject *object)
{
    CcTilingPanel *self = CC_TILING_PANEL (object);

    g_clear_object (&self->settings);
    g_clear_pointer (&self->layouts, g_ptr_array_unref);
    g_clear_pointer (&self->monitor_rows, g_ptr_array_unref);
    g_clear_pointer (&self->edit_name, g_free);

    G_OBJECT_CLASS (cc_tiling_panel_parent_class)->dispose (object);
}

static void
cc_tiling_panel_class_init (CcTilingPanelClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    object_class->dispose = cc_tiling_panel_dispose;

    gtk_widget_class_set_template_from_resource (widget_class,
                                                 "/org/gnome/control-center/multitasking/cc-tiling-panel.ui");

    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, enabled_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, monitors_group);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, layouts_group);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, add_button);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, layouts_box);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, inner_gap_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, outer_gap_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, activation_key_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, span_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, screen_edges_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, snap_assistant_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, keyboard_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, restore_size_row);
    gtk_widget_class_bind_template_child (widget_class, CcTilingPanel, resize_neighbours_row);
}

static void
cc_tiling_panel_init (CcTilingPanel *self)
{
    GSettingsSchemaSource *source = g_settings_schema_source_get_default ();
    g_autoptr(GSettingsSchema) schema = NULL;

    g_resources_register (cc_multitasking_get_resource ());
    gtk_widget_init_template (GTK_WIDGET (self));

    self->layouts = g_ptr_array_new_with_free_func (layout_free);
    self->monitor_rows = g_ptr_array_new ();
    self->editing = -1;

    if (source)
        schema = g_settings_schema_source_lookup (source, TILING_SCHEMA, TRUE);
    if (!schema) {
        /* Not running Nitronic's shell */
        gtk_widget_set_sensitive (GTK_WIDGET (self), FALSE);
        return;
    }

    self->settings = g_settings_new (TILING_SCHEMA);
    load_layouts (self);

    self->monitors = gdk_display_get_monitors (gdk_display_get_default ());
    g_signal_connect_object (self->monitors, "items-changed", G_CALLBACK (rebuild_monitors), self,
                             G_CONNECT_SWAPPED);
    g_signal_connect_object (self->settings, "changed", G_CALLBACK (on_settings_changed), self,
                             G_CONNECT_SWAPPED);
    g_signal_connect_object (self->add_button, "clicked", G_CALLBACK (on_add_clicked), self,
                             G_CONNECT_SWAPPED);
    rebuild (self);

    g_settings_bind (self->settings, "enabled", self->enabled_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "inner-gap", self->inner_gap_row, "value", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "outer-gap", self->outer_gap_row, "value", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "span-multiple-tiles", self->span_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "screen-edges", self->screen_edges_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "snap-assistant", self->snap_assistant_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "keyboard", self->keyboard_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "restore-size", self->restore_size_row, "active", G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->settings, "resize-neighbours", self->resize_neighbours_row, "active",
                     G_SETTINGS_BIND_DEFAULT);

    sync_activation_key (self);
    g_signal_connect_object (self->settings, "changed::activation-key", G_CALLBACK (sync_activation_key), self,
                             G_CONNECT_SWAPPED);
    g_signal_connect_object (self->activation_key_row, "notify::selected", G_CALLBACK (on_activation_key_selected),
                             self, G_CONNECT_SWAPPED);
}
