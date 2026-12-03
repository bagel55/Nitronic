/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The waste check's startup window (nix/tests/waste.nix): waste-counters
 * counts from the shell's first line (WASTE_FROM_START) until leisure; this
 * closes the window there, with the libraries mapped by then. The check runs
 * the shell under strace for the files it opened. */
#include "test-util.h"
#include "waste-counters.h"

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  shell_automation_wait_leisure ();
  waste_set ("libraries_mapped", waste_count_libraries ());
  waste_end ("startup");
  return TRUE;
}
