/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * SECTION:shell-automation
 * @short_description: driving the shell from a test module
 *
 * `nitronic-shell --automation-module=PATH` loads a shared module that
 * drives the shell, for correctness and performance tests. The module
 * exports:
 *
 * - `void nitronic_shell_test_init (void)` (optional): called before the
 *   UI is set up
 * - `gboolean nitronic_shell_test_run (GError **error)`: called once
 *   startup is complete; a test reads like a script, letting the shell run
 *   with shell_automation_sleep() and shell_automation_wait_leisure()
 * - `void nitronic_shell_test_event (gint64 time, const char *name, const GValue *arg)`
 *   (optional): called for each performance log event after the run
 * - `gboolean nitronic_shell_test_finish (GError **error)` (optional): called
 *   after the events, to check what they showed
 *
 * A run or finish that fails makes the shell exit with an error. Metrics set
 * with shell_automation_set_metric() go to the file in `SHELL_PERF_OUTPUT`, or
 * to standard output.
 */

typedef void     (*ShellTestInitFunc)   (void);
typedef gboolean (*ShellTestRunFunc)    (GError **error);
typedef void     (*ShellTestEventFunc)  (gint64        time,
                                         const char   *name,
                                         const GValue *arg);
typedef gboolean (*ShellTestFinishFunc) (GError **error);

typedef gboolean (*ShellAutomationCondition) (gpointer user_data);

void     shell_automation_sleep              (guint                    milliseconds);
void     shell_automation_wait_leisure       (void);
gboolean shell_automation_wait_for           (ShellAutomationCondition condition,
                                              gpointer                 user_data,
                                              guint                    timeout_ms);
gboolean shell_automation_wait_signal        (gpointer                 instance,
                                              const char              *detailed_signal,
                                              guint                    timeout_ms);

void     shell_automation_create_test_window (int                      width,
                                              int                      height,
                                              gboolean                 alpha,
                                              gboolean                 maximized,
                                              gboolean                 redraws,
                                              gboolean                 text_input);
void     shell_automation_create_test_child_window (int                width,
                                                    int                height,
                                                    gboolean           modal);
void     shell_automation_wait_test_windows  (void);
void     shell_automation_destroy_test_windows (void);
void     shell_automation_disable_helper_auto_exit (void);

void     shell_automation_define_event       (const char              *name,
                                              const char              *description);
void     shell_automation_event              (const char              *name);
void     shell_automation_collect_statistics (void);
void     shell_automation_set_metric         (const char              *name,
                                              const char              *description,
                                              const char              *units,
                                              double                   value);

G_END_DECLS
