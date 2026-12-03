/* SPDX-License-Identifier: LGPL-2.0-or-later */
/*
 * Follows the keyboard focus and the text caret in apps through AT-SPI, so
 * the magnifier can follow them. Listeners are only registered while asked
 * for. Replaces js/ui/focusCaretTracker.js.
 */
/*
 * Copyright 2012 Inclusive Design Research Centre, OCAD University.
 */

#include "config.h"

#include <atspi/atspi.h>

#include "shell-focus-caret-tracker.h"

#define CARET_MOVED "object:text-caret-moved"
#define STATE_CHANGED "object:state-changed"

struct _ShellFocusCaretTracker
{
  GObject parent_instance;

  AtspiEventListener *listener;
  gboolean atspi_inited;
  gboolean focus_registered, caret_registered;
};

G_DEFINE_FINAL_TYPE (ShellFocusCaretTracker, shell_focus_caret_tracker, G_TYPE_OBJECT)

enum { FOCUS_CHANGED, CARET_MOVED_SIGNAL, N_SIGNALS };
static guint signals[N_SIGNALS];

static void
on_event (AtspiEvent *event, gpointer data)
{
  ShellFocusCaretTracker *self = data;

  if (g_str_has_prefix (event->type, STATE_CHANGED))
    g_signal_emit (self, signals[FOCUS_CHANGED], 0, event);
  else if (g_str_equal (event->type, CARET_MOVED))
    g_signal_emit (self, signals[CARET_MOVED_SIGNAL], 0, event);
}

static gboolean
init_atspi (ShellFocusCaretTracker *self)
{
  if (!self->atspi_inited && atspi_init () == 0)
    {
      atspi_set_timeout (250, 250);
      self->atspi_inited = TRUE;
    }
  return self->atspi_inited;
}

void
shell_focus_caret_tracker_register_focus (ShellFocusCaretTracker *self)
{
  if (!init_atspi (self) || self->focus_registered)
    return;
  atspi_event_listener_register (self->listener, STATE_CHANGED ":focused", NULL);
  atspi_event_listener_register (self->listener, STATE_CHANGED ":selected", NULL);
  self->focus_registered = TRUE;
}

void
shell_focus_caret_tracker_register_caret (ShellFocusCaretTracker *self)
{
  if (!init_atspi (self) || self->caret_registered)
    return;
  atspi_event_listener_register (self->listener, CARET_MOVED, NULL);
  self->caret_registered = TRUE;
}

void
shell_focus_caret_tracker_deregister_focus (ShellFocusCaretTracker *self)
{
  if (!self->focus_registered)
    return;
  atspi_event_listener_deregister (self->listener, STATE_CHANGED ":focused", NULL);
  atspi_event_listener_deregister (self->listener, STATE_CHANGED ":selected", NULL);
  self->focus_registered = FALSE;
}

void
shell_focus_caret_tracker_deregister_caret (ShellFocusCaretTracker *self)
{
  if (!self->caret_registered)
    return;
  atspi_event_listener_deregister (self->listener, CARET_MOVED, NULL);
  self->caret_registered = FALSE;
}

static void
shell_focus_caret_tracker_dispose (GObject *object)
{
  ShellFocusCaretTracker *self = SHELL_FOCUS_CARET_TRACKER (object);

  if (self->listener)
    {
      shell_focus_caret_tracker_deregister_focus (self);
      shell_focus_caret_tracker_deregister_caret (self);
      g_clear_object (&self->listener);
    }

  G_OBJECT_CLASS (shell_focus_caret_tracker_parent_class)->dispose (object);
}

static void
shell_focus_caret_tracker_class_init (ShellFocusCaretTrackerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_focus_caret_tracker_dispose;

  /**
   * ShellFocusCaretTracker::focus-changed:
   * @event: the AT-SPI state change
   */
  signals[FOCUS_CHANGED] = g_signal_new ("focus-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                         0, NULL, NULL, NULL, G_TYPE_NONE, 1, ATSPI_TYPE_EVENT);
  /**
   * ShellFocusCaretTracker::caret-moved:
   * @event: the AT-SPI caret move
   */
  signals[CARET_MOVED_SIGNAL] = g_signal_new ("caret-moved", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                                              0, NULL, NULL, NULL, G_TYPE_NONE, 1, ATSPI_TYPE_EVENT);
}

static void
shell_focus_caret_tracker_init (ShellFocusCaretTracker *self)
{
  self->listener = atspi_event_listener_new (on_event, self, NULL);
}

/**
 * shell_focus_caret_tracker_new:
 *
 * Returns: (transfer full): a tracker with nothing registered yet
 */
ShellFocusCaretTracker *
shell_focus_caret_tracker_new (void)
{
  return g_object_new (SHELL_TYPE_FOCUS_CARET_TRACKER, NULL);
}
