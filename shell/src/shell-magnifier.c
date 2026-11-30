/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The screen magnifier (Zoom): a magnified clone of the whole UI, with the
 * pointer drawn on top, following the pointer, keyboard focus and the text
 * caret, with optional crosshairs and color effects.
 */
#include "config.h"

#include <atspi/atspi.h>
#include <gsettings-desktop-schemas/gdesktop-enums.h>
#include <math.h>
#include <meta/compositor.h>
#include <meta/display.h>
#include <meta/meta-background-actor.h>
#include <meta/meta-background-content.h>
#include <meta/meta-background.h>
#include <meta/meta-backend.h>
#include <meta/meta-cursor-tracker.h>
#include <meta/meta-later.h>
#include <meta/meta-monitor-manager.h>
#include <meta/prefs.h>
#include <meta/window.h>
#include <st/st.h>

#include "shell-magnifier.h"

#include "shell-ease.h"
#include "shell-focus-caret-tracker.h"
#include "shell-global.h"
#include "shell-invert-lightness-effect.h"
#include "shell-util.h"

G_DEFINE_AUTOPTR_CLEANUP_FUNC (AtspiAccessible, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC (AtspiStateSet, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC (AtspiComponent, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC (AtspiText, g_object_unref)

#define CROSSHAIRS_CLIP_SIZE 100
#define NO_CHANGE 0.0
#define POINTER_REST_TIME 1000 /* ms */
#define MOVE_TIME 100

#define MAGNIFIER_SCHEMA          "org.gnome.desktop.a11y.magnifier"
#define SCREEN_POSITION_KEY       "screen-position"
#define MAG_FACTOR_KEY            "mag-factor"
#define INVERT_LIGHTNESS_KEY      "invert-lightness"
#define COLOR_SATURATION_KEY      "color-saturation"
#define BRIGHT_RED_KEY            "brightness-red"
#define BRIGHT_GREEN_KEY          "brightness-green"
#define BRIGHT_BLUE_KEY           "brightness-blue"
#define CONTRAST_RED_KEY          "contrast-red"
#define CONTRAST_GREEN_KEY        "contrast-green"
#define CONTRAST_BLUE_KEY         "contrast-blue"
#define LENS_MODE_KEY             "lens-mode"
#define CLAMP_MODE_KEY            "scroll-at-edges"
#define MOUSE_TRACKING_KEY        "mouse-tracking"
#define FOCUS_TRACKING_KEY        "focus-tracking"
#define CARET_TRACKING_KEY        "caret-tracking"
#define SHOW_CROSS_HAIRS_KEY      "show-cross-hairs"
#define CROSS_HAIRS_THICKNESS_KEY "cross-hairs-thickness"
#define CROSS_HAIRS_COLOR_KEY     "cross-hairs-color"
#define CROSS_HAIRS_OPACITY_KEY   "cross-hairs-opacity"
#define CROSS_HAIRS_LENGTH_KEY    "cross-hairs-length"
#define CROSS_HAIRS_CLIP_KEY      "cross-hairs-clip"

static void
get_screen_size (float *width, float *height)
{
  int w, h;

  meta_display_get_size (shell_global_get_display (shell_global_get ()), &w, &h);
  *width = w;
  *height = h;
}

/* MouseSpriteContent: the cursor image, at the size the cursor has on the
 * monitor it's on */

#define SHELL_TYPE_MOUSE_SPRITE_CONTENT (shell_mouse_sprite_content_get_type ())
G_DECLARE_FINAL_TYPE (ShellMouseSpriteContent, shell_mouse_sprite_content,
                      SHELL, MOUSE_SPRITE_CONTENT, GObject)

struct _ShellMouseSpriteContent
{
  GObject parent_instance;

  CoglTexture *texture;
  float scale;
  float monitor_scale;
};

static void mouse_sprite_content_iface_init (ClutterContentInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE (ShellMouseSpriteContent, shell_mouse_sprite_content, G_TYPE_OBJECT,
                               G_IMPLEMENT_INTERFACE (CLUTTER_TYPE_CONTENT,
                                                      mouse_sprite_content_iface_init))

static gboolean
mouse_sprite_get_preferred_size (ClutterContent *content, float *width, float *height)
{
  ShellMouseSpriteContent *self = SHELL_MOUSE_SPRITE_CONTENT (content);

  if (!self->texture)
    return FALSE;

  if (width)
    *width = cogl_texture_get_width (self->texture) / self->scale;
  if (height)
    *height = cogl_texture_get_height (self->texture) / self->scale;
  return TRUE;
}

static void
mouse_sprite_paint_content (ClutterContent      *content,
                            ClutterActor        *actor,
                            ClutterPaintNode    *node,
                            ClutterPaintContext *paint_context)
{
  ShellMouseSpriteContent *self = SHELL_MOUSE_SPRITE_CONTENT (content);
  ClutterScalingFilter min_filter, mag_filter;
  g_autoptr (ClutterPaintNode) texture_node = NULL;
  ClutterActorBox box;

  if (!self->texture)
    return;

  clutter_actor_get_content_scaling_filters (actor, &min_filter, &mag_filter);
  texture_node = clutter_texture_node_new (self->texture, NULL, min_filter, mag_filter);
  clutter_paint_node_set_name (texture_node, "MouseSpriteContent");
  clutter_paint_node_add_child (node, texture_node);

  clutter_actor_get_content_box (actor, &box);
  clutter_paint_node_add_rectangle (texture_node, &box);
}

static void
mouse_sprite_content_iface_init (ClutterContentInterface *iface)
{
  iface->get_preferred_size = mouse_sprite_get_preferred_size;
  iface->paint_content = mouse_sprite_paint_content;
}

/* A guess at the sprite's scale, until the compositor tells it */
static int
mouse_sprite_texture_scale (ShellMouseSpriteContent *self)
{
  float average;

  if (!self->texture)
    return 1;

  average = (cogl_texture_get_width (self->texture) + cogl_texture_get_height (self->texture)) / 2.0;
  return MAX (1, (int) floor (average / meta_prefs_get_cursor_size () + .1));
}

static gboolean
mouse_sprite_recompute_scale (ShellMouseSpriteContent *self)
{
  float scale = mouse_sprite_texture_scale (self) / self->monitor_scale;

  if (self->scale == scale)
    return FALSE;
  self->scale = scale;
  return TRUE;
}

static void
mouse_sprite_set_texture (ShellMouseSpriteContent *self, CoglTexture *texture)
{
  g_autoptr (CoglTexture) old = NULL;

  if (self->texture == texture)
    return;

  old = g_steal_pointer (&self->texture);
  self->texture = texture ? g_object_ref (texture) : NULL;
  clutter_content_invalidate (CLUTTER_CONTENT (self));

  if (!old || !texture ||
      cogl_texture_get_width (old) != cogl_texture_get_width (texture) ||
      cogl_texture_get_height (old) != cogl_texture_get_height (texture))
    {
      mouse_sprite_recompute_scale (self);
      clutter_content_invalidate_size (CLUTTER_CONTENT (self));
    }
}

static void
mouse_sprite_set_monitor_scale (ShellMouseSpriteContent *self, float monitor_scale)
{
  self->monitor_scale = monitor_scale;
  if (mouse_sprite_recompute_scale (self))
    clutter_content_invalidate_size (CLUTTER_CONTENT (self));
}

static void
shell_mouse_sprite_content_finalize (GObject *object)
{
  g_clear_object (&SHELL_MOUSE_SPRITE_CONTENT (object)->texture);

  G_OBJECT_CLASS (shell_mouse_sprite_content_parent_class)->finalize (object);
}

static void
shell_mouse_sprite_content_class_init (ShellMouseSpriteContentClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = shell_mouse_sprite_content_finalize;
}

static void
shell_mouse_sprite_content_init (ShellMouseSpriteContent *self)
{
  self->scale = 1.0;
  self->monitor_scale = 1.0;
}

/* Crosshairs: four lines meeting at the magnified pointer, with a gap where
 * they meet */

typedef struct
{
  ClutterActor *group;
  ClutterActor *horiz_left, *horiz_right, *vert_top, *vert_bottom;
  float clip_width, clip_height;
  gulong monitors_changed_id;
} Crosshairs;

static void
crosshairs_recenter (Crosshairs *c)
{
  float group_width, group_height, left_length, top_length, thickness;
  float left, right, top, bottom;

  clutter_actor_get_size (c->group, &group_width, &group_height);
  left_length = clutter_actor_get_width (c->horiz_left);
  top_length = clutter_actor_get_height (c->vert_top);
  thickness = clutter_actor_get_height (c->horiz_left);

  left = group_width / 2 - c->clip_width / 2 - left_length - thickness / 2;
  right = group_width / 2 + c->clip_width / 2 + thickness / 2;
  top = group_height / 2 - c->clip_height / 2 - top_length - thickness / 2;
  bottom = group_height / 2 + c->clip_height / 2 + thickness / 2;
  clutter_actor_set_position (c->horiz_left, left, (group_height - thickness) / 2);
  clutter_actor_set_position (c->horiz_right, right, (group_height - thickness) / 2);
  clutter_actor_set_position (c->vert_top, (group_width - thickness) / 2, top);
  clutter_actor_set_position (c->vert_bottom, (group_width - thickness) / 2, bottom);
}

static void
crosshairs_monitors_changed (Crosshairs *c)
{
  float width, height;

  /* Three times the screen, so they can seem endless */
  get_screen_size (&width, &height);
  clutter_actor_set_size (c->group, width * 3, height * 3);
  crosshairs_recenter (c);
}

static Crosshairs *
crosshairs_new (void)
{
  Crosshairs *c = g_new0 (Crosshairs, 1);
  ClutterActor **hairs[] = { &c->horiz_left, &c->horiz_right, &c->vert_top, &c->vert_bottom };

  c->group = g_object_ref_sink (clutter_actor_new ());
  for (guint i = 0; i < G_N_ELEMENTS (hairs); i++)
    {
      *hairs[i] = clutter_actor_new ();
      clutter_actor_add_child (c->group, *hairs[i]);
    }
  crosshairs_monitors_changed (c);
  return c;
}

static void
crosshairs_set_enabled (Crosshairs *c, gboolean enabled)
{
  MetaMonitorManager *monitors =
    meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));

  if (enabled && !c->monitors_changed_id)
    c->monitors_changed_id = g_signal_connect_swapped (monitors, "monitors-changed",
                                                       G_CALLBACK (crosshairs_monitors_changed), c);
  else if (!enabled)
    g_clear_signal_handler (&c->monitors_changed_id, monitors);
}

static void
crosshairs_free (Crosshairs *c)
{
  crosshairs_set_enabled (c, FALSE);
  if (clutter_actor_get_parent (c->group))
    clutter_actor_remove_child (clutter_actor_get_parent (c->group), c->group);
  g_clear_object (&c->group);
  g_free (c);
}

static void
crosshairs_set_color (Crosshairs *c, const char *color_string)
{
  ClutterActor *hairs[] = { c->horiz_left, c->horiz_right, c->vert_top, c->vert_bottom };
  CoglColor color = { 0, 0, 0, 255 };

  cogl_color_from_string (&color, color_string);
  for (guint i = 0; i < G_N_ELEMENTS (hairs); i++)
    clutter_actor_set_background_color (hairs[i], &color);
}

static void
crosshairs_set_opacity (Crosshairs *c, double opacity)
{
  ClutterActor *hairs[] = { c->horiz_left, c->horiz_right, c->vert_top, c->vert_bottom };
  guint8 value = (guint8) CLAMP (opacity * 255, 0, 255);

  for (guint i = 0; i < G_N_ELEMENTS (hairs); i++)
    clutter_actor_set_opacity (hairs[i], value);
}

static void
crosshairs_set_thickness (Crosshairs *c, float thickness)
{
  clutter_actor_set_height (c->horiz_left, thickness);
  clutter_actor_set_height (c->horiz_right, thickness);
  clutter_actor_set_width (c->vert_top, thickness);
  clutter_actor_set_width (c->vert_bottom, thickness);
  crosshairs_recenter (c);
}

static void
crosshairs_set_length (Crosshairs *c, float length)
{
  clutter_actor_set_width (c->horiz_left, length);
  clutter_actor_set_width (c->horiz_right, length);
  clutter_actor_set_height (c->vert_top, length);
  clutter_actor_set_height (c->vert_bottom, length);
  crosshairs_recenter (c);
}

static void
crosshairs_set_clip (Crosshairs *c, gboolean clip)
{
  /* No clipping is a clip of no size */
  c->clip_width = c->clip_height = clip ? CROSSHAIRS_CLIP_SIZE : 0;
  crosshairs_recenter (c);
}

/* ShellMagnifier with its zoom region */

struct _ShellMagnifier
{
  GObject parent_instance;

  ClutterActor *ui_group;
  MetaCursorTracker *cursor_tracker;
  ClutterSeat *seat;
  GSettings *settings;
  ShellFocusCaretTracker *focus_caret_tracker;
  MetaIdleMonitor *idle_monitor;

  ClutterActor *mouse_sprite;
  ShellMouseSpriteContent *sprite_content;
  ClutterActor *cursor_root;
  float x_mouse, y_mouse;
  gulong pointer_position_id;
  guint pointer_position_later_id;
  gulong cursor_changed_id;
  gulong monitors_changed_id;
  gboolean cursor_unfocus_inhibited;
  gboolean cursor_visible_inhibited;

  Crosshairs *crosshairs;

  /* The zoom region */
  GDesktopMagnifierMouseTrackingMode mouse_tracking_mode;
  GDesktopMagnifierFocusTrackingMode focus_tracking_mode;
  GDesktopMagnifierCaretTrackingMode caret_tracking_mode;
  GDesktopMagnifierScreenPosition screen_position;
  gboolean clamp_scrolling_at_edges;
  gboolean lens_mode;
  gboolean invert_lightness;
  double color_saturation;
  double brightness[3];
  double contrast[3];

  ClutterActor *mag_view;
  ClutterActor *main_group;
  ClutterActor *background;
  ClutterActor *ui_group_clone;
  ClutterEffect *inverse;
  ClutterEffect *brightness_contrast;
  ClutterEffect *desaturate;

  float view_port_x, view_port_y, view_port_width, view_port_height;
  float x_center, y_center;
  float x_mag_factor, y_mag_factor;
  gboolean following_cursor;
  float x_focus, y_focus;
  float x_caret, y_caret;
  gboolean have_delayed;
  float x_delayed, y_delayed;
  guint scroll_contents_timer_id;
  gulong caret_moved_id;
  gulong focus_changed_id;
};

G_DEFINE_FINAL_TYPE (ShellMagnifier, shell_magnifier, G_TYPE_OBJECT)

enum
{
  ACTIVE_CHANGED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

typedef struct
{
  gboolean set_mag;
  float x_mag_factor, y_mag_factor;
  gboolean set_center;
  float x_center, y_center;
  gboolean redo_cursor_tracking;
  gboolean animate;
} RoiChange;

static void change_roi (ShellMagnifier *self, RoiChange change);
static void set_screen_position (ShellMagnifier *self, GDesktopMagnifierScreenPosition position);

static gboolean
region_is_active (ShellMagnifier *self)
{
  return self->mag_view != NULL;
}

static void
show_system_cursor (ShellMagnifier *self)
{
  if (self->cursor_unfocus_inhibited)
    {
      clutter_seat_uninhibit_unfocus (self->seat);
      self->cursor_unfocus_inhibited = FALSE;
    }
  if (self->cursor_visible_inhibited)
    {
      meta_cursor_tracker_uninhibit_cursor_visibility (self->cursor_tracker);
      self->cursor_visible_inhibited = FALSE;
    }
}

static void
hide_system_cursor (ShellMagnifier *self)
{
  if (!self->cursor_unfocus_inhibited)
    {
      clutter_seat_inhibit_unfocus (self->seat);
      self->cursor_unfocus_inhibited = TRUE;
    }
  if (!self->cursor_visible_inhibited)
    {
      meta_cursor_tracker_inhibit_cursor_visibility (self->cursor_tracker);
      self->cursor_visible_inhibited = TRUE;
    }
}

static gboolean
is_full_screen (ShellMagnifier *self)
{
  float width, height;

  /* Whether the view covers the screen; not necessarily the full screen
   * position */
  get_screen_size (&width, &height);
  return self->view_port_x == 0 && self->view_port_y == 0 &&
         self->view_port_width == width && self->view_port_height == height;
}

static gboolean
is_mouse_over_region (ShellMagnifier *self)
{
  if (!region_is_active (self))
    return FALSE;

  return self->x_mouse >= self->view_port_x &&
         self->x_mouse < self->view_port_x + self->view_port_width &&
         self->y_mouse >= self->view_port_y &&
         self->y_mouse < self->view_port_y + self->view_port_height;
}

/* Unmagnified screen coordinates to coordinates in the view */
static void
screen_to_view_port (ShellMagnifier *self, float screen_x, float screen_y, float *x, float *y)
{
  *x = self->view_port_width / 2 + (screen_x - self->x_center) * self->x_mag_factor;
  *y = self->view_port_height / 2 + (screen_y - self->y_center) * self->y_mag_factor;
}

static void
get_mouse_position (ShellMagnifier *self, float *x, float *y)
{
  screen_to_view_port (self, self->x_mouse, self->y_mouse, x, y);
  *x = roundf (*x);
  *y = roundf (*y);
}

static void
get_crosshairs_position (ShellMagnifier *self, float *x, float *y)
{
  float width, height;

  get_mouse_position (self, x, y);
  clutter_actor_get_size (self->crosshairs->group, &width, &height);
  *x -= width / 2;
  *y -= height / 2;
}

static gboolean
crosshairs_shown (ShellMagnifier *self)
{
  return self->crosshairs && clutter_actor_get_parent (self->crosshairs->group) != NULL;
}

static void
update_mag_view_geometry (ShellMagnifier *self)
{
  if (!region_is_active (self))
    return;

  if (is_full_screen (self))
    st_widget_add_style_class_name (ST_WIDGET (self->mag_view), "full-screen");
  else
    st_widget_remove_style_class_name (ST_WIDGET (self->mag_view), "full-screen");

  clutter_actor_set_size (self->mag_view, self->view_port_width, self->view_port_height);
  clutter_actor_set_position (self->mag_view, self->view_port_x, self->view_port_y);
}

static void
ease_to (ClutterActor *actor, const char *property, float value, gboolean animate)
{
  shell_ease_float (actor, property, value, animate ? MOVE_TIME : 0,
                    CLUTTER_EASE_OUT_QUAD, NULL, NULL);
}

static void
update_clone_geometry (ShellMagnifier *self, gboolean animate)
{
  float x, y, mouse_x, mouse_y, source_scale;

  if (!region_is_active (self))
    return;

  screen_to_view_port (self, 0, 0, &x, &y);
  ease_to (self->ui_group_clone, "x", roundf (x), animate);
  ease_to (self->ui_group_clone, "y", roundf (y), animate);
  ease_to (self->ui_group_clone, "scale-x", self->x_mag_factor, animate);
  ease_to (self->ui_group_clone, "scale-y", self->y_mag_factor, animate);

  get_mouse_position (self, &mouse_x, &mouse_y);
  source_scale = clutter_actor_get_resource_scale (self->cursor_root);
  ease_to (self->cursor_root, "x", mouse_x, animate);
  ease_to (self->cursor_root, "y", mouse_y, animate);
  ease_to (self->cursor_root, "scale-x", self->x_mag_factor / source_scale, animate);
  ease_to (self->cursor_root, "scale-y", self->y_mag_factor / source_scale, animate);

  if (crosshairs_shown (self))
    {
      float cross_x, cross_y;

      get_crosshairs_position (self, &cross_x, &cross_y);
      ease_to (self->crosshairs->group, "x", cross_x, animate);
      ease_to (self->crosshairs->group, "y", cross_y, animate);
    }
}

static void
update_mouse_position (ShellMagnifier *self)
{
  float x, y;

  get_mouse_position (self, &x, &y);
  clutter_actor_set_position (self->cursor_root, x, y);

  if (crosshairs_shown (self))
    {
      get_crosshairs_position (self, &x, &y);
      clutter_actor_set_position (self->crosshairs->group, x, y);
    }
}

static void
set_view_port (ShellMagnifier *self,
               float           x,
               float           y,
               float           width,
               float           height,
               gboolean        from_roi_update)
{
  float screen_width, screen_height;

  get_screen_size (&screen_width, &screen_height);
  width = roundf (MIN (width, screen_width));
  height = roundf (MIN (height, screen_height));
  x = roundf (MIN (MAX (x, 0), screen_width - width));
  y = roundf (MIN (MAX (y, 0), screen_height - height));

  self->view_port_x = x;
  self->view_port_y = y;
  self->view_port_width = width;
  self->view_port_height = height;

  update_mag_view_geometry (self);

  if (!from_roi_update)
    change_roi (self, (RoiChange) { .redo_cursor_tracking = self->following_cursor });

  if (region_is_active (self) && is_mouse_over_region (self))
    hide_system_cursor (self);

  /* The real UI is hidden behind a full screen view */
  clutter_actor_set_opacity (self->ui_group,
                             region_is_active (self) && is_full_screen (self) ? 0 : 255);
}

static void
get_roi (ShellMagnifier *self, float *x, float *y, float *width, float *height)
{
  float roi_width = self->view_port_width / self->x_mag_factor;
  float roi_height = self->view_port_height / self->y_mag_factor;

  if (x)
    *x = self->x_center - roi_width / 2;
  if (y)
    *y = self->y_center - roi_height / 2;
  if (width)
    *width = roi_width;
  if (height)
    *height = roi_height;
}

static void
center_from_point_push (ShellMagnifier *self, float x_point, float y_point, float *x, float *y)
{
  float x_roi, y_roi, width_roi, height_roi, cursor_width, cursor_height;

  get_roi (self, &x_roi, &y_roi, &width_roi, &height_roi);
  clutter_actor_get_size (self->cursor_root, &cursor_width, &cursor_height);
  *x = x_roi + width_roi / 2;
  *y = y_roi + height_roi / 2;

  if (x_point < x_roi)
    *x -= x_roi - x_point;
  else if (x_point > x_roi + width_roi - cursor_width)
    *x += x_point - (x_roi + width_roi - cursor_width);

  if (y_point < y_roi)
    *y -= y_roi - y_point;
  else if (y_point > y_roi + height_roi - cursor_height)
    *y += y_point - (y_roi + height_roi - cursor_height);
}

static void
center_from_point_proportional (ShellMagnifier *self,
                                float           x_point,
                                float           y_point,
                                float          *x,
                                float          *y)
{
  float width_roi, height_roi, screen_width, screen_height;
  float half_width, half_height, padding, x_padding, y_padding;

  get_roi (self, NULL, NULL, &width_roi, &height_roi);
  get_screen_size (&screen_width, &screen_height);
  half_width = screen_width / 2;
  half_height = screen_height / 2;
  /* A constant padding after zooming */
  padding = MIN (self->view_port_width, self->view_port_height) / 5;
  x_padding = padding / self->x_mag_factor;
  y_padding = padding / self->y_mag_factor;

  *x = x_point - ((x_point - half_width) / half_width) * (width_roi / 2 - x_padding);
  *y = y_point - ((y_point - half_height) / half_height) * (height_roi / 2 - y_padding);
}

/* The tracking modes share their values: none, centered, proportional, push */
static void
center_from_point (ShellMagnifier *self, int mode, float x_point, float y_point,
                   float *x, float *y)
{
  switch (mode)
    {
    case G_DESKTOP_MAGNIFIER_MOUSE_TRACKING_MODE_PROPORTIONAL:
      center_from_point_proportional (self, x_point, y_point, x, y);
      break;
    case G_DESKTOP_MAGNIFIER_MOUSE_TRACKING_MODE_PUSH:
      center_from_point_push (self, x_point, y_point, x, y);
      break;
    default:
      *x = x_point;
      *y = y_point;
    }
}

static void
change_roi (ShellMagnifier *self, RoiChange change)
{
  float x_center = change.set_center ? change.x_center : self->x_center;
  float y_center = change.set_center ? change.y_center : self->y_center;

  if (change.set_mag)
    {
      if (change.x_mag_factor > 0)
        self->x_mag_factor = change.x_mag_factor;
      if (change.y_mag_factor > 0)
        self->y_mag_factor = change.y_mag_factor;
    }

  /* After the factors are updated */
  if (change.redo_cursor_tracking &&
      self->mouse_tracking_mode != G_DESKTOP_MAGNIFIER_MOUSE_TRACKING_MODE_NONE)
    center_from_point (self, self->mouse_tracking_mode, self->x_mouse, self->y_mouse,
                       &x_center, &y_center);

  if (self->clamp_scrolling_at_edges)
    {
      float roi_width = self->view_port_width / self->x_mag_factor;
      float roi_height = self->view_port_height / self->y_mag_factor;
      float screen_width, screen_height;

      get_screen_size (&screen_width, &screen_height);
      x_center = MAX (MIN (x_center, screen_width - roi_width / 2), roi_width / 2);
      y_center = MAX (MIN (y_center, screen_height - roi_height / 2), roi_height / 2);
    }

  self->x_center = x_center;
  self->y_center = y_center;

  /* In lens mode, the view follows the pointer; not at full screen, where
   * the lens is the screen */
  if (self->lens_mode && !is_full_screen (self))
    set_view_port (self,
                   self->x_center - self->view_port_width / 2,
                   self->y_center - self->view_port_height / 2,
                   self->view_port_width, self->view_port_height, TRUE);

  update_clone_geometry (self, change.animate);
}

static void
set_mag_factor (ShellMagnifier *self, float factor)
{
  change_roi (self, (RoiChange) {
    .set_mag = TRUE,
    .x_mag_factor = factor,
    .y_mag_factor = factor,
    .redo_cursor_tracking = self->following_cursor,
    .animate = TRUE,
  });
}

static void
scroll_contents_to (ShellMagnifier *self, float x, float y)
{
  float width, height;

  get_screen_size (&width, &height);
  if (x < 0 || x > width || y < 0 || y > height)
    return;

  g_clear_handle_id (&self->scroll_contents_timer_id, g_source_remove);
  self->following_cursor = FALSE;
  change_roi (self, (RoiChange) {
    .set_center = TRUE,
    .x_center = x,
    .y_center = y,
    .animate = TRUE,
  });
}

static void
scroll_contents_to_delayed (ShellMagnifier *self, float x, float y)
{
  /* While the pointer moves, focus and caret wait for it to rest */
  if (self->following_cursor)
    {
      self->have_delayed = TRUE;
      self->x_delayed = x;
      self->y_delayed = y;
    }
  else
    {
      scroll_contents_to (self, x, y);
    }
}

static void
on_pointer_rested (gpointer data)
{
  ShellMagnifier *self = data;

  self->scroll_contents_timer_id = 0;
  self->following_cursor = FALSE;
  if (self->have_delayed)
    {
      self->have_delayed = FALSE;
      scroll_contents_to_delayed (self, self->x_delayed, self->y_delayed);
    }
}

/* Returns whether the pointer is over the view */
static gboolean
region_scroll_to_mouse_pos (ShellMagnifier *self)
{
  self->following_cursor = TRUE;
  if (self->mouse_tracking_mode != G_DESKTOP_MAGNIFIER_MOUSE_TRACKING_MODE_NONE)
    {
      change_roi (self, (RoiChange) { .redo_cursor_tracking = TRUE });
    }
  else
    {
      update_clone_geometry (self, FALSE);
      update_mouse_position (self);
    }

  g_clear_handle_id (&self->scroll_contents_timer_id, g_source_remove);
  self->scroll_contents_timer_id = g_timeout_add_once (POINTER_REST_TIME, on_pointer_rested, self);
  g_source_set_name_by_id (self->scroll_contents_timer_id, "[nitronic-shell] magnifier pointer rest");

  return is_mouse_over_region (self);
}

static void
set_screen_view_port (ShellMagnifier *self, float x, float y, float width, float height,
                      GDesktopMagnifierScreenPosition position)
{
  set_view_port (self, x, y, width, height, FALSE);
  self->screen_position = position;
}

static void
set_screen_position (ShellMagnifier *self, GDesktopMagnifierScreenPosition position)
{
  float width, height;

  get_screen_size (&width, &height);
  switch (position)
    {
    case G_DESKTOP_MAGNIFIER_SCREEN_POSITION_FULL_SCREEN:
      set_screen_view_port (self, 0, 0, width, height, position);
      break;
    case G_DESKTOP_MAGNIFIER_SCREEN_POSITION_TOP_HALF:
      set_screen_view_port (self, 0, 0, width, height / 2, position);
      break;
    case G_DESKTOP_MAGNIFIER_SCREEN_POSITION_BOTTOM_HALF:
      set_screen_view_port (self, 0, height / 2, width, height / 2, position);
      break;
    case G_DESKTOP_MAGNIFIER_SCREEN_POSITION_LEFT_HALF:
      set_screen_view_port (self, 0, 0, width / 2, height, position);
      break;
    case G_DESKTOP_MAGNIFIER_SCREEN_POSITION_RIGHT_HALF:
      set_screen_view_port (self, width / 2, 0, width / 2, height, position);
      break;
    default:
      break;
    }
}

static void
update_screen_position (ShellMagnifier *self)
{
  if (self->screen_position == G_DESKTOP_MAGNIFIER_SCREEN_POSITION_NONE)
    set_view_port (self, self->view_port_x, self->view_port_y,
                   self->view_port_width, self->view_port_height, FALSE);
  else
    set_screen_position (self, self->screen_position);
}

static void
set_lens_mode (ShellMagnifier *self, gboolean lens_mode)
{
  self->lens_mode = lens_mode;
  if (!lens_mode)
    set_screen_position (self, self->screen_position);
}

static void
set_clamp_scrolling_at_edges (ShellMagnifier *self, gboolean clamp)
{
  self->clamp_scrolling_at_edges = clamp;
  if (clamp)
    change_roi (self, (RoiChange) { 0 });
}

/* Color effects */

static void
sync_brightness_contrast (ShellMagnifier *self)
{
  ClutterBrightnessContrastEffect *effect;
  gboolean changed = FALSE;

  if (!self->brightness_contrast)
    return;

  effect = CLUTTER_BRIGHTNESS_CONTRAST_EFFECT (self->brightness_contrast);
  clutter_brightness_contrast_effect_set_brightness_full (effect, self->brightness[0],
                                                          self->brightness[1], self->brightness[2]);
  clutter_brightness_contrast_effect_set_contrast_full (effect, self->contrast[0],
                                                        self->contrast[1], self->contrast[2]);
  for (int i = 0; i < 3; i++)
    changed = changed || self->brightness[i] != NO_CHANGE || self->contrast[i] != NO_CHANGE;
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (effect), changed);
}

static void
sync_effects (ShellMagnifier *self)
{
  if (!self->inverse)
    return;

  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->inverse), self->invert_lightness);
  clutter_desaturate_effect_set_factor (CLUTTER_DESATURATE_EFFECT (self->desaturate),
                                        1.0 - self->color_saturation);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->desaturate),
                                  self->color_saturation != 1.0);
  sync_brightness_contrast (self);
}

/* Focus and caret tracking */

static AtspiRect *
convert_extents_to_screen_space (AtspiAccessible *accessible, AtspiRect *extents)
{
  g_autoptr (AtspiAccessible) iter = g_object_ref (accessible);
  g_autoptr (AtspiAccessible) parent_window = NULL;
  g_autoptr (AtspiStateSet) accessible_states = NULL;
  MetaWindow *focus_window;
  MtkRectangle rect;
  AtspiRect *result;
  gboolean window_active = FALSE;
  int scale;

  while (iter)
    {
      AtspiRole role = atspi_accessible_get_role (iter, NULL);
      AtspiAccessible *next;

      if (role == ATSPI_ROLE_APPLICATION)
        {
          g_autofree char *name = atspi_accessible_get_name (iter, NULL);

          /* Our own events are already in stage coordinates */
          if (g_strcmp0 (name, g_get_prgname ()) == 0)
            return g_boxed_copy (ATSPI_TYPE_RECT, extents);
          break;
        }
      if ((role == ATSPI_ROLE_FRAME || role == ATSPI_ROLE_DIALOG || role == ATSPI_ROLE_WINDOW))
        g_set_object (&parent_window, iter);

      next = atspi_accessible_get_parent (iter, NULL);
      g_object_unref (iter);
      iter = next;
    }

  /* Only the focused widget of the focused window: some widgets claim focus
   * while their window doesn't have it */
  if (parent_window)
    {
      g_autoptr (AtspiStateSet) states = atspi_accessible_get_state_set (parent_window);

      window_active = states && atspi_state_set_contains (states, ATSPI_STATE_ACTIVE);
    }
  accessible_states = atspi_accessible_get_state_set (accessible);
  if (!window_active || !accessible_states ||
      !atspi_state_set_contains (accessible_states, ATSPI_STATE_FOCUSED))
    return NULL;

  focus_window = meta_display_get_focus_window (shell_global_get_display (shell_global_get ()));
  if (!focus_window)
    return NULL;

  meta_window_get_client_content_rect (focus_window, &rect);
  scale = st_theme_context_get_scale_factor (
    st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ())));

  result = g_new0 (AtspiRect, 1);
  result->x = rect.x + scale * extents->x;
  result->y = rect.y + scale * extents->y;
  result->width = scale * extents->width;
  result->height = scale * extents->height;
  return result;
}

static void
on_focus_changed (ShellFocusCaretTracker *tracker, AtspiEvent *event, ShellMagnifier *self)
{
  g_autoptr (AtspiComponent) component = NULL;
  g_autoptr (GError) error = NULL;
  AtspiRect *extents, *screen;
  float x, y;

  if (event->detail1 != 1)
    return;
  component = atspi_accessible_get_component_iface (event->source);
  if (!component)
    return;

  extents = atspi_component_get_extents (component, ATSPI_COORD_TYPE_WINDOW, &error);
  if (!extents)
    {
      g_message ("Failed to read extents of focused component: %s", error->message);
      return;
    }
  screen = convert_extents_to_screen_space (event->source, extents);
  g_boxed_free (ATSPI_TYPE_RECT, extents);
  if (!screen)
    return;

  x = screen->x + screen->width / 2.0;
  y = screen->y + screen->height / 2.0;
  g_boxed_free (ATSPI_TYPE_RECT, screen);

  if (self->x_focus == x && self->y_focus == y)
    return;

  self->x_focus = x;
  self->y_focus = y;
  center_from_point (self, self->focus_tracking_mode, x, y, &x, &y);
  scroll_contents_to_delayed (self, x, y);
}

static void
on_caret_moved (ShellFocusCaretTracker *tracker, AtspiEvent *event, ShellMagnifier *self)
{
  g_autoptr (AtspiText) text = atspi_accessible_get_text_iface (event->source);
  g_autoptr (GError) error = NULL;
  AtspiRect *extents, *screen;
  gboolean empty;
  float x, y;
  int offset;

  if (!text)
    return;

  offset = atspi_text_get_caret_offset (text, &error);
  extents = error ? NULL : atspi_text_get_character_extents (text, offset,
                                                             ATSPI_COORD_TYPE_WINDOW, &error);
  if (!extents)
    {
      g_message ("Failed to read extents of text caret: %s", error ? error->message : "none");
      return;
    }
  screen = convert_extents_to_screen_space (ATSPI_ACCESSIBLE (text), extents);
  g_boxed_free (ATSPI_TYPE_RECT, extents);
  if (!screen)
    return;

  x = screen->x;
  y = screen->y;
  /* A caret of no size means its position isn't known */
  empty = screen->width == 0 && screen->height == 0;
  g_boxed_free (ATSPI_TYPE_RECT, screen);
  if (empty)
    return;

  if (self->x_caret == x && self->y_caret == y)
    return;

  self->x_caret = x;
  self->y_caret = y;
  center_from_point (self, self->caret_tracking_mode, x, y, &x, &y);
  scroll_contents_to_delayed (self, x, y);
}

static void
sync_focus_tracking (ShellMagnifier *self)
{
  if (self->focus_tracking_mode != G_DESKTOP_MAGNIFIER_FOCUS_TRACKING_MODE_NONE &&
      region_is_active (self))
    shell_focus_caret_tracker_register_focus (self->focus_caret_tracker);
  else
    shell_focus_caret_tracker_deregister_focus (self->focus_caret_tracker);
}

static void
sync_caret_tracking (ShellMagnifier *self)
{
  if (self->caret_tracking_mode != G_DESKTOP_MAGNIFIER_CARET_TRACKING_MODE_NONE &&
      region_is_active (self))
    shell_focus_caret_tracker_register_caret (self->focus_caret_tracker);
  else
    shell_focus_caret_tracker_deregister_caret (self->focus_caret_tracker);
}

/* Actors */

static void
on_monitors_changed (ShellMagnifier *self)
{
  float width, height;

  get_screen_size (&width, &height);
  if (self->background)
    clutter_actor_set_size (self->background, width, height);
  update_screen_position (self);
}

static ClutterActor *
make_system_background (void)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autoptr (MetaBackground) background = meta_background_new (display);
  CoglColor color = { 40, 40, 40, 255 };
  ClutterActor *actor = meta_background_actor_new (display, 0);

  meta_background_set_color (background, &color);
  meta_background_content_set_background (META_BACKGROUND_CONTENT (clutter_actor_get_content (actor)),
                                           background);
  return actor;
}

static void
add_crosshairs_to_view (ShellMagnifier *self)
{
  float x, y, width, height;

  if (!self->crosshairs || !self->main_group)
    return;

  /* Below the magnified pointer */
  clutter_actor_insert_child_below (self->main_group, self->crosshairs->group, self->cursor_root);
  clutter_actor_get_position (self->cursor_root, &x, &y);
  clutter_actor_get_size (self->crosshairs->group, &width, &height);
  clutter_actor_set_position (self->crosshairs->group, x - width / 2, y - height / 2);
}

static void
create_actors (ShellMagnifier *self)
{
  ClutterActor *stage = CLUTTER_ACTOR (shell_global_get_stage (shell_global_get ()));

  /* Clips the magnified contents */
  self->main_group = g_object_new (CLUTTER_TYPE_ACTOR, "clip-to-allocation", TRUE, NULL);
  self->mag_view = g_object_new (ST_TYPE_BIN,
                                 "style-class", "magnifier-zoom-region",
                                 "child", self->main_group,
                                 NULL);
  clutter_actor_add_child (stage, self->mag_view);
  shell_util_set_hidden_from_pick (self->mag_view, TRUE);

  /* Shown where the clone is scrolled away, instead of the desktop */
  self->background = make_system_background ();
  clutter_actor_add_child (self->main_group, self->background);

  self->ui_group_clone = g_object_new (CLUTTER_TYPE_CLONE,
                                       "source", self->ui_group,
                                       "clip-to-allocation", TRUE,
                                       NULL);
  clutter_actor_add_child (self->main_group, self->ui_group_clone);

  clutter_actor_add_child (self->main_group, self->cursor_root);
  if (self->crosshairs)
    add_crosshairs_to_view (self);

  self->inverse = shell_invert_lightness_effect_new ();
  self->brightness_contrast = clutter_brightness_contrast_effect_new ();
  self->desaturate = clutter_desaturate_effect_new (0.0);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->inverse), FALSE);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->brightness_contrast), FALSE);
  clutter_actor_meta_set_enabled (CLUTTER_ACTOR_META (self->desaturate), FALSE);
  clutter_actor_add_effect (self->main_group, self->inverse);
  clutter_actor_add_effect (self->main_group, self->brightness_contrast);
  clutter_actor_add_effect (self->main_group, self->desaturate);
  sync_effects (self);
}

static void
destroy_actors (ShellMagnifier *self)
{
  clutter_actor_remove_child (self->main_group, self->cursor_root);
  if (crosshairs_shown (self))
    clutter_actor_remove_child (self->main_group, self->crosshairs->group);

  clutter_actor_clear_effects (self->main_group);
  self->inverse = self->brightness_contrast = self->desaturate = NULL;

  clutter_actor_destroy (self->mag_view);
  self->mag_view = NULL;
  self->main_group = NULL;
  self->background = NULL;
  self->ui_group_clone = NULL;
}

static void
region_set_active (ShellMagnifier *self, gboolean activate)
{
  MetaMonitorManager *monitors =
    meta_backend_get_monitor_manager (shell_global_get_backend (shell_global_get ()));

  if (activate == region_is_active (self))
    return;

  if (activate)
    {
      create_actors (self);
      if (is_mouse_over_region (self))
        hide_system_cursor (self);
      update_screen_position (self);
      update_mag_view_geometry (self);
      update_clone_geometry (self, FALSE);
      update_mouse_position (self);

      self->monitors_changed_id =
        g_signal_connect_swapped (monitors, "monitors-changed", G_CALLBACK (on_monitors_changed), self);
      self->caret_moved_id =
        g_signal_connect (self->focus_caret_tracker, "caret-moved", G_CALLBACK (on_caret_moved), self);
      self->focus_changed_id =
        g_signal_connect (self->focus_caret_tracker, "focus-changed", G_CALLBACK (on_focus_changed), self);
    }
  else
    {
      clutter_actor_set_opacity (self->ui_group, 255);
      g_clear_signal_handler (&self->monitors_changed_id, monitors);
      g_clear_signal_handler (&self->caret_moved_id, self->focus_caret_tracker);
      g_clear_signal_handler (&self->focus_changed_id, self->focus_caret_tracker);
      destroy_actors (self);
    }

  sync_caret_tracking (self);
  sync_focus_tracking (self);
}

/* Pointer */

static void
get_pointer_position (ShellMagnifier *self, float *x, float *y)
{
  graphene_point_t point;

  meta_cursor_tracker_get_pointer (self->cursor_tracker, &point, NULL);
  *x = point.x;
  *y = point.y;
}

static void
update_content_scale (ShellMagnifier *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  MtkRectangle rect = { (int) self->x_mouse, (int) self->y_mouse, 1, 1 };
  int monitor = meta_display_get_monitor_index_for_rect (display, &rect);

  mouse_sprite_set_monitor_scale (self->sprite_content,
                                  monitor >= 0 ? meta_display_get_monitor_scale (display, monitor) : 1);
}

static void
scroll_to_mouse_pos (ShellMagnifier *self)
{
  float x, y;

  get_pointer_position (self, &x, &y);
  if (x == self->x_mouse && y == self->y_mouse)
    return;

  self->x_mouse = x;
  self->y_mouse = y;
  update_content_scale (self);

  if (region_scroll_to_mouse_pos (self))
    hide_system_cursor (self);
  else
    show_system_cursor (self);
}

static gboolean
on_pointer_later (gpointer data)
{
  ShellMagnifier *self = data;

  self->pointer_position_later_id = 0;
  scroll_to_mouse_pos (self);
  return G_SOURCE_REMOVE;
}

static void
queue_pointer_position_update (ShellMagnifier *self)
{
  MetaLaters *laters;

  if (self->pointer_position_later_id)
    return;

  laters = meta_compositor_get_laters (shell_global_get_compositor (shell_global_get ()));
  self->pointer_position_later_id = meta_laters_add (laters, META_LATER_BEFORE_REDRAW,
                                                     on_pointer_later, self, NULL);
}

static void
start_tracking_mouse (ShellMagnifier *self)
{
  if (self->pointer_position_id)
    return;

  self->pointer_position_id =
    g_signal_connect_swapped (self->cursor_tracker, "position-invalidated",
                              G_CALLBACK (queue_pointer_position_update), self);
  scroll_to_mouse_pos (self);
}

static void
stop_tracking_mouse (ShellMagnifier *self)
{
  if (!self->pointer_position_id)
    return;

  g_clear_signal_handler (&self->pointer_position_id, self->cursor_tracker);
  if (self->pointer_position_later_id)
    {
      MetaLaters *laters = meta_compositor_get_laters (shell_global_get_compositor (shell_global_get ()));

      meta_laters_remove (laters, self->pointer_position_later_id);
      self->pointer_position_later_id = 0;
    }
}

static void
update_mouse_sprite (ShellMagnifier *self)
{
  CoglTexture *sprite = meta_cursor_tracker_get_sprite (self->cursor_tracker);
  int x_hot, y_hot;

  if (sprite)
    {
      mouse_sprite_set_texture (self->sprite_content, sprite);
      clutter_actor_show (self->mouse_sprite);
    }
  else
    {
      clutter_actor_hide (self->mouse_sprite);
    }

  meta_cursor_tracker_get_hot (self->cursor_tracker, &x_hot, &y_hot);
  clutter_actor_set_translation (self->mouse_sprite, -x_hot, -y_hot, 0);
}

static void
set_active (ShellMagnifier *self, gboolean activate)
{
  MetaCompositor *compositor = shell_global_get_compositor (shell_global_get ());
  gboolean was_active = region_is_active (self);

  region_set_active (self, activate);
  if (was_active == activate)
    return;

  if (activate)
    {
      update_mouse_sprite (self);
      self->cursor_changed_id =
        g_signal_connect_swapped (self->cursor_tracker, "cursor-changed",
                                  G_CALLBACK (update_mouse_sprite), self);
      meta_compositor_disable_unredirect (compositor);
      start_tracking_mouse (self);
    }
  else
    {
      g_clear_signal_handler (&self->cursor_changed_id, self->cursor_tracker);
      mouse_sprite_set_texture (self->sprite_content, NULL);
      meta_compositor_enable_unredirect (compositor);
      stop_tracking_mouse (self);
    }

  if (self->crosshairs)
    crosshairs_set_enabled (self->crosshairs, activate);

  /* The system pointer comes back with the magnifier off */
  if (!activate)
    show_system_cursor (self);

  g_signal_emit (self, signals[ACTIVE_CHANGED], 0, activate);
}

static void
on_magnifier_active_changed (ShellMagnifier *self)
{
  gboolean active = FALSE;

  g_object_get (st_settings_get (), "magnifier-active", &active, NULL);
  set_active (self, active);
}

/* Settings */

static void
update_crosshairs_visible (ShellMagnifier *self)
{
  shell_actor_set_visible (self->crosshairs->group,
                           g_settings_get_boolean (self->settings, SHOW_CROSS_HAIRS_KEY));
}

static void
update_crosshairs (ShellMagnifier *self)
{
  StThemeContext *context =
    st_theme_context_get_for_stage (shell_global_get_stage (shell_global_get ()));
  g_autofree char *color = g_settings_get_string (self->settings, CROSS_HAIRS_COLOR_KEY);

  crosshairs_set_thickness (self->crosshairs,
                            g_settings_get_int (self->settings, CROSS_HAIRS_THICKNESS_KEY));
  crosshairs_set_color (self->crosshairs, color);
  crosshairs_set_opacity (self->crosshairs,
                          g_settings_get_double (self->settings, CROSS_HAIRS_OPACITY_KEY));
  crosshairs_set_length (self->crosshairs,
                         g_settings_get_int (self->settings, CROSS_HAIRS_LENGTH_KEY) /
                         (float) st_theme_context_get_scale_factor (context));
  crosshairs_set_clip (self->crosshairs, g_settings_get_boolean (self->settings, CROSS_HAIRS_CLIP_KEY));
}

/* The magnification factor, to two decimals */
static float
get_mag_factor (ShellMagnifier *self)
{
  return roundf (g_settings_get_double (self->settings, MAG_FACTOR_KEY) * 100) / 100;
}

static void
on_settings_changed (GSettings *settings, const char *key, ShellMagnifier *self)
{
  if (g_str_equal (key, SCREEN_POSITION_KEY))
    {
      int position = g_settings_get_enum (settings, SCREEN_POSITION_KEY);

      set_screen_position (self, position);
      if (position != G_DESKTOP_MAGNIFIER_SCREEN_POSITION_FULL_SCREEN)
        set_lens_mode (self, g_settings_get_boolean (settings, LENS_MODE_KEY));
    }
  else if (g_str_equal (key, MAG_FACTOR_KEY))
    {
      set_mag_factor (self, get_mag_factor (self));
    }
  else if (g_str_equal (key, LENS_MODE_KEY))
    {
      set_lens_mode (self, g_settings_get_boolean (settings, LENS_MODE_KEY));
    }
  else if (g_str_equal (key, CLAMP_MODE_KEY))
    {
      set_clamp_scrolling_at_edges (self, !g_settings_get_boolean (settings, CLAMP_MODE_KEY));
    }
  else if (g_str_equal (key, MOUSE_TRACKING_KEY))
    {
      self->mouse_tracking_mode = g_settings_get_enum (settings, MOUSE_TRACKING_KEY);
    }
  else if (g_str_equal (key, FOCUS_TRACKING_KEY))
    {
      self->focus_tracking_mode = g_settings_get_enum (settings, FOCUS_TRACKING_KEY);
      sync_focus_tracking (self);
    }
  else if (g_str_equal (key, CARET_TRACKING_KEY))
    {
      self->caret_tracking_mode = g_settings_get_enum (settings, CARET_TRACKING_KEY);
      sync_caret_tracking (self);
    }
  else if (g_str_equal (key, INVERT_LIGHTNESS_KEY))
    {
      self->invert_lightness = g_settings_get_boolean (settings, INVERT_LIGHTNESS_KEY);
      sync_effects (self);
    }
  else if (g_str_equal (key, COLOR_SATURATION_KEY))
    {
      self->color_saturation = g_settings_get_double (settings, COLOR_SATURATION_KEY);
      sync_effects (self);
    }
  else if (g_str_has_prefix (key, "brightness-") || g_str_has_prefix (key, "contrast-"))
    {
      self->brightness[0] = g_settings_get_double (settings, BRIGHT_RED_KEY);
      self->brightness[1] = g_settings_get_double (settings, BRIGHT_GREEN_KEY);
      self->brightness[2] = g_settings_get_double (settings, BRIGHT_BLUE_KEY);
      self->contrast[0] = g_settings_get_double (settings, CONTRAST_RED_KEY);
      self->contrast[1] = g_settings_get_double (settings, CONTRAST_GREEN_KEY);
      self->contrast[2] = g_settings_get_double (settings, CONTRAST_BLUE_KEY);
      sync_brightness_contrast (self);
    }
  else if (g_str_equal (key, SHOW_CROSS_HAIRS_KEY))
    {
      update_crosshairs_visible (self);
    }
  else if (g_str_has_prefix (key, "cross-hairs-"))
    {
      update_crosshairs (self);
    }
}

static void
settings_init (ShellMagnifier *self)
{
  float factor;
  int value;

  self->settings = g_settings_new (MAGNIFIER_SCHEMA);
  g_signal_connect (self->settings, "changed", G_CALLBACK (on_settings_changed), self);

  factor = get_mag_factor (self);
  if (factor != 0.0)
    set_mag_factor (self, factor);

  value = g_settings_get_enum (self->settings, SCREEN_POSITION_KEY);
  if (value)
    set_screen_position (self, value);

  set_lens_mode (self, g_settings_get_boolean (self->settings, LENS_MODE_KEY));
  set_clamp_scrolling_at_edges (self, !g_settings_get_boolean (self->settings, CLAMP_MODE_KEY));

  self->mouse_tracking_mode = g_settings_get_enum (self->settings, MOUSE_TRACKING_KEY);
  self->focus_tracking_mode = g_settings_get_enum (self->settings, FOCUS_TRACKING_KEY);
  sync_focus_tracking (self);
  self->caret_tracking_mode = g_settings_get_enum (self->settings, CARET_TRACKING_KEY);
  sync_caret_tracking (self);

  self->invert_lightness = g_settings_get_boolean (self->settings, INVERT_LIGHTNESS_KEY);
  self->color_saturation = g_settings_get_double (self->settings, COLOR_SATURATION_KEY);
  on_settings_changed (self->settings, BRIGHT_RED_KEY, self);
  sync_effects (self);

  self->crosshairs = crosshairs_new ();
  update_crosshairs (self);
  update_crosshairs_visible (self);
}

static void
shell_magnifier_dispose (GObject *object)
{
  ShellMagnifier *self = SHELL_MAGNIFIER (object);

  if (self->cursor_tracker)
    {
      set_active (self, FALSE);
      stop_tracking_mouse (self);
    }
  g_clear_handle_id (&self->scroll_contents_timer_id, g_source_remove);
  g_clear_pointer (&self->crosshairs, crosshairs_free);
  g_clear_object (&self->settings);
  g_clear_object (&self->focus_caret_tracker);
  g_clear_object (&self->cursor_root);
  g_clear_object (&self->sprite_content);
  g_clear_object (&self->ui_group);
  self->cursor_tracker = NULL;

  G_OBJECT_CLASS (shell_magnifier_parent_class)->dispose (object);
}

static void
shell_magnifier_class_init (ShellMagnifierClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = shell_magnifier_dispose;

  signals[ACTIVE_CHANGED] =
    g_signal_new ("active-changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
shell_magnifier_init (ShellMagnifier *self)
{
  self->x_mag_factor = self->y_mag_factor = 1;
  self->color_saturation = 1.0;
  self->screen_position = G_DESKTOP_MAGNIFIER_SCREEN_POSITION_FULL_SCREEN;
}

/**
 * shell_magnifier_new:
 * @ui_group: the actor holding the whole UI, which the magnifier clones
 *
 * Returns: (transfer full): the magnifier; it follows the magnifier-active
 *   setting
 */
ShellMagnifier *
shell_magnifier_new (ClutterActor *ui_group)
{
  ShellMagnifier *self = g_object_new (SHELL_TYPE_MAGNIFIER, NULL);
  ShellGlobal *global = shell_global_get ();
  ClutterBackend *backend;
  float width, height;

  self->ui_group = g_object_ref (ui_group);
  self->cursor_tracker = meta_backend_get_cursor_tracker (shell_global_get_backend (global));
  self->focus_caret_tracker = shell_focus_caret_tracker_new ();

  /* The magnified pointer */
  self->sprite_content = g_object_new (SHELL_TYPE_MOUSE_SPRITE_CONTENT, NULL);
  self->mouse_sprite = g_object_new (CLUTTER_TYPE_ACTOR,
                                     "request-mode", CLUTTER_REQUEST_CONTENT_SIZE,
                                     "content", self->sprite_content,
                                     NULL);
  self->cursor_root = g_object_ref_sink (clutter_actor_new ());
  clutter_actor_add_child (self->cursor_root, self->mouse_sprite);

  backend = clutter_context_get_backend (clutter_actor_get_context (self->cursor_root));
  self->seat = clutter_backend_get_default_seat (backend);

  get_screen_size (&width, &height);
  self->view_port_width = width;
  self->view_port_height = height;
  self->x_center = width / 2;
  self->y_center = height / 2;

  get_pointer_position (self, &self->x_mouse, &self->y_mouse);

  settings_init (self);
  scroll_contents_to (self, self->x_mouse, self->y_mouse);
  update_content_scale (self);

  g_signal_connect_object (st_settings_get (), "notify::magnifier-active",
                           G_CALLBACK (on_magnifier_active_changed), self, G_CONNECT_SWAPPED);
  on_magnifier_active_changed (self);
  return self;
}

gboolean
shell_magnifier_get_active (ShellMagnifier *self)
{
  return region_is_active (self);
}
