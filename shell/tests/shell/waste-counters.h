/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The counters the waste check's preload (waste-counters.c) keeps inside the
 * shell, for the waste modules to window. */
#pragma once

#include <glib.h>

/* Starts counting a window named @name (counters reset). */
void waste_begin (const char *name);
/* Stops counting and writes the window's counts to $WASTE_OUT/@name.json,
 * with the extras set since the window began. */
void waste_end (const char *name);
/* Sets an extra count (frames drawn, libraries mapped) for the window's file. */
void waste_set (const char *key, gint64 value);
/* Marks a point in an strace log and on the buses, without counting. */
void waste_mark (const char *name);
/* Shared libraries mapped into the shell now. */
gint64 waste_count_libraries (void);
/* A no-op where the startup window opens (WASTE_FROM_START), for bpftrace. */
void waste_startup_begin (void);
