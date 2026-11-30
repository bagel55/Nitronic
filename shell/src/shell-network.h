/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_NETWORK_INDICATOR (shell_network_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetworkIndicator, shell_network_indicator,
                      SHELL, NETWORK_INDICATOR, ShellSystemIndicator)

ShellNetworkIndicator *shell_network_indicator_new (void);

G_END_DECLS
