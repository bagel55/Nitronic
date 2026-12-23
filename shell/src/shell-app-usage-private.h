/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

long _shell_app_usage_credited_end (long watch_start,
                                    long now,
                                    long idle_seconds,
                                    long idle_delay);

G_END_DECLS
