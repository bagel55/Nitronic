/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_NETWORK_INDICATOR (shell_network_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetworkIndicator, shell_network_indicator,
                      SHELL, NETWORK_INDICATOR, ShellSystemIndicator)

ShellNetworkIndicator *shell_network_indicator_new (void);

G_END_DECLS

G_BEGIN_DECLS

#define SHELL_TYPE_NETWORK_AGENT_COMPONENT (shell_network_agent_component_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetworkAgentComponent, shell_network_agent_component,
                      SHELL, NETWORK_AGENT_COMPONENT, GObject)

ShellNetworkAgentComponent *shell_network_agent_component_new     (void);
void                        shell_network_agent_component_enable  (ShellNetworkAgentComponent *self);
void                        shell_network_agent_component_disable (ShellNetworkAgentComponent *self);

G_END_DECLS
