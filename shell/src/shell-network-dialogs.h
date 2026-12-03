/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-modal-dialog.h"
#include "shell-network-agent.h"

G_BEGIN_DECLS

#define SHELL_TYPE_NETWORK_SECRET_DIALOG (shell_network_secret_dialog_get_type ())
G_DECLARE_FINAL_TYPE (ShellNetworkSecretDialog, shell_network_secret_dialog,
                      SHELL, NETWORK_SECRET_DIALOG, ShellModalDialog)

ShellNetworkSecretDialog *shell_network_secret_dialog_new    (ShellNetworkAgent        *agent,
                                                              const char               *request_id,
                                                              NMConnection             *connection,
                                                              const char               *setting_name,
                                                              const char * const       *hints,
                                                              int                       flags);
void                      shell_network_secret_dialog_cancel (ShellNetworkSecretDialog *self);

#define SHELL_TYPE_VPN_REQUEST (shell_vpn_request_get_type ())
G_DECLARE_FINAL_TYPE (ShellVpnRequest, shell_vpn_request, SHELL, VPN_REQUEST, GObject)

ShellVpnRequest *shell_vpn_request_new    (ShellNetworkAgent  *agent,
                                           const char         *request_id,
                                           NMConnection       *connection,
                                           const char * const *hints,
                                           int                 flags);
void             shell_vpn_request_cancel (ShellVpnRequest    *self,
                                           gboolean            respond);

G_END_DECLS
