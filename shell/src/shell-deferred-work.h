/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <clutter/clutter.h>

G_BEGIN_DECLS

typedef void (*ShellDeferredWorkFunc) (gpointer user_data);

guint shell_deferred_work_add   (ClutterActor          *actor,
                                 ShellDeferredWorkFunc  func,
                                 gpointer               user_data);
void  shell_deferred_work_queue (guint                  work_id);

G_END_DECLS
