/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "shell-app.h"

G_BEGIN_DECLS

/* The apps pinned to the dash */
#define SHELL_TYPE_APP_FAVORITES (shell_app_favorites_get_type ())
G_DECLARE_FINAL_TYPE (ShellAppFavorites, shell_app_favorites, SHELL, APP_FAVORITES, GObject)

ShellAppFavorites *shell_app_favorites_get_default (void);

GList   *shell_app_favorites_get_favorites        (ShellAppFavorites *self);
guint    shell_app_favorites_get_n_favorites      (ShellAppFavorites *self);
int      shell_app_favorites_get_position         (ShellAppFavorites *self,
                                                   ShellApp          *app);
gboolean shell_app_favorites_is_favorite          (ShellAppFavorites *self,
                                                   const char        *app_id);
void     shell_app_favorites_add_favorite         (ShellAppFavorites *self,
                                                   const char        *app_id);
void     shell_app_favorites_add_favorite_at_pos  (ShellAppFavorites *self,
                                                   const char        *app_id,
                                                   int                pos);
void     shell_app_favorites_move_favorite_to_pos (ShellAppFavorites *self,
                                                   const char        *app_id,
                                                   int                pos);
void     shell_app_favorites_remove_favorite      (ShellAppFavorites *self,
                                                   const char        *app_id);

G_END_DECLS
