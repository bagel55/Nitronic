/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/**
 * ShellPopupAnimation:
 * @SHELL_POPUP_ANIMATION_NONE: no animation
 * @SHELL_POPUP_ANIMATION_SLIDE: slide out of the source (skipped with reduced motion)
 * @SHELL_POPUP_ANIMATION_FADE: fade
 * @SHELL_POPUP_ANIMATION_FULL: slide and fade
 */
typedef enum
{
  SHELL_POPUP_ANIMATION_NONE  = 0,
  SHELL_POPUP_ANIMATION_SLIDE = 1 << 0,
  SHELL_POPUP_ANIMATION_FADE  = 1 << 1,
  SHELL_POPUP_ANIMATION_FULL  = (1 << 0) | (1 << 1),
} ShellPopupAnimation;

/**
 * ShellBoxPointerDone:
 * @user_data: user data
 *
 * Called when opening or closing has finished.
 */
typedef void (*ShellBoxPointerDone) (gpointer user_data);

#define SHELL_TYPE_BOX_POINTER (shell_box_pointer_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellBoxPointer, shell_box_pointer, SHELL, BOX_POINTER, StWidget)

struct _ShellBoxPointerClass
{
  StWidgetClass parent_class;
};

ShellBoxPointer *shell_box_pointer_new                  (StSide               arrow_side);
StBin           *shell_box_pointer_get_bin              (ShellBoxPointer     *self);
StSide           shell_box_pointer_get_arrow_side       (ShellBoxPointer     *self);
void             shell_box_pointer_set_arrow_side       (ShellBoxPointer     *self,
                                                         StSide               side);
void             shell_box_pointer_open                 (ShellBoxPointer     *self,
                                                         ShellPopupAnimation  animate,
                                                         ShellBoxPointerDone  done,
                                                         gpointer             user_data);
void             shell_box_pointer_close                (ShellBoxPointer     *self,
                                                         ShellPopupAnimation  animate,
                                                         ShellBoxPointerDone  done,
                                                         gpointer             user_data);
void             shell_box_pointer_set_source_actor     (ShellBoxPointer     *self,
                                                         ClutterActor        *source,
                                                         float                alignment);
void             shell_box_pointer_set_source_alignment (ShellBoxPointer     *self,
                                                         float                alignment);
void             shell_box_pointer_set_arrow_origin     (ShellBoxPointer     *self,
                                                         float                origin);
void             shell_box_pointer_set_arrow_actor      (ShellBoxPointer     *self,
                                                         ClutterActor        *actor);
double           shell_box_pointer_get_padding          (ShellBoxPointer     *self,
                                                         StSide               side);
float            shell_box_pointer_get_arrow_height     (ShellBoxPointer     *self);

G_END_DECLS
