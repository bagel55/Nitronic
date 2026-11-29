/*
 * Appearance: light/dark style and accent color, previewed on the current wallpaper.
 * Split from the background panel, which is now Wallpaper (as COSMIC Settings splits them).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <config.h>

#include <glib/gi18n-lib.h>

#include <gdesktop-enums.h>

#include "cc-appearance-panel.h"
#include "cc-background-item.h"
#include "cc-background-preview.h"
#include "cc-background-resources.h"

#define WP_PATH_ID "org.gnome.desktop.background"
#define INTERFACE_PATH_ID "org.gnome.desktop.interface"
#define INTERFACE_COLOR_SCHEME_KEY "color-scheme"
#define INTERFACE_ACCENT_COLOR_KEY "accent-color"

struct _CcAppearancePanel {
    CcPanel parent_instance;

    GSettings *wp_settings;
    GSettings *interface_settings;
    GDBusProxy *proxy;
    CcBackgroundItem *current_background;

    GtkWidget *accent_box;
    CcBackgroundPreview *default_preview;
    CcBackgroundPreview *dark_preview;
    GtkToggleButton *default_toggle;
    GtkToggleButton *dark_toggle;
    AdwSwitchRow *auto_dark_row;
    GSettings *color_settings;
};

CC_PANEL_REGISTER (CcAppearancePanel, cc_appearance_panel)

static void
transition_screen (CcAppearancePanel *self)
{
    g_autoptr(GError) error = NULL;

    if (!self->proxy)
        return;

    g_dbus_proxy_call_sync (self->proxy, "ScreenTransition", NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, &error);

    if (error)
        g_warning ("Couldn't transition screen: %s", error->message);
}

static void
on_accent_color_toggled_cb (CcAppearancePanel *self, GtkToggleButton *toggle)
{
    GDesktopAccentColor accent_color_from_key;
    GDesktopAccentColor accent_color = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (toggle), "accent-color"));

    if (!gtk_toggle_button_get_active (toggle))
        return;

    accent_color_from_key = g_settings_get_enum (self->interface_settings, INTERFACE_ACCENT_COLOR_KEY);

    /* Don't unnecessarily set the key again */
    if (accent_color == accent_color_from_key)
        return;

    transition_screen (self);

    g_settings_set_enum (self->interface_settings, INTERFACE_ACCENT_COLOR_KEY, accent_color);
}

/* Adapted from adw-inspector-page.c */
static const char *
get_color_tooltip (GDesktopAccentColor color)
{
    switch (color) {
    case G_DESKTOP_ACCENT_COLOR_BLUE:
        return _("Blue");
    case G_DESKTOP_ACCENT_COLOR_TEAL:
        return _("Teal");
    case G_DESKTOP_ACCENT_COLOR_GREEN:
        return _("Green");
    case G_DESKTOP_ACCENT_COLOR_YELLOW:
        return _("Yellow");
    case G_DESKTOP_ACCENT_COLOR_ORANGE:
        return _("Orange");
    case G_DESKTOP_ACCENT_COLOR_RED:
        return _("Red");
    case G_DESKTOP_ACCENT_COLOR_PINK:
        return _("Pink");
    case G_DESKTOP_ACCENT_COLOR_PURPLE:
        return _("Purple");
    case G_DESKTOP_ACCENT_COLOR_SLATE:
        return _("Slate");
    default:
        g_assert_not_reached ();
    }
}

static const char *
get_untranslated_color (GDesktopAccentColor color)
{
    switch (color) {
    case G_DESKTOP_ACCENT_COLOR_BLUE:
        return "blue";
    case G_DESKTOP_ACCENT_COLOR_TEAL:
        return "teal";
    case G_DESKTOP_ACCENT_COLOR_GREEN:
        return "green";
    case G_DESKTOP_ACCENT_COLOR_YELLOW:
        return "yellow";
    case G_DESKTOP_ACCENT_COLOR_ORANGE:
        return "orange";
    case G_DESKTOP_ACCENT_COLOR_RED:
        return "red";
    case G_DESKTOP_ACCENT_COLOR_PINK:
        return "pink";
    case G_DESKTOP_ACCENT_COLOR_PURPLE:
        return "purple";
    case G_DESKTOP_ACCENT_COLOR_SLATE:
        return "slate";
    default:
        g_assert_not_reached ();
    }
}

static void
setup_accent_color_toggles (CcAppearancePanel *self)
{
    GDesktopAccentColor accent_color = g_settings_get_enum (self->interface_settings, INTERFACE_ACCENT_COLOR_KEY);
    GDesktopAccentColor i;

    for (i = G_DESKTOP_ACCENT_COLOR_BLUE; i <= G_DESKTOP_ACCENT_COLOR_SLATE; i++) {
        GtkWidget *button = GTK_WIDGET (gtk_toggle_button_new ());
        GtkToggleButton *grouping_button = GTK_TOGGLE_BUTTON (gtk_widget_get_first_child (self->accent_box));

        gtk_widget_set_tooltip_text (button, get_color_tooltip (i));
        gtk_widget_add_css_class (button, "accent-button");
        gtk_widget_add_css_class (button, get_untranslated_color (i));
        g_object_set_data (G_OBJECT (button), "accent-color", GINT_TO_POINTER (i));
        g_signal_connect_object (button, "toggled", G_CALLBACK (on_accent_color_toggled_cb), self, G_CONNECT_SWAPPED);

        if (grouping_button != NULL)
            gtk_toggle_button_set_group (GTK_TOGGLE_BUTTON (button), grouping_button);

        if (i == accent_color)
            gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button), TRUE);

        gtk_box_append (GTK_BOX (self->accent_box), button);
    }
}

static void
reload_accent_color_toggles (CcAppearancePanel *self)
{
    GDesktopAccentColor accent_color = g_settings_get_enum (self->interface_settings, INTERFACE_ACCENT_COLOR_KEY);
    GtkWidget *child;

    for (child = gtk_widget_get_first_child (self->accent_box); child; child = gtk_widget_get_next_sibling (child)) {
        GDesktopAccentColor child_color = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (child), "accent-color"));

        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (child), child_color == accent_color);
    }
}

static void
reload_color_scheme (CcAppearancePanel *self)
{
    GDesktopColorScheme scheme;

    scheme = g_settings_get_enum (self->interface_settings, INTERFACE_COLOR_SCHEME_KEY);

    if (scheme == G_DESKTOP_COLOR_SCHEME_DEFAULT) {
        gtk_toggle_button_set_active (self->default_toggle, TRUE);
    } else if (scheme == G_DESKTOP_COLOR_SCHEME_PREFER_DARK) {
        gtk_toggle_button_set_active (self->dark_toggle, TRUE);
    } else {
        gtk_toggle_button_set_active (self->default_toggle, FALSE);
        gtk_toggle_button_set_active (self->dark_toggle, FALSE);
    }
}

static void
set_color_scheme (CcAppearancePanel *self, GDesktopColorScheme color_scheme)
{
    GDesktopColorScheme scheme;

    scheme = g_settings_get_enum (self->interface_settings, INTERFACE_COLOR_SCHEME_KEY);

    /* We have to check the equality manually to avoid starting an unnecessary
     * screen transition */
    if (color_scheme == scheme)
        return;

    transition_screen (self);

    g_settings_set_enum (self->interface_settings, INTERFACE_COLOR_SCHEME_KEY, color_scheme);
}

/* Color schemes */

static void
on_color_scheme_toggle_active_cb (CcAppearancePanel *self)
{
    if (gtk_toggle_button_get_active (self->default_toggle))
        set_color_scheme (self, G_DESKTOP_COLOR_SCHEME_DEFAULT);
    else if (gtk_toggle_button_get_active (self->dark_toggle))
        set_color_scheme (self, G_DESKTOP_COLOR_SCHEME_PREFER_DARK);
}

static void
got_transition_proxy_cb (GObject *source_object, GAsyncResult *res, gpointer data)
{
    g_autoptr(GError) error = NULL;
    CcAppearancePanel *self = data;

    self->proxy = g_dbus_proxy_new_for_bus_finish (res, &error);

    if (self->proxy == NULL) {
        g_warning ("Error creating proxy: %s", error->message);
        return;
    }
}


/* The style previews show the current wallpaper */
static void
reload_preview (CcAppearancePanel *self)
{
    g_autofree gchar *uri = g_settings_get_string (self->wp_settings, "picture-uri");
    g_autofree gchar *dark_uri = g_settings_get_string (self->wp_settings, "picture-uri-dark");
    g_autofree gchar *pcolor = g_settings_get_string (self->wp_settings, "primary-color");
    g_autofree gchar *scolor = g_settings_get_string (self->wp_settings, "secondary-color");
    CcBackgroundItem *item;

    item = cc_background_item_new (uri && *uri ? uri : NULL);
    g_object_set (item, "uri-dark", dark_uri,
                  "placement", g_settings_get_enum (self->wp_settings, "picture-options"),
                  "shading", g_settings_get_enum (self->wp_settings, "color-shading-type"),
                  "primary-color", pcolor, "secondary-color", scolor, NULL);
    cc_background_item_load (item, NULL);

    g_clear_object (&self->current_background);
    g_clear_object (&self->color_settings);
    self->current_background = item;
    cc_background_preview_set_item (self->default_preview, item);
    cc_background_preview_set_item (self->dark_preview, item);
}

static const char *
cc_appearance_panel_get_help_uri (CcPanel *panel)
{
    return "help:gnome-help/look-background";
}

static void
cc_appearance_panel_dispose (GObject *object)
{
    CcAppearancePanel *self = CC_APPEARANCE_PANEL (object);

    g_clear_object (&self->wp_settings);
    g_clear_object (&self->interface_settings);
    g_clear_object (&self->proxy);
    g_clear_object (&self->current_background);

    G_OBJECT_CLASS (cc_appearance_panel_parent_class)->dispose (object);
}

static void
cc_appearance_panel_class_init (CcAppearancePanelClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);
    CcPanelClass *panel_class = CC_PANEL_CLASS (klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

    g_type_ensure (CC_TYPE_BACKGROUND_PREVIEW);

    panel_class->get_help_uri = cc_appearance_panel_get_help_uri;
    object_class->dispose = cc_appearance_panel_dispose;

    gtk_widget_class_set_template_from_resource (widget_class,
                                                 "/org/gnome/control-center/background/cc-appearance-panel.ui");

    gtk_widget_class_bind_template_child (widget_class, CcAppearancePanel, accent_box);
    gtk_widget_class_bind_template_child (widget_class, CcAppearancePanel, default_preview);
    gtk_widget_class_bind_template_child (widget_class, CcAppearancePanel, dark_preview);
    gtk_widget_class_bind_template_child (widget_class, CcAppearancePanel, default_toggle);
    gtk_widget_class_bind_template_child (widget_class, CcAppearancePanel, dark_toggle);
    gtk_widget_class_bind_template_child (widget_class, CcAppearancePanel, auto_dark_row);

    gtk_widget_class_bind_template_callback (widget_class, on_color_scheme_toggle_active_cb);
}

static void
cc_appearance_panel_init (CcAppearancePanel *self)
{
    g_resources_register (cc_background_get_resource ());

    gtk_widget_init_template (GTK_WIDGET (self));

    self->wp_settings = g_settings_new (WP_PATH_ID);
    self->interface_settings = g_settings_new (INTERFACE_PATH_ID);

    reload_preview (self);
    g_signal_connect_object (self->wp_settings, "changed", G_CALLBACK (reload_preview), self, G_CONNECT_SWAPPED);

    reload_color_scheme (self);
    setup_accent_color_toggles (self);

    g_signal_connect_object (self->interface_settings, "changed::" INTERFACE_COLOR_SCHEME_KEY,
                             G_CALLBACK (reload_color_scheme), self, G_CONNECT_SWAPPED);
    g_signal_connect_object (self->interface_settings, "changed::" INTERFACE_ACCENT_COLOR_KEY,
                             G_CALLBACK (reload_accent_color_toggles), self, G_CONNECT_SWAPPED);

    g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_NONE, NULL, "org.gnome.Shell", "/org/gnome/Shell",
                              "org.gnome.Shell", NULL, got_transition_proxy_cb, self);

    /* Automatic light/dark: done by the daemon's color plugin (sunset to sunrise) */
    {
        GSettingsSchemaSource *source = g_settings_schema_source_get_default ();
        g_autoptr(GSettingsSchema) schema = NULL;

        if (source)
            schema = g_settings_schema_source_lookup (source, "io.github.bagel55.Nitronic.Daemon.plugins.color", TRUE);
        if (schema && g_settings_schema_has_key (schema, "auto-dark-mode")) {
            self->color_settings = g_settings_new_full (schema, NULL, NULL);
            g_settings_bind (self->color_settings, "auto-dark-mode", self->auto_dark_row, "active",
                             G_SETTINGS_BIND_DEFAULT);
            gtk_widget_set_visible (GTK_WIDGET (self->auto_dark_row), TRUE);
        }
    }
}
