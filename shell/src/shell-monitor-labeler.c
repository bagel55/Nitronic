/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Monitor labels: the numbers Settings' Displays page shows in the corner of each monitor
 * ("Identify"), through org.gnome.Shell ShowMonitorLabels/HideMonitorLabels. One client at a
 * time; its labels go away when it calls Hide or leaves the bus. Replaces
 * js/ui/osdMonitorLabeler.js.
 */

#include "config.h"

#include <gio/gio.h>
#include <meta/display.h>
#include <meta/compositor.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-workspace-manager.h>
#include <meta/workspace.h>
#include <st/st.h>

#include "shell-global.h"
#include "shell-monitor-labeler.h"
#include "shell-util.h"

struct _ShellMonitorLabeler
{
  GObject parent_instance;

  ClutterActor *ui_group;
  GPtrArray *labels;   /* label actors on screen */
  char *client;
  guint client_watch_id;
};

G_DEFINE_FINAL_TYPE (ShellMonitorLabeler, shell_monitor_labeler, G_TYPE_OBJECT)

static void
on_label_destroy (ClutterActor *actor, gpointer data)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  meta_compositor_enable_unredirect (meta_display_get_compositor (display));
}

/* A label in the top corner of the monitor's work area (top right in RTL) */
static ClutterActor *
make_label (ShellMonitorLabeler *self, int monitor, const char *text)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  MetaWorkspaceManager *wm = shell_global_get_workspace_manager (global);
  MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wm, 0);
  ClutterActor *widget, *box;
  StWidget *label;
  MtkRectangle area;
  float width;

  widget = g_object_new (ST_TYPE_WIDGET, "x-expand", TRUE, "y-expand", TRUE, NULL);
  box = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL, NULL);
  clutter_actor_add_child (widget, box);
  label = g_object_new (ST_TYPE_LABEL, "style-class", "osd-monitor-label", "text", text, NULL);
  clutter_actor_add_child (box, CLUTTER_ACTOR (label));

  clutter_actor_add_child (self->ui_group, widget);
  clutter_actor_set_child_above_sibling (self->ui_group, widget, NULL);

  meta_workspace_get_work_area_for_monitor (ws, monitor, &area);
  clutter_actor_get_preferred_width (box, -1, NULL, &width);
  if (shell_util_is_rtl (NULL))
    clutter_actor_set_x (box, area.x + (area.width - width));
  else
    clutter_actor_set_x (box, area.x);
  clutter_actor_set_y (box, area.y);

  meta_compositor_disable_unredirect (meta_display_get_compositor (display));
  g_signal_connect (widget, "destroy", G_CALLBACK (on_label_destroy), NULL);
  return widget;
}

static void
clear_labels (ShellMonitorLabeler *self)
{
  for (guint i = 0; i < self->labels->len; i++)
    clutter_actor_destroy (g_ptr_array_index (self->labels, i));
  g_ptr_array_set_size (self->labels, 0);
}

static void untrack_client (ShellMonitorLabeler *self);

static void
on_client_vanished (GDBusConnection *connection, const char *name, gpointer data)
{
  ShellMonitorLabeler *self = data;

  shell_monitor_labeler_hide (self, name);
}

static gboolean
track_client (ShellMonitorLabeler *self, const char *client)
{
  if (self->client)
    return g_strcmp0 (self->client, client) == 0;

  self->client = g_strdup (client);
  self->client_watch_id = g_bus_watch_name (G_BUS_TYPE_SESSION, client, G_BUS_NAME_WATCHER_FLAGS_NONE, NULL,
                                            on_client_vanished, self, NULL);
  return TRUE;
}

static void
untrack_client (ShellMonitorLabeler *self)
{
  g_clear_handle_id (&self->client_watch_id, g_bus_unwatch_name);
  g_clear_pointer (&self->client, g_free);
}

static int
compare_strings (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const char **) a, *(const char **) b);
}

static void
shell_monitor_labeler_dispose (GObject *object)
{
  ShellMonitorLabeler *self = SHELL_MONITOR_LABELER (object);

  untrack_client (self);
  if (self->labels)
    {
      clear_labels (self);
      g_clear_pointer (&self->labels, g_ptr_array_unref);
    }
  g_clear_object (&self->ui_group);

  G_OBJECT_CLASS (shell_monitor_labeler_parent_class)->dispose (object);
}

static void
shell_monitor_labeler_class_init (ShellMonitorLabelerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_monitor_labeler_dispose;
}

static void
shell_monitor_labeler_init (ShellMonitorLabeler *self)
{
  self->labels = g_ptr_array_new ();
}

/**
 * shell_monitor_labeler_new:
 * @ui_group: the actor labels are added to (shell_layout_manager_get_ui_group())
 *
 * Returns: (transfer full): the monitor labeler
 */
ShellMonitorLabeler *
shell_monitor_labeler_new (ClutterActor *ui_group)
{
  ShellMonitorLabeler *self = g_object_new (SHELL_TYPE_MONITOR_LABELER, NULL);
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());

  self->ui_group = g_object_ref (ui_group);
  g_signal_connect_object (meta_backend_get_monitor_manager (backend), "monitors-changed",
                           G_CALLBACK (clear_labels), self, G_CONNECT_SWAPPED);
  return self;
}

/**
 * shell_monitor_labeler_show:
 * @self: the labeler
 * @client: D-Bus name of the caller
 * @labels: a{sv} mapping connector names to label strings
 *
 * Shows each label on the monitor of its connector; labels for the same monitor are joined.
 */
void
shell_monitor_labeler_show (ShellMonitorLabeler *self, const char *client, GVariant *labels)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  MetaMonitorManager *monitor_manager = meta_backend_get_monitor_manager (backend);
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  int n_monitors = meta_display_get_n_monitors (display);
  g_autoptr(GPtrArray) per_monitor = g_ptr_array_new_with_free_func ((GDestroyNotify) g_ptr_array_unref);
  GVariantIter iter;
  const char *connector;
  GVariant *value;

  if (!track_client (self, client))
    return;

  clear_labels (self);

  for (int i = 0; i < n_monitors; i++)
    g_ptr_array_add (per_monitor, g_ptr_array_new_with_free_func (g_free));

  g_variant_iter_init (&iter, labels);
  while (g_variant_iter_loop (&iter, "{&sv}", &connector, &value))
    {
      int monitor = meta_monitor_manager_get_monitor_for_connector (monitor_manager, connector);
      g_autoptr(GVariant) inner = NULL;
      g_autofree char *text = NULL;

      if (monitor < 0 || monitor >= n_monitors)
        continue;

      inner = g_variant_is_of_type (value, G_VARIANT_TYPE_VARIANT) ? g_variant_get_variant (value)
                                                                   : g_variant_ref (value);
      if (g_variant_is_of_type (inner, G_VARIANT_TYPE_STRING))
        text = g_variant_dup_string (inner, NULL);
      else if (g_variant_is_of_type (inner, G_VARIANT_TYPE_INT32))
        text = g_strdup_printf ("%d", g_variant_get_int32 (inner));
      else
        text = g_variant_print (inner, FALSE);
      g_ptr_array_add (g_ptr_array_index (per_monitor, monitor), g_steal_pointer (&text));
    }

  for (int i = 0; i < n_monitors; i++)
    {
      GPtrArray *texts = g_ptr_array_index (per_monitor, i);
      g_autofree char *joined = NULL;

      g_ptr_array_sort (texts, compare_strings);
      g_ptr_array_add (texts, NULL);
      joined = g_strjoinv (" ", (char **) texts->pdata);
      g_ptr_array_add (self->labels, make_label (self, i, joined));
    }
}

void
shell_monitor_labeler_hide (ShellMonitorLabeler *self, const char *client)
{
  if (!self->client || g_strcmp0 (self->client, client) != 0)
    return;

  untrack_client (self);
  clear_labels (self);
}
