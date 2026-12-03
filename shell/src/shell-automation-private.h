/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

#include "shell-automation.h"

G_BEGIN_DECLS

gboolean _shell_automation_load   (GFile   *module_file,
                                   GError **error);
gboolean _shell_automation_active (void);
void     _shell_automation_init   (void);
void     _shell_automation_start  (void);

G_END_DECLS
