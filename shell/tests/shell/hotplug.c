/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Monitors appearing, disappearing and changing under the shell, as screens
 * sleeping and waking or a TV switched on and off do: a second monitor added
 * and removed, two added, the primary and a scale changed through
 * DisplayConfig as Settings does, the primary itself removed, and a monitor
 * removed while the overview, a notification banner, Alt+Tab (with a window
 * on that monitor), an OSD and a modal dialog are up. After each step the
 * shell must have one panel along the top of the primary, a background per
 * monitor, the banner tray and OSDs matching the monitors, and (in the
 * overview) a secondary display per other monitor. After the scale changes
 * every mapped icon must reach a texture at its new resource scale, as must an
 * icon moved across scales and one whose holder leaves the stage just before
 * its reload. The run fails on any warning besides.
 *
 * Monitors come and go as headless virtual monitors made through libmutter's
 * own monitor manager, the same objects mutter's tests and its
 * MetaTestMonitor make (exported for tests, not in the public headers). */
#include <math.h>
#include <string.h>

#include <clutter/clutter.h>
#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-window-actor.h>
#include <meta/window.h>
#include <st/st.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
#include "shell-main.h"
#include "shell-osd-window-manager.h"
#include "shell-notification.h"
#include "shell-overview.h"
#include "test-dbus.h"
#include "test-util.h"

typedef struct _MetaVirtualMonitor MetaVirtualMonitor;
typedef struct _MetaVirtualMonitorInfo MetaVirtualMonitorInfo;

MetaVirtualMonitorInfo *meta_virtual_monitor_info_new_simple (int         width,
                                                              int         height,
                                                              float       refresh_rate,
                                                              const char *vendor,
                                                              const char *product,
                                                              const char *serial);
void meta_virtual_monitor_info_free (MetaVirtualMonitorInfo *info);
MetaVirtualMonitor *meta_monitor_manager_create_virtual_monitor (MetaMonitorManager            *manager,
                                                                 const MetaVirtualMonitorInfo  *info,
                                                                 GError                       **error);
void meta_monitor_manager_reload (MetaMonitorManager *manager);

#define KEY_LANDING_MS 100
#define DISPLAY_CONFIG "org.gnome.Mutter.DisplayConfig"
#define DISPLAY_CONFIG_PATH "/org/gnome/Mutter/DisplayConfig"

static ClutterActor *stage;
static MetaDisplay *display;
static MetaMonitorManager *monitor_manager;
static ShellLayoutManager *layout;
static ClutterVirtualInputDevice *keyboard;
static GDBusConnection *bus;

static void
key (guint keyval, gboolean pressed)
{
  clutter_virtual_input_device_notify_keyval (keyboard, g_get_monotonic_time (), keyval,
                                              pressed ? CLUTTER_KEY_STATE_PRESSED
                                                      : CLUTTER_KEY_STATE_RELEASED);
  shell_automation_sleep (KEY_LANDING_MS);
}

static gboolean leisure_reached;

static void
on_leisure (gpointer data)
{
  leisure_reached = TRUE;
}

static gboolean
leisure_flag (gpointer data)
{
  return leisure_reached;
}

static gboolean
settle (GError **error)
{
  leisure_reached = FALSE;
  shell_global_run_at_leisure (shell_global_get (), on_leisure, NULL, NULL);
  if (!shell_automation_wait_for (leisure_flag, NULL, 5000))
    return test_fail (error, "the shell never went idle within 5 s");
  return TRUE;
}

/* Mapped, visible descendants of @actor of the type named @type_name */
static int
count_shown (ClutterActor *actor,
             const char   *type_name)
{
  GType type = g_type_from_name (type_name);
  int n = 0;

  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (type && G_TYPE_CHECK_INSTANCE_TYPE (child, type) &&
          clutter_actor_is_mapped (child) && clutter_actor_get_opacity (child) > 0)
        n++;
      n += count_shown (child, type_name);
    }
  return n;
}

/* Descendants of @actor of the type named @type_name, shown or not */
static int
count_type (ClutterActor *actor,
            const char   *type_name)
{
  GType type = g_type_from_name (type_name);
  int n = 0;

  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (type && G_TYPE_CHECK_INSTANCE_TYPE (child, type))
        n++;
      n += count_type (child, type_name);
    }
  return n;
}

/* ---------------------------------------------------------------------- */
/* Monitors                                                               */

static gboolean
n_monitors_is (gpointer data)
{
  int n = GPOINTER_TO_INT (data);

  return meta_display_get_n_monitors (display) == n &&
         shell_layout_manager_get_n_monitors (layout) == n;
}

static gboolean
wait_monitors (int n, const char *step, GError **error)
{
  if (!shell_automation_wait_for (n_monitors_is, GINT_TO_POINTER (n), 5000))
    return test_fail (error, "%s: the shell has %d monitors (display %d), not %d", step,
                      shell_layout_manager_get_n_monitors (layout),
                      meta_display_get_n_monitors (display), n);
  return settle (error);
}

static guint serial_counter;

static MetaVirtualMonitor *
add_monitor (int width, int height, GError **error)
{
  g_autofree char *serial = g_strdup_printf ("0x%04x", ++serial_counter);
  MetaVirtualMonitorInfo *info =
    meta_virtual_monitor_info_new_simple (width, height, 60.0f, "NTC", "Hotplug", serial);
  MetaVirtualMonitor *monitor =
    meta_monitor_manager_create_virtual_monitor (monitor_manager, info, error);

  meta_virtual_monitor_info_free (info);
  if (monitor)
    meta_monitor_manager_reload (monitor_manager);
  return monitor;
}

/* Unplugs @monitor; the monitor manager reloads from an idle */
static void
remove_monitor (MetaVirtualMonitor **monitor)
{
  g_clear_object (monitor);
}

/* The shell's view of the monitors matches the display's: one panel along
 * the top of the primary, a background and an OSD window per monitor, the
 * banner tray on the primary, and in the overview a secondary display on
 * every other monitor. */
static gboolean
check_shell (const char *step, GError **error)
{
  int n = meta_display_get_n_monitors (display);
  int primary = meta_display_get_primary_monitor (display);
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (layout);
  ClutterActor *panel_box = shell_layout_manager_get_panel_box (layout);
  ClutterActor *tray = CLUTTER_ACTOR (shell_main_get_message_tray ());
  MtkRectangle geometry;
  graphene_rect_t extents;
  ClutterActorBox box;
  int n_panels;

  if (shell_layout_manager_get_n_monitors (layout) != n)
    return test_fail (error, "%s: the shell tracks %d monitors, the display %d", step,
                      shell_layout_manager_get_n_monitors (layout), n);
  if (shell_layout_manager_get_primary_index (layout) != primary)
    return test_fail (error, "%s: the shell's primary is %d, the display's %d", step,
                      shell_layout_manager_get_primary_index (layout), primary);
  if ((int) shell_layout_manager_get_n_backgrounds (layout) != n)
    return test_fail (error, "%s: %u backgrounds for %d monitors", step,
                      shell_layout_manager_get_n_backgrounds (layout), n);

  for (int i = 0; i < n; i++)
    {
      ShellLayoutMonitor *monitor = shell_layout_manager_get_monitor (layout, i);

      meta_display_get_monitor_geometry (display, i, &geometry);
      if (shell_layout_monitor_get_x (monitor) != geometry.x ||
          shell_layout_monitor_get_y (monitor) != geometry.y ||
          shell_layout_monitor_get_width (monitor) != geometry.width ||
          shell_layout_monitor_get_height (monitor) != geometry.height)
        return test_fail (error, "%s: monitor %d is %d,%d %dx%d in the shell, %d,%d %dx%d on the display",
                          step, i, shell_layout_monitor_get_x (monitor), shell_layout_monitor_get_y (monitor),
                          shell_layout_monitor_get_width (monitor), shell_layout_monitor_get_height (monitor),
                          geometry.x, geometry.y, geometry.width, geometry.height);
    }

  clutter_actor_get_allocation_box (ui_group, &box);
  if ((int) clutter_actor_box_get_width (&box) != shell_global_get_screen_width (shell_global_get ()) ||
      (int) clutter_actor_box_get_height (&box) != shell_global_get_screen_height (shell_global_get ()))
    return test_fail (error, "%s: the UI group is %gx%g on a %dx%d screen", step,
                      clutter_actor_box_get_width (&box), clutter_actor_box_get_height (&box),
                      shell_global_get_screen_width (shell_global_get ()),
                      shell_global_get_screen_height (shell_global_get ()));

  n_panels = count_type (stage, "ShellPanel");
  if (n_panels != 1)
    return test_fail (error, "%s: %d panels", step, n_panels);
  meta_display_get_monitor_geometry (display, primary, &geometry);
  clutter_actor_get_transformed_extents (panel_box, &extents);
  if ((int) extents.origin.x != geometry.x || (int) extents.origin.y != geometry.y ||
      (int) extents.size.width != geometry.width)
    return test_fail (error, "%s: the panel box is %g,%g %g wide; the primary is %d,%d %d wide", step,
                      extents.origin.x, extents.origin.y, extents.size.width,
                      geometry.x, geometry.y, geometry.width);

  clutter_actor_get_transformed_extents (tray, &extents);
  if ((int) extents.origin.x != geometry.x || (int) extents.size.width != geometry.width)
    return test_fail (error, "%s: the banner tray is at x %g, %g wide; the primary at %d, %d wide", step,
                      extents.origin.x, extents.size.width, geometry.x, geometry.width);

  if (count_type (ui_group, "ShellOsdWindow") != n)
    return test_fail (error, "%s: %d OSD windows for %d monitors", step,
                      count_type (ui_group, "ShellOsdWindow"), n);

  if (shell_overview_get_visible (shell_overview_get_default ()) &&
      count_shown (stage, "ShellSecondaryMonitorDisplay") != n - 1)
    return test_fail (error, "%s: the overview shows %d secondary monitor displays for %d monitors", step,
                      count_shown (stage, "ShellSecondaryMonitorDisplay"), n);
  return TRUE;
}

/* ---------------------------------------------------------------------- */
/* Icons at the new scale                                                 */

static char *icon_mismatch;
static int icons_seen[3];   /* icons checked at resource scale 1, 2, more */

/* The first mapped StIcon under @actor whose texture is not at its resource
 * scale: an icon draws at icon size x ceil (resource scale) pixels, so a
 * texture left from the old scale shows blurred (1 to 2) or wastes memory */
static gboolean
find_icon_off_scale (ClutterActor *actor)
{
  for (ClutterActor *child = clutter_actor_get_first_child (actor); child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (ST_IS_ICON (child) && clutter_actor_is_mapped (child))
        {
          ClutterActor *texture = clutter_actor_get_first_child (child);
          ClutterContent *content = texture ? clutter_actor_get_content (texture) : NULL;
          CoglTexture *pixels = ST_IS_IMAGE_CONTENT (content)
            ? st_image_content_get_texture (ST_IMAGE_CONTENT (content)) : NULL;

          if (pixels)
            {
              int scale = (int) ceilf (clutter_actor_get_resource_scale (child));
              int size = MAX (st_image_content_get_preferred_width (ST_IMAGE_CONTENT (content)),
                              st_image_content_get_preferred_height (ST_IMAGE_CONTENT (content)));
              int got = MAX (cogl_texture_get_width (pixels), cogl_texture_get_height (pixels));

              icons_seen[CLAMP (scale, 1, 3) - 1]++;

              if (got != size * scale)
                {
                  g_free (icon_mismatch);
                  icon_mismatch = g_strdup_printf ("an icon (%s) of size %d at resource scale %g "
                                                   "has a %d px texture, not %d",
                                                   clutter_actor_get_name (child)
                                                     ? clutter_actor_get_name (child)
                                                     : st_widget_get_style_class_name (ST_WIDGET (child))
                                                       ? st_widget_get_style_class_name (ST_WIDGET (child))
                                                       : "unnamed",
                                                   size, clutter_actor_get_resource_scale (child),
                                                   got, size * scale);
                  return TRUE;
                }
            }
        }
      if (find_icon_off_scale (child))
        return TRUE;
    }
  return FALSE;
}

static gboolean
icons_at_scale (gpointer data)
{
  memset (icons_seen, 0, sizeof icons_seen);
  return !find_icon_off_scale (stage);
}

/* Icons reload after the frame that reports their new scale (st-icon.c), so
 * this waits rather than checking at once. A monitor change brings frames of
 * its own for a while, so it catches an icon that never reloads, not one whose
 * reload waits for a frame nobody asked for (move_icon_across) */
static gboolean
check_icons (const char *step, int scale, GError **error)
{
  if (!shell_automation_wait_for (icons_at_scale, NULL, 2000))
    return test_fail (error, "%s: %s 2 s after the scale changed", step, icon_mismatch);
  g_debug ("hotplug: %s: icons at scale 1, 2, more: %d, %d, %d", step,
           icons_seen[0], icons_seen[1], icons_seen[2]);
  /* Else the check passed without looking at an icon that changed scale */
  if (icons_seen[scale - 1] == 0)
    return test_fail (error, "%s: no mapped icon at resource scale %d to check", step, scale);
  return TRUE;
}

static gboolean
icon_at_scale (gpointer data)
{
  ClutterActor *icon = data;

  memset (icons_seen, 0, sizeof icons_seen);
  return ceilf (clutter_actor_get_resource_scale (icon)) == GPOINTER_TO_INT (g_object_get_data (data, "scale")) &&
         !find_icon_off_scale (clutter_actor_get_parent (icon)) && icons_seen[0] + icons_seen[1] > 0;
}

/* An icon moved from monitor @from to monitor @to (at another scale) in the
 * same turn as it asks for a redraw, as a hovered icon dragged across does:
 * the frame that lays it out on @to reports the new scale with the icon's
 * redraw still pending, so a reload that only queued a redraw would schedule
 * no frame. Headless this still passes with no frame asked for at all: each
 * monitor has its own frame clock, the move damages both, and the reload runs
 * in the other monitor's frame; a lone monitor's last frame is the case only
 * a real machine shows. It does check a moved icon arrives at the new scale. */
static gboolean
move_icon_across (int from, int to, GError **error)
{
  ClutterActor *bin = clutter_actor_new ();
  ClutterActor *icon = g_object_new (ST_TYPE_ICON, "icon-name", "audio-volume-high-symbolic",
                                     "icon-size", 16, NULL);
  MtkRectangle geometry;
  gboolean ok = FALSE;

  clutter_actor_add_child (bin, icon);
  clutter_actor_add_child (shell_layout_manager_get_ui_group (layout), bin);
  meta_display_get_monitor_geometry (display, from, &geometry);
  clutter_actor_set_position (bin, geometry.x + 10, geometry.y + 100);
  g_object_set_data (G_OBJECT (icon), "scale",
                     GINT_TO_POINTER ((int) ceilf (meta_display_get_monitor_scale (display, from))));
  if (!shell_automation_wait_for (icon_at_scale, icon, 2000))
    {
      test_fail (error, "a new icon on monitor %d never showed at its scale: %s", from,
                 icon_mismatch ? icon_mismatch : "no texture");
      goto out;
    }
  if (!settle (error))
    goto out;

  meta_display_get_monitor_geometry (display, to, &geometry);
  g_object_set_data (G_OBJECT (icon), "scale",
                     GINT_TO_POINTER ((int) ceilf (meta_display_get_monitor_scale (display, to))));
  clutter_actor_set_position (bin, geometry.x + 10, geometry.y + 100);
  clutter_actor_queue_redraw (icon);
  if (!shell_automation_wait_for (icon_at_scale, icon, 2000))
    {
      test_fail (error, "an icon moved from monitor %d to %d stayed at resource scale %g, "
                 "texture %s, 2 s later", from, to, clutter_actor_get_resource_scale (icon),
                 icon_mismatch ? icon_mismatch : "missing");
      goto out;
    }
  ok = TRUE;

out:
  clutter_actor_destroy (bin);
  return ok;
}

/* The icon's reload is pending when the next frame's repaint funcs run; one
 * registered after it runs before it (Clutter prepends them), so this takes
 * the icon's holder off the stage, or destroys it, just before the reload */
static gboolean pulled;

static gboolean
pull_holder (gpointer data)
{
  ClutterActor *bin = data;

  if (g_object_get_data (data, "destroy"))
    clutter_actor_destroy (bin);
  else
    clutter_actor_remove_child (clutter_actor_get_parent (bin), bin);
  pulled = TRUE;
  return G_SOURCE_REMOVE;
}

static void
on_icon_scale_changed (ClutterActor *icon,
                       ClutterActor *bin)
{
  g_signal_handlers_disconnect_by_func (icon, on_icon_scale_changed, bin);
  clutter_threads_add_repaint_func (CLUTTER_REPAINT_FLAGS_PRE_PAINT, pull_holder,
                                    g_object_ref (bin), g_object_unref);
}

static gboolean
pulled_flag (gpointer data)
{
  return pulled;
}

/* An icon whose holder (a plain actor, so the icon keeps its style) leaves
 * the stage, or is destroyed, between the frame that reports a new scale and
 * the reload: the reload must do nothing harmful, and a holder put back must
 * show the icon at its scale */
static gboolean
pull_icon_mid_reload (int from, int to, gboolean destroy, GError **error)
{
  ClutterActor *ui_group = shell_layout_manager_get_ui_group (layout);
  ClutterActor *bin = clutter_actor_new ();
  ClutterActor *icon = g_object_new (ST_TYPE_ICON, "icon-name", "audio-volume-high-symbolic",
                                     "icon-size", 16, NULL);
  MtkRectangle geometry;
  gboolean ok = FALSE;

  g_object_ref (bin);
  clutter_actor_add_child (bin, icon);
  clutter_actor_add_child (ui_group, bin);
  meta_display_get_monitor_geometry (display, from, &geometry);
  clutter_actor_set_position (bin, geometry.x + 10, geometry.y + 100);
  g_object_set_data (G_OBJECT (icon), "scale",
                     GINT_TO_POINTER ((int) ceilf (meta_display_get_monitor_scale (display, from))));
  if (!shell_automation_wait_for (icon_at_scale, icon, 2000))
    {
      test_fail (error, "a new icon on monitor %d never showed at its scale", from);
      goto out;
    }
  if (!settle (error))
    goto out;

  pulled = FALSE;
  g_object_set_data (G_OBJECT (bin), "destroy", GINT_TO_POINTER (destroy));
  g_signal_connect_after (icon, "resource-scale-changed", G_CALLBACK (on_icon_scale_changed), bin);
  meta_display_get_monitor_geometry (display, to, &geometry);
  clutter_actor_set_position (bin, geometry.x + 10, geometry.y + 100);
  if (!shell_automation_wait_for (pulled_flag, NULL, 2000))
    {
      g_signal_handlers_disconnect_by_func (icon, on_icon_scale_changed, bin);
      test_fail (error, "an icon moved from monitor %d to %d reported no new scale", from, to);
      goto out;
    }
  if (!settle (error))
    goto out;

  if (!destroy)
    {
      clutter_actor_add_child (ui_group, bin);
      g_object_set_data (G_OBJECT (icon), "scale",
                         GINT_TO_POINTER ((int) ceilf (meta_display_get_monitor_scale (display, to))));
      if (!shell_automation_wait_for (icon_at_scale, icon, 2000))
        {
          test_fail (error, "an icon taken off stage before its reload and put back on "
                     "monitor %d stayed at its old texture: %s", to,
                     icon_mismatch ? icon_mismatch : "no texture");
          goto out;
        }
    }
  ok = TRUE;

out:
  clutter_actor_destroy (bin);
  g_object_unref (bin);
  return ok;
}

static gboolean
plug (MetaVirtualMonitor **monitor, int width, int height, int n_after, const char *step,
      GError **error)
{
  *monitor = add_monitor (width, height, error);
  return *monitor && wait_monitors (n_after, step, error) && check_shell (step, error);
}

static gboolean
unplug (MetaVirtualMonitor **monitor, int n_after, const char *step, GError **error)
{
  remove_monitor (monitor);
  return wait_monitors (n_after, step, error) && check_shell (step, error);
}

/* ---------------------------------------------------------------------- */
/* DisplayConfig, as Settings changes the primary and scale               */

typedef struct
{
  char *connector;
  char *mode;
  int width, height;
  double scale;
  GVariant *scales;
} MonitorState;

static void
monitor_state_clear (MonitorState *state)
{
  g_free (state->connector);
  g_free (state->mode);
  g_clear_pointer (&state->scales, g_variant_unref);
}

static gboolean
scale_supported (GVariant *scales, double scale)
{
  gsize n;
  const double *values = g_variant_get_fixed_array (scales, &n, sizeof (double));

  for (gsize i = 0; i < n; i++)
    if (G_APPROX_VALUE (values[i], scale, 0.001))
      return TRUE;
  return FALSE;
}

/* Lays the monitors out left to right, @primary_index primary and the
 * monitor at @scale_index at @scale (the rest at their current scales). */
static gboolean
apply_config (int primary_index, int scale_index, double scale, GError **error)
{
  g_autoptr (GVariant) state = NULL;
  g_autoptr (GVariant) monitors = NULL;
  g_autoptr (GVariant) logical = NULL;
  g_autoptr (GVariant) properties = NULL;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GArray) states = g_array_new (FALSE, TRUE, sizeof (MonitorState));
  GVariantBuilder builder;
  GVariantIter iter;
  GVariant *monitor;
  guint serial, layout_mode = 2; /* physical */
  int x = 0;

  g_array_set_clear_func (states, (GDestroyNotify) monitor_state_clear);
  state = test_dbus_call (bus, DISPLAY_CONFIG, DISPLAY_CONFIG_PATH, DISPLAY_CONFIG,
                          "GetCurrentState", NULL, error);
  if (!state)
    return FALSE;
  g_variant_get (state, "(u@a((ssss)a(siiddada{sv})a{sv})@a(iiduba(ssss)a{sv})@a{sv})",
                 &serial, &monitors, &logical, &properties);
  g_variant_lookup (properties, "layout-mode", "u", &layout_mode);

  g_variant_iter_init (&iter, monitors);
  while ((monitor = g_variant_iter_next_value (&iter)))
    {
      MonitorState entry = { 0 };
      g_autoptr (GVariant) modes = NULL;
      GVariantIter mode_iter;
      GVariant *mode;

      g_variant_get (monitor, "((ssss)@a(siiddada{sv})@a{sv})", &entry.connector, NULL, NULL, NULL,
                     &modes, NULL);
      g_variant_iter_init (&mode_iter, modes);
      while ((mode = g_variant_iter_next_value (&mode_iter)))
        {
          g_autoptr (GVariant) mode_props = NULL;
          gboolean current = FALSE;
          const char *id;
          int width, height;
          double preferred;
          GVariant *scales;

          g_variant_get (mode, "(&siidd@ad@a{sv})", &id, &width, &height, NULL, &preferred,
                         &scales, &mode_props);
          g_variant_lookup (mode_props, "is-current", "b", &current);
          if (current && !entry.mode)
            {
              entry.mode = g_strdup (id);
              entry.width = width;
              entry.height = height;
              entry.scales = scales;
            }
          else
            g_variant_unref (scales);
          g_variant_unref (mode);
        }
      g_variant_unref (monitor);
      if (!entry.mode)
        {
          monitor_state_clear (&entry);
          continue;
        }
      entry.scale = 1.0;
      g_array_append_val (states, entry);
    }

  /* The current scales, from the logical monitors */
  g_variant_iter_init (&iter, logical);
  while ((monitor = g_variant_iter_next_value (&iter)))
    {
      g_autoptr (GVariant) specs = NULL;
      double lm_scale;
      GVariantIter spec_iter;
      const char *connector;

      g_variant_get (monitor, "(iidub@a(ssss)@a{sv})", NULL, NULL, &lm_scale, NULL, NULL, &specs, NULL);
      g_variant_iter_init (&spec_iter, specs);
      while (g_variant_iter_next (&spec_iter, "(&ssss)", &connector, NULL, NULL, NULL))
        for (guint i = 0; i < states->len; i++)
          if (g_str_equal (g_array_index (states, MonitorState, i).connector, connector))
            g_array_index (states, MonitorState, i).scale = lm_scale;
      g_variant_unref (monitor);
    }

  if (primary_index >= (int) states->len || scale_index >= (int) states->len)
    return test_fail (error, "DisplayConfig lists %u monitors", states->len);
  if (scale_index >= 0)
    {
      MonitorState *target = &g_array_index (states, MonitorState, scale_index);

      if (!scale_supported (target->scales, scale))
        return test_fail (error, "%s does not support scale %g", target->connector, scale);
      target->scale = scale;
    }

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(iiduba(ssa{sv}))"));
  for (guint i = 0; i < states->len; i++)
    {
      MonitorState *entry = &g_array_index (states, MonitorState, i);
      GVariantBuilder specs;

      g_variant_builder_init (&specs, G_VARIANT_TYPE ("a(ssa{sv})"));
      g_variant_builder_add (&specs, "(ss@a{sv})", entry->connector, entry->mode,
                             g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0));
      g_variant_builder_add (&builder, "(iidub@a(ssa{sv}))", x, 0, entry->scale, 0,
                             (int) i == primary_index, g_variant_builder_end (&specs));
      /* Logical layout places monitors by their scaled size */
      x += layout_mode == 1 ? (int) (entry->width / entry->scale) : entry->width;
    }

  reply = test_dbus_call (bus, DISPLAY_CONFIG, DISPLAY_CONFIG_PATH, DISPLAY_CONFIG,
                          "ApplyMonitorsConfig",
                          g_variant_new ("(uu@a(iiduba(ssa{sv}))@a{sv})", serial, 1 /* temporary */,
                                         g_variant_builder_end (&builder),
                                         g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0)),
                          error);
  return reply != NULL;
}

static gboolean
primary_is (gpointer data)
{
  return meta_display_get_primary_monitor (display) == GPOINTER_TO_INT (data) &&
         shell_layout_manager_get_primary_index (layout) == GPOINTER_TO_INT (data);
}

static gboolean
scale_is (gpointer data)
{
  int index = GPOINTER_TO_INT (data);

  return meta_display_get_monitor_scale (display, index) == 2.0f;
}

/* ---------------------------------------------------------------------- */
/* The shell's state while a monitor goes                                 */

static gboolean
overview_shown (gpointer data)
{
  ShellOverview *overview = shell_overview_get_default ();

  return shell_overview_get_visible (overview) && !shell_overview_get_animation_in_progress (overview);
}

static gboolean
overview_hidden (gpointer data)
{
  return !shell_overview_get_visible (shell_overview_get_default ());
}

static gboolean
banner_shown (gpointer data)
{
  ClutterActor *bin = shell_message_tray_get_banner_bin (shell_main_get_message_tray ());

  return clutter_actor_get_first_child (bin) != NULL && clutter_actor_is_mapped (bin);
}

static gboolean
switcher_shown (gpointer data)
{
  return count_shown (stage, "ShellAppSwitcherPopup") > 0;
}

static gboolean
switcher_gone (gpointer data)
{
  return count_type (stage, "ShellAppSwitcherPopup") == 0;
}

static gboolean
run_dialog_shown (gpointer data)
{
  return count_shown (stage, "ShellRunDialog") > 0;
}

static gboolean
run_dialog_gone (gpointer data)
{
  return count_shown (stage, "ShellRunDialog") == 0;
}

static gboolean
osd_shown (gpointer data)
{
  return count_shown (stage, "ShellOsdWindow") > 0;
}

static gboolean
has_windows (gpointer data)
{
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  return actors != NULL;
}

static gboolean
no_windows (gpointer data)
{
  return !has_windows (data);
}

static void
notify (const char *title)
{
  ShellNotificationSource *source =
    shell_notification_manager_get_system_source (shell_notification_manager_get_default ());
  ShellNotification *notification = g_object_new (SHELL_TYPE_NOTIFICATION,
                                                  "source", source,
                                                  "title", title,
                                                  "body", "A monitor goes while this shows",
                                                  NULL);

  shell_notification_source_add_notification (source, notification);
  g_object_unref (notification);
}

static MetaVirtualMonitor *a, *b, *c;

static gboolean
walk (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ShellOverview *overview = shell_overview_get_default ();
  g_autoptr (GList) actors = NULL;
  GIcon *icon;

  /* The headless session starts in the overview */
  shell_overview_hide (overview);
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview stayed open at the start");
  if (!wait_monitors (1, "start", error) || !check_shell ("start", error))
    return FALSE;

  g_debug ("hotplug: a second monitor, then none");
  if (!plug (&a, 1024, 768, 2, "second monitor added", error) ||
      !unplug (&a, 1, "second monitor removed", error))
    return FALSE;

  g_debug ("hotplug: two monitors at once");
  b = add_monitor (1920, 1080, error);
  if (!b)
    return FALSE;
  if (!plug (&c, 800, 600, 3, "two monitors added", error))
    return FALSE;

  g_debug ("hotplug: primary and scale");
  if (!apply_config (1, -1, 1.0, error))
    return FALSE;
  if (!shell_automation_wait_for (primary_is, GINT_TO_POINTER (1), 5000))
    return test_fail (error, "the primary stayed on monitor %d after DisplayConfig moved it to 1",
                 meta_display_get_primary_monitor (display));
  if (!settle (error) || !check_shell ("primary moved", error))
    return FALSE;
  if (!apply_config (1, 1, 2.0, error))
    return FALSE;
  if (!shell_automation_wait_for (scale_is, GINT_TO_POINTER (1), 5000))
    return test_fail (error, "monitor 1 kept scale %g after DisplayConfig set 2",
                 meta_display_get_monitor_scale (display, 1));
  if (!settle (error) || !check_shell ("primary scaled", error) ||
      !check_icons ("primary scaled", 2, error))
    return FALSE;
  if (!move_icon_across (0, 1, error) || !move_icon_across (1, 0, error) ||
      !pull_icon_mid_reload (0, 1, FALSE, error) || !pull_icon_mid_reload (0, 1, TRUE, error))
    return FALSE;

  g_debug ("hotplug: the primary removed");
  if (!unplug (&b, 2, "primary removed", error) ||
      !check_icons ("primary removed", 1, error) ||
      !unplug (&c, 1, "third monitor removed", error))
    return FALSE;

  g_debug ("hotplug: in the overview");
  if (!plug (&a, 1280, 1024, 2, "monitor added for the overview", error))
    return FALSE;
  shell_overview_show (overview);
  if (!shell_automation_wait_for (overview_shown, NULL, 5000))
    return test_fail (error, "the overview did not open");
  if (!settle (error) || !check_shell ("overview open on two monitors", error))
    return FALSE;
  remove_monitor (&a);
  if (!wait_monitors (1, "monitor removed in the overview", error))
    return FALSE;
  /* The overview stays usable: a monitor comes back while it shows, then
   * it closes and opens on the new layout */
  if (!plug (&a, 1024, 768, 2, "monitor added in the overview", error))
    return FALSE;
  shell_overview_hide (overview);
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview did not close after the monitors changed");
  shell_overview_show (overview);
  if (!shell_automation_wait_for (overview_shown, NULL, 5000))
    return test_fail (error, "the overview did not reopen after hotplug");
  if (!settle (error) || !check_shell ("overview reopened after hotplug", error))
    return FALSE;
  shell_overview_hide (overview);
  if (!shell_automation_wait_for (overview_hidden, NULL, 5000))
    return test_fail (error, "the overview did not close");

  g_debug ("hotplug: under a notification banner");
  notify ("Hotplug");
  if (!shell_automation_wait_for (banner_shown, NULL, 5000))
    return test_fail (error, "no notification banner showed");
  if (!unplug (&a, 1, "monitor removed under a banner", error) ||
      !plug (&a, 1024, 768, 2, "monitor added under a banner", error))
    return FALSE;

  g_debug ("hotplug: under an OSD");
  /* The headless session has no sound device for the volume key to change,
   * so the OSD is shown as the media keys show it. */
  icon = g_themed_icon_new ("audio-volume-high-symbolic");
  shell_osd_window_manager_show_all (shell_osd_window_manager_get_default (),
                                     icon, NULL, 0.5, 1.0);
  g_object_unref (icon);
  if (!shell_automation_wait_for (osd_shown, NULL, 2000))
    return test_fail (error, "the OSD never showed");
  if (!unplug (&a, 1, "monitor removed under an OSD", error) ||
      !plug (&a, 1024, 768, 2, "monitor added under an OSD", error))
    return FALSE;

  g_debug ("hotplug: Alt+Tab held, a window on the monitor that goes");
  shell_automation_create_test_window (400, 300, FALSE, FALSE, FALSE, FALSE);
  shell_automation_create_test_window (300, 200, FALSE, FALSE, FALSE, FALSE);
  shell_automation_wait_test_windows ();
  actors = shell_global_get_window_actors (global);
  if (!actors)
    return test_fail (error, "the test windows never showed");
  meta_window_move_to_monitor (meta_window_actor_get_meta_window (actors->data), 1);
  g_clear_pointer (&actors, g_list_free);
  if (!settle (error))
    return FALSE;
  key (CLUTTER_KEY_Alt_L, TRUE);
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  if (!shell_automation_wait_for (switcher_shown, NULL, 2000))
    {
      key (CLUTTER_KEY_Alt_L, FALSE);
      return test_fail (error, "Alt+Tab showed no app switcher");
    }
  remove_monitor (&a);
  if (!wait_monitors (1, "monitor removed under Alt+Tab", error))
    {
      key (CLUTTER_KEY_Alt_L, FALSE);
      return FALSE;
    }
  key (CLUTTER_KEY_Tab, TRUE);
  key (CLUTTER_KEY_Tab, FALSE);
  key (CLUTTER_KEY_Alt_L, FALSE);
  if (!shell_automation_wait_for (switcher_gone, NULL, 2000))
    return test_fail (error, "the app switcher stayed after Alt was released");
  if (!settle (error) || !check_shell ("Alt+Tab released after a monitor went", error))
    return FALSE;
  shell_automation_destroy_test_windows ();
  if (!shell_automation_wait_for (no_windows, NULL, 5000))
    return test_fail (error, "the test windows stayed after the helper closed them");

  g_debug ("hotplug: under a modal dialog");
  if (!plug (&a, 1024, 768, 2, "monitor added for the dialog", error))
    return FALSE;
  key (CLUTTER_KEY_Alt_L, TRUE);
  key (CLUTTER_KEY_F2, TRUE);
  key (CLUTTER_KEY_F2, FALSE);
  key (CLUTTER_KEY_Alt_L, FALSE);
  if (!shell_automation_wait_for (run_dialog_shown, NULL, 2000))
    return test_fail (error, "Alt+F2 showed no run dialog");
  if (!unplug (&a, 1, "monitor removed under the run dialog", error))
    return FALSE;
  if (!run_dialog_shown (NULL))
    return test_fail (error, "the run dialog closed when a monitor went");
  key (CLUTTER_KEY_Escape, TRUE);
  key (CLUTTER_KEY_Escape, FALSE);
  if (!shell_automation_wait_for (run_dialog_gone, NULL, 2000))
    return test_fail (error, "Escape left the run dialog open after a monitor went");
  return settle (error) && check_shell ("end", error);
}

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ShellGlobal *global = shell_global_get ();
  ClutterSeat *seat;
  gboolean ok;

  stage = CLUTTER_ACTOR (shell_global_get_stage (global));
  display = shell_global_get_display (global);
  monitor_manager = meta_backend_get_monitor_manager (shell_global_get_backend (global));
  layout = shell_layout_manager_get_default ();
  seat = clutter_backend_get_default_seat (clutter_context_get_backend (clutter_actor_get_context (stage)));
  keyboard = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);
  bus = test_dbus_connect (error);

  ok = bus && walk (error);

  g_clear_object (&a);
  g_clear_object (&b);
  g_clear_object (&c);
  g_clear_object (&keyboard);
  g_clear_object (&bus);
  g_clear_pointer (&icon_mismatch, g_free);
  return ok;
}
