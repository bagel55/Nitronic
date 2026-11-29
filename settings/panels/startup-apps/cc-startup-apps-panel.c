/*
 * Startup Apps: the apps that start when you log in, as COSMIC Settings has it (GNOME only
 * offered this in Tweaks). Entries are XDG autostart files: ~/.config/autostart and the
 * system's autostart folders, which systemd-xdg-autostart-generator starts at login.
 *
 * Turning a system entry off writes a copy to ~/.config/autostart with
 * X-GNOME-Autostart-enabled=false (honoured by systemd's generator); adding an app copies its
 * .desktop file there. Session services (X-GNOME-Autostart-Phase, X-systemd-skip, NoDisplay)
 * aren't listed: they aren't apps the user starts.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <config.h>

#include <errno.h>
#include <string.h>

#include <gio/gdesktopappinfo.h>
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>

#include "cc-startup-apps-panel.h"

#define GROUP G_KEY_FILE_DESKTOP_GROUP
#define KEY_ENABLED "X-GNOME-Autostart-enabled"

struct _CcStartupAppsPanel {
    CcPanel parent_instance;

    AdwPreferencesGroup *list_group;
    GtkWidget *empty_row;
    GList *rows;
    GFileMonitor *monitor;
    gboolean reloading;
};

CC_PANEL_REGISTER (CcStartupAppsPanel, cc_startup_apps_panel)

static void reload (CcStartupAppsPanel *self);

static gchar *
user_dir (void)
{
    return g_build_filename (g_get_user_config_dir (), "autostart", NULL);
}

static gchar *
user_path (const gchar *basename)
{
    g_autofree gchar *dir = user_dir ();
    return g_build_filename (dir, basename, NULL);
}

/* The system copy of @basename, if any */
static gchar *
system_path (const gchar *basename)
{
    const gchar *const *dirs = g_get_system_config_dirs ();

    for (guint i = 0; dirs[i]; i++) {
        g_autofree gchar *path = g_build_filename (dirs[i], "autostart", basename, NULL);
        if (g_file_test (path, G_FILE_TEST_IS_REGULAR))
            return g_steal_pointer (&path);
    }
    return NULL;
}

static gboolean
keyfile_enabled (GKeyFile *kf)
{
    if (g_key_file_get_boolean (kf, GROUP, G_KEY_FILE_DESKTOP_KEY_HIDDEN, NULL))
        return FALSE;
    if (g_key_file_has_key (kf, GROUP, KEY_ENABLED, NULL) && !g_key_file_get_boolean (kf, GROUP, KEY_ENABLED, NULL))
        return FALSE;
    return TRUE;
}

static gboolean
is_listed (GKeyFile *kf, GDesktopAppInfo *info)
{
    g_autofree gchar *phase = g_key_file_get_string (kf, GROUP, "X-GNOME-Autostart-Phase", NULL);

    if (phase && *phase)
        return FALSE;
    if (g_key_file_get_boolean (kf, GROUP, "X-systemd-skip", NULL))
        return FALSE;
    if (g_key_file_get_boolean (kf, GROUP, G_KEY_FILE_DESKTOP_KEY_NO_DISPLAY, NULL))
        return FALSE;
    return g_desktop_app_info_get_show_in (info, NULL);
}

static void
on_enabled_changed (AdwSwitchRow *row, GParamSpec *pspec, CcStartupAppsPanel *self)
{
    const gchar *basename = g_object_get_data (G_OBJECT (row), "basename");
    const gchar *source = g_object_get_data (G_OBJECT (row), "path");
    g_autofree gchar *dir = user_dir ();
    g_autofree gchar *dest = user_path (basename);
    g_autoptr(GKeyFile) kf = g_key_file_new ();
    g_autoptr(GError) error = NULL;
    gboolean enable = adw_switch_row_get_active (row);

    if (self->reloading)
        return;

    if (!g_key_file_load_from_file (kf, source, G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS, &error)) {
        g_warning ("Could not read %s: %s", source, error->message);
        return;
    }

    g_key_file_remove_key (kf, GROUP, G_KEY_FILE_DESKTOP_KEY_HIDDEN, NULL);
    g_key_file_set_boolean (kf, GROUP, KEY_ENABLED, enable);

    g_mkdir_with_parents (dir, 0700);
    if (!g_key_file_save_to_file (kf, dest, &error))
        g_warning ("Could not write %s: %s", dest, error->message);
}

static void
on_remove_clicked (GtkButton *button, CcStartupAppsPanel *self)
{
    const gchar *basename = g_object_get_data (G_OBJECT (button), "basename");
    g_autofree gchar *path = user_path (basename);

    if (g_unlink (path) != 0)
        g_warning ("Could not remove %s: %s", path, g_strerror (errno));
    reload (self);
}

static void
add_row (CcStartupAppsPanel *self, const gchar *basename, const gchar *path, gboolean user_only)
{
    g_autoptr(GKeyFile) kf = g_key_file_new ();
    g_autoptr(GDesktopAppInfo) info = NULL;
    GtkWidget *row, *image;
    GIcon *icon;
    const gchar *description;

    if (!g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL))
        return;
    info = g_desktop_app_info_new_from_keyfile (kf);
    if (!info || !is_listed (kf, info))
        return;

    row = adw_switch_row_new ();
    adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
    adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), g_app_info_get_display_name (G_APP_INFO (info)));
    description = g_app_info_get_description (G_APP_INFO (info));
    if (description) {
        g_autofree gchar *escaped = g_markup_escape_text (description, -1);
        adw_action_row_set_subtitle (ADW_ACTION_ROW (row), escaped);
    }

    icon = g_app_info_get_icon (G_APP_INFO (info));
    image = icon ? gtk_image_new_from_gicon (icon) : gtk_image_new_from_icon_name ("application-x-executable");
    gtk_image_set_icon_size (GTK_IMAGE (image), GTK_ICON_SIZE_LARGE);
    adw_action_row_add_prefix (ADW_ACTION_ROW (row), image);

    adw_switch_row_set_active (ADW_SWITCH_ROW (row), keyfile_enabled (kf));
    g_object_set_data_full (G_OBJECT (row), "basename", g_strdup (basename), g_free);
    g_object_set_data_full (G_OBJECT (row), "path", g_strdup (path), g_free);
    g_signal_connect (row, "notify::active", G_CALLBACK (on_enabled_changed), self);

    /* Entries the user added (no system copy) can be removed */
    if (user_only) {
        GtkWidget *remove = gtk_button_new_from_icon_name ("user-trash-symbolic");

        gtk_widget_set_valign (remove, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class (remove, "flat");
        gtk_widget_set_tooltip_text (remove, _("Remove"));
        g_object_set_data_full (G_OBJECT (remove), "basename", g_strdup (basename), g_free);
        g_signal_connect (remove, "clicked", G_CALLBACK (on_remove_clicked), self);
        adw_action_row_add_suffix (ADW_ACTION_ROW (row), remove);
    }

    adw_preferences_group_add (self->list_group, row);
    self->rows = g_list_prepend (self->rows, row);
}

static void
collect_dir (GHashTable *paths, const gchar *dir)
{
    g_autoptr(GDir) d = g_dir_open (dir, 0, NULL);
    const gchar *name;

    while (d && (name = g_dir_read_name (d))) {
        if (g_str_has_suffix (name, ".desktop") && !g_hash_table_contains (paths, name))
            g_hash_table_insert (paths, g_strdup (name), g_build_filename (dir, name, NULL));
    }
}

static gint
compare_rows (gconstpointer a, gconstpointer b)
{
    return g_utf8_collate (adw_preferences_row_get_title (ADW_PREFERENCES_ROW ((gpointer) a)),
                           adw_preferences_row_get_title (ADW_PREFERENCES_ROW ((gpointer) b)));
}

static void
reload (CcStartupAppsPanel *self)
{
    g_autoptr(GHashTable) paths = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    g_autofree gchar *udir = user_dir ();
    const gchar *const *dirs = g_get_system_config_dirs ();
    g_autoptr(GList) names = NULL;
    GHashTableIter iter;
    gpointer key, value;

    self->reloading = TRUE;

    for (GList *l = self->rows; l; l = l->next)
        adw_preferences_group_remove (self->list_group, l->data);
    g_clear_pointer (&self->rows, g_list_free);

    /* user entries first: they override the system ones of the same name */
    collect_dir (paths, udir);
    for (guint i = 0; dirs[i]; i++) {
        g_autofree gchar *dir = g_build_filename (dirs[i], "autostart", NULL);
        collect_dir (paths, dir);
    }

    g_hash_table_iter_init (&iter, paths);
    while (g_hash_table_iter_next (&iter, &key, &value)) {
        g_autofree gchar *sys = system_path (key);
        gboolean user_only = sys == NULL;

        add_row (self, key, value, user_only);
    }

    /* alphabetical: re-add sorted */
    self->rows = g_list_sort (self->rows, compare_rows);
    for (GList *l = self->rows; l; l = l->next) {
        g_object_ref (l->data);
        adw_preferences_group_remove (self->list_group, l->data);
        adw_preferences_group_add (self->list_group, l->data);
        g_object_unref (l->data);
    }

    gtk_widget_set_visible (self->empty_row, self->rows == NULL);
    self->reloading = FALSE;
}

static void
on_monitor_changed (GFileMonitor *monitor, GFile *file, GFile *other, GFileMonitorEvent event,
                    CcStartupAppsPanel *self)
{
    if (event == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || event == G_FILE_MONITOR_EVENT_DELETED ||
        event == G_FILE_MONITOR_EVENT_CREATED || event == G_FILE_MONITOR_EVENT_MOVED_IN ||
        event == G_FILE_MONITOR_EVENT_MOVED_OUT)
        reload (self);
}

/* "Add App": pick an installed app; its .desktop file is copied to ~/.config/autostart */

static void
on_app_chosen (GtkListBox *list, GtkListBoxRow *row, AdwDialog *dialog)
{
    CcStartupAppsPanel *self = g_object_get_data (G_OBJECT (dialog), "panel");
    GDesktopAppInfo *info = g_object_get_data (G_OBJECT (row), "app");
    g_autofree gchar *dir = user_dir ();
    g_autofree gchar *dest = user_path (g_app_info_get_id (G_APP_INFO (info)));
    g_autofree gchar *contents = NULL;
    gsize length;
    g_autoptr(GError) error = NULL;

    g_mkdir_with_parents (dir, 0700);
    if (!g_file_get_contents (g_desktop_app_info_get_filename (info), &contents, &length, &error) ||
        !g_file_set_contents (dest, contents, length, &error))
        g_warning ("Could not add %s to startup apps: %s", g_app_info_get_id (G_APP_INFO (info)), error->message);

    adw_dialog_close (dialog);
    reload (self);
}

static gboolean
filter_apps (GtkListBoxRow *row, gpointer user_data)
{
    const gchar *text = gtk_editable_get_text (GTK_EDITABLE (user_data));
    g_autofree gchar *needle = NULL;
    g_autofree gchar *name = NULL;

    if (!text || !*text)
        return TRUE;
    needle = g_utf8_casefold (text, -1);
    name = g_utf8_casefold (adw_preferences_row_get_title (ADW_PREFERENCES_ROW (row)), -1);
    return strstr (name, needle) != NULL;
}

static gint
compare_apps (gconstpointer a, gconstpointer b)
{
    return g_utf8_collate (g_app_info_get_display_name (*(GAppInfo **) a),
                           g_app_info_get_display_name (*(GAppInfo **) b));
}

static void
on_add_clicked (CcStartupAppsPanel *self)
{
    AdwDialog *dialog = adw_dialog_new ();
    GtkWidget *toolbar = adw_toolbar_view_new ();
    GtkWidget *header = adw_header_bar_new ();
    GtkWidget *search = gtk_search_entry_new ();
    GtkWidget *scroll = gtk_scrolled_window_new ();
    GtkWidget *clamp = adw_clamp_new ();
    GtkWidget *list = gtk_list_box_new ();
    g_autoptr(GList) all = g_app_info_get_all ();
    g_autoptr(GPtrArray) apps = g_ptr_array_new ();

    adw_dialog_set_title (dialog, _("Add Startup App"));
    adw_dialog_set_content_width (dialog, 420);
    adw_dialog_set_content_height (dialog, 560);
    g_object_set_data (G_OBJECT (dialog), "panel", self);

    adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), header);
    gtk_widget_set_margin_start (search, 12);
    gtk_widget_set_margin_end (search, 12);
    gtk_widget_set_margin_bottom (search, 6);
    adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), search);

    gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class (list, "boxed-list");
    gtk_widget_set_margin_top (list, 6);
    gtk_widget_set_margin_bottom (list, 12);
    gtk_widget_set_margin_start (list, 12);
    gtk_widget_set_margin_end (list, 12);
    gtk_widget_set_valign (list, GTK_ALIGN_START);
    gtk_list_box_set_filter_func (GTK_LIST_BOX (list), filter_apps, search, NULL);
    g_signal_connect_swapped (search, "search-changed", G_CALLBACK (gtk_list_box_invalidate_filter), list);
    g_signal_connect (list, "row-activated", G_CALLBACK (on_app_chosen), dialog);

    for (GList *l = all; l; l = l->next)
        if (G_IS_DESKTOP_APP_INFO (l->data) && g_app_info_should_show (l->data))
            g_ptr_array_add (apps, l->data);
    g_ptr_array_sort (apps, compare_apps);

    for (guint i = 0; i < apps->len; i++) {
        GAppInfo *app = g_ptr_array_index (apps, i);
        GtkWidget *row = adw_action_row_new ();
        GIcon *icon = g_app_info_get_icon (app);
        GtkWidget *image = icon ? gtk_image_new_from_gicon (icon) : gtk_image_new_from_icon_name ("application-x-executable");

        gtk_image_set_icon_size (GTK_IMAGE (image), GTK_ICON_SIZE_LARGE);
        adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
        adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), g_app_info_get_display_name (app));
        adw_action_row_add_prefix (ADW_ACTION_ROW (row), image);
        gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), TRUE);
        g_object_set_data_full (G_OBJECT (row), "app", g_object_ref (app), g_object_unref);
        gtk_list_box_append (GTK_LIST_BOX (list), row);
    }
    g_list_free_full (g_steal_pointer (&all), g_object_unref);

    adw_clamp_set_child (ADW_CLAMP (clamp), list);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), clamp);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand (scroll, TRUE);
    adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), scroll);
    adw_dialog_set_child (dialog, toolbar);
    adw_dialog_set_focus (dialog, search);

    adw_dialog_present (dialog, GTK_WIDGET (self));
}

static const char *
cc_startup_apps_panel_get_help_uri (CcPanel *panel)
{
    return NULL;
}

static void
cc_startup_apps_panel_dispose (GObject *object)
{
    CcStartupAppsPanel *self = CC_STARTUP_APPS_PANEL (object);

    if (self->monitor)
        g_file_monitor_cancel (self->monitor);
    g_clear_object (&self->monitor);
    g_clear_pointer (&self->rows, g_list_free);

    G_OBJECT_CLASS (cc_startup_apps_panel_parent_class)->dispose (object);
}

static void
cc_startup_apps_panel_class_init (CcStartupAppsPanelClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS (klass);

    CC_PANEL_CLASS (klass)->get_help_uri = cc_startup_apps_panel_get_help_uri;
    object_class->dispose = cc_startup_apps_panel_dispose;
}

static void
cc_startup_apps_panel_init (CcStartupAppsPanel *self)
{
    GtkWidget *toolbar = adw_toolbar_view_new ();
    GtkWidget *page = adw_preferences_page_new ();
    GtkWidget *add = gtk_button_new ();
    GtkWidget *add_content = adw_button_content_new ();
    g_autofree gchar *dir = user_dir ();
    g_autoptr(GFile) dir_file = g_file_new_for_path (dir);

    adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());

    self->list_group = ADW_PREFERENCES_GROUP (adw_preferences_group_new ());
    adw_preferences_group_set_title (self->list_group, _("Startup Apps"));
    adw_preferences_group_set_description (self->list_group, _("Apps that start when you log in"));

    adw_button_content_set_icon_name (ADW_BUTTON_CONTENT (add_content), "list-add-symbolic");
    adw_button_content_set_label (ADW_BUTTON_CONTENT (add_content), _("_Add App…"));
    adw_button_content_set_use_underline (ADW_BUTTON_CONTENT (add_content), TRUE);
    gtk_button_set_child (GTK_BUTTON (add), add_content);
    gtk_widget_add_css_class (add, "flat");
    g_signal_connect_swapped (add, "clicked", G_CALLBACK (on_add_clicked), self);
    adw_preferences_group_set_header_suffix (self->list_group, add);

    self->empty_row = adw_action_row_new ();
    adw_preferences_row_set_title (ADW_PREFERENCES_ROW (self->empty_row), _("No Startup Apps"));
    gtk_widget_add_css_class (self->empty_row, "dim-label");
    adw_preferences_group_add (self->list_group, self->empty_row);

    adw_preferences_page_add (ADW_PREFERENCES_PAGE (page), self->list_group);
    adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), page);
    adw_navigation_page_set_child (ADW_NAVIGATION_PAGE (self), toolbar);

    g_mkdir_with_parents (dir, 0700);
    self->monitor = g_file_monitor_directory (dir_file, G_FILE_MONITOR_NONE, NULL, NULL);
    if (self->monitor)
        g_signal_connect (self->monitor, "changed", G_CALLBACK (on_monitor_changed), self);

    reload (self);
}
