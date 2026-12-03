/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

/**
 * ShellDialogAction:
 * @user_data: user data
 *
 * Called when a dialog button is clicked or its key is pressed.
 */
typedef void (*ShellDialogAction) (gpointer user_data);

#define SHELL_TYPE_DIALOG (shell_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellDialog, shell_dialog, SHELL, DIALOG, StWidget)

ShellDialog  *shell_dialog_new                   (ClutterActor *parent_actor,
                                                  const char   *style_class);
StBoxLayout  *shell_dialog_get_content_layout    (ShellDialog *self);
StWidget     *shell_dialog_get_button_layout     (ShellDialog *self);
ClutterActor *shell_dialog_get_box                (ShellDialog *self);
ClutterActor *shell_dialog_get_initial_key_focus (ShellDialog *self);
StButton     *shell_dialog_add_button            (ShellDialog       *self,
                                                  const char        *label,
                                                  ShellDialogAction  action,
                                                  gpointer           user_data,
                                                  GDestroyNotify     destroy,
                                                  guint              key,
                                                  gboolean           is_default);
void          shell_dialog_clear_buttons         (ShellDialog *self);
void          shell_dialog_make_inactive         (ShellDialog *self);

#define SHELL_TYPE_MESSAGE_DIALOG_CONTENT (shell_message_dialog_content_get_type ())
G_DECLARE_FINAL_TYPE (ShellMessageDialogContent, shell_message_dialog_content,
                      SHELL, MESSAGE_DIALOG_CONTENT, StBoxLayout)

#define SHELL_TYPE_LIST_SECTION (shell_list_section_get_type ())
G_DECLARE_FINAL_TYPE (ShellListSection, shell_list_section, SHELL, LIST_SECTION, StBoxLayout)

StBoxLayout *shell_list_section_get_list (ShellListSection *self);

#define SHELL_TYPE_LIST_SECTION_ITEM (shell_list_section_item_get_type ())
G_DECLARE_FINAL_TYPE (ShellListSectionItem, shell_list_section_item,
                      SHELL, LIST_SECTION_ITEM, StBoxLayout)

G_END_DECLS
