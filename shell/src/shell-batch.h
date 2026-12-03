/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

/* A hold keeps a batch from moving on until it is released */
#define SHELL_TYPE_HOLD (shell_hold_get_type ())
G_DECLARE_FINAL_TYPE (ShellHold, shell_hold, SHELL, HOLD, GObject)

ShellHold *shell_hold_new                (void);
void       shell_hold_acquire            (ShellHold *self);
void       shell_hold_acquire_until_after (ShellHold *self,
                                          ShellHold *other);
void       shell_hold_release            (ShellHold *self);
gboolean   shell_hold_is_acquired        (ShellHold *self);

/**
 * ShellBatchTask:
 * @user_data: the batch's user data
 *
 * One step of a batch.
 *
 * Returns: (transfer full) (nullable): a hold the batch waits on, or %NULL
 */
typedef ShellHold *(*ShellBatchTask) (gpointer user_data);

/* Runs tasks one after the other (consecutive) or all at once
 * (concurrent); the returned hold is released when they are all done */
typedef struct _ShellBatch ShellBatch;

ShellBatch *shell_batch_new_consecutive (gpointer              user_data,
                                         const ShellBatchTask *tasks,
                                         guint                 n_tasks);
ShellBatch *shell_batch_new_concurrent  (gpointer              user_data,
                                         const ShellBatchTask *tasks,
                                         guint                 n_tasks);
ShellHold  *shell_batch_run             (ShellBatch *batch);
void        shell_batch_cancel          (ShellBatch *batch);
ShellBatch *shell_batch_ref             (ShellBatch *batch);
void        shell_batch_unref           (ShellBatch *batch);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (ShellBatch, shell_batch_unref)

G_END_DECLS
