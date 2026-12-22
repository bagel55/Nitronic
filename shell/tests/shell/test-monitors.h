/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Monitors plugged, unplugged and reconfigured under a running shell, for
 * test modules: headless virtual monitors made through libmutter's own
 * monitor manager (the objects mutter's tests and its MetaTestMonitor make,
 * exported for tests, not in the public headers), and the primary and scale
 * changed through DisplayConfig's ApplyMonitorsConfig, as Settings does. */
#pragma once

#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>

#include "shell-global.h"
#include "shell-layout-manager.h"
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

#define TEST_DISPLAY_CONFIG "org.gnome.Mutter.DisplayConfig"
#define TEST_DISPLAY_CONFIG_PATH "/org/gnome/Mutter/DisplayConfig"

static inline MetaDisplay *
test_monitors_display (void)
{
  return shell_global_get_display (shell_global_get ());
}

static inline MetaMonitorManager *
test_monitors_manager (void)
{
  return meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));
}

static gboolean test_monitors_leisure_reached;

static inline void
test_monitors_on_leisure (gpointer data)
{
  test_monitors_leisure_reached = TRUE;
}

static inline gboolean
test_monitors_leisure_flag (gpointer data)
{
  return test_monitors_leisure_reached;
}

/* Waits until the shell has run everything it queued (idles, laters, eases) */
static inline gboolean
test_monitors_settle (GError **error)
{
  test_monitors_leisure_reached = FALSE;
  shell_global_run_at_leisure (shell_global_get (), test_monitors_on_leisure, NULL, NULL);
  if (!shell_automation_wait_for (test_monitors_leisure_flag, NULL, 5000))
    return test_fail (error, "the shell never went idle within 5 s");
  return TRUE;
}

static inline gboolean
test_monitors_n_is (gpointer data)
{
  int n = GPOINTER_TO_INT (data);

  return meta_display_get_n_monitors (test_monitors_display ()) == n &&
         shell_layout_manager_get_n_monitors (shell_layout_manager_get_default ()) == n;
}

/* Waits until the display and the shell both have @n monitors, then settles */
static inline gboolean
test_monitors_wait (int n, const char *step, GError **error)
{
  if (!shell_automation_wait_for (test_monitors_n_is, GINT_TO_POINTER (n), 5000))
    return test_fail (error, "%s: the shell has %d monitors (display %d), not %d", step,
                      shell_layout_manager_get_n_monitors (shell_layout_manager_get_default ()),
                      meta_display_get_n_monitors (test_monitors_display ()), n);
  return test_monitors_settle (error);
}

/* Plugs a @width x @height monitor; the monitor manager reloads from an idle */
static inline MetaVirtualMonitor *
test_monitors_add (int width, int height, GError **error)
{
  static guint serial_counter;
  g_autofree char *serial = g_strdup_printf ("0x%04x", ++serial_counter);
  MetaVirtualMonitorInfo *info =
    meta_virtual_monitor_info_new_simple (width, height, 60.0f, "NTC", "Hotplug", serial);
  MetaVirtualMonitor *monitor =
    meta_monitor_manager_create_virtual_monitor (test_monitors_manager (), info, error);

  meta_virtual_monitor_info_free (info);
  if (monitor)
    meta_monitor_manager_reload (test_monitors_manager ());
  return monitor;
}

/* Unplugs @monitor; the monitor manager reloads from an idle */
static inline void
test_monitors_remove (MetaVirtualMonitor **monitor)
{
  g_clear_object (monitor);
}

typedef struct
{
  char *connector;
  char *mode;
  int width, height;
  double scale;
  GVariant *scales;
} TestMonitorState;

static inline void
test_monitor_state_clear (TestMonitorState *state)
{
  g_free (state->connector);
  g_free (state->mode);
  g_clear_pointer (&state->scales, g_variant_unref);
}

static inline gboolean
test_monitors_scale_supported (GVariant *scales, double scale)
{
  gsize n;
  const double *values = g_variant_get_fixed_array (scales, &n, sizeof (double));

  for (gsize i = 0; i < n; i++)
    if (G_APPROX_VALUE (values[i], scale, 0.001))
      return TRUE;
  return FALSE;
}

/* Lays the monitors out left to right through DisplayConfig on @bus,
 * @primary_index primary and the monitor at @scale_index at @scale (the rest
 * at their current scales; -1 for none). */
static inline gboolean
test_monitors_apply_config (GDBusConnection *bus, int primary_index, int scale_index, double scale,
                            GError **error)
{
  g_autoptr (GVariant) state = NULL;
  g_autoptr (GVariant) monitors = NULL;
  g_autoptr (GVariant) logical = NULL;
  g_autoptr (GVariant) properties = NULL;
  g_autoptr (GVariant) reply = NULL;
  g_autoptr (GArray) states = g_array_new (FALSE, TRUE, sizeof (TestMonitorState));
  GVariantBuilder builder;
  GVariantIter iter;
  GVariant *monitor;
  guint serial, layout_mode = 2; /* physical */
  int x = 0;

  g_array_set_clear_func (states, (GDestroyNotify) test_monitor_state_clear);
  state = test_dbus_call (bus, TEST_DISPLAY_CONFIG, TEST_DISPLAY_CONFIG_PATH, TEST_DISPLAY_CONFIG,
                          "GetCurrentState", NULL, error);
  if (!state)
    return FALSE;
  g_variant_get (state, "(u@a((ssss)a(siiddada{sv})a{sv})@a(iiduba(ssss)a{sv})@a{sv})",
                 &serial, &monitors, &logical, &properties);
  g_variant_lookup (properties, "layout-mode", "u", &layout_mode);

  g_variant_iter_init (&iter, monitors);
  while ((monitor = g_variant_iter_next_value (&iter)))
    {
      TestMonitorState entry = { 0 };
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
          test_monitor_state_clear (&entry);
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
          if (g_str_equal (g_array_index (states, TestMonitorState, i).connector, connector))
            g_array_index (states, TestMonitorState, i).scale = lm_scale;
      g_variant_unref (monitor);
    }

  if (primary_index >= (int) states->len || scale_index >= (int) states->len)
    return test_fail (error, "DisplayConfig lists %u monitors", states->len);
  if (scale_index >= 0)
    {
      TestMonitorState *target = &g_array_index (states, TestMonitorState, scale_index);

      if (!test_monitors_scale_supported (target->scales, scale))
        return test_fail (error, "%s does not support scale %g", target->connector, scale);
      target->scale = scale;
    }

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(iiduba(ssa{sv}))"));
  for (guint i = 0; i < states->len; i++)
    {
      TestMonitorState *entry = &g_array_index (states, TestMonitorState, i);
      GVariantBuilder specs;

      g_variant_builder_init (&specs, G_VARIANT_TYPE ("a(ssa{sv})"));
      g_variant_builder_add (&specs, "(ss@a{sv})", entry->connector, entry->mode,
                             g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0));
      g_variant_builder_add (&builder, "(iidub@a(ssa{sv}))", x, 0, entry->scale, 0,
                             (int) i == primary_index, g_variant_builder_end (&specs));
      /* Logical layout places monitors by their scaled size */
      x += layout_mode == 1 ? (int) (entry->width / entry->scale) : entry->width;
    }

  reply = test_dbus_call (bus, TEST_DISPLAY_CONFIG, TEST_DISPLAY_CONFIG_PATH, TEST_DISPLAY_CONFIG,
                          "ApplyMonitorsConfig",
                          g_variant_new ("(uu@a(iiduba(ssa{sv}))@a{sv})", serial, 1 /* temporary */,
                                         g_variant_builder_end (&builder),
                                         g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0)),
                          error);
  return reply != NULL;
}

static inline gboolean
test_monitors_primary_is (gpointer data)
{
  return meta_display_get_primary_monitor (test_monitors_display ()) == GPOINTER_TO_INT (data) &&
         shell_layout_manager_get_primary_index (shell_layout_manager_get_default ()) == GPOINTER_TO_INT (data);
}

static inline gboolean
test_monitors_scale_is_2 (gpointer data)
{
  return meta_display_get_monitor_scale (test_monitors_display (), GPOINTER_TO_INT (data)) == 2.0f;
}
