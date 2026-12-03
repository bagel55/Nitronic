/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "st.h"

#define SHELL_TYPE_STACK (shell_stack_get_type ())
G_DECLARE_FINAL_TYPE (ShellStack, shell_stack, SHELL, STACK, StWidget)
