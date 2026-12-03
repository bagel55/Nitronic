/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

/**
 * ShellBreakState:
 * @SHELL_BREAK_STATE_DISABLED: break reminders are disabled
 * @SHELL_BREAK_STATE_ACTIVE: break reminders are enabled, the user is active
 *   and no break is needed yet
 * @SHELL_BREAK_STATE_IDLE: the user is idle, but no break is needed
 * @SHELL_BREAK_STATE_IN_BREAK: a break is needed and the user is taking it
 * @SHELL_BREAK_STATE_BREAK_DUE: a break is needed but the user is still active
 *
 * The state of a #ShellBreakManager. The values are public API: they are
 * exported over D-Bus by the screen time interface.
 */
typedef enum
{
  SHELL_BREAK_STATE_DISABLED = 0,
  SHELL_BREAK_STATE_ACTIVE = 1,
  SHELL_BREAK_STATE_IDLE = 2,
  SHELL_BREAK_STATE_IN_BREAK = 3,
  SHELL_BREAK_STATE_BREAK_DUE = 4,
} ShellBreakState;

/* Shortest stretch of inactivity which counts as (part of) a break. */
#define SHELL_BREAK_MIN_LENGTH_SECONDS 10

#define SHELL_TYPE_BREAK_MANAGER (shell_break_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellBreakManager, shell_break_manager, SHELL, BREAK_MANAGER, GObject)

ShellBreakManager *shell_break_manager_new                       (void);

ShellBreakState    shell_break_manager_get_state                 (ShellBreakManager *self);
const char        *shell_break_manager_get_current_break_type    (ShellBreakManager *self);
double             shell_break_manager_get_current_break_start_time (ShellBreakManager *self);
double             shell_break_manager_get_last_break_end_time   (ShellBreakManager *self);
double             shell_break_manager_get_next_break_due_time   (ShellBreakManager *self);
double             shell_break_manager_get_current_time          (ShellBreakManager *self);
double             shell_break_manager_get_next_break_due        (ShellBreakManager *self,
                                                                  double             from_time,
                                                                  const char       **break_type);

void               shell_break_manager_delay_break               (ShellBreakManager *self);
void               shell_break_manager_skip_break                (ShellBreakManager *self);
void               shell_break_manager_take_break                (ShellBreakManager *self);

gboolean           shell_break_manager_break_type_should_notify          (ShellBreakManager *self,
                                                                          const char        *break_type);
gboolean           shell_break_manager_break_type_should_notify_upcoming (ShellBreakManager *self,
                                                                          const char        *break_type);
gboolean           shell_break_manager_break_type_should_notify_overdue  (ShellBreakManager *self,
                                                                          const char        *break_type);
gboolean           shell_break_manager_break_type_should_countdown       (ShellBreakManager *self,
                                                                          const char        *break_type);
gboolean           shell_break_manager_break_type_should_play_sound      (ShellBreakManager *self,
                                                                          const char        *break_type);
gboolean           shell_break_manager_break_type_should_fade_screen     (ShellBreakManager *self,
                                                                          const char        *break_type);
gboolean           shell_break_manager_break_type_should_lock_screen     (ShellBreakManager *self,
                                                                          const char        *break_type);
guint              shell_break_manager_get_duration_for_break_type       (ShellBreakManager *self,
                                                                          const char        *break_type);

G_END_DECLS
