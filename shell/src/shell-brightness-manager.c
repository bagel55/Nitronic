/* SPDX-License-Identifier: GPL-2.0-or-later */

/*
 * Screen brightness: one scale per logical monitor with a backlight plus a
 * global scale on top, the brightness keybindings, saving brightnesses per
 * monitor, dimming and auto brightness, the Brightness D-Bus service and the
 * Quick Settings slider.
 */

#include "config.h"

#include <math.h>

#include <glib/gi18n-lib.h>
#include <meta/display.h>
#include <meta/keybindings.h>
#include <meta/meta-backend.h>
#include <meta/meta-backlight.h>
#include <meta/meta-logical-monitor.h>
#include <meta/meta-monitor.h>

#include "shell-brightness-manager.h"
#include "shell-global.h"
#include "shell-wm.h"

#define SCALE_VALUE_N_STEPS 20
#define SCALE_VALUE_CHANGE_EPSILON 0.001
#define SAVE_TIMEOUT_MS 300

#define KEYBINDING_SCHEMA "io.github.bagel55.Nitronic.Shell.keybindings"
#define POWER_SCHEMA "io.github.bagel55.Nitronic.Daemon.plugins.power"

#define BUS_NAME "io.github.bagel55.Nitronic.Shell.Brightness"
#define OBJECT_PATH "/io/github/bagel55/Nitronic/Shell/Brightness"

static const char iface_xml[] =
  "<node>"
  "  <interface name='io.github.bagel55.Nitronic.Shell.Brightness'>"
  "    <method name='SetDimming'>"
  "      <arg type='b' direction='in' name='enable'/>"
  "    </method>"
  "    <method name='SetAutoBrightnessTarget'>"
  "      <arg type='d' direction='in' name='target'/>"
  "    </method>"
  "    <property name='HasBrightnessControl' type='b' access='read'/>"
  "    <signal name='BrightnessChanged'/>"
  "  </interface>"
  "</node>";

/* Scales */

struct _ShellBrightnessScale
{
  GObject parent_instance;

  char *name;
  double value;
  int n_steps;

  /* Monitor scales only */
  MetaLogicalMonitor *monitor;
  GPtrArray *backlights;
  int current_backlight_brightness;
  double scale_factor;
  gboolean scale_changed;
};

enum
{
  SCALE_PROP_0,
  SCALE_PROP_NAME,
  SCALE_PROP_VALUE,
  SCALE_PROP_N_STEPS,
  SCALE_PROP_MONITOR,
  SCALE_N_PROPS
};

enum
{
  SCALE_DESTROY,
  SCALE_BACKLIGHTS_CHANGED,
  SCALE_N_SIGNALS
};

static GParamSpec *scale_props[SCALE_N_PROPS];
static guint scale_signals[SCALE_N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellBrightnessScale, shell_brightness_scale, G_TYPE_OBJECT)

static void
shell_brightness_scale_finalize (GObject *object)
{
  ShellBrightnessScale *self = SHELL_BRIGHTNESS_SCALE (object);

  g_free (self->name);
  g_clear_object (&self->monitor);
  g_clear_pointer (&self->backlights, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_brightness_scale_parent_class)->finalize (object);
}

static void
shell_brightness_scale_set_property (GObject      *object,
                                     guint         prop_id,
                                     const GValue *value,
                                     GParamSpec   *pspec)
{
  ShellBrightnessScale *self = SHELL_BRIGHTNESS_SCALE (object);

  switch (prop_id)
    {
    case SCALE_PROP_VALUE:
      shell_brightness_scale_set_value (self, g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_brightness_scale_get_property (GObject    *object,
                                     guint       prop_id,
                                     GValue     *value,
                                     GParamSpec *pspec)
{
  ShellBrightnessScale *self = SHELL_BRIGHTNESS_SCALE (object);

  switch (prop_id)
    {
    case SCALE_PROP_NAME:
      g_value_set_string (value, self->name);
      break;
    case SCALE_PROP_VALUE:
      g_value_set_double (value, self->value);
      break;
    case SCALE_PROP_N_STEPS:
      g_value_set_int (value, self->n_steps);
      break;
    case SCALE_PROP_MONITOR:
      g_value_set_object (value, self->monitor);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_brightness_scale_class_init (ShellBrightnessScaleClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = shell_brightness_scale_finalize;
  object_class->set_property = shell_brightness_scale_set_property;
  object_class->get_property = shell_brightness_scale_get_property;

  scale_props[SCALE_PROP_NAME] =
    g_param_spec_string ("name", NULL, NULL, NULL,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  scale_props[SCALE_PROP_VALUE] =
    g_param_spec_double ("value", NULL, NULL, 0.0, 1.0, 1.0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  scale_props[SCALE_PROP_N_STEPS] =
    g_param_spec_int ("n-steps", NULL, NULL, 1, G_MAXINT, SCALE_VALUE_N_STEPS,
                      G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  /**
   * ShellBrightnessScale:monitor: (nullable)
   *
   * The logical monitor of a per-monitor scale, %NULL for the global one.
   */
  scale_props[SCALE_PROP_MONITOR] =
    g_param_spec_object ("monitor", NULL, NULL, META_TYPE_LOGICAL_MONITOR,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, SCALE_N_PROPS, scale_props);

  scale_signals[SCALE_DESTROY] =
    g_signal_new ("destroy", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  scale_signals[SCALE_BACKLIGHTS_CHANGED] =
    g_signal_new ("backlights-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_brightness_scale_init (ShellBrightnessScale *self)
{
  self->value = 1.0;
  self->n_steps = SCALE_VALUE_N_STEPS;
  self->current_backlight_brightness = -1;
  self->scale_factor = 1.0;
}

static ShellBrightnessScale *
scale_new (const char *name,
           double      value,
           int         n_steps)
{
  ShellBrightnessScale *self = g_object_new (SHELL_TYPE_BRIGHTNESS_SCALE, NULL);

  self->name = g_strdup (name);
  self->value = CLAMP (value, 0.0, 1.0);
  self->n_steps = MAX (n_steps, 1);

  return self;
}

static void
scale_destroy (ShellBrightnessScale *self)
{
  if (self->backlights)
    {
      for (guint i = 0; i < self->backlights->len; i++)
        g_signal_handlers_disconnect_by_data (self->backlights->pdata[i], self);
    }

  g_signal_emit (self, scale_signals[SCALE_DESTROY], 0);
}

const char *
shell_brightness_scale_get_name (ShellBrightnessScale *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self), NULL);

  return self->name;
}

double
shell_brightness_scale_get_value (ShellBrightnessScale *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self), 0.0);

  return self->value;
}

/**
 * shell_brightness_scale_set_value:
 * @self: a #ShellBrightnessScale
 * @value: the new value, clamped to 0 to 1
 *
 * Sets the scale's value. This always notifies, so setting the current value
 * again still counts as a change.
 */
void
shell_brightness_scale_set_value (ShellBrightnessScale *self,
                                  double                value)
{
  g_return_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self));

  self->value = CLAMP (value, 0.0, 1.0);
  g_object_notify_by_pspec (G_OBJECT (self), scale_props[SCALE_PROP_VALUE]);
}

int
shell_brightness_scale_get_n_steps (ShellBrightnessScale *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self), 1);

  return self->n_steps;
}

/**
 * shell_brightness_scale_get_monitor:
 * @self: a #ShellBrightnessScale
 *
 * Returns: (transfer none) (nullable): the scale's logical monitor
 */
MetaLogicalMonitor *
shell_brightness_scale_get_monitor (ShellBrightnessScale *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self), NULL);

  return self->monitor;
}

void
shell_brightness_scale_step_up (ShellBrightnessScale *self)
{
  g_return_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self));

  shell_brightness_scale_set_value (self, MIN (1.0, self->value + 1.0 / self->n_steps));
}

void
shell_brightness_scale_step_down (ShellBrightnessScale *self)
{
  g_return_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self));

  shell_brightness_scale_set_value (self, MAX (0.0, self->value - 1.0 / self->n_steps));
}

void
shell_brightness_scale_cycle_up (ShellBrightnessScale *self)
{
  g_return_if_fail (SHELL_IS_BRIGHTNESS_SCALE (self));

  if (fabs (1.0 - self->value) < SCALE_VALUE_CHANGE_EPSILON)
    shell_brightness_scale_set_value (self, 0.0);
  else
    shell_brightness_scale_step_up (self);
}

/* Monitor scales */

static GPtrArray *
logical_monitor_get_backlights (MetaLogicalMonitor *monitor)
{
  GPtrArray *backlights = g_ptr_array_new_with_free_func (g_object_unref);
  GList *monitors = meta_logical_monitor_get_monitors (monitor);

  for (GList *l = monitors; l; l = l->next)
    {
      MetaBacklight *backlight = meta_monitor_get_backlight (l->data);

      if (backlight && meta_monitor_is_active (l->data))
        g_ptr_array_add (backlights, g_object_ref (backlight));
    }


  return backlights;
}

static double
backlight_get_relative (MetaBacklight *backlight)
{
  int min, max;

  meta_backlight_get_brightness_info (backlight, &min, &max);
  if (max <= min)
    return 1.0;

  return (double) (meta_backlight_get_brightness (backlight) - min) / (max - min);
}

static void
backlight_set_relative (MetaBacklight *backlight,
                        double         brightness)
{
  int min, max;

  meta_backlight_get_brightness_info (backlight, &min, &max);
  meta_backlight_set_brightness (backlight, min + (int) round ((max - min) * brightness));
}

static gboolean
monitor_scale_sync_with_backlight (ShellBrightnessScale *self)
{
  MetaBacklight *backlight = self->backlights->pdata[0];
  int brightness = meta_backlight_get_brightness (backlight);

  if (brightness == self->current_backlight_brightness)
    return FALSE;
  self->current_backlight_brightness = brightness;

  shell_brightness_scale_set_value (self, backlight_get_relative (backlight));
  return TRUE;
}

static void
monitor_scale_set_backlight (ShellBrightnessScale *self,
                             double                brightness)
{
  for (guint i = 0; i < self->backlights->len; i++)
    backlight_set_relative (self->backlights->pdata[i], brightness);

  self->current_backlight_brightness =
    meta_backlight_get_brightness (self->backlights->pdata[0]);
}

static void
monitor_scale_backlight_notify (ShellBrightnessScale *self)
{
  g_signal_emit (self, scale_signals[SCALE_BACKLIGHTS_CHANGED], 0);
}

static ShellBrightnessScale *
monitor_scale_new (MetaLogicalMonitor *monitor,
                   double              initial_value)
{
  g_autoptr (GPtrArray) backlights = logical_monitor_get_backlights (monitor);
  GList *monitors = meta_logical_monitor_get_monitors (monitor);
  ShellBrightnessScale *self;
  int max_steps = 0;

  /* Handle backlights with just a few steps */
  for (guint i = 0; i < backlights->len; i++)
    {
      int min, max;

      meta_backlight_get_brightness_info (backlights->pdata[i], &min, &max);
      max_steps = MAX (max_steps, max - min);
    }

  self = scale_new (monitors ? meta_monitor_get_display_name (monitors->data) : NULL,
                    initial_value >= 0 ? initial_value : 1.0,
                    MIN (max_steps, SCALE_VALUE_N_STEPS));

  self->monitor = g_object_ref (monitor);
  self->backlights = g_steal_pointer (&backlights);

  if (initial_value >= 0)
    monitor_scale_set_backlight (self, initial_value);
  else
    monitor_scale_sync_with_backlight (self);

  for (guint i = 0; i < self->backlights->len; i++)
    g_signal_connect_swapped (self->backlights->pdata[i], "notify::brightness",
                              G_CALLBACK (monitor_scale_backlight_notify), self);

  return self;
}

/* Saved brightnesses */

typedef struct
{
  char *vendor;
  char *product;
  char *serial;
  char *color_mode;
  char *connector;
} MonitorId;

typedef struct
{
  MonitorId id;
  double brightness;
} SavedBrightness;

static void
monitor_id_clear (MonitorId *id)
{
  g_free (id->vendor);
  g_free (id->product);
  g_free (id->serial);
  g_free (id->color_mode);
  g_free (id->connector);
}

static void
saved_brightness_free (SavedBrightness *saved)
{
  monitor_id_clear (&saved->id);
  g_free (saved);
}

static char *
nonempty (const char *str)
{
  return str && *str ? g_strdup (str) : NULL;
}

static void
monitor_id_init (MonitorId          *id,
                 MetaLogicalMonitor *logical_monitor)
{
  GList *monitors = meta_logical_monitor_get_monitors (logical_monitor);
  MetaMonitor *monitor = monitors->data;

  id->vendor = nonempty (meta_monitor_get_vendor (monitor));
  id->product = nonempty (meta_monitor_get_product (monitor));
  id->serial = nonempty (meta_monitor_get_serial (monitor));
  id->color_mode = nonempty (meta_monitor_get_color_mode_string (monitor));
  id->connector = nonempty (meta_monitor_get_connector (monitor));

}

static gboolean
monitor_id_equal (const MonitorId *a,
                  const MonitorId *b)
{
  return g_strcmp0 (a->vendor, b->vendor) == 0 &&
         g_strcmp0 (a->product, b->product) == 0 &&
         g_strcmp0 (a->serial, b->serial) == 0 &&
         g_strcmp0 (a->color_mode, b->color_mode) == 0;
}

static gboolean
monitor_id_equal_exact (const MonitorId *a,
                        const MonitorId *b)
{
  return monitor_id_equal (a, b) && g_strcmp0 (a->connector, b->connector) == 0;
}

static GPtrArray *
load_state (void)
{
  GPtrArray *values = g_ptr_array_new_with_free_func ((GDestroyNotify) saved_brightness_free);
  g_autoptr (GVariant) state = NULL;
  GVariantIter iter;
  const char *vendor, *product, *serial, *color_mode, *connector;
  double brightness;

  state = shell_global_get_persistent_state (shell_global_get (), "a(sssssd)", "brightnesses");
  if (!state)
    return values;

  g_variant_iter_init (&iter, state);
  while (g_variant_iter_next (&iter, "(&s&s&s&s&sd)", &vendor, &product, &serial,
                              &color_mode, &connector, &brightness))
    {
      SavedBrightness *saved = g_new0 (SavedBrightness, 1);

      saved->id.vendor = nonempty (vendor);
      saved->id.product = nonempty (product);
      saved->id.serial = nonempty (serial);
      saved->id.color_mode = nonempty (color_mode);
      saved->id.connector = nonempty (connector);
      saved->brightness = brightness;
      g_ptr_array_add (values, saved);
    }

  return values;
}

static void
store_state (GPtrArray *values)
{
  GVariantBuilder builder;

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(sssssd)"));
  for (guint i = 0; i < values->len; i++)
    {
      SavedBrightness *saved = values->pdata[i];

      g_variant_builder_add (&builder, "(sssssd)",
                             saved->id.vendor ? saved->id.vendor : "",
                             saved->id.product ? saved->id.product : "",
                             saved->id.serial ? saved->id.serial : "",
                             saved->id.color_mode ? saved->id.color_mode : "",
                             saved->id.connector ? saved->id.connector : "",
                             saved->brightness);
    }

  shell_global_set_persistent_state (shell_global_get (), "brightnesses",
                                     g_variant_builder_end (&builder));
}

static double
saved_brightness_for (GPtrArray          *saved,
                      MetaLogicalMonitor *monitor)
{
  MonitorId id = { 0, };
  double brightness = -1.0;
  gboolean found = FALSE;

  monitor_id_init (&id, monitor);

  for (guint i = 0; i < saved->len && !found; i++)
    {
      SavedBrightness *s = saved->pdata[i];

      if (monitor_id_equal_exact (&s->id, &id))
        {
          brightness = s->brightness;
          found = TRUE;
        }
    }

  for (guint i = 0; i < saved->len && !found; i++)
    {
      SavedBrightness *s = saved->pdata[i];

      if (monitor_id_equal (&s->id, &id))
        {
          brightness = s->brightness;
          found = TRUE;
        }
    }

  monitor_id_clear (&id);

  return brightness;
}

/* Manager */

struct _ShellBrightnessManager
{
  GObject parent_instance;

  ShellOsdWindowManager *osd;

  ShellBrightnessScale *global_scale;
  GPtrArray *monitor_scales;
  gboolean global_scale_changed;
  gboolean inhibit_updates;

  double dimming_target;
  gboolean dimming;
  double ab_target;

  guint save_id;

  GDBusNodeInfo *info;
  GDBusConnection *bus;
  guint registration_id;
  guint owner_id;
  gboolean has_brightness_control;
};

enum
{
  PROP_0,
  PROP_GLOBAL_SCALE,
  PROP_DIMMING,
  PROP_AUTO_BRIGHTNESS_TARGET,
  N_PROPS
};

enum
{
  CHANGED,
  USER_UPDATE,
  N_SIGNALS
};

static GParamSpec *props[N_PROPS];
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellBrightnessManager, shell_brightness_manager, G_TYPE_OBJECT)

static const char * const keybindings[] = {
  "screen-brightness-up",
  "screen-brightness-up-monitor",
  "screen-brightness-down",
  "screen-brightness-down-monitor",
  "screen-brightness-cycle",
  "screen-brightness-cycle-monitor",
};

static void
show_osd (ShellBrightnessManager *self,
          GPtrArray              *scales)
{
  g_autoptr (GIcon) icon = NULL;
  g_autofree int *monitors = NULL;
  g_autofree double *levels = NULL;

  if (!self->osd || scales->len == 0)
    return;

  icon = g_themed_icon_new ("display-brightness-symbolic");
  monitors = g_new (int, scales->len);
  levels = g_new (double, scales->len);

  for (guint i = 0; i < scales->len; i++)
    {
      ShellBrightnessScale *scale = scales->pdata[i];

      monitors[i] = meta_logical_monitor_get_number (scale->monitor);
      levels[i] = scale->value;
    }

  shell_osd_window_manager_show_on_monitors (self->osd, icon, NULL,
                                             monitors, levels, scales->len);
}

static gboolean
save_timeout (gpointer user_data)
{
  ShellBrightnessManager *self = user_data;
  g_autoptr (GPtrArray) values = load_state ();

  self->save_id = 0;

  for (guint i = 0; i < self->monitor_scales->len; i++)
    {
      ShellBrightnessScale *scale = self->monitor_scales->pdata[i];
      SavedBrightness *saved = g_new0 (SavedBrightness, 1);

      monitor_id_init (&saved->id, scale->monitor);
      saved->brightness = scale->value;

      for (guint j = values->len; j > 0; j--)
        {
          SavedBrightness *s = values->pdata[j - 1];

          if (monitor_id_equal_exact (&s->id, &saved->id))
            g_ptr_array_remove_index (values, j - 1);
        }

      g_ptr_array_add (values, saved);
    }

  store_state (values);

  return G_SOURCE_REMOVE;
}

static void
save_brightnesses (ShellBrightnessManager *self)
{
  g_clear_handle_id (&self->save_id, g_source_remove);
  self->save_id = g_timeout_add_once (SAVE_TIMEOUT_MS, (GSourceOnceFunc) save_timeout, self);
}

static void
manager_sync (ShellBrightnessManager *self,
              gboolean                osd)
{
  g_autoptr (GPtrArray) changed = NULL;
  gboolean scales_updated = TRUE;

  if (!self->global_scale || self->inhibit_updates)
    return;
  self->inhibit_updates = TRUE;

  /* Handle changed backlights */
  for (guint i = 0; i < self->monitor_scales->len; i++)
    {
      /* A single system initiated backlight change turns dimming off for all */
      if (monitor_scale_sync_with_backlight (self->monitor_scales->pdata[i]))
        self->dimming = FALSE;
    }

  /* Find the scales that changed and reset their flag */
  changed = g_ptr_array_new ();
  for (guint i = 0; i < self->monitor_scales->len; i++)
    {
      ShellBrightnessScale *scale = self->monitor_scales->pdata[i];

      if (scale->scale_changed)
        g_ptr_array_add (changed, scale);
      scale->scale_changed = FALSE;
    }

  if (changed->len > 0)
    {
      double max = 0.0;

      /* Normalize everything to the maximum of all scales */
      for (guint i = 0; i < self->monitor_scales->len; i++)
        max = MAX (max, SHELL_BRIGHTNESS_SCALE (self->monitor_scales->pdata[i])->value);

      /* With a maximum of 0 no ratios can be deduced, so don't try */
      if (max > 0.01)
        {
          for (guint i = 0; i < self->monitor_scales->len; i++)
            {
              ShellBrightnessScale *scale = self->monitor_scales->pdata[i];

              scale->scale_factor = scale->value / max;
            }
        }

      /* The global scale always follows the maximum: one monitor scale is
       * at the maximum and the global scale is a factor applied to the
       * ratios of the monitor scales.
       */
      shell_brightness_scale_set_value (self->global_scale, max);

      if (osd)
        show_osd (self, changed);
    }
  else if (self->global_scale_changed)
    {
      /* The global scale changed: update the monitor scales from their
       * scale factor and the global scale.
       */
      self->global_scale_changed = FALSE;

      for (guint i = 0; i < self->monitor_scales->len; i++)
        {
          ShellBrightnessScale *scale = self->monitor_scales->pdata[i];

          shell_brightness_scale_set_value (scale, self->global_scale->value * scale->scale_factor);
        }

      if (osd)
        show_osd (self, self->monitor_scales);
    }
  else
    {
      scales_updated = FALSE;
    }

  /* Update the backlights from the monitor brightnesses and the other
   * factors, such as dimming.
   */
  for (guint i = 0; i < self->monitor_scales->len; i++)
    {
      ShellBrightnessScale *scale = self->monitor_scales->pdata[i];
      double target, max;

      /* With auto brightness active the scale biases the auto brightness
       * target; otherwise the target comes straight from the scale.
       */
      if (self->ab_target >= 0.0)
        target = CLAMP (self->ab_target + scale->value - 0.5, 0.0, 1.0);
      else
        target = scale->value;

      /* Dimming clips to the dimming target */
      max = self->dimming ? self->dimming_target : 1.0;
      monitor_scale_set_backlight (scale, MIN (max, target));
    }

  if (scales_updated)
    save_brightnesses (self);

  self->inhibit_updates = FALSE;
}

static void
dbus_sync (ShellBrightnessManager *self)
{
  gboolean has_control = self->global_scale != NULL;
  GVariantBuilder changed;

  if (has_control == self->has_brightness_control)
    return;
  self->has_brightness_control = has_control;

  if (!self->bus)
    return;

  g_variant_builder_init (&changed, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&changed, "{sv}", "HasBrightnessControl",
                         g_variant_new_boolean (has_control));
  g_dbus_connection_emit_signal (self->bus, NULL, OBJECT_PATH,
                                 "org.freedesktop.DBus.Properties",
                                 "PropertiesChanged",
                                 g_variant_new ("(sa{sv}as)", BUS_NAME, &changed, NULL),
                                 NULL);
}

static void
user_update (ShellBrightnessManager *self)
{
  g_signal_emit (self, signals[USER_UPDATE], 0);

  if (self->bus)
    g_dbus_connection_emit_signal (self->bus, NULL, OBJECT_PATH, BUS_NAME,
                                   "BrightnessChanged", NULL, NULL);
}

static void
on_monitor_scale_value (ShellBrightnessScale   *scale,
                        GParamSpec             *pspec,
                        ShellBrightnessManager *self)
{
  if (self->inhibit_updates)
    return;

  scale->scale_changed = TRUE;
  manager_sync (self, TRUE);
  user_update (self);
}

static void
on_global_scale_value (ShellBrightnessManager *self)
{
  if (self->inhibit_updates)
    return;

  self->global_scale_changed = TRUE;
  manager_sync (self, TRUE);
  user_update (self);
}

static void
on_backlights_changed (ShellBrightnessManager *self)
{
  manager_sync (self, TRUE);
}

static void
clear_monitor_scales (ShellBrightnessManager *self)
{
  for (guint i = 0; i < self->monitor_scales->len; i++)
    {
      ShellBrightnessScale *scale = self->monitor_scales->pdata[i];

      g_signal_handlers_disconnect_by_data (scale, self);
      scale_destroy (scale);
    }

  g_ptr_array_set_size (self->monitor_scales, 0);
}

static gboolean
logical_monitor_has_backlight (MetaLogicalMonitor *logical_monitor)
{
  GList *monitors = meta_logical_monitor_get_monitors (logical_monitor);
  gboolean found = FALSE;

  for (GList *l = monitors; l && !found; l = l->next)
    found = meta_monitor_get_backlight (l->data) && meta_monitor_is_active (l->data);


  return found;
}

static void
monitors_changed (ShellBrightnessManager *self)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  MetaMonitorManager *monitor_manager = meta_backend_get_monitor_manager (backend);
  GList *logical_monitors = meta_monitor_manager_get_logical_monitors (monitor_manager);
  g_autoptr (GPtrArray) saved = load_state ();

  clear_monitor_scales (self);

  for (GList *l = logical_monitors; l; l = l->next)
    {
      ShellBrightnessScale *scale;

      if (!logical_monitor_has_backlight (l->data))
        continue;

      scale = monitor_scale_new (l->data, saved_brightness_for (saved, l->data));
      scale->scale_changed = TRUE;

      g_signal_connect_object (scale, "backlights-changed",
                               G_CALLBACK (on_backlights_changed), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (scale, "notify::value",
                               G_CALLBACK (on_monitor_scale_value), self, 0);

      g_ptr_array_add (self->monitor_scales, scale);
    }

  if (self->monitor_scales->len == 0)
    {
      if (self->global_scale)
        {
          g_signal_handlers_disconnect_by_data (self->global_scale, self);
          g_clear_object (&self->global_scale);
          g_object_notify_by_pspec (G_OBJECT (self), props[PROP_GLOBAL_SCALE]);
        }
    }
  else if (!self->global_scale)
    {
      int max_steps = 0;

      /* Handle scales with just a few steps */
      for (guint i = 0; i < self->monitor_scales->len; i++)
        max_steps = MAX (max_steps, SHELL_BRIGHTNESS_SCALE (self->monitor_scales->pdata[i])->n_steps);

      self->global_scale = scale_new (_("Brightness"), 1.0,
                                      MIN (max_steps, SCALE_VALUE_N_STEPS));
      g_signal_connect_object (self->global_scale, "notify::value",
                               G_CALLBACK (on_global_scale_value), self, G_CONNECT_SWAPPED);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_GLOBAL_SCALE]);
    }

  manager_sync (self, FALSE);
  dbus_sync (self);

  g_signal_emit (self, signals[CHANGED], 0);
}

static ShellBrightnessScale *
current_monitor_scale (ShellBrightnessManager *self)
{
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());
  MetaLogicalMonitor *monitor = meta_backend_get_current_logical_monitor (backend);

  for (guint i = 0; i < self->monitor_scales->len; i++)
    {
      ShellBrightnessScale *scale = self->monitor_scales->pdata[i];

      if (scale->monitor == monitor)
        return scale;
    }

  return NULL;
}

static void
on_keybinding (MetaDisplay        *display,
               MetaWindow         *window,
               const ClutterEvent *event,
               MetaKeyBinding     *binding,
               gpointer            user_data)
{
  ShellBrightnessManager *self = user_data;
  const char *name = meta_key_binding_get_name (binding);
  ShellBrightnessScale *scale;

  scale = g_str_has_suffix (name, "-monitor") ? current_monitor_scale (self)
                                              : self->global_scale;
  if (!scale)
    return;

  if (g_str_has_prefix (name, "screen-brightness-up"))
    shell_brightness_scale_step_up (scale);
  else if (g_str_has_prefix (name, "screen-brightness-down"))
    shell_brightness_scale_step_down (scale);
  else
    shell_brightness_scale_cycle_up (scale);
}

/* D-Bus */

static void
handle_method_call (GDBusConnection       *connection,
                    const char            *sender,
                    const char            *object_path,
                    const char            *interface_name,
                    const char            *method_name,
                    GVariant              *parameters,
                    GDBusMethodInvocation *invocation,
                    gpointer               user_data)
{
  ShellBrightnessManager *self = user_data;

  if (g_strcmp0 (method_name, "SetDimming") == 0)
    {
      gboolean enable;

      g_variant_get (parameters, "(b)", &enable);
      shell_brightness_manager_set_dimming (self, enable);
    }
  else if (g_strcmp0 (method_name, "SetAutoBrightnessTarget") == 0)
    {
      double target;

      g_variant_get (parameters, "(d)", &target);
      shell_brightness_manager_set_auto_brightness_target (self, target);
    }

  g_dbus_method_invocation_return_value (invocation, NULL);
}

static GVariant *
handle_get_property (GDBusConnection  *connection,
                     const char       *sender,
                     const char       *object_path,
                     const char       *interface_name,
                     const char       *property_name,
                     GError          **error,
                     gpointer          user_data)
{
  ShellBrightnessManager *self = user_data;

  if (g_strcmp0 (property_name, "HasBrightnessControl") == 0)
    return g_variant_new_boolean (self->has_brightness_control);

  g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
               "Unknown property %s", property_name);
  return NULL;
}

static const GDBusInterfaceVTable vtable = {
  .method_call = handle_method_call,
  .get_property = handle_get_property,
};

static void
export_dbus (ShellBrightnessManager *self)
{
  g_autoptr (GError) error = NULL;

  self->info = g_dbus_node_info_new_for_xml (iface_xml, NULL);
  self->bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error);
  if (!self->bus)
    {
      g_warning ("Brightness: no session bus: %s", error->message);
      return;
    }

  self->registration_id =
    g_dbus_connection_register_object (self->bus, OBJECT_PATH, self->info->interfaces[0],
                                       &vtable, self, NULL, &error);
  if (!self->registration_id)
    g_warning ("Brightness: %s", error->message);

  self->owner_id = g_bus_own_name_on_connection (self->bus, BUS_NAME,
                                                 G_BUS_NAME_OWNER_FLAGS_NONE,
                                                 NULL, NULL, NULL, NULL);
}

static void
shell_brightness_manager_dispose (GObject *object)
{
  ShellBrightnessManager *self = SHELL_BRIGHTNESS_MANAGER (object);
  ShellGlobal *global = shell_global_get ();

  if (self->monitor_scales)
    {
      ShellWM *wm = global ? shell_global_get_window_manager (global) : NULL;

      for (guint i = 0; wm && i < G_N_ELEMENTS (keybindings); i++)
        shell_wm_remove_keybinding (wm, keybindings[i]);

      if (global)
        g_signal_handlers_disconnect_by_data (
          meta_backend_get_monitor_manager (shell_global_get_backend (global)), self);

      clear_monitor_scales (self);
      g_clear_pointer (&self->monitor_scales, g_ptr_array_unref);
    }

  if (self->save_id)
    {
      g_clear_handle_id (&self->save_id, g_source_remove);
      save_timeout (self);
    }

  if (self->registration_id)
    g_dbus_connection_unregister_object (self->bus, self->registration_id);
  self->registration_id = 0;
  g_clear_handle_id (&self->owner_id, g_bus_unown_name);
  g_clear_object (&self->bus);
  g_clear_pointer (&self->info, g_dbus_node_info_unref);

  g_clear_object (&self->global_scale);
  g_clear_object (&self->osd);

  G_OBJECT_CLASS (shell_brightness_manager_parent_class)->dispose (object);
}

static void
shell_brightness_manager_set_property (GObject      *object,
                                       guint         prop_id,
                                       const GValue *value,
                                       GParamSpec   *pspec)
{
  ShellBrightnessManager *self = SHELL_BRIGHTNESS_MANAGER (object);

  switch (prop_id)
    {
    case PROP_DIMMING:
      shell_brightness_manager_set_dimming (self, g_value_get_boolean (value));
      break;
    case PROP_AUTO_BRIGHTNESS_TARGET:
      shell_brightness_manager_set_auto_brightness_target (self, g_value_get_double (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_brightness_manager_get_property (GObject    *object,
                                       guint       prop_id,
                                       GValue     *value,
                                       GParamSpec *pspec)
{
  ShellBrightnessManager *self = SHELL_BRIGHTNESS_MANAGER (object);

  switch (prop_id)
    {
    case PROP_GLOBAL_SCALE:
      g_value_set_object (value, self->global_scale);
      break;
    case PROP_DIMMING:
      g_value_set_boolean (value, self->dimming);
      break;
    case PROP_AUTO_BRIGHTNESS_TARGET:
      g_value_set_double (value, self->ab_target);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_brightness_manager_class_init (ShellBrightnessManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_brightness_manager_dispose;
  object_class->set_property = shell_brightness_manager_set_property;
  object_class->get_property = shell_brightness_manager_get_property;

  /**
   * ShellBrightnessManager:global-scale: (nullable)
   *
   * The scale over all monitors, %NULL without any backlight.
   */
  props[PROP_GLOBAL_SCALE] =
    g_param_spec_object ("global-scale", NULL, NULL, SHELL_TYPE_BRIGHTNESS_SCALE,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_DIMMING] =
    g_param_spec_boolean ("dimming", NULL, NULL, FALSE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  props[PROP_AUTO_BRIGHTNESS_TARGET] =
    g_param_spec_double ("auto-brightness-target", NULL, NULL, -1.0, 1.0, -1.0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[CHANGED] =
    g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[USER_UPDATE] =
    g_signal_new ("user-update", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_brightness_manager_init (ShellBrightnessManager *self)
{
  self->monitor_scales = g_ptr_array_new_with_free_func (g_object_unref);
  self->ab_target = -1.0;
  self->dimming_target = 0.3;
}

/**
 * shell_brightness_manager_new:
 * @osd: (nullable): the OSD manager showing brightness changes
 *
 * Creates the brightness manager, binds the brightness keys and exports the
 * Brightness D-Bus service.
 *
 * Returns: (transfer full): a new #ShellBrightnessManager
 */
ShellBrightnessManager *
shell_brightness_manager_new (ShellOsdWindowManager *osd)
{
  ShellBrightnessManager *self = g_object_new (SHELL_TYPE_BRIGHTNESS_MANAGER, NULL);
  ShellGlobal *global = shell_global_get ();
  GSettingsSchemaSource *source = g_settings_schema_source_get_default ();
  g_autoptr (GSettingsSchema) power_schema = NULL;
  g_autoptr (GSettings) keybinding_settings = NULL;
  ShellWM *wm = shell_global_get_window_manager (global);
  MetaMonitorManager *monitor_manager;

  self->osd = osd ? g_object_ref (osd) : NULL;

  /* The power plugin still uses this for the keyboard backlight, so the
   * screen uses it too.
   */
  power_schema = source ? g_settings_schema_source_lookup (source, POWER_SCHEMA, TRUE) : NULL;
  if (power_schema)
    {
      g_autoptr (GSettings) power = g_settings_new_full (power_schema, NULL, NULL);

      self->dimming_target = g_settings_get_int (power, "idle-brightness") / 100.0;
    }

  keybinding_settings = g_settings_new (KEYBINDING_SCHEMA);
  for (guint i = 0; wm && i < G_N_ELEMENTS (keybindings); i++)
    shell_wm_add_keybinding (wm, keybindings[i], keybinding_settings,
                             META_KEY_BINDING_NONE, SHELL_ACTION_MODE_ALL,
                             on_keybinding, self, NULL);

  export_dbus (self);

  monitor_manager = meta_backend_get_monitor_manager (shell_global_get_backend (global));
  g_signal_connect_swapped (monitor_manager, "monitors-changed",
                            G_CALLBACK (monitors_changed), self);
  monitors_changed (self);

  return self;
}

/**
 * shell_brightness_manager_get_global_scale:
 * @self: a #ShellBrightnessManager
 *
 * Returns: (transfer none) (nullable): the scale over all monitors
 */
ShellBrightnessScale *
shell_brightness_manager_get_global_scale (ShellBrightnessManager *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (self), NULL);

  return self->global_scale;
}

/**
 * shell_brightness_manager_get_scales:
 * @self: a #ShellBrightnessManager
 *
 * Returns: (transfer container) (element-type ShellBrightnessScale): the
 *   per-monitor scales
 */
GList *
shell_brightness_manager_get_scales (ShellBrightnessManager *self)
{
  GList *scales = NULL;

  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (self), NULL);

  for (guint i = self->monitor_scales->len; i > 0; i--)
    scales = g_list_prepend (scales, self->monitor_scales->pdata[i - 1]);

  return scales;
}

gboolean
shell_brightness_manager_get_dimming (ShellBrightnessManager *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (self), FALSE);

  return self->dimming;
}

void
shell_brightness_manager_set_dimming (ShellBrightnessManager *self,
                                      gboolean                dimming)
{
  g_return_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (self));

  self->dimming = !!dimming;
  manager_sync (self, TRUE);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_DIMMING]);
}

double
shell_brightness_manager_get_auto_brightness_target (ShellBrightnessManager *self)
{
  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (self), -1.0);

  return self->ab_target;
}

/**
 * shell_brightness_manager_set_auto_brightness_target:
 * @self: a #ShellBrightnessManager
 * @target: the auto brightness target from 0 to 1, or a negative value to
 *   turn auto brightness off
 */
void
shell_brightness_manager_set_auto_brightness_target (ShellBrightnessManager *self,
                                                     double                  target)
{
  g_return_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (self));

  self->ab_target = target < 0.0 ? -1.0 : MIN (target, 1.0);
  manager_sync (self, TRUE);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_AUTO_BRIGHTNESS_TARGET]);
}

/* Quick Settings */

struct _ShellBrightnessIndicator
{
  ShellSystemIndicator parent_instance;

  ShellBrightnessManager *manager;
  ShellQuickSlider *item;
  ShellPopupMenuSection *section;
  ShellBrightnessScale *connected_global;
};

G_DEFINE_FINAL_TYPE (ShellBrightnessIndicator, shell_brightness_indicator, SHELL_TYPE_SYSTEM_INDICATOR)

static void
on_slider_value (ShellSlider          *slider,
                 GParamSpec           *pspec,
                 ShellBrightnessScale *scale)
{
  double value;

  g_object_get (slider, "value", &value, NULL);
  shell_brightness_scale_set_value (scale, value);
}

static void
on_scale_value (ShellBrightnessScale *scale,
                GParamSpec           *pspec,
                ShellSlider          *slider)
{
  g_signal_handlers_block_by_func (slider, on_slider_value, scale);
  g_object_set (slider, "value", scale->value, NULL);
  g_signal_handlers_unblock_by_func (slider, on_slider_value, scale);
}

static void
connect_slider (ShellSlider          *slider,
                ShellBrightnessScale *scale)
{
  g_signal_connect_object (slider, "notify::value", G_CALLBACK (on_slider_value), scale, 0);
  g_signal_connect_object (scale, "notify::value", G_CALLBACK (on_scale_value), slider, 0);
  on_scale_value (scale, NULL, slider);
}

static void
add_monitor_slider (ShellBrightnessIndicator *self,
                    ShellBrightnessScale     *scale)
{
  ShellPopupMenuBase *section = SHELL_POPUP_MENU_BASE (self->section);
  ShellPopupMenuItem *text;
  ShellPopupBaseMenuItem *slider_item;
  ShellSlider *slider;
  ClutterActor *bin;

  text = g_object_new (SHELL_TYPE_POPUP_MENU_ITEM,
                       "text", scale->name,
                       "interactive", FALSE,
                       NULL);
  shell_popup_menu_base_add_menu_item (section, G_OBJECT (text), -1);

  slider = shell_slider_new (0);
  clutter_actor_set_accessible_name (CLUTTER_ACTOR (slider), scale->name);

  bin = g_object_new (ST_TYPE_BIN,
                      "style-class", "slider-bin",
                      "child", slider,
                      "reactive", TRUE,
                      "can-focus", TRUE,
                      "x-expand", TRUE,
                      "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                      NULL);

  slider_item = g_object_new (SHELL_TYPE_POPUP_BASE_MENU_ITEM,
                              "interactive", FALSE,
                              NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (slider_item), bin);
  shell_popup_menu_base_add_menu_item (section, G_OBJECT (slider_item), -1);

  connect_slider (slider, scale);
}

static void
indicator_sync (ShellBrightnessIndicator *self)
{
  ShellBrightnessScale *global_scale = self->manager->global_scale;
  ShellSlider *slider = shell_quick_slider_get_slider (self->item);
  guint n_scales = self->manager->monitor_scales->len;

  g_object_set (self->item,
                "visible", global_scale != NULL,
                "menu-enabled", n_scales > 1,
                NULL);

  if (!global_scale)
    return;

  shell_popup_menu_base_remove_all (SHELL_POPUP_MENU_BASE (self->section));

  if (self->connected_global != global_scale)
    {
      if (self->connected_global)
        {
          g_signal_handlers_disconnect_by_data (slider, self->connected_global);
          g_signal_handlers_disconnect_by_data (self->connected_global, slider);
        }
      g_set_weak_pointer (&self->connected_global, global_scale);
      connect_slider (slider, global_scale);
    }

  for (guint i = 0; i < n_scales; i++)
    add_monitor_slider (self, self->manager->monitor_scales->pdata[i]);
}

static void
shell_brightness_indicator_dispose (GObject *object)
{
  ShellBrightnessIndicator *self = SHELL_BRIGHTNESS_INDICATOR (object);

  g_clear_weak_pointer (&self->connected_global);
  g_clear_object (&self->manager);

  G_OBJECT_CLASS (shell_brightness_indicator_parent_class)->dispose (object);
}

static void
shell_brightness_indicator_class_init (ShellBrightnessIndicatorClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_brightness_indicator_dispose;
}

static void
shell_brightness_indicator_init (ShellBrightnessIndicator *self)
{
  ShellPopupMenuBase *menu;

  self->item = g_object_new (SHELL_TYPE_QUICK_SLIDER,
                             "icon-name", "display-brightness-symbolic",
                             "menu-button-accessible-name", _("Open brightness menu"),
                             NULL);
  clutter_actor_set_accessible_name (CLUTTER_ACTOR (shell_quick_slider_get_slider (self->item)),
                                     _("Brightness"));

  menu = shell_quick_settings_item_get_menu (SHELL_QUICK_SETTINGS_ITEM (self->item));
  shell_quick_toggle_menu_set_header (SHELL_QUICK_TOGGLE_MENU (menu),
                                      "display-brightness-symbolic", _("Brightness"), NULL);
  self->section = shell_popup_menu_section_new ();
  shell_popup_menu_base_add_menu_item (menu, G_OBJECT (self->section), -1);

  shell_system_indicator_add_quick_settings_item (SHELL_SYSTEM_INDICATOR (self),
                                                  CLUTTER_ACTOR (self->item));
}

/**
 * shell_brightness_indicator_new:
 * @manager: the #ShellBrightnessManager
 *
 * Returns: the screen brightness slider's indicator
 */
ShellBrightnessIndicator *
shell_brightness_indicator_new (ShellBrightnessManager *manager)
{
  ShellBrightnessIndicator *self;

  g_return_val_if_fail (SHELL_IS_BRIGHTNESS_MANAGER (manager), NULL);

  self = g_object_new (SHELL_TYPE_BRIGHTNESS_INDICATOR, NULL);
  self->manager = g_object_ref (manager);
  g_signal_connect_object (manager, "changed", G_CALLBACK (indicator_sync),
                           self, G_CONNECT_SWAPPED);
  indicator_sync (self);

  return self;
}
