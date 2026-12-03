/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Wraps the malcontent library: the user's app filter and session limits,
 * which an administrator can change at runtime.
 * Replaces js/misc/parentalControlsManager.js.
 */
/*
 * Copyright (C) 2018, 2019, 2020 Endless Mobile, Inc.
 */

#include "config.h"

#include <gio/gdesktopappinfo.h>
#include <unistd.h>

#ifdef HAVE_MALCONTENT
#include <libmalcontent/malcontent.h>
#endif

#include "shell-parental-controls.h"

struct _ShellParentalControls
{
  GObject parent_instance;

  gboolean initialized;
  gboolean disabled;

#ifdef HAVE_MALCONTENT
  MctManager *manager;
  MctAppFilter *app_filter;
  MctSessionLimits *session_limits;
  GCancellable *cancellable;
#endif
};

enum
{
  PROP_0,
  PROP_ANY_PARENTAL_CONTROLS_ENABLED,
  N_PROPS,
};

static GParamSpec *props[N_PROPS];

enum
{
  APP_FILTER_CHANGED,
  SESSION_LIMITS_CHANGED,
  N_SIGNALS,
};

static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (ShellParentalControls, shell_parental_controls, G_TYPE_OBJECT)

static void
finish_initialization (ShellParentalControls *self)
{
  self->initialized = TRUE;
  g_signal_emit (self, signals[APP_FILTER_CHANGED], 0);
  g_signal_emit (self, signals[SESSION_LIMITS_CHANGED], 0);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ANY_PARENTAL_CONTROLS_ENABLED]);
}

#ifdef HAVE_MALCONTENT

/* Returns FALSE on a real error; a globally disabled malcontent is not one */
static gboolean
handle_error (ShellParentalControls *self,
              GError                *error,
              const char            *what)
{
  if (g_error_matches (error, MCT_MANAGER_ERROR, MCT_MANAGER_ERROR_DISABLED))
    {
      g_debug ("Parental controls: globally disabled");
      self->disabled = TRUE;
      return TRUE;
    }

  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("Parental controls: failed to get the %s: %s", what, error->message);
  return FALSE;
}

static void
on_session_limits (GObject      *source,
                   GAsyncResult *result,
                   gpointer      user_data)
{
  ShellParentalControls *self = user_data;
  g_autoptr (GError) error = NULL;
  MctSessionLimits *limits;

  limits = mct_manager_get_session_limits_finish (MCT_MANAGER (source), result, &error);
  if (!limits && !handle_error (self, error, "session limits"))
    {
      g_object_unref (self);
      return;
    }

  g_clear_pointer (&self->session_limits, mct_session_limits_unref);
  self->session_limits = limits;

  if (!self->initialized)
    {
      finish_initialization (self);
    }
  else
    {
      g_signal_emit (self, signals[SESSION_LIMITS_CHANGED], 0);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ANY_PARENTAL_CONTROLS_ENABLED]);
    }
  g_object_unref (self);
}

static void
on_app_filter (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  ShellParentalControls *self = user_data;
  g_autoptr (GError) error = NULL;
  MctAppFilter *filter;

  filter = mct_manager_get_app_filter_finish (MCT_MANAGER (source), result, &error);
  if (!filter && !handle_error (self, error, "app filter"))
    {
      /* Keep the old app filter */
      g_object_unref (self);
      return;
    }

  g_clear_pointer (&self->app_filter, mct_app_filter_unref);
  self->app_filter = filter;

  if (!self->initialized)
    {
      /* Initialization continues with the session limits */
      mct_manager_get_session_limits_async (self->manager, getuid (),
                                            MCT_MANAGER_GET_VALUE_FLAGS_NONE,
                                            self->cancellable,
                                            on_session_limits, self);
      return;
    }

  g_signal_emit (self, signals[APP_FILTER_CHANGED], 0);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_ANY_PARENTAL_CONTROLS_ENABLED]);
  g_object_unref (self);
}

static void
on_manager_app_filter_changed (ShellParentalControls *self,
                               guint64                uid)
{
  /* Only the logged-in user's filter matters */
  if (uid != getuid () || !self->initialized)
    return;

  mct_manager_get_app_filter_async (self->manager, getuid (),
                                    MCT_MANAGER_GET_VALUE_FLAGS_NONE,
                                    self->cancellable,
                                    on_app_filter, g_object_ref (self));
}

static void
on_manager_session_limits_changed (ShellParentalControls *self,
                                   guint64                uid)
{
  if (uid != getuid () || !self->initialized)
    return;

  mct_manager_get_session_limits_async (self->manager, getuid (),
                                        MCT_MANAGER_GET_VALUE_FLAGS_NONE,
                                        self->cancellable,
                                        on_session_limits, g_object_ref (self));
}

static void
on_system_bus (GObject      *source,
               GAsyncResult *result,
               gpointer      user_data)
{
  ShellParentalControls *self = user_data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) connection = NULL;

  connection = g_bus_get_finish (result, &error);
  if (!connection)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_warning ("Parental controls: failed to get parental controls settings: %s", error->message);
      g_object_unref (self);
      return;
    }

  self->manager = mct_manager_new (connection);
  g_signal_connect_object (self->manager, "app-filter-changed",
                           G_CALLBACK (on_manager_app_filter_changed), self,
                           G_CONNECT_SWAPPED);
  g_signal_connect_object (self->manager, "session-limits-changed",
                           G_CALLBACK (on_manager_session_limits_changed), self,
                           G_CONNECT_SWAPPED);

  /* The reference passes on to the app filter request */
  mct_manager_get_app_filter_async (self->manager, getuid (),
                                    MCT_MANAGER_GET_VALUE_FLAGS_NONE,
                                    self->cancellable,
                                    on_app_filter, self);
}

#endif

static void
shell_parental_controls_get_property (GObject    *object,
                                      guint       prop_id,
                                      GValue     *value,
                                      GParamSpec *pspec)
{
  ShellParentalControls *self = SHELL_PARENTAL_CONTROLS (object);

  switch (prop_id)
    {
    case PROP_ANY_PARENTAL_CONTROLS_ENABLED:
      g_value_set_boolean (value, shell_parental_controls_get_any_parental_controls_enabled (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_parental_controls_finalize (GObject *object)
{
#ifdef HAVE_MALCONTENT
  ShellParentalControls *self = SHELL_PARENTAL_CONTROLS (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_clear_object (&self->manager);
  g_clear_pointer (&self->app_filter, mct_app_filter_unref);
  g_clear_pointer (&self->session_limits, mct_session_limits_unref);
#endif

  G_OBJECT_CLASS (shell_parental_controls_parent_class)->finalize (object);
}

static void
shell_parental_controls_class_init (ShellParentalControlsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = shell_parental_controls_get_property;
  object_class->finalize = shell_parental_controls_finalize;

  props[PROP_ANY_PARENTAL_CONTROLS_ENABLED] =
    g_param_spec_boolean ("any-parental-controls-enabled", NULL, NULL, FALSE,
                          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[APP_FILTER_CHANGED] =
    g_signal_new ("app-filter-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SESSION_LIMITS_CHANGED] =
    g_signal_new ("session-limits-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static gboolean
initialize_without_malcontent (gpointer data)
{
  finish_initialization (data);
  return G_SOURCE_REMOVE;
}

static void
shell_parental_controls_init (ShellParentalControls *self)
{
#ifdef HAVE_MALCONTENT
  self->cancellable = g_cancellable_new ();
  g_bus_get (G_BUS_TYPE_SYSTEM, self->cancellable, on_system_bus, g_object_ref (self));
#else
  g_debug ("Parental controls: malcontent not found, not supported");
  /* Without malcontent everything is allowed right away; the signals still
   * come asynchronously, as they would with it */
  self->initialized = TRUE;
  g_source_set_name_by_id (g_idle_add_full (G_PRIORITY_DEFAULT, initialize_without_malcontent,
                   g_object_ref (self), g_object_unref),
                           "[nitronic-shell] parental controls without malcontent");
#endif
}

/**
 * shell_parental_controls_get_default:
 *
 * Returns: (transfer none): the parental controls
 */
ShellParentalControls *
shell_parental_controls_get_default (void)
{
  static ShellParentalControls *instance = NULL;

  if (!instance)
    instance = g_object_new (SHELL_TYPE_PARENTAL_CONTROLS, NULL);
  return instance;
}

gboolean
shell_parental_controls_get_initialized (ShellParentalControls *self)
{
  g_return_val_if_fail (SHELL_IS_PARENTAL_CONTROLS (self), FALSE);

  return self->initialized;
}

/**
 * shell_parental_controls_should_show_app:
 * @self: the parental controls
 * @app_info: an app
 *
 * Whether @app_info should be shown on the desktop, in search results and
 * so on: its desktop file doesn't hide it and neither its executable nor
 * its flatpak IDs are denied by the user's parental controls.
 *
 * Returns: whether to show the app
 */
gboolean
shell_parental_controls_should_show_app (ShellParentalControls *self,
                                         GAppInfo              *app_info)
{
  g_return_val_if_fail (SHELL_IS_PARENTAL_CONTROLS (self), FALSE);
  g_return_val_if_fail (G_IS_APP_INFO (app_info), FALSE);

  if (!g_app_info_should_show (app_info))
    return FALSE;

#ifdef HAVE_MALCONTENT
  if (self->disabled)
    return TRUE;

  if (!self->initialized || !self->app_filter)
    {
      g_debug ("Parental controls: hiding app until initialised: %s",
               g_app_info_get_id (app_info));
      return FALSE;
    }

  return mct_app_filter_is_appinfo_allowed (self->app_filter, app_info);
#else
  return TRUE;
#endif
}

/**
 * shell_parental_controls_app_filter_enabled:
 * @self: the parental controls
 *
 * Whether app filtering is supported and enabled for the user. Rather
 * check shell_parental_controls_should_show_app() for a given app.
 *
 * Returns: whether app filtering is enabled
 */
gboolean
shell_parental_controls_app_filter_enabled (ShellParentalControls *self)
{
  g_return_val_if_fail (SHELL_IS_PARENTAL_CONTROLS (self), FALSE);

#ifdef HAVE_MALCONTENT
  if (self->disabled || !self->initialized || !self->app_filter)
    return FALSE;
  return mct_app_filter_is_enabled (self->app_filter);
#else
  return FALSE;
#endif
}

/**
 * shell_parental_controls_session_limits_enabled:
 * @self: the parental controls
 *
 * Returns: whether session limits are supported and enabled for the user
 */
gboolean
shell_parental_controls_session_limits_enabled (ShellParentalControls *self)
{
  g_return_val_if_fail (SHELL_IS_PARENTAL_CONTROLS (self), FALSE);

#ifdef HAVE_MALCONTENT
  if (self->disabled || !self->initialized || !self->session_limits)
    return FALSE;
  return mct_session_limits_is_enabled (self->session_limits);
#else
  return FALSE;
#endif
}

gboolean
shell_parental_controls_get_any_parental_controls_enabled (ShellParentalControls *self)
{
  return shell_parental_controls_app_filter_enabled (self) ||
         shell_parental_controls_session_limits_enabled (self);
}
