/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

#include "shell-square-bin.h"

G_BEGIN_DECLS

#define SHELL_ICON_GRID_ICON_SIZE 96
#define SHELL_ICON_GRID_LEFT_DIVIDER_LEEWAY 20
#define SHELL_ICON_GRID_RIGHT_DIVIDER_LEEWAY 20

typedef enum
{
  SHELL_DRAG_LOCATION_INVALID,
  SHELL_DRAG_LOCATION_START_EDGE,
  SHELL_DRAG_LOCATION_ON_ICON,
  SHELL_DRAG_LOCATION_END_EDGE,
  SHELL_DRAG_LOCATION_EMPTY_SPACE,
} ShellDragLocation;

/* An icon with an optional label under it */
#define SHELL_TYPE_BASE_ICON (shell_base_icon_get_type ())
G_DECLARE_FINAL_TYPE (ShellBaseIcon, shell_base_icon, SHELL, BASE_ICON, ShellSquareBin)

typedef ClutterActor * (*ShellBaseIconCreateFunc) (int      size,
                                                   gpointer user_data);

ShellBaseIcon *shell_base_icon_new (const char              *label,
                                    gboolean                 show_label,
                                    gboolean                 set_size_manually,
                                    ShellBaseIconCreateFunc  create_icon,
                                    gpointer                 user_data,
                                    GDestroyNotify           destroy);

int           shell_base_icon_get_icon_size (ShellBaseIcon *self);
void          shell_base_icon_set_icon_size (ShellBaseIcon *self,
                                             int            size);
ClutterActor *shell_base_icon_get_icon      (ShellBaseIcon *self);
StLabel      *shell_base_icon_get_label     (ShellBaseIcon *self);
void          shell_base_icon_set_label_text (ShellBaseIcon *self,
                                              const char    *text);
void          shell_base_icon_update        (ShellBaseIcon *self);
void          shell_base_icon_animate_zoom_out        (ShellBaseIcon *self);
void          shell_base_icon_animate_zoom_out_at_pos (ShellBaseIcon *self,
                                                       float          x,
                                                       float          y);

void shell_zoom_out_actor        (ClutterActor *actor);
void shell_zoom_out_actor_at_pos (ClutterActor *actor,
                                  float         x,
                                  float         y);

/* A paged grid of app icons; its children are ShellAppViewItems */
#define SHELL_TYPE_ICON_GRID (shell_icon_grid_get_type ())
G_DECLARE_FINAL_TYPE (ShellIconGrid, shell_icon_grid, SHELL, ICON_GRID, StViewport)

typedef struct
{
  int rows;
  int columns;
} ShellIconGridMode;

ShellIconGrid *shell_icon_grid_new (gboolean          allow_incomplete_pages,
                                    int               columns_per_page,
                                    int               rows_per_page,
                                    ClutterActorAlign page_halign,
                                    ClutterActorAlign page_valign);

void          shell_icon_grid_set_grid_modes      (ShellIconGrid           *self,
                                                   const ShellIconGridMode *modes,
                                                   int                      n_modes);
void          shell_icon_grid_add_item            (ShellIconGrid *self,
                                                   ClutterActor  *item,
                                                   int            page,
                                                   int            index);
void          shell_icon_grid_move_item           (ShellIconGrid *self,
                                                   ClutterActor  *item,
                                                   int            new_page,
                                                   int            new_position);
void          shell_icon_grid_remove_item         (ShellIconGrid *self,
                                                   ClutterActor  *item);
void          shell_icon_grid_go_to_page          (ShellIconGrid *self,
                                                   int            page,
                                                   gboolean       animate);
int           shell_icon_grid_get_current_page    (ShellIconGrid *self);
int           shell_icon_grid_get_n_pages         (ShellIconGrid *self);
int           shell_icon_grid_get_item_page       (ShellIconGrid *self,
                                                   ClutterActor  *item);
void          shell_icon_grid_get_item_position   (ShellIconGrid *self,
                                                   ClutterActor  *item,
                                                   int           *page,
                                                   int           *position);
ClutterActor *shell_icon_grid_get_item_at         (ShellIconGrid *self,
                                                   int            page,
                                                   int            position);
GPtrArray    *shell_icon_grid_get_items_at_page   (ShellIconGrid *self,
                                                   int            page,
                                                   gboolean       visible_only);
void          shell_icon_grid_get_drop_target     (ShellIconGrid     *self,
                                                   float              x,
                                                   float              y,
                                                   int               *page,
                                                   int               *position,
                                                   ShellDragLocation *location);
int           shell_icon_grid_get_items_per_page  (ShellIconGrid *self);
int           shell_icon_grid_get_columns_per_page (ShellIconGrid *self);
int           shell_icon_grid_get_column_spacing  (ShellIconGrid *self);
gboolean      shell_icon_grid_get_allow_incomplete_pages (ShellIconGrid *self);
void          shell_icon_grid_get_indicators_padding (ShellIconGrid *self,
                                                      float         *left,
                                                      float         *right);
void          shell_icon_grid_set_indicators_padding (ShellIconGrid *self,
                                                      float          left,
                                                      float          right);
float         shell_icon_grid_get_page_width      (ShellIconGrid *self);
float         shell_icon_grid_get_page_height     (ShellIconGrid *self);

G_END_DECLS
