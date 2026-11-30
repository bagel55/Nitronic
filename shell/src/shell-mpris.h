/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "shell-app.h"
#include "shell-notification.h"

G_BEGIN_DECLS

#define SHELL_TYPE_MPRIS_PLAYER (shell_mpris_player_get_type ())
G_DECLARE_FINAL_TYPE (ShellMprisPlayer, shell_mpris_player, SHELL, MPRIS_PLAYER, GObject)

gboolean            shell_mpris_player_get_can_play          (ShellMprisPlayer *player);
const char         *shell_mpris_player_get_status            (ShellMprisPlayer *player);
const char * const *shell_mpris_player_get_track_artists     (ShellMprisPlayer *player);
const char         *shell_mpris_player_get_track_title       (ShellMprisPlayer *player);
const char         *shell_mpris_player_get_track_cover_url   (ShellMprisPlayer *player);
gboolean            shell_mpris_player_get_can_go_next       (ShellMprisPlayer *player);
gboolean            shell_mpris_player_get_can_go_previous   (ShellMprisPlayer *player);
ShellApp           *shell_mpris_player_get_app               (ShellMprisPlayer *player);
ShellMessageSource *shell_mpris_player_get_source            (ShellMprisPlayer *player);
void                shell_mpris_player_play_pause            (ShellMprisPlayer *player);
void                shell_mpris_player_next                  (ShellMprisPlayer *player);
void                shell_mpris_player_previous              (ShellMprisPlayer *player);
void                shell_mpris_player_raise                 (ShellMprisPlayer *player);

#define SHELL_TYPE_MPRIS_SOURCE (shell_mpris_source_get_type ())
G_DECLARE_FINAL_TYPE (ShellMprisSource, shell_mpris_source, SHELL, MPRIS_SOURCE, GObject)

ShellMprisSource *shell_mpris_source_new         (void);
GList            *shell_mpris_source_get_players (ShellMprisSource *source);

G_END_DECLS
