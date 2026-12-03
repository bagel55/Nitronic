/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

#include "shell-action-modes.h"
#include "shell-dialog.h"

G_BEGIN_DECLS

/**
 * ShellModalDialogState:
 * @SHELL_MODAL_DIALOG_STATE_OPENED: shown and modal
 * @SHELL_MODAL_DIALOG_STATE_CLOSED: hidden
 * @SHELL_MODAL_DIALOG_STATE_OPENING: fading in
 * @SHELL_MODAL_DIALOG_STATE_CLOSING: fading out
 * @SHELL_MODAL_DIALOG_STATE_FADED_OUT: dialog faded out, shade still up
 */
typedef enum
{
  SHELL_MODAL_DIALOG_STATE_OPENED,
  SHELL_MODAL_DIALOG_STATE_CLOSED,
  SHELL_MODAL_DIALOG_STATE_OPENING,
  SHELL_MODAL_DIALOG_STATE_CLOSING,
  SHELL_MODAL_DIALOG_STATE_FADED_OUT,
} ShellModalDialogState;

#define SHELL_TYPE_MODAL_DIALOG (shell_modal_dialog_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellModalDialog, shell_modal_dialog, SHELL, MODAL_DIALOG, StWidget)

struct _ShellModalDialogClass
{
  StWidgetClass parent_class;
};

void                  shell_modal_dialog_set_dialog_group     (ClutterActor *group);

ShellModalDialogState shell_modal_dialog_get_state            (ShellModalDialog *self);
ShellDialog          *shell_modal_dialog_get_dialog_layout    (ShellModalDialog *self);
StBoxLayout          *shell_modal_dialog_get_content_layout   (ShellModalDialog *self);
StWidget             *shell_modal_dialog_get_button_layout    (ShellModalDialog *self);
StWidget             *shell_modal_dialog_get_background_stack (ShellModalDialog *self);

StButton *shell_modal_dialog_add_button  (ShellModalDialog  *self,
                                          const char        *label,
                                          ShellDialogAction  action,
                                          gpointer           user_data,
                                          GDestroyNotify     destroy,
                                          guint              key,
                                          gboolean           is_default);
void      shell_modal_dialog_clear_buttons         (ShellModalDialog *self);
void      shell_modal_dialog_set_initial_key_focus (ShellModalDialog *self,
                                                    ClutterActor     *actor);
gboolean  shell_modal_dialog_open                  (ShellModalDialog *self);
void      shell_modal_dialog_close                 (ShellModalDialog *self);
gboolean  shell_modal_dialog_push_modal            (ShellModalDialog *self);
void      shell_modal_dialog_pop_modal             (ShellModalDialog *self);
void      shell_modal_dialog_fade_out_dialog       (ShellModalDialog *self);

G_END_DECLS
