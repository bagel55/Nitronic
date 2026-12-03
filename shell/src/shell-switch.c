/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * An on/off switch: click to toggle or drag the handle; on and off icons
 * when org.gnome.desktop.a11y.interface show-status-shapes is on.
 * Replaces Switch in js/ui/popupMenu.js.
 */

#include "config.h"

#include <gio/gio.h>

#include "shell-ease.h"
#include "shell-switch.h"

struct _ShellSwitch
{
  StWidget parent_instance;

  gboolean state;
  ClutterActor *on_icon, *off_icon, *handle;
  ClutterConstraint *handle_align;
  ClutterAction *pan;
  ClutterGrab *grab;
  float initial_grab_x;
  GSettings *a11y_settings;
};

G_DEFINE_FINAL_TYPE (ShellSwitch, shell_switch, ST_TYPE_WIDGET)

enum { PROP_0, PROP_STATE, N_PROPS };
static GParamSpec *props[N_PROPS];

gboolean
shell_switch_get_state (ShellSwitch *self)
{
  return self->state;
}

void
shell_switch_set_state (ShellSwitch *self, gboolean state)
{
  g_auto (GValue) v = G_VALUE_INIT;
  guint duration = 0;

  /* get_theme_node() while unmapped is an error */
  if (clutter_actor_is_mapped (self->handle))
    duration = st_theme_node_get_transition_duration (st_widget_get_theme_node (ST_WIDGET (self->handle)));

  if (state)
    st_widget_add_style_pseudo_class (ST_WIDGET (self), "checked");
  else
    st_widget_remove_style_pseudo_class (ST_WIDGET (self), "checked");

  g_value_init (&v, G_TYPE_FLOAT);
  g_value_set_float (&v, state ? 1.0 : 0.0);
  shell_ease_property (self->handle, "@constraints.align.factor", &v, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);

  if (self->state != !!state)
    {
      self->state = !!state;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_STATE]);
    }
}

void
shell_switch_toggle (ShellSwitch *self)
{
  shell_switch_set_state (self, !self->state);
}

static void
on_drag_start (ClutterPanGesture *pan, ShellSwitch *self)
{
  graphene_point_t coords;
  ClutterActor *stage = clutter_actor_get_stage (CLUTTER_ACTOR (self));

  clutter_pan_gesture_get_centroid_abs (pan, &coords);
  self->initial_grab_x = coords.x;
  if (stage)
    self->grab = clutter_stage_grab (CLUTTER_STAGE (stage), CLUTTER_ACTOR (self));
}

static void
on_drag_update (ClutterPanGesture *pan, ShellSwitch *self)
{
  graphene_point_t coords;
  float range = clutter_actor_get_width (CLUTTER_ACTOR (self)) - clutter_actor_get_width (self->handle);
  float factor;

  if (range <= 0)
    return;
  clutter_pan_gesture_get_centroid_abs (pan, &coords);
  factor = (coords.x - self->initial_grab_x) / range + (self->state ? 1.0 : 0.0);
  clutter_align_constraint_set_factor (CLUTTER_ALIGN_CONSTRAINT (self->handle_align), CLAMP (factor, 0, 1));
}

static void
on_drag_end (ClutterPanGesture *pan, ShellSwitch *self)
{
  graphene_vec2_t delta;

  if (self->grab)
    {
      clutter_grab_dismiss (self->grab);
      g_clear_object (&self->grab);
    }

  clutter_pan_gesture_get_accumulated_delta (pan, &delta);
  if (graphene_vec2_get_x (&delta) > 0)
    shell_switch_set_state (self, clutter_align_constraint_get_factor (CLUTTER_ALIGN_CONSTRAINT (self->handle_align)) > 0.5);
  else
    shell_switch_toggle (self);
}

static void
update_icon_opacity (ShellSwitch *self)
{
  guint8 opacity = g_settings_get_boolean (self->a11y_settings, "show-status-shapes") ? 255 : 0;

  clutter_actor_set_opacity (self->on_icon, opacity);
  clutter_actor_set_opacity (self->off_icon, opacity);
}

static ClutterActor *
state_icon (const char *name)
{
  return g_object_new (ST_TYPE_ICON,
                       "icon-name", name,
                       "x-expand", TRUE,
                       "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                       NULL);
}

static void
shell_switch_dispose (GObject *object)
{
  ShellSwitch *self = SHELL_SWITCH (object);

  if (self->grab)
    {
      clutter_grab_dismiss (self->grab);
      g_clear_object (&self->grab);
    }
  g_clear_object (&self->a11y_settings);

  G_OBJECT_CLASS (shell_switch_parent_class)->dispose (object);
}

static void
shell_switch_set_property (GObject *object, guint id, const GValue *value, GParamSpec *pspec)
{
  if (id == PROP_STATE)
    shell_switch_set_state (SHELL_SWITCH (object), g_value_get_boolean (value));
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
shell_switch_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec)
{
  if (id == PROP_STATE)
    g_value_set_boolean (value, SHELL_SWITCH (object)->state);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
shell_switch_class_init (ShellSwitchClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->dispose = shell_switch_dispose;
  object_class->set_property = shell_switch_set_property;
  object_class->get_property = shell_switch_get_property;

  props[PROP_STATE] = g_param_spec_boolean ("state", NULL, NULL, FALSE,
                                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, N_PROPS, props);
}

static void
shell_switch_init (ShellSwitch *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *box;

  st_widget_add_style_class_name (ST_WIDGET (self), "toggle-switch");
  clutter_actor_set_accessible_role (actor, ATK_ROLE_CHECK_BOX);
  clutter_actor_set_y_align (actor, CLUTTER_ACTOR_ALIGN_CENTER);
  st_widget_set_track_hover (ST_WIDGET (self), TRUE);
  clutter_actor_set_reactive (actor, TRUE);

  box = g_object_new (ST_TYPE_BOX_LAYOUT, "x-expand", TRUE, "y-expand", TRUE, NULL);
  clutter_actor_add_constraint (box, clutter_bind_constraint_new (actor, CLUTTER_BIND_SIZE, 0));
  clutter_actor_add_child (actor, box);

  self->on_icon = state_icon ("switch-on-symbolic");
  clutter_actor_add_child (box, self->on_icon);
  self->off_icon = state_icon ("switch-off-symbolic");
  clutter_actor_add_child (box, self->off_icon);

  self->handle = g_object_new (ST_TYPE_WIDGET, "style-class", "handle",
                               "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_constraint (self->handle, clutter_bind_constraint_new (actor, CLUTTER_BIND_HEIGHT, 0));
  g_object_bind_property (self, "reactive", self->handle, "reactive", G_BINDING_SYNC_CREATE);

  self->handle_align = clutter_align_constraint_new (actor, CLUTTER_ALIGN_X_AXIS, 0);
  clutter_actor_add_constraint_with_name (self->handle, "align", self->handle_align);
  clutter_actor_add_child (actor, self->handle);

  self->pan = clutter_pan_gesture_new ();
  clutter_pan_gesture_set_begin_threshold (CLUTTER_PAN_GESTURE (self->pan), 0);
  g_signal_connect (self->pan, "recognize", G_CALLBACK (on_drag_start), self);
  g_signal_connect (self->pan, "pan-update", G_CALLBACK (on_drag_update), self);
  g_signal_connect (self->pan, "end", G_CALLBACK (on_drag_end), self);
  clutter_actor_add_action (self->handle, self->pan);

  self->a11y_settings = g_settings_new ("org.gnome.desktop.a11y.interface");
  g_signal_connect_object (self->a11y_settings, "changed::show-status-shapes",
                           G_CALLBACK (update_icon_opacity), self, G_CONNECT_SWAPPED);
  update_icon_opacity (self);
}

/**
 * shell_switch_new:
 * @state: on or off
 *
 * Returns: a new switch
 */
ShellSwitch *
shell_switch_new (gboolean state)
{
  ShellSwitch *self = g_object_new (SHELL_TYPE_SWITCH, NULL);

  shell_switch_set_state (self, state);
  return self;
}
