/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_CHECK_BOX (shell_check_box_get_type ())
G_DECLARE_FINAL_TYPE (ShellCheckBox, shell_check_box, SHELL, CHECK_BOX, StButton)

ShellCheckBox *shell_check_box_new             (const char    *label);
void           shell_check_box_set_label_text  (ShellCheckBox *self,
                                                const char    *label);

G_END_DECLS
