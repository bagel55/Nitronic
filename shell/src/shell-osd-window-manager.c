/*
 * On-screen displays: the volume/brightness/keyboard-layout pop-ups near the bottom of each
 * monitor. One window per monitor; each shows an icon, an optional label and an optional
 * level bar, fades in, and hides 1.5 s after the last update. Replaces js/ui/osdWindow.js.
 *
 * A level < 0 means "no level bar"; a max_level < 1 means the default maximum (1).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <meta/display.h>
#include <meta/compositor.h>
#include <meta/meta-backend.h>
#include <meta/meta-monitor-manager.h>
#include <st/st.h>

#include "shell-bar-level.h"
#include "shell-global.h"
#include "shell-ease.h"
#include "shell-osd-window-manager.h"
#include "shell-blur-manager.h"

#define HIDE_TIMEOUT_MS 1500
#define FADE_TIME_MS 100
#define LEVEL_ANIMATION_TIME_MS 100

/* ---- constraint: the window takes its monitor's rectangle (then aligns itself in it) ---- */

#define SHELL_TYPE_OSD_MONITOR_CONSTRAINT (shell_osd_monitor_constraint_get_type ())
G_DECLARE_FINAL_TYPE (ShellOsdMonitorConstraint, shell_osd_monitor_constraint, SHELL, OSD_MONITOR_CONSTRAINT,
                      ClutterConstraint)

struct _ShellOsdMonitorConstraint
{
  ClutterConstraint parent_instance;
  int index;
};

G_DEFINE_FINAL_TYPE (ShellOsdMonitorConstraint, shell_osd_monitor_constraint, CLUTTER_TYPE_CONSTRAINT)

static void
shell_osd_monitor_constraint_update_allocation (ClutterConstraint *constraint, ClutterActor *actor,
                                                ClutterActorBox *box)
{
  ShellOsdMonitorConstraint *self = SHELL_OSD_MONITOR_CONSTRAINT (constraint);
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  int n = meta_display_get_n_monitors (display);
  MtkRectangle rect;

  if (n == 0)
    return;
  meta_display_get_monitor_geometry (display, MIN (self->index, n - 1), &rect);
  clutter_actor_box_init_rect (box, rect.x, rect.y, rect.width, rect.height);
}

static void
shell_osd_monitor_constraint_class_init (ShellOsdMonitorConstraintClass *klass)
{
  CLUTTER_CONSTRAINT_CLASS (klass)->update_allocation = shell_osd_monitor_constraint_update_allocation;
}

static void
shell_osd_monitor_constraint_init (ShellOsdMonitorConstraint *self)
{
}

/* ---- one window ---- */

#define SHELL_TYPE_OSD_WINDOW (shell_osd_window_get_type ())
G_DECLARE_FINAL_TYPE (ShellOsdWindow, shell_osd_window, SHELL, OSD_WINDOW, ClutterActor)

struct _ShellOsdWindow
{
  ClutterActor parent_instance;

  StIcon *icon;
  StBoxLayout *vbox;
  StLabel *label;
  ShellBarLevel *level;
  guint hide_timeout_id;
  gboolean unredirect_disabled;
};

G_DEFINE_FINAL_TYPE (ShellOsdWindow, shell_osd_window, CLUTTER_TYPE_ACTOR)

static void
set_visible (ClutterActor *actor, gboolean visible)
{
  if (visible)
    clutter_actor_show (actor);
  else
    clutter_actor_hide (actor);
}

static void
osd_update_box_visibility (ShellOsdWindow *self)
{
  set_visible (CLUTTER_ACTOR (self->vbox),
                             clutter_actor_is_visible (CLUTTER_ACTOR (self->label)) ||
                             clutter_actor_is_visible (CLUTTER_ACTOR (self->level)));
}

static void
osd_set_label (ShellOsdWindow *self, const char *label)
{
  set_visible (CLUTTER_ACTOR (self->label), label != NULL);
  if (label)
    st_label_set_text (self->label, label);
  osd_update_box_visibility (self);
}

static void
osd_set_max_level (ShellOsdWindow *self, double max_level)
{
  shell_bar_level_set_maximum_value (self->level, max_level < 1 ? 1 : max_level);
}

static void
osd_set_level (ShellOsdWindow *self, double level)
{
  gboolean has_level = level >= 0;

  set_visible (CLUTTER_ACTOR (self->level), has_level);
  if (has_level)
    {
      clutter_actor_remove_transition (CLUTTER_ACTOR (self->level), "value");
      if (clutter_actor_is_visible (CLUTTER_ACTOR (self)))
        {
          ClutterTransition *t = clutter_property_transition_new_for_actor (CLUTTER_ACTOR (self->level), "value");
          GValue from = G_VALUE_INIT, to = G_VALUE_INIT;

          g_value_init (&from, G_TYPE_DOUBLE);
          g_value_init (&to, G_TYPE_DOUBLE);
          g_value_set_double (&from, shell_bar_level_get_value (self->level));
          g_value_set_double (&to, CLAMP (level, 0, shell_bar_level_get_maximum_value (self->level)));
          clutter_transition_set_from_value (t, &from);
          clutter_transition_set_to_value (t, &to);
          clutter_timeline_set_duration (CLUTTER_TIMELINE (t), shell_ease_adjust_time (LEVEL_ANIMATION_TIME_MS));
          clutter_timeline_set_progress_mode (CLUTTER_TIMELINE (t), CLUTTER_EASE_OUT_QUAD);
          clutter_transition_set_remove_on_complete (t, TRUE);
          clutter_actor_add_transition (CLUTTER_ACTOR (self->level), "value", t);
          g_object_unref (t);
        }
      else
        {
          shell_bar_level_set_value (self->level, level);
        }
    }
  osd_update_box_visibility (self);
}

static void
osd_reset (ShellOsdWindow *self)
{
  clutter_actor_hide (CLUTTER_ACTOR (self));
  osd_set_label (self, NULL);
  osd_set_max_level (self, 1);
  osd_set_level (self, -1);
}

static void
on_fade_out_stopped (ClutterActor *actor, const char *name, gboolean finished, ShellOsdWindow *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());

  g_signal_handlers_disconnect_by_func (actor, on_fade_out_stopped, self);
  if (!finished)
    return;

  osd_reset (self);
  if (self->unredirect_disabled)
    {
      meta_compositor_enable_unredirect (meta_display_get_compositor (display));
      self->unredirect_disabled = FALSE;
    }
}

static void
osd_hide (ShellOsdWindow *self)
{
  self->hide_timeout_id = 0;

  g_signal_connect (self, "transition-stopped::opacity", G_CALLBACK (on_fade_out_stopped), self);
  clutter_actor_save_easing_state (CLUTTER_ACTOR (self));
  clutter_actor_set_easing_duration (CLUTTER_ACTOR (self), shell_ease_adjust_time (FADE_TIME_MS));
  clutter_actor_set_easing_mode (CLUTTER_ACTOR (self), CLUTTER_EASE_OUT_QUAD);
  clutter_actor_set_opacity (CLUTTER_ACTOR (self), 0);
  clutter_actor_restore_easing_state (CLUTTER_ACTOR (self));
}

static void
osd_hide_timeout (gpointer data)
{
  osd_hide (SHELL_OSD_WINDOW (data));
}

static void
osd_show (ShellOsdWindow *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  if (!st_icon_get_gicon (self->icon))
    return;

  if (!clutter_actor_is_visible (actor))
    {
      MetaDisplay *display = shell_global_get_display (shell_global_get ());
      ClutterActor *parent = clutter_actor_get_parent (actor);

      if (!self->unredirect_disabled)
        {
          meta_compositor_disable_unredirect (meta_display_get_compositor (display));
          self->unredirect_disabled = TRUE;
        }
      clutter_actor_show (actor);
      clutter_actor_set_opacity (actor, 0);
      if (parent)
        clutter_actor_set_child_above_sibling (parent, actor, NULL);

      clutter_actor_save_easing_state (actor);
      clutter_actor_set_easing_duration (actor, shell_ease_adjust_time (FADE_TIME_MS));
      clutter_actor_set_easing_mode (actor, CLUTTER_EASE_OUT_QUAD);
      clutter_actor_set_opacity (actor, 255);
      clutter_actor_restore_easing_state (actor);
    }
  else
    {
      /* updated while fading out: stay */
      g_signal_handlers_disconnect_by_func (actor, on_fade_out_stopped, self);
      clutter_actor_set_opacity (actor, 255);
    }

  g_clear_handle_id (&self->hide_timeout_id, g_source_remove);
  self->hide_timeout_id = g_timeout_add_once (HIDE_TIMEOUT_MS, osd_hide_timeout, self);
  g_source_set_name_by_id (self->hide_timeout_id, "[nitronic-shell] osd hide");
}

static void
osd_cancel (ShellOsdWindow *self)
{
  if (!self->hide_timeout_id)
    return;
  g_clear_handle_id (&self->hide_timeout_id, g_source_remove);
  osd_hide (self);
}

static void
shell_osd_window_dispose (GObject *object)
{
  ShellOsdWindow *self = SHELL_OSD_WINDOW (object);

  g_clear_handle_id (&self->hide_timeout_id, g_source_remove);
  if (self->unredirect_disabled)
    {
      MetaDisplay *display = shell_global_get_display (shell_global_get ());
      meta_compositor_enable_unredirect (meta_display_get_compositor (display));
      self->unredirect_disabled = FALSE;
    }

  G_OBJECT_CLASS (shell_osd_window_parent_class)->dispose (object);
}

static void
shell_osd_window_class_init (ShellOsdWindowClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_osd_window_dispose;
}

static void
shell_osd_window_init (ShellOsdWindow *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  StBoxLayout *hbox;

  clutter_actor_set_x_expand (actor, TRUE);
  clutter_actor_set_y_expand (actor, TRUE);
  clutter_actor_set_x_align (actor, CLUTTER_ACTOR_ALIGN_CENTER);
  clutter_actor_set_y_align (actor, CLUTTER_ACTOR_ALIGN_END);

  hbox = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "osd-window", NULL);
  shell_blur_manager_add (shell_blur_manager_get_default (), CLUTTER_ACTOR (hbox), SHELL_BLUR_TARGET_OSD);
  clutter_actor_add_child (actor, CLUTTER_ACTOR (hbox));

  self->icon = g_object_new (ST_TYPE_ICON, "y-expand", TRUE, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (hbox), CLUTTER_ACTOR (self->icon));

  self->vbox = g_object_new (ST_TYPE_BOX_LAYOUT, "orientation", CLUTTER_ORIENTATION_VERTICAL,
                             "y-align", CLUTTER_ACTOR_ALIGN_CENTER, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (hbox), CLUTTER_ACTOR (self->vbox));

  self->label = ST_LABEL (st_label_new (NULL));
  clutter_actor_add_child (CLUTTER_ACTOR (self->vbox), CLUTTER_ACTOR (self->label));

  self->level = shell_bar_level_new ();
  st_widget_add_style_class_name (ST_WIDGET (self->level), "level");
  clutter_actor_add_child (CLUTTER_ACTOR (self->vbox), CLUTTER_ACTOR (self->level));

  osd_reset (self);
}

static ShellOsdWindow *
shell_osd_window_new (int monitor)
{
  ShellOsdWindow *self = g_object_new (SHELL_TYPE_OSD_WINDOW, NULL);
  ShellOsdMonitorConstraint *constraint = g_object_new (SHELL_TYPE_OSD_MONITOR_CONSTRAINT, NULL);

  constraint->index = monitor;
  clutter_actor_add_constraint (CLUTTER_ACTOR (self), CLUTTER_CONSTRAINT (constraint));
  return self;
}

static void
osd_show_with (ShellOsdWindow *self, GIcon *icon, const char *label, double level, double max_level)
{
  st_icon_set_gicon (self->icon, icon);
  osd_set_label (self, label);
  osd_set_max_level (self, max_level);
  osd_set_level (self, level);
  osd_show (self);
}

/* ---- manager ---- */

struct _ShellOsdWindowManager
{
  GObject parent_instance;

  ClutterActor *ui_group;
  GPtrArray *windows; /* ShellOsdWindow, one per monitor */
};

G_DEFINE_FINAL_TYPE (ShellOsdWindowManager, shell_osd_window_manager, G_TYPE_OBJECT)

static ShellOsdWindowManager *default_manager;

static void
on_monitors_changed (ShellOsdWindowManager *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  guint n = meta_display_get_n_monitors (display);

  while (self->windows->len < n)
    {
      ShellOsdWindow *window = shell_osd_window_new (self->windows->len);
      clutter_actor_add_child (self->ui_group, CLUTTER_ACTOR (window));
      g_ptr_array_add (self->windows, g_object_ref (window));
    }
  while (self->windows->len > n)
    {
      ClutterActor *window = g_ptr_array_steal_index (self->windows, self->windows->len - 1);
      clutter_actor_destroy (window);
      g_object_unref (window);
    }
}

static void
shell_osd_window_manager_dispose (GObject *object)
{
  ShellOsdWindowManager *self = SHELL_OSD_WINDOW_MANAGER (object);

  if (self->windows)
    {
      for (guint i = 0; i < self->windows->len; i++)
        clutter_actor_destroy (g_ptr_array_index (self->windows, i));
      g_clear_pointer (&self->windows, g_ptr_array_unref);
    }
  g_clear_object (&self->ui_group);

  G_OBJECT_CLASS (shell_osd_window_manager_parent_class)->dispose (object);
}

static void
shell_osd_window_manager_class_init (ShellOsdWindowManagerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_osd_window_manager_dispose;
}

static void
shell_osd_window_manager_init (ShellOsdWindowManager *self)
{
  self->windows = g_ptr_array_new_with_free_func (g_object_unref);
}

/**
 * shell_osd_window_manager_new:
 * @ui_group: the actor the OSD windows are added to (Main.uiGroup)
 *
 * Returns: (transfer full): the OSD window manager
 */
ShellOsdWindowManager *
shell_osd_window_manager_new (ClutterActor *ui_group)
{
  ShellOsdWindowManager *self = g_object_new (SHELL_TYPE_OSD_WINDOW_MANAGER, NULL);
  MetaBackend *backend = shell_global_get_backend (shell_global_get ());

  g_set_weak_pointer (&default_manager, self);

  self->ui_group = g_object_ref (ui_group);
  g_signal_connect_object (meta_backend_get_monitor_manager (backend), "monitors-changed",
                           G_CALLBACK (on_monitors_changed), self, G_CONNECT_SWAPPED);
  on_monitors_changed (self);
  return self;
}

/**
 * shell_osd_window_manager_get_default:
 *
 * Returns: (transfer none) (nullable): the OSD manager of the shell, once made
 */
ShellOsdWindowManager *
shell_osd_window_manager_get_default (void)
{
  return default_manager;
}

static void
show_internal (ShellOsdWindowManager *self, GIcon *icon, const char *label, const int *monitors,
               const double *levels, const double *max_levels, int n)
{
  for (guint i = 0; i < self->windows->len; i++)
    {
      ShellOsdWindow *window = g_ptr_array_index (self->windows, i);
      int j;

      for (j = 0; j < n; j++)
        if (monitors[j] == (int) i)
          break;

      if (j < n)
        osd_show_with (window, icon, label, levels[j], max_levels ? max_levels[j] : -1);
      else
        osd_cancel (window);
    }
}

/**
 * shell_osd_window_manager_show_one:
 * @self: the manager
 * @monitor: monitor index
 * @icon: (nullable): icon; nothing is shown without one
 * @label: (nullable): text
 * @level: level, or < 0 for no level bar
 * @max_level: maximum level (> 1 for overdrive), or < 1 for the default
 *
 * Shows the OSD on one monitor and hides it on the others.
 */
void
shell_osd_window_manager_show_one (ShellOsdWindowManager *self, int monitor, GIcon *icon, const char *label,
                                   double level, double max_level)
{
  show_internal (self, icon, label, &monitor, &level, &max_level, 1);
}

/**
 * shell_osd_window_manager_show_all:
 * @self: the manager
 * @icon: (nullable): icon
 * @label: (nullable): text
 * @level: level, or < 0 for no level bar
 * @max_level: maximum level, or < 1 for the default
 */
void
shell_osd_window_manager_show_all (ShellOsdWindowManager *self, GIcon *icon, const char *label, double level,
                                   double max_level)
{
  for (guint i = 0; i < self->windows->len; i++)
    osd_show_with (g_ptr_array_index (self->windows, i), icon, label, level, max_level);
}

/**
 * shell_osd_window_manager_show_on_monitors:
 * @self: the manager
 * @icon: (nullable): icon
 * @label: (nullable): text
 * @monitors: (array length=n_monitors): monitor indices to show on
 * @levels: (array length=n_monitors): level per monitor, or < 0 for no level bar
 * @n_monitors: length of both arrays
 *
 * Shows the OSD on the given monitors, each with its own level; hides it on the others.
 */
void
shell_osd_window_manager_show_on_monitors (ShellOsdWindowManager *self, GIcon *icon, const char *label,
                                           const int *monitors, const double *levels, int n_monitors)
{
  show_internal (self, icon, label, monitors, levels, NULL, n_monitors);
}

void
shell_osd_window_manager_hide_all (ShellOsdWindowManager *self)
{
  for (guint i = 0; i < self->windows->len; i++)
    osd_cancel (g_ptr_array_index (self->windows, i));
}
