/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>

#define SHELL_TYPE_APP_CACHE (shell_app_cache_get_type())

G_DECLARE_FINAL_TYPE (ShellAppCache, shell_app_cache, SHELL, APP_CACHE, GObject)

ShellAppCache   *shell_app_cache_get_default      (void);
GList           *shell_app_cache_get_all          (ShellAppCache *cache);
GDesktopAppInfo *shell_app_cache_get_info         (ShellAppCache *cache,
                                                   const char    *id);
char            *shell_app_cache_translate_folder (ShellAppCache *cache,
                                                   const char    *name);
guint            shell_app_cache_get_n_updates    (ShellAppCache *cache);
