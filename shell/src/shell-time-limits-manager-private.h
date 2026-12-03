/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-time-limits-manager.h"
#include "shell-screen-time-clock.h"

G_BEGIN_DECLS

/* What the time limits manager needs from the rest of the system: logind for
 * the user's state, sleep and the sleep inhibitor, parental controls and the
 * malcontent timer daemon. The default talks to the real services; unit tests
 * pass their own. A backend tells the manager about changes by calling the
 * shell_time_limits_manager_*_changed() functions below. */
typedef struct
{
  /* Called once at construction; the backend keeps @manager (unowned) to report changes */
  void      (*attach)                     (gpointer                data,
                                           ShellTimeLimitsManager *manager);
  /* Called once at finalization; frees @data */
  void      (*detach)                     (gpointer                data);

  gboolean  (*session_limits_enabled)     (gpointer                data);
  /* logind's user State is "active" and IdleHint is false; TRUE until known */
  gboolean  (*get_user_active)            (gpointer                data);
  gboolean  (*get_preparing_for_sleep)    (gpointer                data);
  /* A delay inhibitor for sleep, so the history is saved before suspending */
  void      (*take_inhibitor)             (gpointer                data);
  void      (*release_inhibitor)          (gpointer                data);

  /* org.freedesktop.MalcontentTimer1.Child.RecordUsage (a(ttss)) */
  void      (*record_usage)               (gpointer                data,
                                           GVariant               *entries,
                                           GCancellable           *cancellable,
                                           GAsyncReadyCallback     callback,
                                           gpointer                user_data);
  gboolean  (*record_usage_finish)        (gpointer                data,
                                           GAsyncResult           *result,
                                           GError                **error);
  /* org.freedesktop.MalcontentTimer1.Child.GetEstimatedTimes ("login-session"),
   * returning the reply tuple (ta{s(btttt)}) */
  void      (*get_estimated_times)        (gpointer                data,
                                           GCancellable           *cancellable,
                                           GAsyncReadyCallback     callback,
                                           gpointer                user_data);
  GVariant *(*get_estimated_times_finish) (gpointer                data,
                                           GAsyncResult           *result,
                                           GError                **error);
} ShellTimeLimitsBackend;

ShellTimeLimitsManager *shell_time_limits_manager_new_full (const ShellScreenTimeClock   *clock,
                                                            gpointer                      clock_data,
                                                            const ShellTimeLimitsBackend *backend,
                                                            gpointer                      backend_data,
                                                            GSettings                    *settings,
                                                            GFile                        *history_file);

void     shell_time_limits_manager_user_changed            (ShellTimeLimitsManager *self);
void     shell_time_limits_manager_prepare_for_sleep       (ShellTimeLimitsManager *self,
                                                            gboolean                preparing_for_sleep);
void     shell_time_limits_manager_session_limits_changed  (ShellTimeLimitsManager *self);
void     shell_time_limits_manager_estimated_times_changed (ShellTimeLimitsManager *self);

/* Whether reading or writing the history file is still under way */
gboolean shell_time_limits_manager_is_busy                 (ShellTimeLimitsManager *self);

/* The backend talking to logind, parental controls and malcontent-timerd */
const ShellTimeLimitsBackend *shell_time_limits_system_backend (void);
gpointer                      shell_time_limits_system_backend_data_new (void);

G_END_DECLS
