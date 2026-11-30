/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shared bits of the shell's test modules (see shell-automation.h). */
#pragma once

#include <gio/gio.h>

#include "shell-automation.h"

#define TEST_ERROR (g_quark_from_static_string ("nitronic-shell-test-error"))

#define test_fail(error, ...) \
  (g_set_error ((error), TEST_ERROR, 0, __VA_ARGS__), FALSE)

/* Fails the test with @desc unless @a equals @b. */
#define test_expect_equal(error, a, b, desc) \
  G_STMT_START { \
    long long _a = (a), _b = (b); \
    if (_a != _b) \
      return test_fail ((error), "%s %lld does not match %lld", (desc), _a, _b); \
  } G_STMT_END
