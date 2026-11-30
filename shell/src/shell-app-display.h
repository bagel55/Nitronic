/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-app.h"
#include "shell-dnd.h"
#include "shell-icon-grid.h"

G_BEGIN_DECLS

/* An item of the app grid: an app or a folder */
#define SHELL_TYPE_APP_VIEW_ITEM (shell_app_view_item_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellAppViewItem, shell_app_view_item, SHELL, APP_VIEW_ITEM, StButton)

/**
 * ShellAppViewItemClass:
 * @can_accept: whether @source may be dropped on the item
 * @set_hovering_by_dnd: another item is dragged over the item, or no longer
 * @handle_drag_over: #ShellDropTarget
 * @accept_drop: #ShellDropTarget
 * @get_drag_actor: #ShellDragSource
 * @get_drag_actor_source: #ShellDragSource
 * @scale_and_fade: the item is being dragged
 * @undo_scale_and_fade: the drag is over
 * @hover_drag_motion: a drag moves while another item hovers the item
 */
struct _ShellAppViewItemClass
{
  StButtonClass parent_class;

  gboolean              (*can_accept)            (ShellAppViewItem *self,
                                                  GObject          *source);
  void                  (*set_hovering_by_dnd)   (ShellAppViewItem *self,
                                                  gboolean          hovering);
  ShellDragMotionResult (*handle_drag_over)      (ShellAppViewItem *self,
                                                  GObject          *source,
                                                  ClutterActor     *actor,
                                                  float             x,
                                                  float             y,
                                                  guint32           time);
  gboolean              (*accept_drop)           (ShellAppViewItem *self,
                                                  GObject          *source,
                                                  ClutterActor     *actor,
                                                  float             x,
                                                  float             y,
                                                  guint32           time);
  ClutterActor *        (*get_drag_actor)        (ShellAppViewItem *self);
  ClutterActor *        (*get_drag_actor_source) (ShellAppViewItem *self);
  void                  (*scale_and_fade)        (ShellAppViewItem *self);
  void                  (*undo_scale_and_fade)   (ShellAppViewItem *self);
  void                  (*hover_drag_motion)     (ShellAppViewItem *self,
                                                  ShellDragEvent   *event);
};

ShellBaseIcon *shell_app_view_item_get_icon             (ShellAppViewItem *self);
const char    *shell_app_view_item_get_id               (ShellAppViewItem *self);
const char    *shell_app_view_item_get_name             (ShellAppViewItem *self);
void           shell_app_view_item_set_forced_highlight (ShellAppViewItem *self,
                                                         gboolean          highlighted);
void           shell_app_view_item_scale_in             (ShellAppViewItem *self);
void           shell_app_view_item_scale_and_fade       (ShellAppViewItem *self);
void           shell_app_view_item_undo_scale_and_fade  (ShellAppViewItem *self);

/* The icon of an app */
#define SHELL_TYPE_APP_ICON (shell_app_icon_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellAppIcon, shell_app_icon, SHELL, APP_ICON, ShellAppViewItem)

struct _ShellAppIconClass
{
  ShellAppViewItemClass parent_class;
};

ShellAppIcon *shell_app_icon_new                (ShellApp     *app,
                                                 gboolean      is_draggable,
                                                 gboolean      expand_title_on_hover);
ShellApp     *shell_app_icon_get_app            (ShellAppIcon *self);
void          shell_app_icon_popup_menu         (ShellAppIcon *self);
gboolean      shell_app_icon_should_show_tooltip (ShellAppIcon *self);
void          shell_app_icon_animate_launch     (ShellAppIcon *self);
void          shell_app_icon_activate           (ShellAppIcon *self,
                                                 guint         button);

/* The app grid */
#define SHELL_TYPE_APP_DISPLAY (shell_app_display_get_type ())
#define SHELL_APP_DISPLAY(o) (G_TYPE_CHECK_INSTANCE_CAST ((o), SHELL_TYPE_APP_DISPLAY, ShellAppDisplay))
#define SHELL_IS_APP_DISPLAY(o) (G_TYPE_CHECK_INSTANCE_TYPE ((o), SHELL_TYPE_APP_DISPLAY))

typedef struct _ShellAppDisplay ShellAppDisplay;

GType shell_app_display_get_type (void);

ShellAppDisplay *shell_app_display_new        (void);
void             shell_app_display_select_app (ShellAppDisplay *self,
                                               const char      *app_id);

G_END_DECLS
