/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Starts the shell and does nothing. */
#include "test-util.h"

G_MODULE_EXPORT gboolean
nitronic_shell_test_run (GError **error)
{
  return TRUE;
}
