/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The screenshot UI's selectors: the area selection with its shade and
 * handles, and the window selector with each window's picture. Part of
 * js/ui/screenshot.js's replacement, with shell-screenshot-ui.c.
 */

#include "config.h"

#include "shell-screenshot-ui-private.h"

/* AreaIndicator: shades everything but the selection                     */

struct _ShellScreenshotAreaIndicator
{
  StWidget parent_instance;

  ClutterActor *selection_rect;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotAreaIndicator, screenshot_area_indicator, ST_TYPE_WIDGET)

static void
add_snap (ClutterActor *actor,
          ClutterActor *source,
          ClutterSnapEdge from_edge,
          ClutterSnapEdge to_edge)
{
  clutter_actor_add_constraint (actor, clutter_snap_constraint_new (source, from_edge, to_edge, 0));
}

static ClutterActor *
new_shade (void)
{
  return g_object_new (ST_TYPE_WIDGET, "style-class", "screenshot-ui-area-indicator-shade", NULL);
}

void
screenshot_area_indicator_set_selection_rect (ShellScreenshotAreaIndicator *self,
                                              float                        x,
                                              float                        y,
                                              float                        width,
                                              float                        height)
{
  clutter_actor_set_position (self->selection_rect, x, y);
  clutter_actor_set_size (self->selection_rect, width, height);
}

static void
screenshot_area_indicator_class_init (ShellScreenshotAreaIndicatorClass *klass)
{
}

static void
screenshot_area_indicator_init (ShellScreenshotAreaIndicator *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterActor *top, *bottom, *left, *right;

  top = new_shade ();
  clutter_actor_add_constraint (top, clutter_bind_constraint_new (actor, CLUTTER_BIND_WIDTH, 0));
  add_snap (top, actor, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_TOP);
  add_snap (top, actor, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_LEFT);
  clutter_actor_add_child (actor, top);

  bottom = new_shade ();
  clutter_actor_add_constraint (bottom, clutter_bind_constraint_new (actor, CLUTTER_BIND_WIDTH, 0));
  add_snap (bottom, actor, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (bottom, actor, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_LEFT);
  clutter_actor_add_child (actor, bottom);

  left = new_shade ();
  add_snap (left, actor, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_LEFT);
  add_snap (left, top, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (left, bottom, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_TOP);
  clutter_actor_add_child (actor, left);

  right = new_shade ();
  add_snap (right, actor, CLUTTER_SNAP_EDGE_RIGHT, CLUTTER_SNAP_EDGE_RIGHT);
  add_snap (right, top, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (right, bottom, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_TOP);
  clutter_actor_add_child (actor, right);

  self->selection_rect = g_object_new (ST_TYPE_WIDGET,
                                       "style-class", "screenshot-ui-area-indicator-selection",
                                       NULL);
  clutter_actor_add_child (actor, self->selection_rect);

  add_snap (top, self->selection_rect, CLUTTER_SNAP_EDGE_BOTTOM, CLUTTER_SNAP_EDGE_TOP);
  add_snap (bottom, self->selection_rect, CLUTTER_SNAP_EDGE_TOP, CLUTTER_SNAP_EDGE_BOTTOM);
  add_snap (left, self->selection_rect, CLUTTER_SNAP_EDGE_RIGHT, CLUTTER_SNAP_EDGE_LEFT);
  add_snap (right, self->selection_rect, CLUTTER_SNAP_EDGE_LEFT, CLUTTER_SNAP_EDGE_RIGHT);
}

/* ---------------------------------------------------------------------- */
/* AreaSelector: the movable, resizable selection                         */

struct _ShellScreenshotAreaSelector
{
  StWidget parent_instance;

  ShellScreenshotAreaIndicator *area_indicator;
  ClutterActor *top_left_handle;
  ClutterActor *top_right_handle;
  ClutterActor *bottom_left_handle;
  ClutterActor *bottom_right_handle;
  float handle_size;

  ClutterAction *pan_gesture;

  int start_x, start_y;
  int last_x, last_y;
  float drag_start_x, drag_start_y;
  ClutterCursorType drag_cursor;
  ClutterGrab *drag_grab;

  StDirectionType current_side;
  StDirectionType last_resize_direction;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotAreaSelector, screenshot_area_selector, ST_TYPE_WIDGET)

enum { DRAG_STARTED, DRAG_ENDED, N_SELECTOR_SIGNALS };
static guint selector_signals[N_SELECTOR_SIGNALS];

void
screenshot_area_selector_get_geometry (ShellScreenshotAreaSelector *self,
                                       int                         *x,
                                       int                         *y,
                                       int                         *width,
                                       int                         *height)
{
  int left_x = MIN (self->start_x, self->last_x);
  int top_y = MIN (self->start_y, self->last_y);
  int right_x = MAX (self->start_x, self->last_x);
  int bottom_y = MAX (self->start_y, self->last_y);

  *x = left_x;
  *y = top_y;
  *width = right_x - left_x + 1;
  *height = bottom_y - top_y + 1;
}

static int
selector_width (ShellScreenshotAreaSelector *self)
{
  return (int) clutter_actor_get_width (CLUTTER_ACTOR (self));
}

static int
selector_height (ShellScreenshotAreaSelector *self)
{
  return (int) clutter_actor_get_height (CLUTTER_ACTOR (self));
}

static void
screenshot_area_selector_update_selection_rect (ShellScreenshotAreaSelector *self)
{
  int x, y, w, h;
  float offset = self->handle_size / 2;

  screenshot_area_selector_get_geometry (self, &x, &y, &w, &h);
  screenshot_area_indicator_set_selection_rect (self->area_indicator, x, y, w, h);

  clutter_actor_set_position (self->top_left_handle, x - offset, y - offset);
  clutter_actor_set_position (self->top_right_handle, x + w - 1 - offset, y - offset);
  clutter_actor_set_position (self->bottom_left_handle, x - offset, y + h - 1 - offset);
  clutter_actor_set_position (self->bottom_right_handle, x + w - 1 - offset, y + h - 1 - offset);
}

static ClutterCursorType
screenshot_area_selector_compute_cursor_type (ShellScreenshotAreaSelector *self,
                                              float                       x,
                                              float                       y)
{
  int left_x, top_y, width, height, right_x, bottom_y;
  float limit, threshold;

  screenshot_area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
  right_x = left_x + width - 1;
  bottom_y = top_y + height - 1;

  /* Check if the cursor overlaps the handles first. */
  limit = (self->handle_size / 2) * (self->handle_size / 2);
  if ((left_x - x) * (left_x - x) + (top_y - y) * (top_y - y) <= limit)
    return CLUTTER_CURSOR_NW_RESIZE;
  else if ((right_x - x) * (right_x - x) + (top_y - y) * (top_y - y) <= limit)
    return CLUTTER_CURSOR_NE_RESIZE;
  else if ((left_x - x) * (left_x - x) + (bottom_y - y) * (bottom_y - y) <= limit)
    return CLUTTER_CURSOR_SW_RESIZE;
  else if ((right_x - x) * (right_x - x) + (bottom_y - y) * (bottom_y - y) <= limit)
    return CLUTTER_CURSOR_SE_RESIZE;

  /* Now check the rest of the rectangle. */
  threshold = 10 * shell_global_get_scale_factor (shell_global_get ());

  if (left_x - x >= 0 && left_x - x <= threshold)
    {
      if (top_y - y >= 0 && top_y - y <= threshold)
        return CLUTTER_CURSOR_NW_RESIZE;
      else if (y - bottom_y >= 0 && y - bottom_y <= threshold)
        return CLUTTER_CURSOR_SW_RESIZE;
      else if (top_y - y < 0 && y - bottom_y < 0)
        return CLUTTER_CURSOR_W_RESIZE;
    }
  else if (x - right_x >= 0 && x - right_x <= threshold)
    {
      if (top_y - y >= 0 && top_y - y <= threshold)
        return CLUTTER_CURSOR_NE_RESIZE;
      else if (y - bottom_y >= 0 && y - bottom_y <= threshold)
        return CLUTTER_CURSOR_SE_RESIZE;
      else if (top_y - y < 0 && y - bottom_y < 0)
        return CLUTTER_CURSOR_E_RESIZE;
    }
  else if (left_x - x < 0 && x - right_x < 0)
    {
      if (top_y - y >= 0 && top_y - y <= threshold)
        return CLUTTER_CURSOR_N_RESIZE;
      else if (y - bottom_y >= 0 && y - bottom_y <= threshold)
        return CLUTTER_CURSOR_S_RESIZE;
      else if (top_y - y < 0 && y - bottom_y < 0)
        return CLUTTER_CURSOR_MOVE;
    }

  return CLUTTER_CURSOR_CROSSHAIR;
}

static void
screenshot_area_selector_update_cursor (ShellScreenshotAreaSelector *self,
                                        float                       x,
                                        float                       y)
{
  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self),
                                 screenshot_area_selector_compute_cursor_type (self, x, y));
}

void
screenshot_area_selector_reset_area (ShellScreenshotAreaSelector *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  int primary = meta_display_get_primary_monitor (display);

  /* This can be called when running headless without any monitors. */
  if (primary >= 0 && primary < meta_display_get_n_monitors (display))
    {
      MtkRectangle monitor;

      meta_display_get_monitor_geometry (display, primary, &monitor);
      self->start_x = monitor.x + monitor.width * 3 / 8;
      self->start_y = monitor.y + monitor.height * 3 / 8;
      self->last_x = monitor.x + monitor.width * 5 / 8 - 1;
      self->last_y = monitor.y + monitor.height * 5 / 8 - 1;
    }

  screenshot_area_selector_update_selection_rect (self);
}

void
screenshot_area_selector_stop_drag (ShellScreenshotAreaSelector *self)
{
  if (self->drag_grab)
    {
      clutter_grab_dismiss (self->drag_grab);
      g_clear_object (&self->drag_grab);
    }

  if (self->drag_cursor == CLUTTER_CURSOR_CROSSHAIR &&
      self->last_x == self->start_x && self->last_y == self->start_y)
    {
      /* The user clicked without dragging. Make up a larger selection
       * to reduce confusion. */
      int offset = 20 * shell_global_get_scale_factor (shell_global_get ());
      int width = selector_width (self), height = selector_height (self);

      self->start_x -= offset;
      self->start_y -= offset;
      self->last_x += offset;
      self->last_y += offset;

      /* Keep the coordinates inside the stage. */
      if (self->start_x < 0)
        {
          self->last_x -= self->start_x;
          self->start_x = 0;
        }
      else if (self->last_x >= width)
        {
          self->start_x -= self->last_x - width + 1;
          self->last_x = width - 1;
        }

      if (self->start_y < 0)
        {
          self->last_y -= self->start_y;
          self->start_y = 0;
        }
      else if (self->last_y >= height)
        {
          self->start_y -= self->last_y - height + 1;
          self->last_y = height - 1;
        }

      screenshot_area_selector_update_selection_rect (self);
    }

  g_signal_emit (self, selector_signals[DRAG_ENDED], 0);
}

void
screenshot_area_selector_reset (ShellScreenshotAreaSelector *self)
{
  int x, y, w, h;

  screenshot_area_selector_stop_drag (self);
  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_INHERIT);

  self->current_side = ST_DIR_LEFT;
  self->last_resize_direction = ST_DIR_LEFT;

  /* Preserve area selection if possible. If the area goes out of bounds,
   * the monitors might have changed, so reset the area. */
  screenshot_area_selector_get_geometry (self, &x, &y, &w, &h);
  if (x < 0 || y < 0 || x + w > selector_width (self) || y + h > selector_height (self))
    {
      /* Initialize area to out of bounds so if there's no monitor,
       * the area will be reset once a monitor does appear. */
      self->start_x = -1;
      self->start_y = 0;
      self->last_x = 0;
      self->last_y = 0;

      screenshot_area_selector_reset_area (self);
    }
}

gboolean
screenshot_direction_is_vertical (StDirectionType direction)
{
  return direction == ST_DIR_UP || direction == ST_DIR_DOWN;
}

static gboolean
screenshot_area_selector_maybe_change_resize_direction (ShellScreenshotAreaSelector *self,
                                                        StDirectionType             direction)
{
  if (screenshot_direction_is_vertical (direction) == screenshot_direction_is_vertical (self->last_resize_direction))
    return FALSE;

  self->last_resize_direction = direction;
  self->current_side = direction;
  return TRUE;
}

static void
screenshot_area_selector_warp (ShellScreenshotAreaSelector *self,
                               float                       x,
                               float                       y)
{
  clutter_seat_warp_pointer (screenshot_get_default_seat (), x, y);
  screenshot_area_selector_update_cursor (self, x, y);
}

static void
screenshot_area_selector_center_cursor (ShellScreenshotAreaSelector *self)
{
  int left_x, top_y, width, height;
  float right_x, bottom_y;

  screenshot_area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
  right_x = left_x + width - 1;
  bottom_y = top_y + height - 1;

  screenshot_area_selector_warp (self, (right_x - left_x) / 2 + left_x, (top_y - bottom_y) / 2 + bottom_y);
}

static void
screenshot_area_selector_move_cursor_to_side (ShellScreenshotAreaSelector *self,
                                              StDirectionType             direction)
{
  int left_x, top_y, width, height;
  float right_x, bottom_y, cursor_x = 0, cursor_y = 0;

  screenshot_area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
  right_x = left_x + width - 1;
  bottom_y = top_y + height - 1;

  switch (direction)
    {
    case ST_DIR_LEFT:
      cursor_x = self->start_x < self->last_x ? left_x : right_x;
      cursor_y = (top_y - bottom_y) / 2 + bottom_y;
      break;
    case ST_DIR_RIGHT:
      cursor_x = self->start_x < self->last_x ? right_x : left_x;
      cursor_y = (top_y - bottom_y) / 2 + bottom_y;
      break;
    case ST_DIR_UP:
      cursor_x = (right_x - left_x) / 2 + left_x;
      cursor_y = self->start_y < self->last_y ? top_y : bottom_y;
      break;
    case ST_DIR_DOWN:
      cursor_x = (right_x - left_x) / 2 + left_x;
      cursor_y = self->start_y < self->last_y ? bottom_y : top_y;
      break;
    default:
      return;
    }

  screenshot_area_selector_warp (self, cursor_x, cursor_y);
}

void
screenshot_area_selector_move_in_direction (ShellScreenshotAreaSelector *self,
                                            StDirectionType             direction,
                                            int                         increment)
{
  int x, y, sel_width, sel_height;
  int new_start_x = self->start_x, new_start_y = self->start_y;
  int new_last_x = self->last_x, new_last_y = self->last_y;
  int width = selector_width (self), height = selector_height (self);

  screenshot_area_selector_get_geometry (self, &x, &y, &sel_width, &sel_height);

  switch (direction)
    {
    case ST_DIR_LEFT:
      new_start_x -= increment;
      new_last_x -= increment;
      break;
    case ST_DIR_RIGHT:
      new_start_x += increment;
      new_last_x += increment;
      break;
    case ST_DIR_UP:
      new_start_y -= increment;
      new_last_y -= increment;
      break;
    case ST_DIR_DOWN:
      new_start_y += increment;
      new_last_y += increment;
      break;
    default:
      break;
    }

  /* Ensure area does not move off the stage edge. */
  if (new_start_x < 0 || new_last_x < 0)
    {
      new_start_x = 0;
      new_last_x = new_start_x + (sel_width - 1);
    }
  else if (new_last_x > width - 1)
    {
      new_last_x = width - 1;
      new_start_x = new_last_x - (sel_width - 1);
    }

  if (new_start_y < 0 || new_last_y < 0)
    {
      new_start_y = 0;
      new_last_y = new_start_y + (sel_height - 1);
    }
  else if (new_last_y > height - 1)
    {
      new_last_y = height - 1;
      new_start_y = new_last_y - (sel_height - 1);
    }

  self->start_x = new_start_x;
  self->start_y = new_start_y;
  self->last_x = new_last_x;
  self->last_y = new_last_y;

  screenshot_area_selector_update_selection_rect (self);

  /* Update cursor to center of the selection rectangle */
  screenshot_area_selector_center_cursor (self);
}

void
screenshot_area_selector_resize_in_direction (ShellScreenshotAreaSelector *self,
                                              StDirectionType             direction,
                                              int                         increment)
{
  int new_start_x = self->start_x, new_start_y = self->start_y;
  int new_last_x = self->last_x, new_last_y = self->last_y;
  int width = selector_width (self), height = selector_height (self);

  /* Only move the current side if the key is on the same axis, otherwise
   * change cursor direction and exit early. */
  if (screenshot_area_selector_maybe_change_resize_direction (self, direction))
    {
      screenshot_area_selector_move_cursor_to_side (self, direction);
      return;
    }

  switch (direction)
    {
    case ST_DIR_LEFT:
      if (self->current_side == ST_DIR_LEFT)
        new_start_x -= increment;
      else if (self->current_side == ST_DIR_RIGHT)
        new_last_x -= increment;
      break;
    case ST_DIR_RIGHT:
      if (self->current_side == ST_DIR_LEFT)
        new_start_x += increment;
      else if (self->current_side == ST_DIR_RIGHT)
        new_last_x += increment;
      break;
    case ST_DIR_UP:
      if (self->current_side == ST_DIR_UP)
        new_start_y -= increment;
      else if (self->current_side == ST_DIR_DOWN)
        new_last_y -= increment;
      break;
    case ST_DIR_DOWN:
      if (self->current_side == ST_DIR_UP)
        new_start_y += increment;
      else if (self->current_side == ST_DIR_DOWN)
        new_last_y += increment;
      break;
    default:
      break;
    }

  /* Ensure new resized area does not go off the stage edge. */
  self->start_x = CLAMP (new_start_x, 0, width - 1);
  self->last_x = CLAMP (new_last_x, 0, width - 1);
  self->start_y = CLAMP (new_start_y, 0, height - 1);
  self->last_y = CLAMP (new_last_y, 0, height - 1);
  self->last_resize_direction = direction;

  screenshot_area_selector_update_selection_rect (self);

  screenshot_area_selector_move_cursor_to_side (self, self->current_side);
}

static void
on_pan_begin (ShellScreenshotAreaSelector *self)
{
  ClutterPanGesture *pan = CLUTTER_PAN_GESTURE (self->pan_gesture);
  graphene_point_t centroid;
  ClutterCursorType cursor;

  clutter_pan_gesture_get_centroid_abs (pan, &centroid);
  cursor = screenshot_area_selector_compute_cursor_type (self, centroid.x, centroid.y);

  /* Clicking outside of the selection, or using the right mouse button,
   * or with Ctrl results in dragging a new selection from scratch. */
  if (cursor == CLUTTER_CURSOR_CROSSHAIR ||
      clutter_pan_gesture_get_button (pan) == CLUTTER_BUTTON_SECONDARY ||
      (clutter_pan_gesture_get_state (pan) & CLUTTER_CONTROL_MASK))
    {
      self->drag_cursor = CLUTTER_CURSOR_CROSSHAIR;
      clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), self->drag_cursor);

      self->last_x = self->start_x = floorf (centroid.x);
      self->last_y = self->start_y = floorf (centroid.y);

      screenshot_area_selector_update_selection_rect (self);
    }
  else
    {
      /* This is a move or resize operation. */
      int left_x, top_y, width, height, right_x, bottom_y;
      float snap_x = centroid.x, snap_y = centroid.y;

      self->drag_cursor = cursor;

      screenshot_area_selector_get_geometry (self, &left_x, &top_y, &width, &height);
      right_x = left_x + width - 1;
      bottom_y = top_y + height - 1;

      switch (cursor)
        {
        case CLUTTER_CURSOR_NW_RESIZE:
          snap_x = left_x;
          snap_y = top_y;
          break;
        case CLUTTER_CURSOR_NE_RESIZE:
          snap_x = right_x;
          snap_y = top_y;
          break;
        case CLUTTER_CURSOR_SW_RESIZE:
          snap_x = left_x;
          snap_y = bottom_y;
          break;
        case CLUTTER_CURSOR_SE_RESIZE:
          snap_x = right_x;
          snap_y = bottom_y;
          break;
        case CLUTTER_CURSOR_N_RESIZE:
          snap_y = top_y;
          break;
        case CLUTTER_CURSOR_S_RESIZE:
          snap_y = bottom_y;
          break;
        case CLUTTER_CURSOR_W_RESIZE:
          snap_x = left_x;
          break;
        case CLUTTER_CURSOR_E_RESIZE:
          snap_x = right_x;
          break;
        default:
          break;
        }

      clutter_seat_warp_pointer (screenshot_get_default_seat (), snap_x, snap_y);
      self->drag_start_x = snap_x;
      self->drag_start_y = snap_y;

      /* For moving, start X and Y are the top left corner, while
       * last X and Y are the bottom right corner. */
      if (cursor == CLUTTER_CURSOR_MOVE)
        {
          self->start_x = left_x;
          self->start_y = top_y;
          self->last_x = right_x;
          self->last_y = bottom_y;
        }

      /* Start X and Y are set to the stationary sides, while last X
       * and Y are set to the moving sides. */
      if (cursor == CLUTTER_CURSOR_NW_RESIZE || cursor == CLUTTER_CURSOR_W_RESIZE ||
          cursor == CLUTTER_CURSOR_SW_RESIZE)
        {
          self->start_x = right_x;
          self->last_x = left_x;
        }
      if (cursor == CLUTTER_CURSOR_NE_RESIZE || cursor == CLUTTER_CURSOR_E_RESIZE ||
          cursor == CLUTTER_CURSOR_SE_RESIZE)
        {
          self->start_x = left_x;
          self->last_x = right_x;
        }
      if (cursor == CLUTTER_CURSOR_NW_RESIZE || cursor == CLUTTER_CURSOR_N_RESIZE ||
          cursor == CLUTTER_CURSOR_NE_RESIZE)
        {
          self->start_y = bottom_y;
          self->last_y = top_y;
        }
      if (cursor == CLUTTER_CURSOR_SW_RESIZE || cursor == CLUTTER_CURSOR_S_RESIZE ||
          cursor == CLUTTER_CURSOR_SE_RESIZE)
        {
          self->start_y = top_y;
          self->last_y = bottom_y;
        }
    }

  g_clear_object (&self->drag_grab);
  self->drag_grab = clutter_stage_grab (shell_global_get_stage (shell_global_get ()), CLUTTER_ACTOR (self));
  g_signal_emit (self, selector_signals[DRAG_STARTED], 0);
}

static void
on_pan_end (ShellScreenshotAreaSelector *self)
{
  graphene_point_t centroid;

  screenshot_area_selector_stop_drag (self);

  /* We might have finished creating a new selection, so we need to
   * update the cursor. */
  clutter_pan_gesture_get_centroid_abs (CLUTTER_PAN_GESTURE (self->pan_gesture), &centroid);
  screenshot_area_selector_update_cursor (self, centroid.x, centroid.y);
}

static ClutterCursorType
swap_cursor (ClutterCursorType cursor,
             ClutterCursorType from_a, ClutterCursorType to_a,
             ClutterCursorType from_b, ClutterCursorType to_b,
             ClutterCursorType from_c, ClutterCursorType to_c)
{
  if (cursor == from_a)
    return to_a;
  if (cursor == from_b)
    return to_b;
  if (cursor == from_c)
    return to_c;
  return cursor;
}

static void
on_pan_update (ShellScreenshotAreaSelector *self)
{
  graphene_point_t centroid;
  int width = selector_width (self), height = selector_height (self);

  clutter_pan_gesture_get_centroid_abs (CLUTTER_PAN_GESTURE (self->pan_gesture), &centroid);

  if (self->drag_cursor == CLUTTER_CURSOR_CROSSHAIR)
    {
      self->last_x = floorf (centroid.x);
      self->last_y = floorf (centroid.y);
    }
  else
    {
      int dx = roundf (centroid.x - self->drag_start_x);
      int dy = roundf (centroid.y - self->drag_start_y);

      if (self->drag_cursor == CLUTTER_CURSOR_MOVE)
        {
          int x, y, sel_width, sel_height;
          int new_start_x = self->start_x + dx, new_start_y = self->start_y + dy;
          int new_last_x = self->last_x + dx, new_last_y = self->last_y + dy;
          int overshoot_x = 0, overshoot_y = 0;

          screenshot_area_selector_get_geometry (self, &x, &y, &sel_width, &sel_height);

          /* Keep the size intact if we bumped into the stage edge. */
          if (new_start_x < 0)
            {
              overshoot_x = 0 - new_start_x;
              new_start_x = 0;
              new_last_x = new_start_x + (sel_width - 1);
            }
          else if (new_last_x > width - 1)
            {
              overshoot_x = (width - 1) - new_last_x;
              new_last_x = width - 1;
              new_start_x = new_last_x - (sel_width - 1);
            }

          if (new_start_y < 0)
            {
              overshoot_y = 0 - new_start_y;
              new_start_y = 0;
              new_last_y = new_start_y + (sel_height - 1);
            }
          else if (new_last_y > height - 1)
            {
              overshoot_y = (height - 1) - new_last_y;
              new_last_y = height - 1;
              new_start_y = new_last_y - (sel_height - 1);
            }

          /* Add the overshoot to the delta to create a "rubberbanding"
           * behavior of the pointer when dragging. */
          dx += overshoot_x;
          dy += overshoot_y;

          self->start_x = new_start_x;
          self->start_y = new_start_y;
          self->last_x = new_last_x;
          self->last_y = new_last_y;
        }
      else
        {
          if (self->drag_cursor == CLUTTER_CURSOR_W_RESIZE ||
              self->drag_cursor == CLUTTER_CURSOR_E_RESIZE)
            dy = 0;
          if (self->drag_cursor == CLUTTER_CURSOR_N_RESIZE ||
              self->drag_cursor == CLUTTER_CURSOR_S_RESIZE)
            dx = 0;

          /* Make sure last X and Y are clamped between 0 and size - 1,
           * while always preserving the cursor dragging position relative
           * to the selection rectangle. */
          self->last_x += dx;
          if (self->last_x >= width)
            {
              dx -= self->last_x - width + 1;
              self->last_x = width - 1;
            }
          else if (self->last_x < 0)
            {
              dx -= self->last_x;
              self->last_x = 0;
            }

          self->last_y += dy;
          if (self->last_y >= height)
            {
              dy -= self->last_y - height + 1;
              self->last_y = height - 1;
            }
          else if (self->last_y < 0)
            {
              dy -= self->last_y;
              self->last_y = 0;
            }

          /* If we drag the handle past a selection side, update which
           * handles are which. */
          if (self->last_x > self->start_x)
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_NW_RESIZE, CLUTTER_CURSOR_NE_RESIZE,
                                             CLUTTER_CURSOR_SW_RESIZE, CLUTTER_CURSOR_SE_RESIZE,
                                             CLUTTER_CURSOR_W_RESIZE, CLUTTER_CURSOR_E_RESIZE);
          else
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_NE_RESIZE, CLUTTER_CURSOR_NW_RESIZE,
                                             CLUTTER_CURSOR_SE_RESIZE, CLUTTER_CURSOR_SW_RESIZE,
                                             CLUTTER_CURSOR_E_RESIZE, CLUTTER_CURSOR_W_RESIZE);

          if (self->last_y > self->start_y)
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_NW_RESIZE, CLUTTER_CURSOR_SW_RESIZE,
                                             CLUTTER_CURSOR_NE_RESIZE, CLUTTER_CURSOR_SE_RESIZE,
                                             CLUTTER_CURSOR_N_RESIZE, CLUTTER_CURSOR_S_RESIZE);
          else
            self->drag_cursor = swap_cursor (self->drag_cursor,
                                             CLUTTER_CURSOR_SW_RESIZE, CLUTTER_CURSOR_NW_RESIZE,
                                             CLUTTER_CURSOR_SE_RESIZE, CLUTTER_CURSOR_NE_RESIZE,
                                             CLUTTER_CURSOR_S_RESIZE, CLUTTER_CURSOR_N_RESIZE);

          clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), self->drag_cursor);
        }

      self->drag_start_x += dx;
      self->drag_start_y += dy;
    }

  screenshot_area_selector_update_selection_rect (self);
}

static void
on_selector_motion (ClutterAction               *controller,
                    ClutterSprite               *sprite,
                    float                       x,
                    float                       y,
                    ShellScreenshotAreaSelector *self)
{
  if (clutter_gesture_get_state (CLUTTER_GESTURE (self->pan_gesture)) == CLUTTER_GESTURE_STATE_WAITING)
    screenshot_area_selector_update_cursor (self, x, y);
}

static void
on_selector_leave (ShellScreenshotAreaSelector *self)
{
  clutter_actor_set_cursor_type (CLUTTER_ACTOR (self), CLUTTER_CURSOR_INHERIT);
}

static void
on_handle_style_changed (StWidget                    *widget,
                         ShellScreenshotAreaSelector *self)
{
  self->handle_size = st_theme_node_get_width (st_widget_get_theme_node (widget));
  screenshot_area_selector_update_selection_rect (self);
}

static void
on_selector_mapped (ShellScreenshotAreaSelector *self)
{
  int x, y;

  if (!clutter_actor_is_mapped (CLUTTER_ACTOR (self)))
    return;

  shell_global_get_pointer (shell_global_get (), &x, &y, NULL);
  screenshot_area_selector_update_cursor (self, x, y);
}

static void
screenshot_area_selector_destroy (ClutterActor *actor)
{
  ShellScreenshotAreaSelector *self = SHELL_AREA_SELECTOR (actor);

  if (self->drag_grab)
    {
      clutter_grab_dismiss (self->drag_grab);
      g_clear_object (&self->drag_grab);
    }

  CLUTTER_ACTOR_CLASS (screenshot_area_selector_parent_class)->destroy (actor);
}

static void
screenshot_area_selector_class_init (ShellScreenshotAreaSelectorClass *klass)
{
  CLUTTER_ACTOR_CLASS (klass)->destroy = screenshot_area_selector_destroy;

  selector_signals[DRAG_STARTED] =
    g_signal_new ("drag-started", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  selector_signals[DRAG_ENDED] =
    g_signal_new ("drag-ended", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST,
                  0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static ClutterActor *
new_handle (ShellScreenshotAreaSelector *self)
{
  ClutterActor *handle = g_object_new (ST_TYPE_WIDGET,
                                       "style-class", "screenshot-ui-area-selector-handle",
                                       NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), handle);
  return handle;
}

static void
screenshot_area_selector_init (ShellScreenshotAreaSelector *self)
{
  ClutterActor *actor = CLUTTER_ACTOR (self);
  ClutterAction *motion;

  self->area_indicator = g_object_new (SHELL_TYPE_AREA_INDICATOR, NULL);
  clutter_actor_add_constraint (CLUTTER_ACTOR (self->area_indicator),
                                clutter_bind_constraint_new (actor, CLUTTER_BIND_ALL, 0));
  clutter_actor_add_child (actor, CLUTTER_ACTOR (self->area_indicator));

  self->top_left_handle = new_handle (self);
  self->top_right_handle = new_handle (self);
  self->bottom_left_handle = new_handle (self);
  self->bottom_right_handle = new_handle (self);

  /* This will be updated before the first drawn frame. */
  self->handle_size = 0;
  g_signal_connect (self->top_left_handle, "style-changed",
                    G_CALLBACK (on_handle_style_changed), self);

  g_signal_connect (self, "notify::mapped", G_CALLBACK (on_selector_mapped), NULL);

  self->pan_gesture = clutter_pan_gesture_new ();
  clutter_pan_gesture_set_begin_threshold (CLUTTER_PAN_GESTURE (self->pan_gesture), 0);
  clutter_pan_gesture_set_required_button (CLUTTER_PAN_GESTURE (self->pan_gesture), 0);
  g_signal_connect_swapped (self->pan_gesture, "recognize", G_CALLBACK (on_pan_begin), self);
  g_signal_connect_swapped (self->pan_gesture, "pan-update", G_CALLBACK (on_pan_update), self);
  g_signal_connect_swapped (self->pan_gesture, "end", G_CALLBACK (on_pan_end), self);
  clutter_actor_add_action (actor, self->pan_gesture);

  motion = clutter_motion_controller_new ();
  g_signal_connect (motion, "motion", G_CALLBACK (on_selector_motion), self);
  g_signal_connect_swapped (motion, "leave", G_CALLBACK (on_selector_leave), self);
  clutter_actor_add_action (actor, motion);

  /* Initialize area to out of bounds so reset() below resets it. */
  self->start_x = -1;
  self->start_y = 0;
  self->last_x = 0;
  self->last_y = 0;

  screenshot_area_selector_reset (self);
}

/* ---------------------------------------------------------------------- */
/* WindowContent: a window's picture with a border and maybe the pointer  */

G_DEFINE_FINAL_TYPE (ShellScreenshotWindowContent, screenshot_window_content, CLUTTER_TYPE_ACTOR)

static void
screenshot_window_content_allocate (ClutterActor          *actor,
                                    const ClutterActorBox *box)
{
  ShellScreenshotWindowContent *self = SHELL_WINDOW_CONTENT (actor);
  ClutterActorBox border_box, actor_box, cursor_box;
  float x_scale, y_scale, window_w = 0, window_h = 0;

  clutter_actor_set_allocation (actor, box);

  /* Border goes around the window. */
  border_box.x1 = -self->border_size;
  border_box.y1 = -self->border_size;
  border_box.x2 = clutter_actor_box_get_width (box) + self->border_size;
  border_box.y2 = clutter_actor_box_get_height (box) + self->border_size;
  clutter_actor_allocate (self->border, &border_box);

  /* box should contain bounding_box worth of window. Compute origin and
   * size for the actor box to satisfy that. */
  x_scale = clutter_actor_box_get_width (box) / self->bounding_box.width;
  y_scale = clutter_actor_box_get_height (box) / self->bounding_box.height;

  if (clutter_actor_get_content (self->actor))
    clutter_content_get_preferred_size (clutter_actor_get_content (self->actor),
                                        &window_w, &window_h);

  actor_box.x1 = (self->buffer_rect.x - self->bounding_box.x) * x_scale;
  actor_box.y1 = (self->buffer_rect.y - self->bounding_box.y) * y_scale;
  actor_box.x2 = actor_box.x1 + window_w * x_scale / self->buffer_scale;
  actor_box.y2 = actor_box.y1 + window_h * y_scale / self->buffer_scale;
  clutter_actor_allocate (self->actor, &actor_box);

  /* Allocate the cursor if we have one. */
  if (self->cursor)
    {
      float w, h;

      clutter_actor_get_preferred_size (self->cursor, NULL, NULL, &w, &h);
      w *= self->cursor_scale;
      h *= self->cursor_scale;

      cursor_box.x1 = self->cursor_point.x * x_scale;
      cursor_box.y1 = self->cursor_point.y * y_scale;
      cursor_box.x2 = (self->cursor_point.x + w) * x_scale;
      cursor_box.y2 = (self->cursor_point.y + h) * y_scale;
      clutter_actor_allocate (self->cursor, &cursor_box);
    }
}

static void
on_border_style_changed (StWidget                     *border,
                         ShellScreenshotWindowContent *self)
{
  self->border_size = st_theme_node_get_border_width (st_widget_get_theme_node (border),
                                                      ST_SIDE_TOP);
}

static void
screenshot_window_content_destroy (ClutterActor *actor)
{
  ShellScreenshotWindowContent *self = SHELL_WINDOW_CONTENT (actor);

  g_clear_pointer (&self->actor, clutter_actor_destroy);
  g_clear_pointer (&self->border, clutter_actor_destroy);
  g_clear_pointer (&self->cursor, clutter_actor_destroy);

  CLUTTER_ACTOR_CLASS (screenshot_window_content_parent_class)->destroy (actor);
}

static void
screenshot_window_content_class_init (ShellScreenshotWindowContentClass *klass)
{
  ClutterActorClass *actor_class = CLUTTER_ACTOR_CLASS (klass);

  actor_class->allocate = screenshot_window_content_allocate;
  actor_class->destroy = screenshot_window_content_destroy;
}

static void
screenshot_window_content_init (ShellScreenshotWindowContent *self)
{
}

static ShellScreenshotWindowContent *
screenshot_window_content_new (MetaWindowActor *window_actor)
{
  ShellScreenshotWindowContent *self = g_object_new (SHELL_TYPE_WINDOW_CONTENT,
                                      "x-expand", TRUE,
                                      "y-expand", TRUE,
                                      NULL);
  MetaWindow *window = meta_window_actor_get_meta_window (window_actor);
  g_autoptr (ClutterContent) content = NULL;
  g_autoptr (GError) error = NULL;
  ClutterActor *check;

  meta_window_get_frame_rect (window, &self->bounding_box);
  meta_window_get_buffer_rect (window, &self->buffer_rect);
  self->buffer_scale = clutter_actor_get_resource_scale (CLUTTER_ACTOR (window_actor));

  content = meta_window_actor_paint_to_content (window_actor, NULL, &error);
  if (!content)
    g_warning ("Could not paint window for the screenshot UI: %s", error->message);
  self->actor = g_object_new (CLUTTER_TYPE_ACTOR, "content", content, NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->actor);

  check = g_object_new (ST_TYPE_ICON,
                        "icon-name", "object-select-symbolic",
                        "style-class", "screenshot-ui-window-selector-check",
                        "x-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        "y-align", CLUTTER_ACTOR_ALIGN_CENTER,
                        NULL);
  self->border = g_object_new (ST_TYPE_BIN,
                               "style-class", "screenshot-ui-window-selector-window-border",
                               "child", check,
                               NULL);
  g_signal_connect (self->border, "style-changed", G_CALLBACK (on_border_style_changed), self);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->border);

  self->should_show_cursor = meta_window_has_pointer (window);

  return self;
}

void
screenshot_window_content_add_cursor_texture (ShellScreenshotWindowContent *self,
                                              ClutterContent               *content,
                                              const graphene_point_t       *point,
                                              float                        scale)
{
  if (!self->should_show_cursor)
    return;

  self->cursor = g_object_new (ST_TYPE_WIDGET,
                               "content", content,
                               "request-mode", CLUTTER_REQUEST_CONTENT_SIZE,
                               NULL);
  self->cursor_point.x = point->x - self->bounding_box.x;
  self->cursor_point.y = point->y - self->bounding_box.y;
  self->cursor_scale = scale;

  clutter_actor_insert_child_below (CLUTTER_ACTOR (self), self->cursor, self->border);
}

/* ---------------------------------------------------------------------- */
/* WindowSelectorLayout: the overview's window grid, for one monitor      */

struct _ShellScreenshotWindowSelectorLayout
{
  ClutterLayoutManager parent_instance;

  int monitor_index;
  float spacing;
  ClutterActor *container;
  GPtrArray *windows;         /* StButton, children of container */

  MtkRectangle workarea;
  gulong workareas_changed_id;

  ShellWindowLayout *layout;
  GArray *window_slots;       /* ShellLayoutSlot */
  gboolean have_last_box;
  ClutterActorBox last_box;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotWindowSelectorLayout, screenshot_window_selector_layout, CLUTTER_TYPE_LAYOUT_MANAGER)

static void
screenshot_window_selector_layout_update_workarea (ShellScreenshotWindowSelectorLayout *self)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *workspace = meta_workspace_manager_get_active_workspace (manager);

  if (self->monitor_index < meta_display_get_n_monitors (shell_global_get_display (shell_global_get ())))
    meta_workspace_get_work_area_for_monitor (workspace, self->monitor_index, &self->workarea);
}

static void
on_workareas_changed (ShellScreenshotWindowSelectorLayout *self)
{
  screenshot_window_selector_layout_update_workarea (self);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
screenshot_window_selector_layout_set_container (ClutterLayoutManager *manager,
                                                 ClutterActor         *container)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);

  self->container = container;

  if (container && !self->workareas_changed_id)
    {
      screenshot_window_selector_layout_update_workarea (self);
      self->workareas_changed_id =
        g_signal_connect_swapped (display, "workareas-changed",
                                  G_CALLBACK (on_workareas_changed), self);
    }
  else if (!container && self->workareas_changed_id)
    {
      g_clear_signal_handler (&self->workareas_changed_id, display);
    }

  CLUTTER_LAYOUT_MANAGER_CLASS (screenshot_window_selector_layout_parent_class)->set_container (manager,
                                                                                    container);
}

static void
get_adjusted_workarea (ShellScreenshotWindowSelectorLayout *self,
                       ClutterActor                        *container,
                       float                               *width,
                       float                               *height)
{
  *width = self->workarea.width;
  *height = self->workarea.height;

  if (ST_IS_WIDGET (container))
    {
      StThemeNode *node = st_widget_get_theme_node (ST_WIDGET (container));

      *width -= st_theme_node_get_horizontal_padding (node);
      *height -= st_theme_node_get_vertical_padding (node);
    }
}

static void
screenshot_window_selector_layout_get_preferred_width (ClutterLayoutManager *manager,
                                                       ClutterActor         *container,
                                                       float                 for_height,
                                                       float                *min_width,
                                                       float                *nat_width)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);
  float width, height;

  get_adjusted_workarea (self, container, &width, &height);

  *min_width = 0;
  if (for_height < 0 || height <= 0)
    *nat_width = width;
  else
    *nat_width = for_height * (width / height);
}

static void
screenshot_window_selector_layout_get_preferred_height (ClutterLayoutManager *manager,
                                                        ClutterActor         *container,
                                                        float                 for_width,
                                                        float                *min_height,
                                                        float                *nat_height)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);
  float width, height;

  get_adjusted_workarea (self, container, &width, &height);

  *min_height = 0;
  if (for_width < 0 || width <= 0)
    *nat_height = height;
  else
    *nat_height = for_width / (width / height);
}

ShellScreenshotWindowContent *
screenshot_selector_window_get_content (ClutterActor *window)
{
  return SHELL_WINDOW_CONTENT (st_bin_get_child (ST_BIN (window)));
}

static void
screenshot_window_selector_layout_create_best_layout (ShellScreenshotWindowSelectorLayout *self)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  g_autofree ShellLayoutWindow *windows = g_new0 (ShellLayoutWindow, self->windows->len);
  graphene_rect_t area = GRAPHENE_RECT_INIT (self->workarea.x, self->workarea.y,
                                             self->workarea.width, self->workarea.height);
  MtkRectangle monitor = { 0 };

  if (self->monitor_index < meta_display_get_n_monitors (display))
    meta_display_get_monitor_geometry (display, self->monitor_index, &monitor);

  for (guint i = 0; i < self->windows->len; i++)
    {
      ClutterActor *window = g_ptr_array_index (self->windows, i);
      ShellScreenshotWindowContent *content = screenshot_selector_window_get_content (window);

      windows[i].bounding_box = GRAPHENE_RECT_INIT (content->bounding_box.x,
                                                    content->bounding_box.y,
                                                    content->bounding_box.width,
                                                    content->bounding_box.height);
      windows[i].data = window;
    }

  g_clear_pointer (&self->layout, shell_window_layout_free);
  self->layout = shell_window_layout_new_best (windows, self->windows->len,
                                               MAX (monitor.height, 1),
                                               self->spacing, self->spacing, &area);
}

static void
screenshot_window_selector_layout_allocate (ClutterLayoutManager  *manager,
                                            ClutterActor          *container,
                                            const ClutterActorBox *box)
{
  MetaDisplay *display = shell_global_get_display (shell_global_get ());
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (manager);
  ClutterActorBox container_box;
  gboolean layout_changed = FALSE, allocation_changed;

  clutter_actor_get_allocation_box (container, &container_box);
  allocation_changed = !self->have_last_box ||
                       !clutter_actor_box_equal (&self->last_box, &container_box);
  self->last_box = container_box;
  self->have_last_box = TRUE;

  if (!self->layout && self->windows->len > 0)
    {
      screenshot_window_selector_layout_create_best_layout (self);
      layout_changed = TRUE;
    }

  if (self->layout && (layout_changed || allocation_changed))
    {
      ClutterActorBox avail = *box;
      MtkRectangle monitor;
      graphene_rect_t area;

      /* Keep the bottom inside the monitor. */
      if (self->monitor_index < meta_display_get_n_monitors (display))
        {
          graphene_point3d_t bottom = GRAPHENE_POINT3D_INIT (0, avail.y2, 0), transformed;
          float bottom_free_space;

          meta_display_get_monitor_geometry (display, self->monitor_index, &monitor);
          clutter_actor_apply_transform_to_point (container, &bottom, &transformed);
          bottom_free_space = (monitor.y + monitor.height) - transformed.y;
          if (bottom_free_space < 0)
            avail.y2 += bottom_free_space;
        }

      area = GRAPHENE_RECT_INIT ((int) avail.x1, (int) avail.y1,
                                 (int) clutter_actor_box_get_width (&avail),
                                 (int) clutter_actor_box_get_height (&avail));
      g_clear_pointer (&self->window_slots, g_array_unref);
      self->window_slots = shell_window_layout_get_slots (self->layout, &area);
    }

  for (guint i = 0; self->window_slots && i < self->window_slots->len; i++)
    {
      ShellLayoutSlot *slot = &g_array_index (self->window_slots, ShellLayoutSlot, i);
      ClutterActorBox child_box = { slot->x, slot->y, slot->x + slot->width, slot->y + slot->height };

      clutter_actor_allocate (slot->data, &child_box);
    }
}

static void
screenshot_window_selector_layout_add_window (ShellScreenshotWindowSelectorLayout *self,
                                              ClutterActor                        *window)
{
  if (g_ptr_array_find (self->windows, window, NULL))
    return;

  g_ptr_array_add (self->windows, window);
  clutter_actor_add_child (self->container, window);

  g_clear_pointer (&self->layout, shell_window_layout_free);
  clutter_layout_manager_layout_changed (CLUTTER_LAYOUT_MANAGER (self));
}

static void
screenshot_window_selector_layout_reset (ShellScreenshotWindowSelectorLayout *self)
{
  g_autoptr (GPtrArray) windows = g_steal_pointer (&self->windows);

  self->windows = g_ptr_array_new ();
  for (guint i = 0; i < windows->len; i++)
    clutter_actor_destroy (g_ptr_array_index (windows, i));

  g_clear_pointer (&self->window_slots, g_array_unref);
  g_clear_pointer (&self->layout, shell_window_layout_free);
}

static void
screenshot_window_selector_layout_finalize (GObject *object)
{
  ShellScreenshotWindowSelectorLayout *self = SHELL_WINDOW_SELECTOR_LAYOUT (object);

  if (self->workareas_changed_id)
    g_clear_signal_handler (&self->workareas_changed_id, shell_global_get_display (shell_global_get ()));
  g_ptr_array_unref (self->windows);
  g_clear_pointer (&self->window_slots, g_array_unref);
  g_clear_pointer (&self->layout, shell_window_layout_free);

  G_OBJECT_CLASS (screenshot_window_selector_layout_parent_class)->finalize (object);
}

static void
screenshot_window_selector_layout_class_init (ShellScreenshotWindowSelectorLayoutClass *klass)
{
  ClutterLayoutManagerClass *layout_class = CLUTTER_LAYOUT_MANAGER_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = screenshot_window_selector_layout_finalize;
  layout_class->set_container = screenshot_window_selector_layout_set_container;
  layout_class->get_preferred_width = screenshot_window_selector_layout_get_preferred_width;
  layout_class->get_preferred_height = screenshot_window_selector_layout_get_preferred_height;
  layout_class->allocate = screenshot_window_selector_layout_allocate;
}

static void
screenshot_window_selector_layout_init (ShellScreenshotWindowSelectorLayout *self)
{
  self->windows = g_ptr_array_new ();
  self->spacing = 20;
}

/* ---------------------------------------------------------------------- */
/* WindowSelector: the windows of one monitor to pick from                */

struct _ShellScreenshotWindowSelector
{
  StWidget parent_instance;

  int monitor_index;
  ShellScreenshotWindowSelectorLayout *layout;
  ClutterActor *container;
};

G_DEFINE_FINAL_TYPE (ShellScreenshotWindowSelector, screenshot_window_selector, ST_TYPE_WIDGET)

static void
screenshot_window_selector_class_init (ShellScreenshotWindowSelectorClass *klass)
{
}

static void
screenshot_window_selector_init (ShellScreenshotWindowSelector *self)
{
}

static void
on_window_key_focus_in (StButton *window)
{
  clutter_actor_grab_key_focus (CLUTTER_ACTOR (shell_screenshot_ui_get_default ()));
  st_button_set_checked (window, TRUE);
}

ShellScreenshotWindowSelector *
screenshot_window_selector_new (int      monitor_index,
                                gboolean visible)
{
  ShellScreenshotWindowSelector *self = g_object_new (SHELL_TYPE_WINDOW_SELECTOR,
                                       "style-class", "screenshot-ui-window-selector",
                                       "x-expand", TRUE,
                                       "y-expand", TRUE,
                                       "visible", visible,
                                       "layout-manager", clutter_bin_layout_new (),
                                       NULL);

  self->monitor_index = monitor_index;
  self->layout = g_object_new (SHELL_TYPE_WINDOW_SELECTOR_LAYOUT, NULL);
  self->layout->monitor_index = monitor_index;

  /* Window screenshots */
  self->container = g_object_new (ST_TYPE_WIDGET,
                                  "style-class", "screenshot-ui-window-selector-window-container",
                                  "x-expand", TRUE,
                                  "y-expand", TRUE,
                                  "layout-manager", self->layout,
                                  NULL);
  clutter_actor_add_child (CLUTTER_ACTOR (self), self->container);

  return self;
}

void
screenshot_window_selector_capture (ShellScreenshotWindowSelector *self)
{
  MetaWorkspaceManager *manager = shell_global_get_workspace_manager (shell_global_get ());
  MetaWorkspace *active = meta_workspace_manager_get_active_workspace (manager);
  g_autoptr (GList) actors = shell_global_get_window_actors (shell_global_get ());

  for (GList *l = actors; l; l = l->next)
    {
      MetaWindowActor *actor = l->data;
      MetaWindow *window = meta_window_actor_get_meta_window (actor);
      StButton *widget;

      if (meta_window_is_override_redirect (window) ||
          !meta_window_located_on_workspace (window, active) ||
          meta_window_get_monitor (window) != self->monitor_index)
        continue;

      widget = g_object_new (ST_TYPE_BUTTON,
                             "style-class", "screenshot-ui-window-selector-window",
                             "reactive", TRUE,
                             "can-focus", TRUE,
                             "toggle-mode", TRUE,
                             "child", screenshot_window_content_new (actor),
                             NULL);
      g_signal_connect (widget, "key-focus-in", G_CALLBACK (on_window_key_focus_in), NULL);

      if (meta_window_has_focus (window))
        {
          st_button_set_checked (widget, TRUE);
          st_button_set_toggle_mode (widget, FALSE);
        }

      screenshot_window_selector_layout_add_window (self->layout, CLUTTER_ACTOR (widget));
    }
}

void
screenshot_window_selector_reset (ShellScreenshotWindowSelector *self)
{
  screenshot_window_selector_layout_reset (self->layout);
}

GPtrArray *
screenshot_window_selector_get_windows (ShellScreenshotWindowSelector *self)
{
  return self->layout->windows;
}

/* ---------------------------------------------------------------------- */
