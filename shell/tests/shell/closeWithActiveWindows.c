/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tests that the shell exits cleanly with a window open. */
#include "shell-global.h"
#include "shell-overview.h"
#include "test-util.h"

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  ClutterBackend *backend = clutter_context_get_backend (
    clutter_actor_get_context (CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()))));
  ClutterSeat *seat = clutter_backend_get_default_seat (backend);
  g_autoptr (ClutterVirtualInputDevice) virtual_device = NULL;

  /* created windows stay visible during exit */
  shell_automation_disable_helper_auto_exit ();

  virtual_device = clutter_seat_create_virtual_device (seat, CLUTTER_KEYBOARD_DEVICE);

  shell_overview_hide (shell_overview_get_default ());
  shell_automation_wait_leisure ();
  shell_automation_sleep (1000);

  shell_automation_create_test_window (640, 480, FALSE, FALSE, FALSE, TRUE);

  shell_automation_wait_test_windows ();
  shell_automation_wait_leisure ();
  shell_automation_sleep (1000);

  /* The device stays until the shell exits, as in a session, where its
   * owners go at the shutdown notification or with the stage: the global
   * itself outlives the backend */
  g_signal_connect_swapped (shell_global_get (), "shutdown",
                            G_CALLBACK (g_object_unref),
                            g_steal_pointer (&virtual_device));
  return TRUE;
}
