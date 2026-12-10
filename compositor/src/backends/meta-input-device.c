/*
 * Copyright © 2020  Red Hat Ltd.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <http://www.gnu.org/licenses/>.
 *
 * Author: Carlos Garnacho <carlosg@gnome.org>
 */

#include "config.h"

#include "backends/meta-backend-private.h"
#include "backends/meta-input-device-private.h"

typedef struct _MetaInputDevicePrivate MetaInputDevicePrivate;

struct _MetaInputDevicePrivate
{
  MetaBackend *backend;

#ifdef HAVE_LIBWACOM
  WacomDevice *wacom_device;
  gboolean wacom_looked_up;   /* looked up on first use, which loads libwacom's database */
#else
  /* Just something to have non-zero sized struct otherwise */
  gpointer wacom_device;
#endif
};

enum
{
  PROP_0,

  PROP_BACKEND,
  PROP_WACOM_DEVICE,

  N_PROPS
};

static GParamSpec *props[N_PROPS] = { 0 };

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (MetaInputDevice,
                                     meta_input_device,
                                     CLUTTER_TYPE_INPUT_DEVICE)

static void
meta_input_device_init (MetaInputDevice *input_device)
{
}

static void
meta_input_device_finalize (GObject *object)
{
#ifdef HAVE_LIBWACOM
  MetaInputDevicePrivate *priv;

  priv = meta_input_device_get_instance_private (META_INPUT_DEVICE (object));

  g_clear_pointer (&priv->wacom_device, libwacom_destroy);
#endif /* HAVE_LIBWACOM */

  G_OBJECT_CLASS (meta_input_device_parent_class)->finalize (object);
}

static void
meta_input_device_set_property (GObject      *object,
                                guint         prop_id,
                                const GValue *value,
                                GParamSpec   *pspec)
{
  MetaInputDevicePrivate *priv;

  priv = meta_input_device_get_instance_private (META_INPUT_DEVICE (object));

  switch (prop_id)
    {
    case PROP_BACKEND:
      priv->backend = g_value_get_object (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_input_device_get_property (GObject    *object,
                                guint       prop_id,
                                GValue     *value,
                                GParamSpec *pspec)
{
  MetaInputDevicePrivate *priv;

  priv = meta_input_device_get_instance_private (META_INPUT_DEVICE (object));

  switch (prop_id)
    {
    case PROP_WACOM_DEVICE:
#ifdef HAVE_LIBWACOM
      g_value_set_pointer (value, meta_input_device_get_wacom_device (META_INPUT_DEVICE (object)));
#else
      g_value_set_pointer (value, NULL);
#endif
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_input_device_class_init (MetaInputDeviceClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = meta_input_device_finalize;
  object_class->set_property = meta_input_device_set_property;
  object_class->get_property = meta_input_device_get_property;

  props[PROP_BACKEND] =
    g_param_spec_object ("backend", NULL, NULL,
                         META_TYPE_BACKEND,
                         G_PARAM_WRITABLE |
                         G_PARAM_CONSTRUCT_ONLY |
                         G_PARAM_STATIC_STRINGS);
  props[PROP_WACOM_DEVICE] =
    g_param_spec_pointer ("wacom-device", NULL, NULL,
                          G_PARAM_READABLE |
                          G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, N_PROPS, props);
}

#ifdef HAVE_LIBWACOM
WacomDevice *
meta_input_device_get_wacom_device (MetaInputDevice *input_device)
{
  MetaInputDevicePrivate *priv;

  priv = meta_input_device_get_instance_private (input_device);

  if (!priv->wacom_looked_up)
    {
      WacomDeviceDatabase *wacom_db = meta_backend_get_wacom_database (priv->backend);
      const char *node = clutter_input_device_get_device_node (CLUTTER_INPUT_DEVICE (input_device));

      priv->wacom_looked_up = TRUE;
      if (wacom_db && node)
        priv->wacom_device = libwacom_new_from_path (wacom_db, node, WFALLBACK_NONE, NULL);
    }

  return priv->wacom_device;
}
#endif /* HAVE_LIBWACOM */

MetaBackend *
meta_input_device_get_backend (MetaInputDevice *input_device)
{
  MetaInputDevicePrivate *priv =
    meta_input_device_get_instance_private (input_device);

  return priv->backend;
}
