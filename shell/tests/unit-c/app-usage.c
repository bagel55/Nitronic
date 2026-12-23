/* SPDX-License-Identifier: GPL-2.0-or-later */
/* App usage's credit as the session goes idle: the focus counts up to the
 * last input and a 30 s transition, never the idle minutes after it, and
 * never less than what was used before the break. */
#include "config.h"

#include "shell-app-usage-private.h"

static void
test_credited_end (void)
{
  const long start = 1000000;

  /* Two hours focused, idle after five minutes without input: credited up
   * to the last input and 30 s, not 30 s from the focus's start */
  g_assert_cmpint (_shell_app_usage_credited_end (start, start + 7200, 300), ==, start + 6900 + 30);
  /* Focused after the last input (a window raised by itself): only the
   * transition from the focus's start */
  g_assert_cmpint (_shell_app_usage_credited_end (start, start + 300, 600), ==, start + 30);
  /* Input just before going idle: never past now */
  g_assert_cmpint (_shell_app_usage_credited_end (start, start + 100, 10), ==, start + 100);
  /* A clock that went back: never before the focus's start */
  g_assert_cmpint (_shell_app_usage_credited_end (start, start - 50, 0), ==, start);
}

int
main (int    argc,
      char **argv)
{
  g_test_init (&argc, &argv, NULL);

  g_test_add_func ("/app-usage/credited-end", test_credited_end);

  return g_test_run ();
}
