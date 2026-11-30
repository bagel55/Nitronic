#include "config.h"

#include "shell-workspace-background.h"

#include "shell-background.h"
#include "shell-global.h"
#include "shell-layout-manager.h"
#include <meta/meta-background-content.h>
#include <meta/meta-background-group.h>
#include <meta/meta-workspace-manager.h>
#include <mtk/mtk.h>

#define BACKGROUND_MARGIN 12
#define BACKGROUND_CORNER_RADIUS_PIXELS 30

enum
{
  PROP_0,

  PROP_MONITOR_INDEX,
  PROP_STATE_ADJUSTMENT_VALUE,

  PROP_LAST
};

static GParamSpec *obj_props[PROP_LAST] = { NULL, };

struct _ShellWorkspaceBackground
{
  /*< private >*/
  StWidget parent_instance;

  int monitor_index;
  double state_adjustment_value;

  MtkRectangle work_area;
  MtkRectangle monitor_geometry;

  StAdjustment *state_adjustment;
  ShellBackgroundManager *bg_manager;
};

G_DEFINE_TYPE (ShellWorkspaceBackground, shell_workspace_background, ST_TYPE_WIDGET);

#define EPSILON (1e-10)

static void
on_workareas_changed (ShellWorkspaceBackground *self)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);
  MetaWorkspaceManager *workspace_manager = shell_global_get_workspace_manager (global);
  MetaWorkspace *workspace =
    meta_workspace_manager_get_workspace_by_index (workspace_manager, 0);

  meta_workspace_get_work_area_for_monitor (workspace,
                                            self->monitor_index,
                                            &self->work_area);

  meta_display_get_monitor_geometry (display,
                                     self->monitor_index,
                                     &self->monitor_geometry);
}

static void
shell_workspace_background_allocate (ClutterActor          *actor,
                                     const ClutterActorBox *box)
{
  ShellWorkspaceBackground *self = SHELL_WORKSPACE_BACKGROUND (actor);
  ShellGlobal *global = shell_global_get ();
  ClutterStage *stage = shell_global_get_stage (global);
  StThemeContext *context = st_theme_context_get_for_stage (stage);
  StThemeNode *theme_node = st_widget_get_theme_node (ST_WIDGET (actor));
  ClutterActorBox scaled_box, my_box, content_box;
  ClutterActor *child;
  float content_width, content_height;
  float scaled_width, scaled_height;
  float x_scale, y_scale;
  float width, height;
  int left_offset, right_offset;
  int top_offset, bottom_offset;
  int scale_factor;

  scale_factor = st_theme_context_get_scale_factor (context);

  clutter_actor_box_get_size (box, &width, &height);
  scaled_height = height - BACKGROUND_MARGIN * 2 * scale_factor;
  scaled_width = (scaled_height / height) * width;

  scaled_box.x1 = box->x1 + (width - scaled_width) / 2;
  scaled_box.y1 = box->y1 + (height - scaled_height) / 2;
  clutter_actor_box_set_size (&scaled_box, scaled_width, scaled_height);

  clutter_actor_box_interpolate(box, &scaled_box,
                                self->state_adjustment_value, &my_box);

  clutter_actor_set_allocation (actor, &my_box);

  st_theme_node_get_content_box (theme_node, &my_box, &content_box);

  child = clutter_actor_get_first_child (actor);
  clutter_actor_allocate (child, &content_box);

  clutter_actor_box_get_size (&content_box, &content_width, &content_height);
  x_scale = content_width / self->work_area.width;
  y_scale = content_height / self->work_area.height;

  left_offset = self->work_area.x - self->monitor_geometry.x;
  top_offset = self->work_area.y - self->monitor_geometry.y;
  right_offset = self->monitor_geometry.width - self->work_area.width - left_offset;
  bottom_offset = self->monitor_geometry.height - self->work_area.height - top_offset;

  clutter_actor_box_set_origin (&content_box,
                                -left_offset * x_scale,
                                -top_offset * y_scale);
  clutter_actor_box_set_size (&content_box,
                              content_width + (left_offset + right_offset) * x_scale,
                              content_height + (top_offset + bottom_offset) * y_scale);

  child = clutter_actor_get_first_child (child);
  clutter_actor_allocate (child, &content_box);
}

static void
shell_workspace_background_constructed (GObject *object)
{
  G_OBJECT_CLASS (shell_workspace_background_parent_class)->constructed (object);

  on_workareas_changed (SHELL_WORKSPACE_BACKGROUND (object));
}

static void
shell_workspace_background_get_property (GObject      *gobject,
                                         unsigned int  property_id,
                                         GValue       *value,
                                         GParamSpec   *pspec)
{
  ShellWorkspaceBackground *self = SHELL_WORKSPACE_BACKGROUND (gobject);

  switch (property_id)
    {
    case PROP_MONITOR_INDEX:
      g_value_set_int (value, self->monitor_index);
      break;

    case PROP_STATE_ADJUSTMENT_VALUE:
      g_value_set_double (value, self->state_adjustment_value);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (gobject, property_id, pspec);
    }
}

static void
shell_workspace_background_set_property (GObject      *gobject,
                                         unsigned int  property_id,
                                         const GValue *value,
                                         GParamSpec   *pspec)
{
  ShellWorkspaceBackground *self = SHELL_WORKSPACE_BACKGROUND (gobject);

  switch (property_id)
    {
    case PROP_MONITOR_INDEX:
      self->monitor_index = g_value_get_int (value);
      break;

    case PROP_STATE_ADJUSTMENT_VALUE:
      shell_workspace_background_set_state_adjustment_value (self, g_value_get_double (value));
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (gobject, property_id, pspec);
    }
}

static void
shell_workspace_background_class_init (ShellWorkspaceBackgroundClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);

  actor_class->allocate = shell_workspace_background_allocate;

  gobject_class->constructed = shell_workspace_background_constructed;
  gobject_class->get_property = shell_workspace_background_get_property;
  gobject_class->set_property = shell_workspace_background_set_property;

  /**
   * ShellWorkspaceBackground:monitor-index:
   */
  obj_props[PROP_MONITOR_INDEX] =
    g_param_spec_int ("monitor-index", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_CONSTRUCT_ONLY |
                      G_PARAM_STATIC_STRINGS);

  /**
   * ShellWorkspaceBackground:state-adjustment-value:
   */
  obj_props[PROP_STATE_ADJUSTMENT_VALUE] =
    g_param_spec_double ("state-adjustment-value", NULL, NULL,
                         -G_MAXDOUBLE, G_MAXDOUBLE, 0.0,
                         G_PARAM_READWRITE |
                         G_PARAM_STATIC_STRINGS |
                         G_PARAM_EXPLICIT_NOTIFY);

  g_object_class_install_properties (gobject_class, PROP_LAST, obj_props);
}

static void
shell_workspace_background_init (ShellWorkspaceBackground *self)
{
  ShellGlobal *global = shell_global_get ();
  MetaDisplay *display = shell_global_get_display (global);

  g_signal_connect_object (display, "workareas-changed",
                           G_CALLBACK (on_workareas_changed),
                           self, G_CONNECT_SWAPPED);
}

int
shell_workspace_background_get_monitor_index (ShellWorkspaceBackground *self)
{
  g_return_val_if_fail (SHELL_IS_WORKSPACE_BACKGROUND (self), -1);

  return self->monitor_index;
}

double
shell_workspace_background_get_state_adjustment_value (ShellWorkspaceBackground *self)
{
  g_return_val_if_fail (SHELL_IS_WORKSPACE_BACKGROUND (self), -1);

  return self->state_adjustment_value;
}

void
shell_workspace_background_set_state_adjustment_value (ShellWorkspaceBackground *self,
                                                       double                    value)
{
  g_return_if_fail (SHELL_IS_WORKSPACE_BACKGROUND (self));

  if (fabs (self->state_adjustment_value - value) < EPSILON)
    return;

  self->state_adjustment_value = value;
  g_object_notify_by_pspec (G_OBJECT (self), obj_props[PROP_STATE_ADJUSTMENT_VALUE]);
}

static MetaBackgroundContent *
background_content (ShellWorkspaceBackground *self)
{
  ClutterActor *actor = shell_background_manager_get_background_actor (self->bg_manager);

  return actor ? META_BACKGROUND_CONTENT (clutter_actor_get_content (actor)) : NULL;
}

static void
update_border_radius (ShellWorkspaceBackground *self)
{
  StThemeContext *context = st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ()));
  float corner_radius = st_theme_context_get_scale_factor (context) * BACKGROUND_CORNER_RADIUS_PIXELS;
  MetaBackgroundContent *content = background_content (self);

  if (content)
    meta_background_content_set_rounded_clip_radius (content,
                                                     corner_radius * st_adjustment_get_value (self->state_adjustment));
}

static void
update_rounded_clip_bounds (ShellWorkspaceBackground *self)
{
  MetaBackgroundContent *content = background_content (self);
  graphene_rect_t rect;

  if (!content)
    return;

  graphene_rect_init (&rect,
                      self->work_area.x - self->monitor_geometry.x,
                      self->work_area.y - self->monitor_geometry.y,
                      self->work_area.width, self->work_area.height);
  meta_background_content_set_rounded_clip_bounds (content, &rect);
}

static void
on_state_changed (ShellWorkspaceBackground *self)
{
  update_border_radius (self);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
on_bg_changed (ShellWorkspaceBackground *self)
{
  update_rounded_clip_bounds (self);
  update_border_radius (self);
}

static void
on_work_area_changed (ShellWorkspaceBackground *self)
{
  update_rounded_clip_bounds (self);
  clutter_actor_queue_relayout (CLUTTER_ACTOR (self));
}

static void
on_destroy (ShellWorkspaceBackground *self)
{
  if (self->bg_manager)
    {
      shell_background_manager_destroy (self->bg_manager);
      g_clear_object (&self->bg_manager);
    }
  g_clear_object (&self->state_adjustment);
}

/**
 * shell_workspace_background_new:
 * @monitor_index: the monitor whose background to show
 * @state_adjustment: the workspace state, 0 on screen to 1 in the window picker
 *
 * Returns: (transfer floating): the background of a workspace in the
 *   window picker, shrinking and rounding with @state_adjustment
 */
ShellWorkspaceBackground *
shell_workspace_background_new (int           monitor_index,
                                StAdjustment *state_adjustment)
{
  ShellWorkspaceBackground *self = g_object_new (SHELL_TYPE_WORKSPACE_BACKGROUND,
                                                 "style-class", "workspace-background",
                                                 "x-expand", TRUE,
                                                 "y-expand", TRUE,
                                                 "monitor-index", monitor_index,
                                                 NULL);
  ClutterActor *bin, *group;

  self->state_adjustment = g_object_ref (state_adjustment);
  g_signal_connect_object (state_adjustment, "notify::value",
                           G_CALLBACK (on_state_changed), self, G_CONNECT_SWAPPED);
  g_object_bind_property (state_adjustment, "value", self, "state-adjustment-value",
                          G_BINDING_SYNC_CREATE);

  bin = clutter_actor_new ();
  clutter_actor_set_layout_manager (bin, clutter_bin_layout_new ());
  clutter_actor_set_clip_to_allocation (bin, TRUE);

  group = meta_background_group_new ();
  clutter_actor_set_layout_manager (group, clutter_bin_layout_new ());
  clutter_actor_set_x_expand (group, TRUE);
  clutter_actor_set_y_expand (group, TRUE);
  clutter_actor_add_child (bin, group);
  clutter_actor_add_child (CLUTTER_ACTOR (self), bin);

  self->bg_manager = g_object_new (SHELL_TYPE_BACKGROUND_MANAGER,
                                   "container", group,
                                   "monitor-index", monitor_index,
                                   "control-position", FALSE,
                                   "use-content-size", FALSE,
                                   NULL);
  g_signal_connect_object (self->bg_manager, "changed",
                           G_CALLBACK (on_bg_changed), self, G_CONNECT_SWAPPED);

  g_signal_connect_object (shell_global_get_display (shell_global_get ()), "workareas-changed",
                           G_CALLBACK (on_work_area_changed), self, G_CONNECT_SWAPPED | G_CONNECT_AFTER);
  update_rounded_clip_bounds (self);
  update_border_radius (self);

  g_signal_connect (self, "destroy", G_CALLBACK (on_destroy), NULL);

  return self;
}
