/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_BLUETOOTH_INDICATOR (shell_bluetooth_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellBluetoothIndicator, shell_bluetooth_indicator,
                      SHELL, BLUETOOTH_INDICATOR, ShellSystemIndicator)

ShellBluetoothIndicator *shell_bluetooth_indicator_new (void);

G_END_DECLS
