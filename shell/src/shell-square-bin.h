/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SQUARE_BIN (shell_square_bin_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellSquareBin, shell_square_bin, SHELL, SQUARE_BIN, StBin)

struct _ShellSquareBinClass
{
  StBinClass parent_class;
};

G_END_DECLS
