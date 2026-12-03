/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

/**
 * ShellTimeLimitsState:
 * @SHELL_TIME_LIMITS_STATE_DISABLED: screen time history is disabled
 * @SHELL_TIME_LIMITS_STATE_ACTIVE: screen time history is recorded, but limits
 *   are disabled or the limit has not been reached yet
 * @SHELL_TIME_LIMITS_STATE_LIMIT_REACHED: the limit has been reached
 *
 * The state of a #ShellTimeLimitsManager.
 */
typedef enum
{
  SHELL_TIME_LIMITS_STATE_DISABLED = 0,
  SHELL_TIME_LIMITS_STATE_ACTIVE = 1,
  SHELL_TIME_LIMITS_STATE_LIMIT_REACHED = 2,
} ShellTimeLimitsState;

/* How long screen time history is kept */
#define SHELL_TIME_LIMITS_HISTORY_THRESHOLD_SECONDS (14 * 7 * 24 * 60 * 60)

#define SHELL_TYPE_TIME_LIMITS_MANAGER (shell_time_limits_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellTimeLimitsManager, shell_time_limits_manager, SHELL, TIME_LIMITS_MANAGER, GObject)

ShellTimeLimitsManager *shell_time_limits_manager_new  (void);

ShellTimeLimitsState shell_time_limits_manager_get_state               (ShellTimeLimitsManager *self);
guint64              shell_time_limits_manager_get_daily_limit_time    (ShellTimeLimitsManager *self);
gboolean             shell_time_limits_manager_get_daily_limit_enabled (ShellTimeLimitsManager *self);
gboolean             shell_time_limits_manager_get_grayscale_enabled   (ShellTimeLimitsManager *self);
gboolean             shell_time_limits_manager_get_should_lock_session (ShellTimeLimitsManager *self);
gboolean             shell_time_limits_manager_get_parental_controls_session_limits_enabled (ShellTimeLimitsManager *self);
gint64               shell_time_limits_manager_get_current_time        (ShellTimeLimitsManager *self);

void                 shell_time_limits_manager_shutdown                (ShellTimeLimitsManager *self);

G_END_DECLS
