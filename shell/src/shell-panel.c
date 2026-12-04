/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * ShellPanel:
 *
 * The top bar: the Activities button with its workspace dots, the date
 * menu, the quick settings menu and the other indicators the session mode
 * asks for, laid out in a left, centre and right box.
 * Replaces js/ui/panel.js.
 */

#include "config.h"

#include <glib/gi18n-lib.h>
#include <math.h>
#include <meta/display.h>
#include <meta/meta-workspace-manager.h>
#include <meta/window.h>
#include <meta/workspace.h>

#include "shell-action-modes.h"
#include "shell-background-apps.h"
#include "shell-bluetooth.h"
#include "shell-blur-manager.h"
#include "shell-date-menu.h"
#include "shell-dnd.h"
#include "shell-ease.h"
#include "shell-global.h"
#include "shell-input-sources.h"
#include "shell-layout-manager.h"
#include "shell-location.h"
#ifdef HAVE_NETWORKMANAGER
#include "shell-network.h"
#endif
#include "shell-osd-window-manager.h"
#include "shell-overview.h"
#include "shell-panel.h"
#include "shell-panel-button.h"
#include "shell-panel-indicators.h"
#include "shell-popup-menu.h"
#include "shell-quick-settings.h"
#include "shell-screenshot-ui.h"
#include "shell-session-mode.h"
#include "shell-status-indicators.h"
#include "shell-switcher-popup.h"
#include "shell-thunderbolt.h"
#include "shell-tray-area.h"
#include "shell-volume.h"
#include "shell-window-manager.h"
#include "shell-util.h"

#define BUTTON_DND_ACTIVATION_TIMEOUT 250
#define N_QUICK_SETTINGS_COLUMNS 2
#define INACTIVE_WORKSPACE_DOT_SCALE 0.75
#define DOT_EASE_TIME 500

/* WorkspaceDot: one dot per workspace, stretched for the active one */

#define WORKSPACE_TYPE_DOT (workspace_dot_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspaceDot, workspace_dot, WORKSPACE, DOT, ClutterActor)

struct _ShellWorkspaceDot
{
  ClutterActor parent_instance;

  ClutterActor *dot;
  double expansion;
  double width_multiplier;
  gboolean destroying;
};

enum
{
  DOT_PROP_0,
  DOT_PROP_EXPANSION,
  DOT_PROP_WIDTH_MULTIPLIER,
  DOT_N_PROPS
};

static GParamSpec *dot_props[DOT_N_PROPS];

G_DEFINE_FINAL_TYPE (ShellWorkspaceDot, workspace_dot, CLUTTER_TYPE_ACTOR)

static void
workspace_dot_update_visuals (ShellWorkspaceDot *self)
{
  double scale = shell_util_lerp (INACTIVE_WORKSPACE_DOT_SCALE, 1.0, self->expansion);

  clutter_actor_set_opacity (self->dot, (guint8) (shell_util_lerp (0.5, 1.0, self->expansion) * 255));
  clutter_actor_set_scale (self->dot, scale, scale);
}

static void
workspace_dot_set_property (GObject      *object,
                            guint         prop_id,
                            const GValue *value,
                            GParamSpec   *pspec)
{
  ShellWorkspaceDot *self = WORKSPACE_DOT (object);

  switch (prop_id)
    {
    case DOT_PROP_EXPANSION:
      if (self->expansion == g_value_get_double (value))
        return;
      self->expansion = g_value_get_double (value);
      workspace_dot_update_visuals (self);
      clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
      g_object_notify_by_pspec (object, pspec);
      break;
    case DOT_PROP_WIDTH_MULTIPLIER:
      if (self->width_multiplier == g_value_get_double (value))
        return;
      self->width_multiplier = g_value_get_double (value);
      clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
      g_object_notify_by_pspec (object, pspec);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
workspace_dot_get_property (GObject    *object,
                            guint       prop_id,
                            GValue     *value,
                            GParamSpec *pspec)
{
  ShellWorkspaceDot *self = WORKSPACE_DOT (object);

  switch (prop_id)
    {
    case DOT_PROP_EXPANSION:
      g_value_set_double (value, self->expansion);
      break;
    case DOT_PROP_WIDTH_MULTIPLIER:
      g_value_set_double (value, self->width_multiplier);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
workspace_dot_get_preferred_width (ClutterActor *actor,
                                   float         for_height,
                                   float        *min_width,
                                   float        *nat_width)
{
  ShellWorkspaceDot *self = WORKSPACE_DOT (actor);
  double factor = shell_util_lerp (1.0, self->width_multiplier, self->expansion);
  float min, nat;

  clutter_actor_get_preferred_width (self->dot, for_height, &min, &nat);
  if (min_width)
    *min_width = roundf (min * factor);
  if (nat_width)
    *nat_width = roundf (nat * factor);
}

static void
workspace_dot_get_preferred_height (ClutterActor *actor,
                                    float         for_width,
                                    float        *min_height,
                                    float        *nat_height)
{
  clutter_actor_get_preferred_height (WORKSPACE_DOT (actor)->dot, for_width,
                                      min_height, nat_height);
}

static void
workspace_dot_allocate (ClutterActor          *actor,
                        const ClutterActorBox *box)
{
  ClutterActorBox child_box;

  clutter_actor_set_allocation (actor, box);

  child_box = *box;
  clutter_actor_box_set_origin (&child_box, 0, 0);
  clutter_actor_allocate (WORKSPACE_DOT (actor)->dot, &child_box);
}

static void
workspace_dot_class_init (ShellWorkspaceDotClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  object_class->set_property = workspace_dot_set_property;
  object_class->get_property = workspace_dot_get_property;

  actor_class->get_preferred_width = workspace_dot_get_preferred_width;
  actor_class->get_preferred_height = workspace_dot_get_preferred_height;
  actor_class->allocate = workspace_dot_allocate;

  dot_props[DOT_PROP_EXPANSION] =
    g_param_spec_double ("expansion", NULL, NULL, 0.0, 1.0, 0.0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  dot_props[DOT_PROP_WIDTH_MULTIPLIER] =
    g_param_spec_double ("width-multiplier", NULL, NULL, 1.0, 10.0, 1.0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | G_PARAM_EXPLICIT_NOTIFY);
  g_object_class_install_properties (object_class, DOT_N_PROPS, dot_props);
}

static void
workspace_dot_init (ShellWorkspaceDot *self)
{
  graphene_point_t center = GRAPHENE_POINT_INIT (0.5, 0.5);

  self->width_multiplier = 1.0;
  clutter_actor_set_pivot_point (CLUTTER_ACTOR (self), center.x, center.y);

  self->dot = g_object_new (ST_TYPE_WIDGET,
                            "style-class", "workspace-dot",
                            "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                            "pivot-point", &center,
                            "request-mode", CLUTTER_REQUEST_WIDTH_FOR_HEIGHT,
                            NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->dot);
  workspace_dot_update_visuals (self);
}

static void
workspace_dot_scale_in (ShellWorkspaceDot *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  clutter_actor_set_scale (actor, 0.0, 0.0);
  shell_ease_float (actor, "scale-x", 1.0, DOT_EASE_TIME, CLUTTER_EASE_OUT_CUBIC, NULL, NULL);
  shell_ease_float (actor, "scale-y", 1.0, DOT_EASE_TIME, CLUTTER_EASE_OUT_CUBIC, NULL, NULL);
}

static void
workspace_dot_scale_out_and_destroy (ShellWorkspaceDot *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);

  self->destroying = TRUE;
  shell_ease_float (actor, "scale-x", 0.0, DOT_EASE_TIME, CLUTTER_EASE_OUT_CUBIC, NULL, NULL);
  shell_ease_float (actor, "scale-y", 0.0, DOT_EASE_TIME, CLUTTER_EASE_OUT_CUBIC,
                    shell_ease_destroy_actor, NULL);
}

/* WorkspaceIndicators: the row of dots in the Activities button */

#define WORKSPACE_TYPE_INDICATORS (workspace_indicators_get_type ())
G_DECLARE_FINAL_TYPE (ShellWorkspaceIndicators, workspace_indicators, WORKSPACE, INDICATORS, StBoxLayout)

struct _ShellWorkspaceIndicators
{
  StBoxLayout parent_instance;

  StAdjustment *adjustment;
};

G_DEFINE_FINAL_TYPE (ShellWorkspaceIndicators, workspace_indicators, ST_TYPE_BOX_LAYOUT)

static GList *
workspace_indicators_get_active (ShellWorkspaceIndicators *self)
{
  ClutterActor *child;
  GList *active = NULL;

  for (child = clutter_actor_get_first_child (CLUTTER_ACTOR (self));
       child;
       child = clutter_actor_get_next_sibling (child))
    {
      if (!WORKSPACE_DOT (child)->destroying)
        active = g_list_prepend (active, child);
    }

  return g_list_reverse (active);
}

static void
workspace_indicators_update_expansion (ShellWorkspaceIndicators *self)
{
  GList *active = workspace_indicators_get_active (self);
  guint n_indicators = g_list_length (active);
  double active_workspace = st_adjustment_get_value (self->adjustment);
  double width_multiplier;
  ClutterActor *child;
  int index = 0;

  if (n_indicators <= 2)
    width_multiplier = 3.625;
  else if (n_indicators <= 5)
    width_multiplier = 3.25;
  else
    width_multiplier = 2.75;

  for (child = clutter_actor_get_first_child (CLUTTER_ACTOR (self));
       child;
       child = clutter_actor_get_next_sibling (child), index++)
    {
      double distance = fabs (index - active_workspace);

      g_object_set (child,
                    "expansion", CLAMP (1.0 - distance, 0.0, 1.0),
                    "width-multiplier", width_multiplier,
                    NULL);
    }

  g_list_free (active);
}

static void
workspace_indicators_recalculate_dots (ShellWorkspaceIndicators *self)
{
  GList *active = workspace_indicators_get_active (self);
  int n_indicators = g_list_length (active);
  int target = (int) st_adjustment_get_upper (self->adjustment);
  int remaining = ABS (n_indicators - target);

  while (remaining--)
    {
      if (n_indicators < target)
        {
          ShellWorkspaceDot *dot = g_object_new (WORKSPACE_TYPE_DOT, NULL);

          clutter_actor_add_child (CLUTTER_ACTOR (self), CLUTTER_ACTOR (dot));
          workspace_dot_scale_in (dot);
        }
      else
        {
          ShellWorkspaceDot *dot = g_list_nth_data (active, n_indicators - remaining - 1);

          workspace_dot_scale_out_and_destroy (dot);
        }
    }

  g_list_free (active);
  workspace_indicators_update_expansion (self);
}

static void
workspace_indicators_dispose (GObject *object)
{
  ShellWorkspaceIndicators *self = WORKSPACE_INDICATORS (object);

  if (self->adjustment)
    g_signal_handlers_disconnect_by_data (self->adjustment, self);
  g_clear_object (&self->adjustment);

  G_OBJECT_CLASS (workspace_indicators_parent_class)->dispose (object);
}

static void
workspace_indicators_class_init (ShellWorkspaceIndicatorsClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = workspace_indicators_dispose;
}

static void
workspace_indicators_init (ShellWorkspaceIndicators *self)
{
  ShellWindowManager *wm = shell_window_manager_get_default ();
  int i, n;

  self->adjustment = shell_window_manager_create_workspaces_adjustment (wm, CLUTTER_ACTOR (self));
  g_signal_connect_swapped (self->adjustment, "notify::value",
                            G_CALLBACK (workspace_indicators_update_expansion), self);
  g_signal_connect_swapped (self->adjustment, "notify::upper",
                            G_CALLBACK (workspace_indicators_recalculate_dots), self);

  n = (int) st_adjustment_get_upper (self->adjustment);
  for (i = 0; i < n; i++)
    clutter_actor_insert_child_at_index (CLUTTER_ACTOR (self),
                                         g_object_new (WORKSPACE_TYPE_DOT, NULL), i);
  workspace_indicators_update_expansion (self);
}

/* ActivitiesButton */

#define ACTIVITIES_TYPE_BUTTON (activities_button_get_type ())
G_DECLARE_FINAL_TYPE (ShellActivitiesButton, activities_button, ACTIVITIES, BUTTON, ShellPanelButton)

struct _ShellActivitiesButton
{
  ShellPanelButton parent_instance;

  guint xdnd_timeout_id;
};

static void activities_button_drop_target_init (ShellDropTargetInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellActivitiesButton, activities_button, SHELL_TYPE_PANEL_BUTTON,
                               G_IMPLEMENT_INTERFACE (SHELL_TYPE_DROP_TARGET,
                                                      activities_button_drop_target_init))

static gboolean
activities_button_toggle_action (ShellActivitiesButton *self)
{
  ShellOverview *overview = shell_overview_get_default ();

  if (shell_overview_should_toggle_by_corner_or_button (overview))
    {
      shell_overview_toggle (overview);
      return CLUTTER_EVENT_STOP;
    }

  return CLUTTER_EVENT_PROPAGATE;
}

static void
activities_button_xdnd_toggle_overview (gpointer user_data)
{
  ShellActivitiesButton *self = user_data;
  ShellGlobal *global = shell_global_get ();
  ShellOverview *overview = shell_overview_get_default ();
  ClutterActor *picked;
  int x, y;

  self->xdnd_timeout_id = 0;

  shell_global_get_pointer (global, &x, &y, NULL);
  picked = clutter_stage_get_actor_at_pos (shell_global_get_stage (global),
                                           CLUTTER_PICK_REACTIVE, x, y);

  if (picked == CLUTTER_ACTOR (self) &&
      shell_overview_should_toggle_by_corner_or_button (overview))
    shell_overview_toggle (overview);
}

static ShellDragMotionResult
activities_button_handle_drag_over (ShellDropTarget *target,
                                    GObject         *source,
                                    ClutterActor    *drag_actor,
                                    float            x,
                                    float            y,
                                    guint32          time)
{
  ShellActivitiesButton *self = ACTIVITIES_BUTTON (target);

  if (source != G_OBJECT (shell_xdnd_handler_get_default ()))
    return SHELL_DRAG_MOTION_RESULT_CONTINUE;

  g_clear_handle_id (&self->xdnd_timeout_id, g_source_remove);
  self->xdnd_timeout_id = g_timeout_add_once (BUTTON_DND_ACTIVATION_TIMEOUT,
                                              activities_button_xdnd_toggle_overview,
                                              self);
  g_source_set_name_by_id (self->xdnd_timeout_id,
                           "[nitronic-shell] activities_button_xdnd_toggle_overview");

  return SHELL_DRAG_MOTION_RESULT_CONTINUE;
}

static void
activities_button_drop_target_init (ShellDropTargetInterface *iface)
{
  iface->handle_drag_over = activities_button_handle_drag_over;
}

static gboolean
activities_button_scroll_event (ClutterActor *actor,
                                ClutterEvent *event)
{
  return shell_window_manager_handle_workspace_scroll (shell_window_manager_get_default (),
                                                       event);
}

static gboolean
on_activities_binding (GObject             *object,
                       const char          *action_name,
                       guint                key_val,
                       ClutterModifierType  modifiers,
                       gpointer             user_data)
{
  activities_button_toggle_action (ACTIVITIES_BUTTON (object));
  return CLUTTER_EVENT_STOP;
}

static void
on_activities_clicked (ShellActivitiesButton *self)
{
  ShellOverview *overview = shell_overview_get_default ();

  if (shell_overview_should_toggle_by_corner_or_button (overview))
    shell_overview_toggle (overview);
}

static void
on_overview_showing_checked (ShellActivitiesButton *self)
{
  st_widget_add_style_pseudo_class (ST_WIDGET (self), "checked");
}

static void
on_overview_hiding_checked (ShellActivitiesButton *self)
{
  st_widget_remove_style_pseudo_class (ST_WIDGET (self), "checked");
}

static void
activities_button_constructed (GObject *object)
{
  ShellActivitiesButton *self = ACTIVITIES_BUTTON (object);
  ShellOverview *overview = shell_overview_get_default ();
  ClutterAction *click;

  G_OBJECT_CLASS (activities_button_parent_class)->constructed (object);

  clutter_actor_set_name (CLUTTER_ACTOR (self), "panelActivities");
  clutter_actor_set_accessible_role (CLUTTER_ACTOR (self), ATK_ROLE_TOGGLE_BUTTON);
  /* Translators: If there is no suitable word for "Activities"
     in your language, you can use the word for "Overview". */
  clutter_actor_set_accessible_name (CLUTTER_ACTOR (self), _("Activities"));

  clutter_actor_add_child (CLUTTER_ACTOR (self),
                           g_object_new (WORKSPACE_TYPE_INDICATORS, NULL));

  g_signal_connect_object (overview, "showing",
                           G_CALLBACK (on_overview_showing_checked), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "hiding",
                           G_CALLBACK (on_overview_hiding_checked), self, G_CONNECT_SWAPPED);

  shell_dnd_set_delegate (CLUTTER_ACTOR (self), G_OBJECT (self));

  click = clutter_click_gesture_new ();
  g_signal_connect_object (click, "recognize",
                           G_CALLBACK (on_activities_clicked), self, G_CONNECT_SWAPPED);
  clutter_actor_add_action (CLUTTER_ACTOR (self), click);
}

static void
activities_button_dispose (GObject *object)
{
  ShellActivitiesButton *self = ACTIVITIES_BUTTON (object);

  g_clear_handle_id (&self->xdnd_timeout_id, g_source_remove);

  G_OBJECT_CLASS (activities_button_parent_class)->dispose (object);
}

static void
activities_button_class_init (ShellActivitiesButtonClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->constructed = activities_button_constructed;
  object_class->dispose = activities_button_dispose;
  actor_class->scroll_event = activities_button_scroll_event;

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "toggle", CLUTTER_KEY_Return, CLUTTER_RELEASE_MASK,
                                       G_CALLBACK (on_activities_binding), NULL, NULL);
  clutter_binding_pool_install_action (pool, "toggle", CLUTTER_KEY_space, CLUTTER_RELEASE_MASK,
                                       G_CALLBACK (on_activities_binding), NULL, NULL);
}

static void
activities_button_init (ShellActivitiesButton *self)
{
}

/* QuickSettings: the system menu in the top bar */

#define QUICK_TYPE_SETTINGS (quick_settings_get_type ())
G_DECLARE_FINAL_TYPE (ShellQuickSettings, quick_settings, QUICK, SETTINGS, ShellPanelButton)

struct _ShellQuickSettings
{
  ShellPanelButton parent_instance;

  ClutterActor *indicators;
  ShellBrightnessManager *brightness_manager;
};

G_DEFINE_FINAL_TYPE (ShellQuickSettings, quick_settings, SHELL_TYPE_PANEL_BUTTON)

static void
quick_settings_add_items_before (ShellQuickSettingsMenu *menu,
                                 ShellSystemIndicator   *indicator,
                                 ClutterActor           *sibling,
                                 int                     col_span)
{
  GList *items = shell_system_indicator_get_quick_settings_items (indicator);
  GList *l;

  for (l = items; l; l = l->next)
    shell_quick_settings_menu_insert_item_before (menu, l->data, sibling, col_span);

  g_list_free (items);
}

static ShellSystemIndicator *
unsafe_mode_indicator_new (void)
{
  ShellSystemIndicator *indicator = g_object_new (SHELL_TYPE_SYSTEM_INDICATOR, NULL);
  StIcon *icon = shell_system_indicator_add_indicator (indicator);

  st_icon_set_icon_name (icon, "channel-insecure-symbolic");
  g_object_bind_property (shell_global_get_context (shell_global_get ()), "unsafe-mode",
                          icon, "visible", G_BINDING_SYNC_CREATE);

  return indicator;
}

static void
quick_settings_setup_indicators (ShellQuickSettings *self)
{
  ShellQuickSettingsMenu *menu =
    SHELL_QUICK_SETTINGS_MENU (shell_panel_button_get_menu (SHELL_PANEL_BUTTON (self)));
  ShellOsdWindowManager *osd = shell_osd_window_manager_get_default ();
  ShellSystemIndicator *network = NULL, *bluetooth, *system, *camera, *volume_output;
  ShellSystemIndicator *volume_input, *brightness, *remote_access, *location;
  ShellSystemIndicator *thunderbolt, *night_light, *dark_mode, *do_not_disturb;
  ShellSystemIndicator *backlight, *power_profiles, *rfkill, *auto_rotate;
  ShellSystemIndicator *unsafe_mode, *background_apps;
  ClutterActor *box = self->indicators;
  ClutterActor *sibling;
  GList *items, *l;
  int pos = 0;

#ifdef HAVE_NETWORKMANAGER
  network = SHELL_SYSTEM_INDICATOR (shell_network_indicator_new ());
#endif
  bluetooth = SHELL_SYSTEM_INDICATOR (shell_bluetooth_indicator_new ());
  system = SHELL_SYSTEM_INDICATOR (shell_system_menu_indicator_new ());
  camera = SHELL_SYSTEM_INDICATOR (shell_camera_indicator_new ());
  volume_output = SHELL_SYSTEM_INDICATOR (shell_volume_output_indicator_new (osd));
  volume_input = SHELL_SYSTEM_INDICATOR (shell_volume_input_indicator_new (osd));
  brightness = SHELL_SYSTEM_INDICATOR (shell_brightness_indicator_new (self->brightness_manager));
  remote_access = SHELL_SYSTEM_INDICATOR (shell_remote_access_indicator_new ());
  g_object_bind_property (shell_screenshot_ui_get_default (), "screencast-in-progress",
                          remote_access, "screencast-in-progress", G_BINDING_SYNC_CREATE);
  location = SHELL_SYSTEM_INDICATOR (shell_location_indicator_new ());
  thunderbolt = SHELL_SYSTEM_INDICATOR (shell_thunderbolt_indicator_new ());
  night_light = SHELL_SYSTEM_INDICATOR (shell_night_light_indicator_new ());
  dark_mode = SHELL_SYSTEM_INDICATOR (shell_dark_mode_indicator_new ());
  do_not_disturb = SHELL_SYSTEM_INDICATOR (shell_do_not_disturb_indicator_new ());
  backlight = SHELL_SYSTEM_INDICATOR (shell_backlight_indicator_new ());
  power_profiles = SHELL_SYSTEM_INDICATOR (shell_power_profiles_indicator_new ());
  rfkill = SHELL_SYSTEM_INDICATOR (shell_rfkill_indicator_new ());
  auto_rotate = SHELL_SYSTEM_INDICATOR (shell_auto_rotate_indicator_new ());
  unsafe_mode = unsafe_mode_indicator_new ();
  background_apps = SHELL_SYSTEM_INDICATOR (shell_background_apps_indicator_new ());

  /* privacy-related indicators first */
  clutter_actor_insert_child_at_index (box, CLUTTER_ACTOR (remote_access), pos++);
  clutter_actor_insert_child_at_index (box, CLUTTER_ACTOR (camera), pos++);
  clutter_actor_insert_child_at_index (box, CLUTTER_ACTOR (volume_input), pos++);
  clutter_actor_insert_child_at_index (box, CLUTTER_ACTOR (location), pos++);

  clutter_actor_add_child (box, CLUTTER_ACTOR (brightness));
  clutter_actor_add_child (box, CLUTTER_ACTOR (thunderbolt));
  clutter_actor_add_child (box, CLUTTER_ACTOR (night_light));
  if (network)
    clutter_actor_add_child (box, CLUTTER_ACTOR (network));
  clutter_actor_add_child (box, CLUTTER_ACTOR (dark_mode));
  clutter_actor_add_child (box, CLUTTER_ACTOR (do_not_disturb));
  clutter_actor_add_child (box, CLUTTER_ACTOR (backlight));
  clutter_actor_add_child (box, CLUTTER_ACTOR (bluetooth));
  clutter_actor_add_child (box, CLUTTER_ACTOR (rfkill));
  clutter_actor_add_child (box, CLUTTER_ACTOR (auto_rotate));
  clutter_actor_add_child (box, CLUTTER_ACTOR (volume_output));
  clutter_actor_add_child (box, CLUTTER_ACTOR (unsafe_mode));
  clutter_actor_add_child (box, CLUTTER_ACTOR (power_profiles));
  clutter_actor_add_child (box, CLUTTER_ACTOR (system));

  sibling = shell_quick_settings_menu_get_first_item (menu);
  quick_settings_add_items_before (menu, system, sibling, N_QUICK_SETTINGS_COLUMNS);
  quick_settings_add_items_before (menu, volume_output, sibling, N_QUICK_SETTINGS_COLUMNS);
  quick_settings_add_items_before (menu, volume_input, sibling, N_QUICK_SETTINGS_COLUMNS);
  quick_settings_add_items_before (menu, brightness, sibling, N_QUICK_SETTINGS_COLUMNS);

  quick_settings_add_items_before (menu, camera, sibling, 1);
  quick_settings_add_items_before (menu, remote_access, sibling, 1);
  quick_settings_add_items_before (menu, thunderbolt, sibling, 1);
  quick_settings_add_items_before (menu, location, sibling, 1);
  if (network)
    quick_settings_add_items_before (menu, network, sibling, 1);
  quick_settings_add_items_before (menu, bluetooth, sibling, 1);
  quick_settings_add_items_before (menu, power_profiles, sibling, 1);
  quick_settings_add_items_before (menu, night_light, sibling, 1);
  quick_settings_add_items_before (menu, dark_mode, sibling, 1);
  quick_settings_add_items_before (menu, do_not_disturb, sibling, 1);
  quick_settings_add_items_before (menu, backlight, sibling, 1);
  quick_settings_add_items_before (menu, rfkill, sibling, 1);
  quick_settings_add_items_before (menu, auto_rotate, sibling, 1);
  quick_settings_add_items_before (menu, unsafe_mode, sibling, 1);

  items = shell_system_indicator_get_quick_settings_items (background_apps);
  for (l = items; l; l = l->next)
    shell_quick_settings_menu_add_item (menu, l->data, N_QUICK_SETTINGS_COLUMNS);
  g_list_free (items);
}

static void
quick_settings_constructed (GObject *object)
{
  ShellQuickSettings *self = QUICK_SETTINGS (object);

  G_OBJECT_CLASS (quick_settings_parent_class)->constructed (object);

  clutter_actor_set_accessible_name (CLUTTER_ACTOR (self),
                                     C_("System menu in the top bar", "System"));

  self->indicators = g_object_new (ST_TYPE_BOX_LAYOUT,
                                   "style-class", "panel-status-indicators-box",
                                   NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->indicators);

  shell_panel_button_set_menu (SHELL_PANEL_BUTTON (self),
                               SHELL_POPUP_MENU_BASE (shell_quick_settings_menu_new (CLUTTER_ACTOR (self),
                                                                                     N_QUICK_SETTINGS_COLUMNS)));
}

static void
quick_settings_dispose (GObject *object)
{
  g_clear_object (&QUICK_SETTINGS (object)->brightness_manager);

  G_OBJECT_CLASS (quick_settings_parent_class)->dispose (object);
}

static void
quick_settings_class_init (ShellQuickSettingsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = quick_settings_constructed;
  object_class->dispose = quick_settings_dispose;
}

static void
quick_settings_init (ShellQuickSettings *self)
{
}

/* ShellPanel */

struct _ShellPanel
{
  StWidget parent_instance;

  ShellMessageTray *message_tray;
  ShellBrightnessManager *brightness_manager;
  ShellPanelAutohide *autohide;
  ShellPopupMenuManager *menu_manager;

  ClutterActor *left_box;
  ClutterActor *center_box;
  ClutterActor *right_box;
  ShellTrayArea *tray;
  ClutterAction *click_gesture;

  GHashTable *status_area;  /* role -> ClutterActor (unowned) */
  char *session_style;
};

G_DEFINE_FINAL_TYPE (ShellPanel, shell_panel, ST_TYPE_WIDGET)

static void
on_screen_recording_stop (void)
{
  shell_screenshot_ui_stop_screencast (shell_screenshot_ui_get_default ());
}

static ClutterActor *
shell_panel_create_indicator (ShellPanel *self,
                              const char *role)
{
  if (g_str_equal (role, "activities"))
    return g_object_new (ACTIVITIES_TYPE_BUTTON,
                         "menu-alignment", 0.0f,
                         "dont-create-menu", TRUE,
                         NULL);
  if (g_str_equal (role, "quickSettings"))
    {
      ShellQuickSettings *qs = g_object_new (QUICK_TYPE_SETTINGS,
                                        "menu-alignment", 0.0f,
                                        "dont-create-menu", TRUE,
                                        NULL);

      if (self->brightness_manager)
        qs->brightness_manager = g_object_ref (self->brightness_manager);
      quick_settings_setup_indicators (qs);
      return CLUTTER_ACTOR (qs);
    }
  if (g_str_equal (role, "dateMenu"))
    return CLUTTER_ACTOR (shell_date_menu_button_new (self->message_tray));
  if (g_str_equal (role, "a11y"))
    return CLUTTER_ACTOR (shell_accessibility_indicator_new ());
  if (g_str_equal (role, "keyboard"))
    return CLUTTER_ACTOR (shell_input_source_indicator_new ());
  if (g_str_equal (role, "dwellClick"))
    return CLUTTER_ACTOR (shell_dwell_click_indicator_new ());
  if (g_str_equal (role, "screenRecording"))
    {
      ShellScreenRecordingIndicator *indicator = shell_screen_recording_indicator_new ();

      g_object_bind_property (shell_screenshot_ui_get_default (), "screencast-in-progress",
                              indicator, "screencast-in-progress", G_BINDING_SYNC_CREATE);
      g_signal_connect (indicator, "stop", G_CALLBACK (on_screen_recording_stop), NULL);
      return CLUTTER_ACTOR (indicator);
    }
  if (g_str_equal (role, "screenSharing"))
    return CLUTTER_ACTOR (shell_screen_sharing_indicator_new ());

  return NULL;
}

static void
shell_panel_get_preferred_width (ClutterActor *actor,
                                 float         for_height,
                                 float        *min_width,
                                 float        *nat_width)
{
  ShellLayoutMonitor *primary =
    shell_layout_manager_get_primary_monitor (shell_layout_manager_get_default ());

  if (min_width)
    *min_width = 0;
  if (nat_width)
    *nat_width = primary ? shell_layout_monitor_get_width (primary) : 0;
}

static void
shell_panel_allocate (ClutterActor          *actor,
                      const ClutterActorBox *box)
{
  ShellPanel *self = SHELL_PANEL (actor);
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  ShellLayoutMonitor *monitor;
  gboolean rtl = shell_util_is_rtl (actor);
  float alloc_width = box->x2 - box->x1;
  float alloc_height = box->y2 - box->y1;
  float left_nat, center_nat, right_nat, side_width;
  float center_offset = 0;
  ClutterActorBox child_box;

  clutter_actor_set_allocation (actor, box);

  clutter_actor_get_preferred_width (self->left_box, -1, NULL, &left_nat);
  clutter_actor_get_preferred_width (self->center_box, -1, NULL, &center_nat);
  clutter_actor_get_preferred_width (self->right_box, -1, NULL, &right_nat);

  /* centre the middle box on the work area, not the monitor */
  monitor = shell_layout_manager_find_monitor_for_actor (layout, actor);
  if (monitor)
    {
      MtkRectangle work_area;

      shell_layout_manager_get_work_area_for_monitor (layout,
                                                      shell_layout_monitor_get_index (monitor),
                                                      &work_area);
      center_offset = 2 * (work_area.x - shell_layout_monitor_get_x (monitor)) +
                      work_area.width - shell_layout_monitor_get_width (monitor);
    }

  side_width = MAX (0, (alloc_width - center_nat + center_offset) / 2);

  child_box.y1 = 0;
  child_box.y2 = alloc_height;
  if (rtl)
    {
      child_box.x1 = MAX (alloc_width - MIN (floorf (side_width), left_nat), 0);
      child_box.x2 = alloc_width;
    }
  else
    {
      child_box.x1 = 0;
      child_box.x2 = MIN (floorf (side_width), left_nat);
    }
  clutter_actor_allocate (self->left_box, &child_box);

  child_box.x1 = ceilf (side_width);
  child_box.x2 = child_box.x1 + center_nat;
  clutter_actor_allocate (self->center_box, &child_box);

  if (rtl)
    {
      child_box.x1 = 0;
      child_box.x2 = MIN (floorf (side_width), right_nat);
    }
  else
    {
      child_box.x1 = MAX (alloc_width - MIN (floorf (side_width), right_nat), 0);
      child_box.x2 = alloc_width;
    }
  clutter_actor_allocate (self->right_box, &child_box);
}

static MetaWindow *
shell_panel_get_draggable_window (float stage_x)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  MetaWorkspaceManager *manager = meta_display_get_workspace_manager (display);
  MetaWorkspace *workspace = meta_workspace_manager_get_active_workspace (manager);
  GList *windows = meta_workspace_list_windows (workspace);
  GSList *list = NULL, *sorted, *l;
  MetaWindow *found = NULL;
  GList *w;

  for (w = windows; w; w = w->next)
    list = g_slist_prepend (list, w->data);

  /* topmost first */
  sorted = g_slist_reverse (meta_display_sort_windows_by_stacking (display, list));
  g_slist_free (list);

  for (l = sorted; l; l = l->next)
    {
      MetaWindow *window = l->data;
      MtkRectangle rect;

      meta_window_get_frame_rect (window, &rect);
      if (meta_window_is_on_primary_monitor (window) &&
          meta_window_showing_on_its_workspace (window) &&
          meta_window_get_window_type (window) != META_WINDOW_DESKTOP &&
          (meta_window_get_maximize_flags (window) & META_MAXIMIZE_VERTICAL) &&
          stage_x > rect.x && stage_x < rect.x + rect.width)
        {
          found = window;
          break;
        }
    }

  g_slist_free (sorted);
  g_list_free (windows);
  return found;
}

static void
on_window_drag_recognize (ShellPanel *self)
{
  ShellGlobal *global = shell_global_get ();
  ClutterGesture *gesture = CLUTTER_GESTURE (self->click_gesture);
  const ClutterEvent *event;
  ClutterStage *stage;
  ClutterBackend *backend;
  ClutterSprite *sprite;
  graphene_point_t coords;
  MetaWindow *window;

  if (shell_global_get_modal_count (global) > 0)
    return;

  event = clutter_gesture_get_point_event (gesture, 0);
  stage = shell_global_get_stage (global);
  backend = clutter_context_get_backend (clutter_actor_get_context (CLUTTER_ACTOR (stage)));
  sprite = clutter_backend_get_sprite (backend, stage, event);

  clutter_gesture_get_point_coords_abs (gesture, 0, &coords);
  window = shell_panel_get_draggable_window (coords.x);
  if (!window)
    return;

  meta_window_begin_grab_op (window, META_GRAB_OP_MOVING, sprite,
                             clutter_event_get_time (event), &coords);
}

static void shell_panel_toggle_menu_shown (ClutterActor *indicator);

static void
shell_panel_toggle_menu (ShellPanel   *self,
                         ClutterActor *indicator)
{
  /* A bar shown only in the overview comes in for its menu shortcuts, as
   * the Hide Top Bar extension's did; the open menu then keeps it shown */
  if (self->autohide && indicator)
    {
      shell_panel_autohide_hold (self->autohide, TRUE);
      shell_panel_toggle_menu_shown (indicator);
      shell_panel_autohide_hold (self->autohide, FALSE);
      return;
    }

  shell_panel_toggle_menu_shown (indicator);
}

static void
shell_panel_toggle_menu_shown (ClutterActor *indicator)
{
  ShellPopupMenuBase *menu;

  /* not supported by the current session mode */
  if (!indicator || !clutter_actor_is_mapped (indicator) ||
      !SHELL_IS_PANEL_BUTTON (indicator) || !clutter_actor_get_reactive (indicator))
    return;

  menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator));
  if (!menu)
    return;

  shell_popup_menu_base_toggle (menu);
  if (shell_popup_menu_base_get_is_open (menu))
    st_widget_navigate_focus (ST_WIDGET (shell_popup_menu_base_get_actor (menu)),
                              NULL, ST_DIR_TAB_FORWARD, FALSE);
}

static void
shell_panel_close_menu (ClutterActor *indicator)
{
  ShellPopupMenuBase *menu;

  if (!indicator || !clutter_actor_is_mapped (indicator) ||
      !SHELL_IS_PANEL_BUTTON (indicator) || !clutter_actor_get_reactive (indicator))
    return;

  menu = shell_panel_button_get_menu (SHELL_PANEL_BUTTON (indicator));
  if (menu)
    shell_popup_menu_base_close (menu, SHELL_POPUP_ANIMATION_FULL);
}

static ClutterActor *
indicator_get_container (ClutterActor *indicator)
{
  return CLUTTER_ACTOR (shell_panel_button_box_get_container (SHELL_PANEL_BUTTON_BOX (indicator)));
}

static void
on_menu_open_state_changed (ShellPopupMenuBase *menu,
                            gboolean            open,
                            ShellPanel         *self)
{
  ClutterActor *indicator = g_object_get_data (G_OBJECT (menu), "shell-panel-indicator");
  ClutterActor *container;
  ClutterActorAlign alignment;
  gboolean known = TRUE;

  /* Disposing: the indicators' menus close as their buttons go, after the
   * boxes and the tray are gone */
  if (!self->status_area)
    return;

  if (indicator)
    {
      container = indicator_get_container (indicator);
      if (clutter_actor_contains (self->left_box, container))
        alignment = CLUTTER_ACTOR_ALIGN_START;
      else if (clutter_actor_contains (self->center_box, container))
        alignment = CLUTTER_ACTOR_ALIGN_CENTER;
      else if (clutter_actor_contains (self->right_box, container))
        alignment = CLUTTER_ACTOR_ALIGN_END;
      else
        known = FALSE;

      if (known && alignment == shell_message_tray_get_banner_alignment (self->message_tray))
        shell_message_tray_set_banner_blocked (self->message_tray, open);
    }

  if (self->autohide)
    shell_panel_autohide_set_menu_open (self->autohide, open);
}

static void
on_menu_set (ShellPanelButton *indicator,
             ShellPanel       *self)
{
  ShellPopupMenuBase *menu = shell_panel_button_get_menu (indicator);

  if (!menu || g_object_get_data (G_OBJECT (menu), "shell-panel-indicator"))
    return;

  shell_popup_menu_manager_add_menu (self->menu_manager, menu, -1);
  g_object_set_data (G_OBJECT (menu), "shell-panel-indicator", indicator);
  g_signal_connect_object (menu, "open-state-changed",
                           G_CALLBACK (on_menu_open_state_changed), self, 0);
}

static void
on_indicator_destroy (ClutterActor *indicator,
                      ShellPanel   *self)
{
  GHashTableIter iter;
  gpointer value;

  if (!self->status_area)
    return;

  g_hash_table_iter_init (&iter, self->status_area);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      if (value == indicator)
        g_hash_table_iter_remove (&iter);
    }
}

static ClutterActor *
shell_panel_ensure_indicator (ShellPanel *self,
                              const char *role)
{
  ClutterActor *indicator = g_hash_table_lookup (self->status_area, role);

  if (indicator)
    return indicator;

  indicator = shell_panel_create_indicator (self, role);
  if (!indicator)
    {
      g_warning ("Top bar: item '%s' is not implemented", role);
      return NULL;
    }

  g_hash_table_insert (self->status_area, g_strdup (role), indicator);
  g_signal_connect_object (indicator, "destroy",
                           G_CALLBACK (on_indicator_destroy), self, 0);
  if (SHELL_IS_PANEL_BUTTON (indicator))
    {
      g_signal_connect_object (indicator, "menu-set", G_CALLBACK (on_menu_set), self, 0);
      on_menu_set (SHELL_PANEL_BUTTON (indicator), self);
    }

  return indicator;
}

static void
shell_panel_update_box (ShellPanel   *self,
                        char        **roles,
                        ClutterActor *box)
{
  int n_children = clutter_actor_get_n_children (box);
  int i;

  for (i = 0; roles && roles[i]; i++)
    {
      ClutterActor *indicator = shell_panel_ensure_indicator (self, roles[i]);
      ClutterActor *container, *parent;

      if (!indicator)
        continue;

      container = indicator_get_container (indicator);
      clutter_actor_show (container);

      parent = clutter_actor_get_parent (container);
      g_object_ref (container);
      if (parent)
        clutter_actor_remove_child (parent, container);
      clutter_actor_insert_child_at_index (box, container, i + n_children);
      g_object_unref (container);
    }
}

static void
shell_panel_update (ShellPanel *self)
{
  ShellSessionMode *mode = shell_session_mode_get_default ();
  g_auto (GStrv) left = NULL, center = NULL, right = NULL;
  g_autofree char *style = NULL;
  GHashTableIter iter;
  gpointer value;

  g_object_get (mode,
                "panel-left", &left,
                "panel-center", &center,
                "panel-right", &right,
                "panel-style", &style,
                NULL);

  g_hash_table_iter_init (&iter, self->status_area);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    clutter_actor_hide (indicator_get_container (value));

  shell_panel_update_box (self, left, self->left_box);
  shell_panel_update_box (self, center, self->center_box);
  shell_panel_update_box (self, right, self->right_box);

  shell_actor_set_visible (CLUTTER_ACTOR (self->tray),
                             !shell_session_mode_get_is_locked (mode) &&
                             !shell_session_mode_get_is_greeter (mode));

  if (left && g_strv_contains ((const char * const *) left, "dateMenu"))
    shell_message_tray_set_banner_alignment (self->message_tray, CLUTTER_ACTOR_ALIGN_START);
  else if (right && g_strv_contains ((const char * const *) right, "dateMenu"))
    shell_message_tray_set_banner_alignment (self->message_tray, CLUTTER_ACTOR_ALIGN_END);
  else
    shell_message_tray_set_banner_alignment (self->message_tray, CLUTTER_ACTOR_ALIGN_CENTER);

  if (self->session_style)
    st_widget_remove_style_class_name (ST_WIDGET (self), self->session_style);
  g_clear_pointer (&self->session_style, g_free);

  if (style && *style)
    {
      self->session_style = g_steal_pointer (&style);
      st_widget_add_style_class_name (ST_WIDGET (self), self->session_style);
    }
}

static gboolean
on_unfocus_binding (GObject             *object,
                    const char          *action_name,
                    guint                key_val,
                    ClutterModifierType  modifiers,
                    gpointer             user_data)
{
  ShellGlobal *global = shell_global_get ();

  meta_display_focus_default_window (shell_global_get_display (global),
                                     shell_global_get_current_time (global));
  return CLUTTER_EVENT_STOP;
}

static void
on_overview_showing (ShellPanel *self)
{
  st_widget_add_style_pseudo_class (ST_WIDGET (self), "overview");
}

static void
on_overview_hiding (ShellPanel *self)
{
  st_widget_remove_style_pseudo_class (ST_WIDGET (self), "overview");
}

static void
on_tray_menu_open_changed (ShellTrayArea *tray,
                           gboolean       open,
                           ShellPanel    *self)
{
  if (self->autohide)
    shell_panel_autohide_set_menu_open (self->autohide, open);
}

static void
on_autohide_active_changed (ShellPanel *self)
{
  shell_layout_manager_queue_update_regions (shell_layout_manager_get_default ());
}

static void
shell_panel_dispose (GObject *object)
{
  ShellPanel *self = SHELL_PANEL (object);

  g_clear_object (&self->autohide);
  g_clear_object (&self->menu_manager);
  g_clear_object (&self->message_tray);
  g_clear_object (&self->brightness_manager);
  g_clear_pointer (&self->status_area, g_hash_table_unref);

  G_OBJECT_CLASS (shell_panel_parent_class)->dispose (object);
}

static void
shell_panel_finalize (GObject *object)
{
  g_free (SHELL_PANEL (object)->session_style);

  G_OBJECT_CLASS (shell_panel_parent_class)->finalize (object);
}

static void
shell_panel_class_init (ShellPanelClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  ClutterBindingPool *pool;

  object_class->dispose = shell_panel_dispose;
  object_class->finalize = shell_panel_finalize;

  actor_class->get_preferred_width = shell_panel_get_preferred_width;
  actor_class->allocate = shell_panel_allocate;

  pool = clutter_binding_pool_get_for_class (klass);
  clutter_binding_pool_install_action (pool, "unfocus", CLUTTER_KEY_Escape, 0,
                                       G_CALLBACK (on_unfocus_binding), NULL, NULL);
}

static void
shell_panel_init (ShellPanel *self)
{
  self->status_area = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
}

/**
 * shell_panel_new:
 * @message_tray: the message tray, whose banners avoid the open menus
 * @brightness_manager: (nullable): drives the brightness slider
 *
 * Creates the top bar, puts it in the layout manager's panel box and sets
 * up its autohide.
 *
 * Returns: (transfer none): the top bar
 */
ShellPanel *
shell_panel_new (ShellMessageTray       *message_tray,
                 ShellBrightnessManager *brightness_manager)
{
  ShellGlobal *global = shell_global_get ();
  ShellLayoutManager *layout = shell_layout_manager_get_default ();
  ShellOverview *overview = shell_overview_get_default ();
  ShellPanel *self;
  ClutterActor *actor;

  self = g_object_new (SHELL_TYPE_PANEL,
                       "name", "panel",
                       "reactive", TRUE,
                       NULL);
  actor = CLUTTER_ACTOR (self);

  self->message_tray = g_object_ref (message_tray);
  if (brightness_manager)
    self->brightness_manager = g_object_ref (brightness_manager);

  /* Flattened only while it fades. GNOME (2018, before regional redraws and
   * culling) cached the whole bar offscreen so a window redrawing beneath it
   * wouldn't repaint it; windows are now kept below the bar, and a redraw
   * there paints only the items it touches. The cache's cost stayed: any
   * change in the bar (the clock each minute, an indicator) repainted every
   * item into it, uncullable, and the whole bar's texture. */
  clutter_actor_set_offscreen_redirect (actor, CLUTTER_OFFSCREEN_REDIRECT_AUTOMATIC_FOR_OPACITY);
  shell_blur_manager_add (shell_blur_manager_get_default (), actor, SHELL_BLUR_TARGET_PANEL);

  self->menu_manager = shell_popup_menu_manager_new (SHELL_ACTION_MODE_POPUP);

  self->left_box = g_object_new (ST_TYPE_BOX_LAYOUT, "name", "panelLeft", NULL);
  clutter_actor_add_child (actor, self->left_box);
  self->center_box = g_object_new (ST_TYPE_BOX_LAYOUT, "name", "panelCenter", NULL);
  clutter_actor_add_child (actor, self->center_box);
  self->right_box = g_object_new (ST_TYPE_BOX_LAYOUT, "name", "panelRight", NULL);
  clutter_actor_add_child (actor, self->right_box);

  self->tray = shell_tray_area_new (shell_layout_manager_get_ui_group (layout));
  g_signal_connect_object (self->tray, "menu-open-changed",
                           G_CALLBACK (on_tray_menu_open_changed), self, 0);
  clutter_actor_insert_child_at_index (self->right_box, CLUTTER_ACTOR (self->tray), 0);

  self->click_gesture = clutter_click_gesture_new ();
  clutter_click_gesture_set_recognize_on_press (CLUTTER_CLICK_GESTURE (self->click_gesture), TRUE);
  g_signal_connect_object (self->click_gesture, "recognize",
                           G_CALLBACK (on_window_drag_recognize), self, G_CONNECT_SWAPPED);
  clutter_actor_add_action_full (actor, "window-drag", CLUTTER_PHASE_TARGET, self->click_gesture);

  g_signal_connect_object (overview, "showing", G_CALLBACK (on_overview_showing),
                           self, G_CONNECT_SWAPPED);
  g_signal_connect_object (overview, "hiding", G_CALLBACK (on_overview_hiding),
                           self, G_CONNECT_SWAPPED);

  clutter_actor_add_child (shell_layout_manager_get_panel_box (layout), actor);
  shell_ctrl_alt_tab_manager_add_group (shell_ctrl_alt_tab_manager_get_default (),
                                        actor, _("Top Bar"), "shell-focus-top-bar-symbolic",
                                        SHELL_CTRL_ALT_TAB_SORT_GROUP_TOP);

  g_signal_connect_object (shell_session_mode_get_default (), "updated",
                           G_CALLBACK (shell_panel_update), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (shell_global_get_display (global), "workareas-changed",
                           G_CALLBACK (clutter_actor_queue_relayout), self, G_CONNECT_SWAPPED);
  shell_panel_update (self);

  self->autohide = shell_panel_autohide_new (shell_layout_manager_get_panel_box (layout),
                                             ST_WIDGET (self));
  g_object_set (layout, "panel-autohide", self->autohide, NULL);
  g_signal_connect_object (self->autohide, "notify::active",
                           G_CALLBACK (on_autohide_active_changed), self, G_CONNECT_SWAPPED);

  return self;
}

/**
 * shell_panel_get_indicator:
 * @self: the top bar
 * @role: the item's role, as the session mode names it (e.g. `dateMenu`)
 *
 * Returns: (transfer none) (nullable): the top bar item for @role, if it has
 *   been created
 */
ClutterActor *
shell_panel_get_indicator (ShellPanel *self,
                           const char *role)
{
  g_return_val_if_fail (SHELL_IS_PANEL (self), NULL);

  return g_hash_table_lookup (self->status_area, role);
}

/**
 * shell_panel_get_menu_manager:
 * @self: the top bar
 *
 * Returns: (transfer none): the manager of the top bar's menus
 */
ShellPopupMenuManager *
shell_panel_get_menu_manager (ShellPanel *self)
{
  g_return_val_if_fail (SHELL_IS_PANEL (self), NULL);

  return self->menu_manager;
}

void
shell_panel_toggle_calendar (ShellPanel *self)
{
  shell_panel_toggle_menu (self, shell_panel_get_indicator (self, "dateMenu"));
}

void
shell_panel_toggle_quick_settings (ShellPanel *self)
{
  shell_panel_toggle_menu (self, shell_panel_get_indicator (self, "quickSettings"));
}

void
shell_panel_close_calendar (ShellPanel *self)
{
  shell_panel_close_menu (shell_panel_get_indicator (self, "dateMenu"));
}

void
shell_panel_close_quick_settings (ShellPanel *self)
{
  shell_panel_close_menu (shell_panel_get_indicator (self, "quickSettings"));
}
