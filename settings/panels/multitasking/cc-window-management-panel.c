/*
 * Window Management, as COSMIC Settings has it: window controls, focus and window
 * behavior. Brings in what GNOME only offered in Tweaks (title bar buttons, focus mode,
 * action key, centering, attached dialogs), next to window resize at screen edges and
 * reopening windows after login from the old Multitasking panel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <config.h>

#include <glib/gi18n-lib.h>

#include "cc-illustrated-row.h"
#include "cc-multitasking-resources.h"
#include "cc-window-management-panel.h"

#define WM_SCHEMA "org.gnome.desktop.wm.preferences"
#define COMPOSITOR_SCHEMA "io.github.bagel55.Nitronic.Compositor"

struct _CcWindowManagementPanel {
    CcPanel parent_instance;

    GSettings *wm_settings;
    GSettings *compositor_settings;
    GSettings *session_settings;
    gboolean updating;

    AdwSwitchRow *minimize_row;
    AdwSwitchRow *maximize_row;
    AdwSwitchRow *focus_follows_mouse_row;
    AdwSwitchRow *auto_raise_row;
    CcIllustratedRow *active_screen_edges_row;
    GtkSwitch *active_screen_edges_switch;
    AdwComboRow *action_key_row;
    AdwSwitchRow *center_new_windows_row;
    AdwSwitchRow *attach_modal_dialogs_row;
    AdwPreferencesGroup *session_group;
    AdwSwitchRow *save_restore_row;
};

CC_PANEL_REGISTER (CcWindowManagementPanel, cc_window_management_panel)

/* Title bar buttons: "button-layout" is "left:right", each a comma list such as
 * "appmenu:minimize,maximize,close". Minimize and maximize go next to close, on
 * whichever side close is; other buttons are kept where they are. */

static gboolean
layout_has (const char *layout, const char *button)
{
    g_auto(GStrv) sides = g_strsplit (layout, ":", 2);

    for (guint s = 0; sides[s]; s++) {
        g_auto(GStrv) buttons = g_strsplit (sides[s], ",", -1);
        if (g_strv_contains ((const char *const *) buttons, button))
            return TRUE;
    }
    return FALSE;
}

static char *
join_without_min_max (const char *side)
{
    g_auto(GStrv) buttons = g_strsplit (side ? side : "", ",", -1);
    g_autoptr(GPtrArray) kept = g_ptr_array_new ();

    for (guint i = 0; buttons[i]; i++)
        if (*buttons[i] && g_strcmp0 (buttons[i], "minimize") != 0 && g_strcmp0 (buttons[i], "maximize") != 0)
            g_ptr_array_add (kept, buttons[i]);
    g_ptr_array_add (kept, NULL);
    return g_strjoinv (",", (char **) kept->pdata);
}

static char *
layout_with (const char *layout, gboolean minimize, gboolean maximize)
{
    g_auto(GStrv) sides = g_strsplit (layout, ":", 2);
    g_autofree char *left = join_without_min_max (sides[0]);
    g_autofree char *right = join_without_min_max (sides[0] ? sides[1] : NULL);
    gboolean close_left = layout_has (sides[0] ? sides[0] : "", "close");
    g_autoptr(GString) extra = g_string_new (NULL);
    char **target = close_left ? &left : &right;
    g_autofree char *old = *target;
    g_auto(GStrv) buttons = g_strsplit (old, ",", -1);
    g_autoptr(GPtrArray) out = g_ptr_array_new ();
    gboolean placed = FALSE;

    if (minimize)
        g_string_append (extra, "minimize,");
    if (maximize)
        g_string_append (extra, "maximize,");
    if (extra->len)
        g_string_truncate (extra, extra->len - 1);

    /* Right side: minimize,maximize before close. Left side: after close. */
    for (guint i = 0; buttons[i]; i++) {
        if (!*buttons[i])
            continue;
        if (!placed && extra->len && !close_left && g_strcmp0 (buttons[i], "close") == 0) {
            g_ptr_array_add (out, extra->str);
            placed = TRUE;
        }
        g_ptr_array_add (out, buttons[i]);
        if (!placed && extra->len && close_left && g_strcmp0 (buttons[i], "close") == 0) {
            g_ptr_array_add (out, extra->str);
            placed = TRUE;
        }
    }
    if (!placed && extra->len)
        g_ptr_array_add (out, extra->str);
    g_ptr_array_add (out, NULL);

    *target = g_strjoinv (",", (char **) out->pdata);
    return g_strconcat (left, ":", right, NULL);
}

static void
sync_buttons_from_settings (CcWindowManagementPanel *self)
{
    g_autofree char *layout = g_settings_get_string (self->wm_settings, "button-layout");

    self->updating = TRUE;
    adw_switch_row_set_active (self->minimize_row, layout_has (layout, "minimize"));
    adw_switch_row_set_active (self->maximize_row, layout_has (layout, "maximize"));
    self->updating = FALSE;
}

static void
on_button_row_changed (CcWindowManagementPanel *self)
{
    g_autofree char *layout = NULL;
    g_autofree char *new_layout = NULL;

    if (self->updating)
        return;

    layout = g_settings_get_string (self->wm_settings, "button-layout");
    new_layout = layout_with (layout, adw_switch_row_get_active (self->minimize_row),
                              adw_switch_row_get_active (self->maximize_row));
    if (g_strcmp0 (layout, new_layout) != 0)
        g_settings_set_string (self->wm_settings, "button-layout", new_layout);
}

/* Focus mode: "click", or "sloppy" for focus follows mouse ("mouse" also counts as on) */

static void
sync_focus_from_settings (CcWindowManagementPanel *self)
{
    g_autofree char *mode = g_settings_get_string (self->wm_settings, "focus-mode");

    self->updating = TRUE;
    adw_switch_row_set_active (self->focus_follows_mouse_row, g_strcmp0 (mode, "click") != 0);
    self->updating = FALSE;
}

static void
on_focus_row_changed (CcWindowManagementPanel *self)
{
    if (!self->updating)
        g_settings_set_string (self->wm_settings, "focus-mode",
                               adw_switch_row_get_active (self->focus_follows_mouse_row) ? "sloppy" : "click");
}

/* Action key: "<Super>" or "<Alt>" */

static void
sync_action_key_from_settings (CcWindowManagementPanel *self)
{
    g_autofree char *key = g_settings_get_string (self->wm_settings, "mouse-button-modifier");

    self->updating = TRUE;
    adw_combo_row_set_selected (self->action_key_row, g_ascii_strcasecmp (key, "<Alt>") == 0 ? 1 : 0);
    self->updating = FALSE;
}

static void
on_action_key_changed (CcWindowManagementPanel *self)
{
    if (!self->updating)
        g_settings_set_string (self->wm_settings, "mouse-button-modifier",
                               adw_combo_row_get_selected (self->action_key_row) == 1 ? "<Alt>" : "<Super>");
}

static void
query_supports_restore_cb (GObject *source_object, GAsyncResult *result, gpointer data)
{
    g_autoptr(GVariant) value = NULL;
    g_autoptr(GError) error = NULL;
    CcWindowManagementPanel *self;
    gboolean supported = FALSE;

    value = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source_object), result, &error);
    if (value == NULL) {
        if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return;
        g_warning ("Failed to determine if save/restore is supported: %s", error->message);
    } else {
        g_autoptr(GVariant) unwrapped = NULL;
        g_variant_get (value, "(v)", &unwrapped);
        supported = g_variant_get_boolean (unwrapped);
    }

    self = CC_WINDOW_MANAGEMENT_PANEL (data);
    gtk_widget_set_visible (GTK_WIDGET (self->session_group), supported);
}

static void
cc_window_management_panel_finalize (GObject *object)
{
    CcWindowManagementPanel *self = CC_WINDOW_MANAGEMENT_PANEL (object);

    g_clear_object (&self->wm_settings);
    g_clear_object (&self->compositor_settings);
    g_clear_object (&self->session_settings);

    G_OBJECT_CLASS (cc_window_management_panel_parent_class)->finalize (object);
}

static void
cc_window_management_panel_class_init (CcWindowManagementPanelClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    object_class->finalize = cc_window_management_panel_finalize;

    g_type_ensure (CC_TYPE_ILLUSTRATED_ROW);

    gtk_widget_class_set_template_from_resource (
        widget_class, "/org/gnome/control-center/multitasking/cc-window-management-panel.ui");

    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, minimize_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, maximize_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, focus_follows_mouse_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, auto_raise_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, active_screen_edges_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, active_screen_edges_switch);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, action_key_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, center_new_windows_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, attach_modal_dialogs_row);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, session_group);
    gtk_widget_class_bind_template_child (widget_class, CcWindowManagementPanel, save_restore_row);
}

static void
cc_window_management_panel_init (CcWindowManagementPanel *self)
{
    g_autoptr(GDBusConnection) bus = NULL;

    g_resources_register (cc_multitasking_get_resource ());

    gtk_widget_init_template (GTK_WIDGET (self));

    self->wm_settings = g_settings_new (WM_SCHEMA);
    self->compositor_settings = g_settings_new (COMPOSITOR_SCHEMA);
    self->session_settings = g_settings_new ("org.gnome.desktop.session");

    sync_buttons_from_settings (self);
    g_signal_connect_object (self->wm_settings, "changed::button-layout", G_CALLBACK (sync_buttons_from_settings),
                             self, G_CONNECT_SWAPPED);
    g_signal_connect_object (self->minimize_row, "notify::active", G_CALLBACK (on_button_row_changed), self,
                             G_CONNECT_SWAPPED);
    g_signal_connect_object (self->maximize_row, "notify::active", G_CALLBACK (on_button_row_changed), self,
                             G_CONNECT_SWAPPED);

    sync_focus_from_settings (self);
    g_signal_connect_object (self->wm_settings, "changed::focus-mode", G_CALLBACK (sync_focus_from_settings), self,
                             G_CONNECT_SWAPPED);
    g_signal_connect_object (self->focus_follows_mouse_row, "notify::active", G_CALLBACK (on_focus_row_changed),
                             self, G_CONNECT_SWAPPED);
    g_settings_bind (self->wm_settings, "auto-raise", self->auto_raise_row, "active", G_SETTINGS_BIND_DEFAULT);

    sync_action_key_from_settings (self);
    g_signal_connect_object (self->wm_settings, "changed::mouse-button-modifier",
                             G_CALLBACK (sync_action_key_from_settings), self, G_CONNECT_SWAPPED);
    g_signal_connect_object (self->action_key_row, "notify::selected", G_CALLBACK (on_action_key_changed), self,
                             G_CONNECT_SWAPPED);

    g_settings_bind (self->compositor_settings, "edge-tiling", self->active_screen_edges_switch, "active",
                     G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->compositor_settings, "center-new-windows", self->center_new_windows_row, "active",
                     G_SETTINGS_BIND_DEFAULT);
    g_settings_bind (self->compositor_settings, "attach-modal-dialogs", self->attach_modal_dialogs_row, "active",
                     G_SETTINGS_BIND_DEFAULT);

    g_settings_bind (self->session_settings, "save-restore", self->save_restore_row, "active",
                     G_SETTINGS_BIND_DEFAULT);
    bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
    if (bus)
        g_dbus_connection_call (bus, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                                "org.freedesktop.DBus.Properties", "Get",
                                g_variant_new ("(ss)", "org.gnome.SessionManager", "RestoreSupported"),
                                G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, -1,
                                cc_panel_get_cancellable (CC_PANEL (self)), query_supports_restore_cb, self);

    if (gtk_widget_get_default_direction () == GTK_TEXT_DIR_RTL)
        cc_illustrated_row_set_resource (self->active_screen_edges_row,
                                         "/org/gnome/control-center/multitasking/assets/active-screen-edges-rtl.svg");
}
