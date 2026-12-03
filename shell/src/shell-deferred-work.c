/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Work for an actor that isn't always visible (everything in the overview,
 * say): it runs before the next redraw while the actor is mapped, otherwise
 * when the actor gets mapped or after a while.
 * Replaces the deferred work in js/ui/main.js.
 */

#include "config.h"

#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-later.h>

#include "shell-deferred-work.h"
#include "shell-global.h"

/* Long enough that the user is likely just reading the screen */
#define DEFERRED_TIMEOUT_SECONDS 20

typedef struct
{
  guint id;
  ClutterActor *actor;   /* weak */
  ShellDeferredWorkFunc func;
  gpointer user_data;
  gboolean queued;
} DeferredWork;

static GHashTable *works;     /* id → DeferredWork */
static GQueue queue;          /* ids, in queuing order */
static GArray *before_redraw; /* ids */
static guint before_redraw_id;
static guint timeout_id;
static guint last_id;

static void
run_work (guint id)
{
  DeferredWork *work = g_hash_table_lookup (works, GUINT_TO_POINTER (id));

  if (!work || !work->queued)
    return;

  g_queue_remove (&queue, GUINT_TO_POINTER (id));
  work->queued = FALSE;
  work->func (work->user_data);

  if (g_queue_is_empty (&queue))
    g_clear_handle_id (&timeout_id, g_source_remove);
}

static void
run_all (gpointer data)
{
  timeout_id = 0;
  while (!g_queue_is_empty (&queue))
    run_work (GPOINTER_TO_UINT (g_queue_peek_head (&queue)));
}

static gboolean
run_before_redraw (gpointer data)
{
  g_autoptr (GArray) ids = before_redraw;

  before_redraw = g_array_new (FALSE, FALSE, sizeof (guint));
  before_redraw_id = 0;

  for (guint i = 0; i < ids->len; i++)
    run_work (g_array_index (ids, guint, i));
  return G_SOURCE_REMOVE;
}

static void
queue_before_redraw (guint id)
{
  g_array_append_val (before_redraw, id);
  if (before_redraw_id == 0)
    {
      MetaDisplay *display = shell_global_get_display (shell_global_get ());
      MetaLaters *laters = meta_compositor_get_laters (meta_display_get_compositor (display));

      before_redraw_id = meta_laters_add (laters, META_LATER_BEFORE_REDRAW,
                                          run_before_redraw, NULL, NULL);
    }
}

static void
on_mapped (ClutterActor *actor,
           GParamSpec   *pspec,
           gpointer      data)
{
  guint id = GPOINTER_TO_UINT (data);
  DeferredWork *work = g_hash_table_lookup (works, data);

  if (work && work->queued && clutter_actor_is_mapped (actor))
    queue_before_redraw (id);
}

static void
on_destroy (ClutterActor *actor,
            gpointer      data)
{
  g_queue_remove (&queue, data);
  g_hash_table_remove (works, data);
}

/**
 * shell_deferred_work_add:
 * @actor: the actor the work is for
 * @func: does the work
 * @user_data: data for @func
 *
 * Sets up the work and queues it, assuming a new actor needs it. The work
 * goes away with @actor.
 *
 * Returns: the work's ID, for shell_deferred_work_queue()
 */
guint
shell_deferred_work_add (ClutterActor          *actor,
                         ShellDeferredWorkFunc  func,
                         gpointer               user_data)
{
  DeferredWork *work;

  if (!works)
    {
      works = g_hash_table_new_full (NULL, NULL, NULL, g_free);
      before_redraw = g_array_new (FALSE, FALSE, sizeof (guint));
    }

  work = g_new0 (DeferredWork, 1);
  work->id = ++last_id;
  work->actor = actor;
  work->func = func;
  work->user_data = user_data;
  g_hash_table_insert (works, GUINT_TO_POINTER (work->id), work);

  g_signal_connect (actor, "notify::mapped", G_CALLBACK (on_mapped),
                    GUINT_TO_POINTER (work->id));
  g_signal_connect (actor, "destroy", G_CALLBACK (on_destroy),
                    GUINT_TO_POINTER (work->id));

  shell_deferred_work_queue (work->id);
  return work->id;
}

/**
 * shell_deferred_work_queue:
 * @work_id: the work
 *
 * Makes sure the work runs on map or timeout, for example because what
 * the actor shows changed.
 */
void
shell_deferred_work_queue (guint work_id)
{
  DeferredWork *work = works ? g_hash_table_lookup (works, GUINT_TO_POINTER (work_id)) : NULL;

  if (!work)
    {
      g_warning ("Invalid deferred work id %u", work_id);
      return;
    }

  if (!work->queued)
    {
      work->queued = TRUE;
      g_queue_push_tail (&queue, GUINT_TO_POINTER (work_id));
    }

  if (clutter_actor_is_mapped (work->actor))
    queue_before_redraw (work_id);
  else if (timeout_id == 0)
    timeout_id = g_timeout_add_seconds_once (DEFERRED_TIMEOUT_SECONDS, run_all, NULL);
}
