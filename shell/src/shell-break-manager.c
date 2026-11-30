/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Break reminders: tracks how long the user has been active and idle, and says
 * when a break is due according to the org.gnome.desktop.break-reminders
 * settings. ShellBreakDispatcher turns the state into notifications, fades and
 * screen locks.
 */
#include "config.h"

#include <math.h>

#include "shell-break-manager-private.h"
#include "shell-enum-types.h"

typedef enum
{
  IDLE_STATE_ACTIVE,
  IDLE_STATE_IDLE,
} IdleState;

/* Each break type needs a child schema of org.gnome.desktop.break-reminders
 * (they have different defaults), so only the ones gsettings-desktop-schemas
 * defines are accepted. */
static const char * const supported_break_types[] = { "eyesight", "movement", NULL };

typedef struct
{
  const char *type;       /* one of supported_break_types */
  GSettings *settings;
  double last_end;        /* wall clock seconds */
} BreakType;

struct _ShellBreakManager
{
  GObject parent_instance;

  const ShellScreenTimeClock *clock;
  gpointer clock_data;

  GSettings *settings;
  GPtrArray *break_types;  /* of BreakType, enabled ones only */

  ShellBreakState state;
  const char *current_break_type;
  double current_break_start_time;
  IdleState idle_state;
  double idle_start_time;

  guint idle_watch_id;
  guint active_watch_id;
  guint timer_id;
};

enum
{
  PROP_0,
  PROP_STATE,
  PROP_LAST_BREAK_END_TIME,
  PROP_NEXT_BREAK_DUE_TIME,
  N_PROPS
};

enum
{
  BREAK_DUE,
  BREAK_FINISHED,
  TAKE_BREAK,
  N_SIGNALS
};

static GParamSpec *props[N_PROPS] = { NULL, };
static guint signals[N_SIGNALS] = { 0, };

G_DEFINE_FINAL_TYPE (ShellBreakManager, shell_break_manager, G_TYPE_OBJECT)

static void update_state (ShellBreakManager *self,
                          double             current_time);

static const char *
state_to_string (ShellBreakState state)
{
  g_autoptr (GEnumClass) klass = g_type_class_ref (SHELL_TYPE_BREAK_STATE);
  GEnumValue *value = g_enum_get_value (klass, state);

  return value ? value->value_nick : "unknown";
}

static void
break_type_free (BreakType *type)
{
  g_signal_handlers_disconnect_by_data (type->settings, type);
  g_object_unref (type->settings);
  g_free (type);
}

static BreakType *
find_break_type (ShellBreakManager *self,
                 const char        *break_type)
{
  if (!break_type)
    return NULL;

  for (guint i = 0; i < self->break_types->len; i++)
    {
      BreakType *type = g_ptr_array_index (self->break_types, i);

      if (g_str_equal (type->type, break_type))
        return type;
    }

  return NULL;
}

static guint
duration (BreakType *type)
{
  return g_settings_get_uint (type->settings, "duration-seconds");
}

static guint
interval (BreakType *type)
{
  return g_settings_get_uint (type->settings, "interval-seconds");
}

double
shell_break_manager_get_current_time (ShellBreakManager *self)
{
  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), 0);

  return self->clock->get_real_time (self->clock_data);
}

static gboolean
on_timer (gpointer user_data)
{
  ShellBreakManager *self = user_data;

  self->timer_id = 0;
  g_debug ("BreakManager: Scheduled state update");
  update_state (self, shell_break_manager_get_current_time (self));
  return G_SOURCE_REMOVE;
}

static void
schedule_update_state (ShellBreakManager *self,
                       double             timeout)
{
  /* round up to avoid spinning */
  guint seconds = (guint) ceil (timeout);

  if (self->timer_id)
    self->clock->source_remove (self->timer_id, self->clock_data);

  g_debug ("BreakManager: Scheduling state update in %us", seconds);
  self->timer_id = self->clock->timeout_add_seconds (seconds, on_timer, self, self->clock_data);
}

/**
 * shell_break_manager_get_next_break_due:
 * @self: a #ShellBreakManager
 * @from_time: the 'current' time to calculate from, in seconds since the epoch
 * @break_type: (out) (optional) (nullable) (transfer none): the type of break
 *   which is due or will be due next, or %NULL if no break types are enabled
 *
 * Works out which break is due now or will be due next.
 *
 * Returns: the time when the next break is due; if a break is due now, the
 *   time it became due. Zero if no break types are enabled.
 */
double
shell_break_manager_get_next_break_due (ShellBreakManager  *self,
                                        double              from_time,
                                        const char        **break_type)
{
  guint max_duration = 0;
  const char *max_duration_type = NULL;
  double next_due_time = 0;

  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), 0);

  for (guint i = 0; i < self->break_types->len; i++)
    {
      BreakType *type = g_ptr_array_index (self->break_types, i);
      double would_be_due_at = type->last_end + interval (type);

      g_debug ("BreakManager: Break type %s: would be due at %f", type->type, would_be_due_at);

      if (would_be_due_at <= from_time)
        {
          guint type_duration = duration (type);

          next_due_time = would_be_due_at;

          /* of the break types now due, the longest one wins */
          if (max_duration == 0 || type_duration > max_duration)
            {
              max_duration = type_duration;
              max_duration_type = type->type;
            }
        }
      else if (next_due_time == 0 || next_due_time > would_be_due_at)
        {
          next_due_time = would_be_due_at;
          max_duration_type = type->type;
        }
    }

  if (break_type)
    *break_type = max_duration_type;

  return next_due_time;
}

static void
set_state (ShellBreakManager *self,
           ShellBreakState    state,
           const char        *break_type,
           double             break_start_time)
{
  g_debug ("BreakManager: Changing state to %s", state_to_string (state));

  self->state = state;
  self->current_break_type = break_type;
  self->current_break_start_time = break_start_time;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_STATE]);
}

static void
update_state_idle (ShellBreakManager *self,
                   double             current_time)
{
  const char *due_break_type;
  double next_due_time = shell_break_manager_get_next_break_due (self, current_time, &due_break_type);
  gboolean in_break = FALSE;
  double due_break_start_time = 0;
  ShellBreakState new_state;

  if (due_break_type && next_due_time <= current_time)
    {
      guint due_duration = duration (find_break_type (self, due_break_type));

      if (next_due_time + due_duration <= current_time)
        {
          /* the break is over */
          if (self->state == SHELL_BREAK_STATE_IN_BREAK)
            g_signal_emit (self, signals[BREAK_FINISHED], 0);
        }
      else
        {
          /* announce the end of the break when it comes */
          in_break = TRUE;
          due_break_start_time = next_due_time;
          schedule_update_state (self, next_due_time + due_duration - current_time);
        }
    }
  else if (next_due_time != 0)
    {
      /* Idle but no break due yet: the idle time is counted when the user is
       * next active, but the start of the break still needs announcing. */
      g_warn_if_fail (next_due_time > current_time);
      schedule_update_state (self, next_due_time - current_time);
    }

  new_state = in_break ? SHELL_BREAK_STATE_IN_BREAK : SHELL_BREAK_STATE_IDLE;
  if (self->state != new_state)
    set_state (self, new_state, due_break_type, due_break_start_time);
}

static void
update_state_active (ShellBreakManager *self,
                     double             current_time)
{
  double idle_time = current_time - self->idle_start_time;
  const char *due_break_type;
  double next_due_time;
  gboolean emit_break_due = FALSE;

  g_object_freeze_notify (G_OBJECT (self));

  /* Every break type no longer than the time the user was just idle for
   * counts as taken, so a break taken early or unplanned isn't followed by a
   * reminder shortly after the user gets back. */
  if (self->idle_start_time > 0)
    {
      for (guint i = 0; i < self->break_types->len; i++)
        {
          BreakType *type = g_ptr_array_index (self->break_types, i);

          if (idle_time >= duration (type))
            type->last_end = current_time;
        }

      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_NEXT_BREAK_DUE_TIME]);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_LAST_BREAK_END_TIME]);
    }

  self->idle_start_time = 0;

  next_due_time = shell_break_manager_get_next_break_due (self, current_time, &due_break_type);
  g_debug ("BreakManager: nextDueTime: %fs, currentTime: %fs, dueBreakType: %s",
           next_due_time, current_time, due_break_type);

  if (due_break_type && next_due_time <= current_time)
    {
      /* Say a break is due, once. This also covers coming back during a
       * break (or idle just as it became due): the break is due again, not
       * still running. */
      if (self->state != SHELL_BREAK_STATE_BREAK_DUE)
        {
          set_state (self, SHELL_BREAK_STATE_BREAK_DUE, due_break_type, next_due_time);
          emit_break_due = TRUE;
        }
    }
  else
    {
      if (next_due_time != 0)
        {
          g_warn_if_fail (next_due_time > current_time);
          schedule_update_state (self, next_due_time - current_time);
        }

      if (self->state != SHELL_BREAK_STATE_ACTIVE)
        set_state (self, SHELL_BREAK_STATE_ACTIVE, NULL, 0);
    }

  g_object_thaw_notify (G_OBJECT (self));

  if (emit_break_due)
    g_signal_emit (self, signals[BREAK_DUE], 0);
}

static void
update_state (ShellBreakManager *self,
              double             current_time)
{
  if (self->state == SHELL_BREAK_STATE_DISABLED)
    return;

  if (self->idle_state == IDLE_STATE_IDLE)
    update_state_idle (self, current_time);
  else
    update_state_active (self, current_time);
}

static void
on_user_active (gpointer user_data)
{
  ShellBreakManager *self = user_data;
  double current_time = shell_break_manager_get_current_time (self);

  g_return_if_fail (self->state != SHELL_BREAK_STATE_DISABLED);
  g_debug ("BreakManager: user active at %fs", current_time);

  /* the active watch is one-shot; the idle watch stays */
  self->clock->remove_watch (self->active_watch_id, self->clock_data);
  self->active_watch_id = 0;

  self->idle_state = IDLE_STATE_ACTIVE;
  update_state (self, current_time);
}

static void
on_idle (gpointer user_data)
{
  ShellBreakManager *self = user_data;
  double current_time = shell_break_manager_get_current_time (self);

  g_return_if_fail (self->state != SHELL_BREAK_STATE_DISABLED);
  g_debug ("BreakManager: idle at %fs", current_time);

  if (!self->active_watch_id)
    self->active_watch_id = self->clock->add_user_active_watch (on_user_active, self,
                                                                self->clock_data);

  self->idle_state = IDLE_STATE_IDLE;
  /* the idle watch already waited this long */
  self->idle_start_time = current_time - SHELL_BREAK_MIN_LENGTH_SECONDS;
  update_state (self, current_time);
}

static void
start_state_machine (ShellBreakManager *self)
{
  self->idle_watch_id = self->clock->add_idle_watch (SHELL_BREAK_MIN_LENGTH_SECONDS * 1000,
                                                     on_idle, self, self->clock_data);

  self->state = SHELL_BREAK_STATE_ACTIVE;
  self->current_break_type = NULL;
  self->current_break_start_time = 0;
  self->idle_state = IDLE_STATE_ACTIVE;
  self->idle_start_time = 0;

  update_state (self, shell_break_manager_get_current_time (self));
}

static void
stop_state_machine (ShellBreakManager *self)
{
  if (self->idle_watch_id)
    self->clock->remove_watch (self->idle_watch_id, self->clock_data);
  self->idle_watch_id = 0;

  if (self->active_watch_id)
    self->clock->remove_watch (self->active_watch_id, self->clock_data);
  self->active_watch_id = 0;

  if (self->timer_id)
    self->clock->source_remove (self->timer_id, self->clock_data);
  self->timer_id = 0;

  g_ptr_array_set_size (self->break_types, 0);

  self->current_break_type = NULL;
  self->current_break_start_time = 0;
  self->idle_state = IDLE_STATE_ACTIVE;
  self->idle_start_time = 0;

  if (self->state != SHELL_BREAK_STATE_DISABLED)
    {
      self->state = SHELL_BREAK_STATE_DISABLED;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_STATE]);
    }
}

static void
on_break_type_changed (GSettings *settings,
                       const char *key,
                       BreakType *type)
{
  ShellBreakManager *self = g_object_get_data (G_OBJECT (settings), "shell-break-manager");

  update_state (self, shell_break_manager_get_current_time (self));
}

static void
update_settings (ShellBreakManager *self)
{
  g_auto (GStrv) selected = g_settings_get_strv (self->settings, "selected-breaks");
  double current_time;

  if (!selected || !selected[0])
    {
      stop_state_machine (self);
      return;
    }

  current_time = shell_break_manager_get_current_time (self);

  for (int i = 0; supported_break_types[i]; i++)
    {
      const char *name = supported_break_types[i];
      gboolean wanted = g_strv_contains ((const char * const *) selected, name);
      BreakType *type = find_break_type (self, name);

      if (wanted && !type)
        {
          g_autofree char *schema = g_strconcat ("org.gnome.desktop.break-reminders.", name, NULL);
          g_autofree char *base = NULL;
          g_autofree char *path = NULL;

          g_object_get (self->settings, "path", &base, NULL);
          path = g_strconcat (base, name, "/", NULL);

          type = g_new0 (BreakType, 1);
          type->type = name;
          type->settings = g_settings_new_with_path (schema, path);
          type->last_end = current_time;
          g_object_set_data (G_OBJECT (type->settings), "shell-break-manager", self);
          g_signal_connect (type->settings, "changed",
                            G_CALLBACK (on_break_type_changed), type);
          g_ptr_array_add (self->break_types, type);
        }
      else if (!wanted && type)
        {
          g_ptr_array_remove (self->break_types, type);
        }
    }

  g_object_freeze_notify (G_OBJECT (self));
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_NEXT_BREAK_DUE_TIME]);

  if (self->state == SHELL_BREAK_STATE_DISABLED)
    start_state_machine (self);
  else
    update_state (self, current_time);

  g_object_thaw_notify (G_OBJECT (self));
}

static void
shell_break_manager_dispose (GObject *object)
{
  ShellBreakManager *self = SHELL_BREAK_MANAGER (object);

  if (self->break_types)
    stop_state_machine (self);

  if (self->settings)
    g_signal_handlers_disconnect_by_data (self->settings, self);
  g_clear_object (&self->settings);
  g_clear_pointer (&self->break_types, g_ptr_array_unref);

  G_OBJECT_CLASS (shell_break_manager_parent_class)->dispose (object);
}

static void
shell_break_manager_get_property (GObject    *object,
                                  guint       prop_id,
                                  GValue     *value,
                                  GParamSpec *pspec)
{
  ShellBreakManager *self = SHELL_BREAK_MANAGER (object);

  switch (prop_id)
    {
    case PROP_STATE:
      g_value_set_enum (value, self->state);
      break;
    case PROP_LAST_BREAK_END_TIME:
      g_value_set_uint64 (value, (guint64) shell_break_manager_get_last_break_end_time (self));
      break;
    case PROP_NEXT_BREAK_DUE_TIME:
      g_value_set_uint64 (value, (guint64) shell_break_manager_get_next_break_due_time (self));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_break_manager_class_init (ShellBreakManagerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_break_manager_dispose;
  object_class->get_property = shell_break_manager_get_property;

  props[PROP_STATE] =
    g_param_spec_enum ("state", NULL, NULL,
                       SHELL_TYPE_BREAK_STATE, SHELL_BREAK_STATE_DISABLED,
                       G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_LAST_BREAK_END_TIME] =
    g_param_spec_uint64 ("last-break-end-time", NULL, NULL,
                         0, G_MAXUINT64, 0,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_NEXT_BREAK_DUE_TIME] =
    g_param_spec_uint64 ("next-break-due-time", NULL, NULL,
                         0, G_MAXUINT64, 0,
                         G_PARAM_READABLE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);

  signals[BREAK_DUE] =
    g_signal_new ("break-due", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[BREAK_FINISHED] =
    g_signal_new ("break-finished", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[TAKE_BREAK] =
    g_signal_new ("take-break", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_break_manager_init (ShellBreakManager *self)
{
  self->break_types = g_ptr_array_new_with_free_func ((GDestroyNotify) break_type_free);
  self->state = SHELL_BREAK_STATE_DISABLED;
}

ShellBreakManager *
shell_break_manager_new_full (const ShellScreenTimeClock *clock,
                              gpointer                    clock_data)
{
  ShellBreakManager *self = g_object_new (SHELL_TYPE_BREAK_MANAGER, NULL);

  self->clock = clock;
  self->clock_data = clock_data;

  self->settings = g_settings_new ("org.gnome.desktop.break-reminders");
  g_signal_connect_swapped (self->settings, "changed",
                            G_CALLBACK (update_settings), self);

  update_settings (self);
  return self;
}

/**
 * shell_break_manager_new:
 *
 * Returns: (transfer full): a new break manager tracking the session
 */
ShellBreakManager *
shell_break_manager_new (void)
{
  return shell_break_manager_new_full (shell_screen_time_clock_get_default (), NULL);
}

ShellBreakState
shell_break_manager_get_state (ShellBreakManager *self)
{
  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), SHELL_BREAK_STATE_DISABLED);

  return self->state;
}

/**
 * shell_break_manager_get_current_break_type:
 * @self: a #ShellBreakManager
 *
 * Returns: (nullable): the type of break due or in progress, or %NULL
 */
const char *
shell_break_manager_get_current_break_type (ShellBreakManager *self)
{
  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), NULL);

  return self->current_break_type;
}

/**
 * shell_break_manager_get_current_break_start_time:
 * @self: a #ShellBreakManager
 *
 * When the break in progress started. If the user was already idle, this
 * falls during the idle stretch, when the break became due.
 *
 * Returns: the start time, or 0 if no break is in progress
 */
double
shell_break_manager_get_current_break_start_time (ShellBreakManager *self)
{
  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), 0);

  if (self->state != SHELL_BREAK_STATE_IN_BREAK)
    return 0;

  return self->current_break_start_time;
}

/**
 * shell_break_manager_get_last_break_end_time:
 * @self: a #ShellBreakManager
 *
 * Returns: when the latest break ended, or 0 during a break or before any
 */
double
shell_break_manager_get_last_break_end_time (ShellBreakManager *self)
{
  double last = 0;

  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), 0);

  if (self->state == SHELL_BREAK_STATE_IN_BREAK)
    return 0;

  for (guint i = 0; i < self->break_types->len; i++)
    last = MAX (last, ((BreakType *) g_ptr_array_index (self->break_types, i))->last_end);

  return last;
}

/**
 * shell_break_manager_get_next_break_due_time:
 * @self: a #ShellBreakManager
 *
 * Returns: when the next break is due (or the due break became due), from
 *   now; 0 if no break types are enabled
 */
double
shell_break_manager_get_next_break_due_time (ShellBreakManager *self)
{
  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), 0);

  return shell_break_manager_get_next_break_due (self, shell_break_manager_get_current_time (self), NULL);
}

static void
times_changed (ShellBreakManager *self,
               double             current_time)
{
  g_object_freeze_notify (G_OBJECT (self));
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_NEXT_BREAK_DUE_TIME]);
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_LAST_BREAK_END_TIME]);
  update_state (self, current_time);
  g_object_thaw_notify (G_OBJECT (self));
}

/**
 * shell_break_manager_delay_break:
 * @self: a #ShellBreakManager
 *
 * Delays the break which is upcoming, due or in progress. Every break type
 * due is delayed, so another one doesn't become due straight away.
 */
void
shell_break_manager_delay_break (ShellBreakManager *self)
{
  double current_time;

  g_return_if_fail (SHELL_IS_BREAK_MANAGER (self));

  if (self->state == SHELL_BREAK_STATE_DISABLED)
    return;

  current_time = shell_break_manager_get_current_time (self);
  g_debug ("BreakManager: Delaying current break");

  for (guint i = 0; i < self->break_types->len; i++)
    {
      BreakType *type = g_ptr_array_index (self->break_types, i);

      if (type->last_end + interval (type) <= current_time)
        type->last_end += g_settings_get_uint (type->settings, "delay-seconds");
    }

  times_changed (self, current_time);
}

/**
 * shell_break_manager_skip_break:
 * @self: a #ShellBreakManager
 *
 * Skips the break which is upcoming, due or in progress, for every break
 * type due.
 */
void
shell_break_manager_skip_break (ShellBreakManager *self)
{
  double current_time;

  g_return_if_fail (SHELL_IS_BREAK_MANAGER (self));

  if (self->state == SHELL_BREAK_STATE_DISABLED)
    return;

  current_time = shell_break_manager_get_current_time (self);
  g_debug ("BreakManager: Skipping current break");

  for (guint i = 0; i < self->break_types->len; i++)
    {
      BreakType *type = g_ptr_array_index (self->break_types, i);

      if (type->last_end + interval (type) <= current_time)
        type->last_end = current_time;
    }

  times_changed (self, current_time);
}

/**
 * shell_break_manager_take_break:
 * @self: a #ShellBreakManager
 *
 * The user wants to take a break now. The manager can't make them idle, but
 * the dispatcher can help (fading or locking the screen).
 */
void
shell_break_manager_take_break (ShellBreakManager *self)
{
  g_return_if_fail (SHELL_IS_BREAK_MANAGER (self));

  g_signal_emit (self, signals[TAKE_BREAK], 0);
}

static gboolean
get_boolean (ShellBreakManager *self,
             const char        *break_type,
             const char        *key)
{
  BreakType *type;

  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), FALSE);

  type = find_break_type (self, break_type);
  return type && g_settings_get_boolean (type->settings, key);
}

/**
 * shell_break_manager_break_type_should_notify:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether reminders for @break_type pop up
 */
gboolean
shell_break_manager_break_type_should_notify (ShellBreakManager *self,
                                              const char        *break_type)
{
  return get_boolean (self, break_type, "notify");
}

/**
 * shell_break_manager_break_type_should_notify_upcoming:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether the user is told before @break_type is due
 */
gboolean
shell_break_manager_break_type_should_notify_upcoming (ShellBreakManager *self,
                                                       const char        *break_type)
{
  return get_boolean (self, break_type, "notify-upcoming");
}

/**
 * shell_break_manager_break_type_should_notify_overdue:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether the user is told when @break_type is overdue
 */
gboolean
shell_break_manager_break_type_should_notify_overdue (ShellBreakManager *self,
                                                      const char        *break_type)
{
  return get_boolean (self, break_type, "notify-overdue");
}

/**
 * shell_break_manager_break_type_should_countdown:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether a countdown shows for the last minute before @break_type
 */
gboolean
shell_break_manager_break_type_should_countdown (ShellBreakManager *self,
                                                 const char        *break_type)
{
  return get_boolean (self, break_type, "countdown");
}

/**
 * shell_break_manager_break_type_should_play_sound:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether @break_type plays sounds
 */
gboolean
shell_break_manager_break_type_should_play_sound (ShellBreakManager *self,
                                                  const char        *break_type)
{
  return get_boolean (self, break_type, "play-sound");
}

/**
 * shell_break_manager_break_type_should_fade_screen:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether the screen fades during @break_type
 */
gboolean
shell_break_manager_break_type_should_fade_screen (ShellBreakManager *self,
                                                   const char        *break_type)
{
  return get_boolean (self, break_type, "fade-screen");
}

/**
 * shell_break_manager_break_type_should_lock_screen:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: whether the screen locks during @break_type
 */
gboolean
shell_break_manager_break_type_should_lock_screen (ShellBreakManager *self,
                                                   const char        *break_type)
{
  return get_boolean (self, break_type, "lock-screen");
}

/**
 * shell_break_manager_get_duration_for_break_type:
 * @self: a #ShellBreakManager
 * @break_type: (nullable): a break type
 *
 * Returns: how long @break_type lasts, in seconds, or 0 if it isn't enabled
 */
guint
shell_break_manager_get_duration_for_break_type (ShellBreakManager *self,
                                                 const char        *break_type)
{
  BreakType *type;

  g_return_val_if_fail (SHELL_IS_BREAK_MANAGER (self), 0);

  type = find_break_type (self, break_type);
  return type ? duration (type) : 0;
}
