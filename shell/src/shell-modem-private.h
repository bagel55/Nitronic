/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <NetworkManager.h>

G_BEGIN_DECLS

/* A mobile broadband modem's operator name and signal quality, from
 * ModemManager (both its current and its legacy D-Bus API) */
#define SHELL_TYPE_MODEM (shell_modem_get_type ())
G_DECLARE_FINAL_TYPE (ShellModem, shell_modem, SHELL, MODEM, GObject)

ShellModem *shell_modem_new_for_device (NMDeviceModem *device);

const char *shell_modem_get_operator_name  (ShellModem *modem);
int         shell_modem_get_signal_quality (ShellModem *modem);

G_END_DECLS
