/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

void shell_mime_sniffer_sniff_async (GFile               *root,
                                     GCancellable        *cancellable,
                                     GAsyncReadyCallback  callback,
                                     gpointer             user_data);

char **shell_mime_sniffer_sniff_finish (GAsyncResult  *result,
                                        GError       **error);

G_END_DECLS
