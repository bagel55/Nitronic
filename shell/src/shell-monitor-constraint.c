/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ShellMonitorConstraint: sizes and places an actor to cover one monitor (the
 * primary, or by index), optionally only its work area. Follows monitor and
 * work area changes. Replaces Layout.MonitorConstraint in js/ui/layout.js.
 */

#include "config.h"

#include <meta/display.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <meta/meta-workspace-manager.h>
#include <meta/workspace.h>

#include "shell-global.h"
#include "shell-monitor-constraint.h"

struct _ShellMonitorConstraint
{
  ClutterConstraint parent_instance;

  gboolean primary;
  int index;
  gboolean work_area;

  ClutterActor *actor;
  gulong monitors_changed_id;
  gulong workareas_changed_id;
};

G_DEFINE_FINAL_TYPE (ShellMonitorConstraint, shell_monitor_constraint, CLUTTER_TYPE_CONSTRAINT)

enum { PROP_0, PROP_PRIMARY, PROP_INDEX, PROP_WORK_AREA, N_PROPS };
static GParamSpec *props[N_PROPS];

static void
relayout (ShellMonitorConstraint *self)
{
  if (self->actor)
    clutter_actor_queue_relayout (self->actor);
}

static void
on_monitors_changed (gpointer instance, ShellMonitorConstraint *self)
{
  relayout (self);
}

static void
on_workareas_changed (gpointer instance, ShellMonitorConstraint *self)
{
  if (self->work_area)
    relayout (self);
}

static void
shell_monitor_constraint_set_actor (ClutterActorMeta *meta, ClutterActor *actor)
{
  ShellMonitorConstraint *self = SHELL_MONITOR_CONSTRAINT (meta);
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  MetaMonitorManager *mm = meta_backend_get_monitor_manager (shell_global_get_backend (global));

  if (actor && !self->monitors_changed_id)
    {
      self->monitors_changed_id = g_signal_connect (mm, "monitors-changed",
                                                    G_CALLBACK (on_monitors_changed), self);
      self->workareas_changed_id = g_signal_connect (display, "workareas-changed",
                                                     G_CALLBACK (on_workareas_changed), self);
    }
  else if (!actor)
    {
      g_clear_signal_handler (&self->monitors_changed_id, mm);
      g_clear_signal_handler (&self->workareas_changed_id, display);
    }
  self->actor = actor;

  CLUTTER_ACTOR_META_CLASS (shell_monitor_constraint_parent_class)->set_actor (meta, actor);
}

static void
shell_monitor_constraint_update_allocation (ClutterConstraint *constraint,
                                            ClutterActor      *actor,
                                            ClutterActorBox   *box)
{
  ShellMonitorConstraint *self = SHELL_MONITOR_CONSTRAINT (constraint);
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  int n_monitors = meta_display_get_n_monitors (display);
  int index;
  MtkRectangle rect;

  if (!self->primary && self->index < 0)
    return;
  if (n_monitors <= 0)
    return;

  if (self->primary)
    index = meta_display_get_primary_monitor (display);
  else
    index = MIN (self->index, n_monitors - 1);
  if (index < 0)
    return;

  if (self->work_area)
    {
      MetaWorkspaceManager *wm = shell_global_get_workspace_manager (global);
      MetaWorkspace *ws = meta_workspace_manager_get_workspace_by_index (wm, 0);
      meta_workspace_get_work_area_for_monitor (ws, index, &rect);
    }
  else
    {
      meta_display_get_monitor_geometry (display, index, &rect);
    }

  clutter_actor_box_init_rect (box, rect.x, rect.y, rect.width, rect.height);
}

static void
shell_monitor_constraint_set_property (GObject *object, guint prop_id, const GValue *value, GParamSpec *pspec)
{
  ShellMonitorConstraint *self = SHELL_MONITOR_CONSTRAINT (object);

  switch (prop_id)
    {
    case PROP_PRIMARY:
      if (g_value_get_boolean (value))
        self->index = -1;
      self->primary = g_value_get_boolean (value);
      relayout (self);
      g_object_notify_by_pspec (object, pspec);
      break;
    case PROP_INDEX:
      self->primary = FALSE;
      self->index = g_value_get_int (value);
      relayout (self);
      g_object_notify_by_pspec (object, pspec);
      break;
    case PROP_WORK_AREA:
      if (self->work_area == g_value_get_boolean (value))
        return;
      self->work_area = g_value_get_boolean (value);
      relayout (self);
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_monitor_constraint_get_property (GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
  ShellMonitorConstraint *self = SHELL_MONITOR_CONSTRAINT (object);

  switch (prop_id)
    {
    case PROP_PRIMARY:
      g_value_set_boolean (value, self->primary);
      break;
    case PROP_INDEX:
      g_value_set_int (value, self->index);
      break;
    case PROP_WORK_AREA:
      g_value_set_boolean (value, self->work_area);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
shell_monitor_constraint_class_init (ShellMonitorConstraintClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->set_property = shell_monitor_constraint_set_property;
  object_class->get_property = shell_monitor_constraint_get_property;
  CLUTTER_ACTOR_META_CLASS (klass)->set_actor = shell_monitor_constraint_set_actor;
  CLUTTER_CONSTRAINT_CLASS (klass)->update_allocation = shell_monitor_constraint_update_allocation;

  props[PROP_PRIMARY] = g_param_spec_boolean ("primary", NULL, NULL, FALSE,
                                              G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_INDEX] = g_param_spec_int ("index", NULL, NULL, -1, 64, -1,
                                        G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  props[PROP_WORK_AREA] = g_param_spec_boolean ("work-area", NULL, NULL, FALSE,
                                                G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_monitor_constraint_init (ShellMonitorConstraint *self)
{
  self->index = -1;
}

/**
 * shell_monitor_constraint_new:
 *
 * Returns: (transfer full): a new #ShellMonitorConstraint
 */
ClutterConstraint *
shell_monitor_constraint_new (void)
{
  return g_object_new (SHELL_TYPE_MONITOR_CONSTRAINT, NULL);
}
