/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <glib-object.h>

G_BEGIN_DECLS

#define SHELL_TYPE_POLKIT_AGENT (shell_polkit_agent_get_type ())
G_DECLARE_FINAL_TYPE (ShellPolkitAgent, shell_polkit_agent, SHELL, POLKIT_AGENT, GObject)

ShellPolkitAgent *shell_polkit_agent_new     (void);
void              shell_polkit_agent_enable  (ShellPolkitAgent *self);
void              shell_polkit_agent_disable (ShellPolkitAgent *self);

G_END_DECLS
