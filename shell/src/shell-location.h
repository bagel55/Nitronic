/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-quick-settings.h"

G_BEGIN_DECLS

#define SHELL_TYPE_GEOCLUE_AGENT (shell_geoclue_agent_get_type ())
G_DECLARE_FINAL_TYPE (ShellGeoclueAgent, shell_geoclue_agent,
                      SHELL, GEOCLUE_AGENT, GObject)

ShellGeoclueAgent *shell_geoclue_agent_get_default            (void);
gboolean           shell_geoclue_agent_get_enabled            (ShellGeoclueAgent *self);
void               shell_geoclue_agent_set_enabled            (ShellGeoclueAgent *self,
                                                               gboolean           enabled);
gboolean           shell_geoclue_agent_get_in_use             (ShellGeoclueAgent *self);
guint              shell_geoclue_agent_get_max_accuracy_level (ShellGeoclueAgent *self);

#define SHELL_TYPE_LOCATION_INDICATOR (shell_location_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellLocationIndicator, shell_location_indicator,
                      SHELL, LOCATION_INDICATOR, ShellSystemIndicator)

ShellLocationIndicator *shell_location_indicator_new (void);

G_END_DECLS
