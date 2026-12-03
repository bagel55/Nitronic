/*
 * The row of dots shown at the bottom of each monitor (or the primary one,
 * with workspaces only on primary) while switching workspaces from the
 * keyboard; fades out shortly after the last switch and destroys itself.
 * Replaces js/ui/workspaceSwitcherPopup.js.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "config.h"

#include <meta/display.h>
#include <meta/compositor.h>
#include <meta/meta-workspace-manager.h>
#include <meta/prefs.h>
#include <st/st.h>

#include "shell-ease.h"
#include "shell-global.h"
#include "shell-monitor-constraint.h"
#include "shell-workspace-switcher-popup.h"

#define ANIMATION_TIME 100
#define DISPLAY_TIMEOUT 600

struct _ShellWorkspaceSwitcherPopup
{
  ClutterActor parent_instance;

  GPtrArray *lists;   /* one dot row per monitor popup */
  int active_index;
  guint timeout_id;
};

G_DEFINE_FINAL_TYPE (ShellWorkspaceSwitcherPopup, shell_workspace_switcher_popup, CLUTTER_TYPE_ACTOR)

static MetaCompositor *
compositor (void)
{
  return meta_display_get_compositor (shell_global_get_display (shell_global_get ()));
}

static void
redisplay (ShellWorkspaceSwitcherPopup *self)
{
  MetaWorkspaceManager *wm = shell_global_get_workspace_manager (shell_global_get ());
  int n = meta_workspace_manager_get_n_workspaces (wm);

  for (guint l = 0; l < self->lists->len; l++)
    {
      ClutterActor *list = g_ptr_array_index (self->lists, l);

      clutter_actor_destroy_all_children (list);
      for (int i = 0; i < n; i++)
        {
          StWidget *dot = g_object_new (ST_TYPE_BIN, "style-class", "ws-switcher-indicator", NULL);

          if (i == self->active_index)
            st_widget_add_style_pseudo_class (dot, "active");
          clutter_actor_add_child (list, CLUTTER_ACTOR (dot));
        }
    }
}

static void
add_monitor_popup (ShellWorkspaceSwitcherPopup *self, gboolean primary, int index)
{
  ClutterConstraint *constraint = shell_monitor_constraint_new ();
  ClutterActor *popup, *list;

  if (primary)
    g_object_set (constraint, "primary", TRUE, NULL);
  else
    g_object_set (constraint, "index", index, NULL);

  popup = g_object_new (CLUTTER_TYPE_ACTOR,
                        "offscreen-redirect", CLUTTER_OFFSCREEN_REDIRECT_ALWAYS,
                        "x-expand", TRUE,
                        "y-expand", TRUE,
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        "y-align", CLUTTER_ACTOR_ALIGN_END,
                        NULL);
  clutter_actor_set_layout_manager (popup, clutter_bin_layout_new ());
  clutter_actor_add_constraint (popup, constraint);

  list = g_object_new (ST_TYPE_BOX_LAYOUT, "style-class", "workspace-switcher", NULL);
  clutter_actor_add_child (popup, list);
  clutter_actor_add_child (CLUTTER_ACTOR (self), popup);
  g_ptr_array_add (self->lists, list);
}

static void
on_faded (ClutterActor *actor, gboolean finished, gpointer data)
{
  /* Switching again during the fade shows the popup again: keep it */
  if (finished)
    clutter_actor_destroy (actor);
}

static void
on_timeout (gpointer data)
{
  ShellWorkspaceSwitcherPopup *self = data;

  self->timeout_id = 0;
  shell_ease_opacity (CLUTTER_ACTOR (self), 0, ANIMATION_TIME, CLUTTER_EASE_OUT_QUAD, on_faded, NULL);
}

/**
 * shell_workspace_switcher_popup_display:
 * @active_index: the workspace switched to
 *
 * Shows the popup (or keeps it up) with @active_index highlighted.
 */
void
shell_workspace_switcher_popup_display (ShellWorkspaceSwitcherPopup *self, int active_index)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  guint duration = clutter_actor_is_visible (actor) ? 0 : ANIMATION_TIME;

  self->active_index = active_index;

  g_clear_handle_id (&self->timeout_id, g_source_remove);
  self->timeout_id = g_timeout_add_once (DISPLAY_TIMEOUT, on_timeout, self);
  g_source_set_name_by_id (self->timeout_id, "[nitronic-shell] workspace switcher popup");

  redisplay (self);

  clutter_actor_show (actor);
  clutter_actor_set_opacity (actor, 0);
  shell_ease_opacity (actor, 255, duration, CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
shell_workspace_switcher_popup_map (ClutterActor *actor)
{
  meta_compositor_disable_unredirect (compositor ());
  CLUTTER_ACTOR_CLASS (shell_workspace_switcher_popup_parent_class)->map (actor);
}

static void
shell_workspace_switcher_popup_unmap (ClutterActor *actor)
{
  meta_compositor_enable_unredirect (compositor ());
  CLUTTER_ACTOR_CLASS (shell_workspace_switcher_popup_parent_class)->unmap (actor);
}

static void
shell_workspace_switcher_popup_destroy (ClutterActor *actor)
{
  ShellWorkspaceSwitcherPopup *self = SHELL_WORKSPACE_SWITCHER_POPUP (actor);

  g_clear_handle_id (&self->timeout_id, g_source_remove);
  g_ptr_array_set_size (self->lists, 0);

  if (CLUTTER_ACTOR_CLASS (shell_workspace_switcher_popup_parent_class)->destroy)
    CLUTTER_ACTOR_CLASS (shell_workspace_switcher_popup_parent_class)->destroy (actor);
}

static void
shell_workspace_switcher_popup_finalize (GObject *object)
{
  g_ptr_array_unref (SHELL_WORKSPACE_SWITCHER_POPUP (object)->lists);

  G_OBJECT_CLASS (shell_workspace_switcher_popup_parent_class)->finalize (object);
}

static void
shell_workspace_switcher_popup_class_init (ShellWorkspaceSwitcherPopupClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = shell_workspace_switcher_popup_finalize;
  actor_class->map = shell_workspace_switcher_popup_map;
  actor_class->unmap = shell_workspace_switcher_popup_unmap;
  actor_class->destroy = shell_workspace_switcher_popup_destroy;
}

static void
shell_workspace_switcher_popup_init (ShellWorkspaceSwitcherPopup *self)
{
  self->lists = g_ptr_array_new ();
}

/**
 * shell_workspace_switcher_popup_new:
 * @ui_group: the actor the popup goes in
 *
 * Returns: (transfer none): a hidden popup, owned by @ui_group; it destroys
 *   itself once it has faded out
 */
ShellWorkspaceSwitcherPopup *
shell_workspace_switcher_popup_new (ClutterActor *ui_group)
{
  ShellWorkspaceSwitcherPopup *self = g_object_new (SHELL_TYPE_WORKSPACE_SWITCHER_POPUP, NULL);
  MetaWorkspaceManager *wm = shell_global_get_workspace_manager (shell_global_get ());

  clutter_actor_add_child (ui_group, CLUTTER_ACTOR (self));
  clutter_actor_hide (CLUTTER_ACTOR (self));

  if (meta_prefs_get_workspaces_only_on_primary ())
    add_monitor_popup (self, TRUE, -1);
  else
    for (int i = 0; i < meta_display_get_n_monitors (shell_global_get_display (shell_global_get ())); i++)
      add_monitor_popup (self, FALSE, i);

  g_signal_connect_object (wm, "workspace-added", G_CALLBACK (redisplay), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (wm, "workspace-removed", G_CALLBACK (redisplay), self, G_CONNECT_SWAPPED);

  return self;
}
