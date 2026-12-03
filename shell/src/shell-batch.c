/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Holds and batches: sequencing for the login screen's animations, so
 * one step (fade out the user list, wait for the timed-login countdown,
 * ...) can wait for the previous one. Replaces js/gdm/batch.js.
 */

#include "config.h"

#include "shell-batch.h"

struct _ShellHold
{
  GObject parent_instance;
  int acquisitions;
};

G_DEFINE_FINAL_TYPE (ShellHold, shell_hold, G_TYPE_OBJECT)

enum { RELEASE, N_SIGNALS };
static guint signals[N_SIGNALS];

static void
shell_hold_class_init (ShellHoldClass *klass)
{
  signals[RELEASE] =
    g_signal_new ("release", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
shell_hold_init (ShellHold *self)
{
  self->acquisitions = 1;
}

/**
 * shell_hold_new:
 *
 * Returns: (transfer full): a hold, acquired once
 */
ShellHold *
shell_hold_new (void)
{
  return g_object_new (SHELL_TYPE_HOLD, NULL);
}

void
shell_hold_acquire (ShellHold *self)
{
  g_return_if_fail (self->acquisitions > 0);
  self->acquisitions++;
}

static void
on_other_released (ShellHold *other,
                   ShellHold *self)
{
  g_signal_handlers_disconnect_by_func (other, on_other_released, self);
  shell_hold_release (self);
  g_object_unref (self);
  g_object_unref (other);
}

/**
 * shell_hold_acquire_until_after:
 * @self: a hold
 * @other: another hold
 *
 * Keeps @self acquired until @other is released.
 */
void
shell_hold_acquire_until_after (ShellHold *self,
                                ShellHold *other)
{
  if (!shell_hold_is_acquired (other))
    return;

  shell_hold_acquire (self);
  g_object_ref (other);
  g_signal_connect (other, "release", G_CALLBACK (on_other_released), g_object_ref (self));
}

void
shell_hold_release (ShellHold *self)
{
  self->acquisitions--;
  if (self->acquisitions == 0)
    g_signal_emit (self, signals[RELEASE], 0);
}

gboolean
shell_hold_is_acquired (ShellHold *self)
{
  return self->acquisitions > 0;
}

/* Batches */

struct _ShellBatch
{
  grefcount ref;
  gboolean concurrent;
  gpointer user_data;
  GArray *tasks;      /* ShellBatchTask */
  guint current;
  ShellHold *hold;
};

static ShellBatch *
batch_new (gboolean              concurrent,
           gpointer              user_data,
           const ShellBatchTask *tasks,
           guint                 n_tasks)
{
  ShellBatch *batch = g_new0 (ShellBatch, 1);

  g_ref_count_init (&batch->ref);
  batch->concurrent = concurrent;
  batch->user_data = user_data;
  batch->tasks = g_array_new (FALSE, FALSE, sizeof (ShellBatchTask));
  g_array_append_vals (batch->tasks, tasks, n_tasks);
  return batch;
}

/**
 * shell_batch_new_consecutive: (skip)
 */
ShellBatch *
shell_batch_new_consecutive (gpointer              user_data,
                             const ShellBatchTask *tasks,
                             guint                 n_tasks)
{
  return batch_new (FALSE, user_data, tasks, n_tasks);
}

/**
 * shell_batch_new_concurrent: (skip)
 */
ShellBatch *
shell_batch_new_concurrent (gpointer              user_data,
                            const ShellBatchTask *tasks,
                            guint                 n_tasks)
{
  return batch_new (TRUE, user_data, tasks, n_tasks);
}

ShellBatch *
shell_batch_ref (ShellBatch *batch)
{
  g_ref_count_inc (&batch->ref);
  return batch;
}

void
shell_batch_unref (ShellBatch *batch)
{
  if (!g_ref_count_dec (&batch->ref))
    return;

  g_array_unref (batch->tasks);
  g_clear_object (&batch->hold);
  g_free (batch);
}

static void process (ShellBatch *batch);

static void
next_task (ShellBatch *batch)
{
  batch->current++;

  /* When every task is done, let anyone waiting on the batch go on */
  if (batch->current >= batch->tasks->len)
    {
      shell_hold_release (batch->hold);
      return;
    }
  process (batch);
}

static void
on_task_released (ShellHold  *hold,
                  ShellBatch *batch)
{
  g_signal_handlers_disconnect_by_func (hold, on_task_released, batch);
  next_task (batch);
  shell_batch_unref (batch);
  g_object_unref (hold);
}

static void
process (ShellBatch *batch)
{
  ShellBatchTask task = g_array_index (batch->tasks, ShellBatchTask, batch->current);
  g_autoptr (ShellHold) hold = task (batch->user_data);

  if (batch->concurrent)
    {
      /* Fire off the next one whatever this one does, so they all run at once */
      if (hold)
        shell_hold_acquire_until_after (batch->hold, hold);
      next_task (batch);
      return;
    }

  if (hold && shell_hold_is_acquired (hold))
    {
      /* This task holds the batch up; wait for it */
      g_signal_connect (g_object_ref (hold), "release", G_CALLBACK (on_task_released),
                        shell_batch_ref (batch));
      return;
    }
  next_task (batch);
}

/**
 * shell_batch_run: (skip)
 * @batch: a batch
 *
 * Returns: (transfer none): a hold released once every task finished
 */
ShellHold *
shell_batch_run (ShellBatch *batch)
{
  g_autoptr (ShellBatch) keep = shell_batch_ref (batch);

  g_clear_object (&batch->hold);
  batch->hold = shell_hold_new ();
  batch->current = 0;

  if (batch->tasks->len == 0)
    shell_hold_release (batch->hold);
  else
    process (batch);

  return batch->hold;
}

/**
 * shell_batch_cancel: (skip)
 * @batch: a batch
 *
 * Drops the tasks after the one running now.
 */
void
shell_batch_cancel (ShellBatch *batch)
{
  if (batch->current + 1 < batch->tasks->len)
    g_array_set_size (batch->tasks, batch->current + 1);
}
