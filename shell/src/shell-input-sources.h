/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <ibus.h>
#include <st/st.h>

#include "shell-panel-button.h"

G_BEGIN_DECLS

#define SHELL_INPUT_SOURCE_TYPE_XKB  "xkb"
#define SHELL_INPUT_SOURCE_TYPE_IBUS "ibus"

#define SHELL_TYPE_IBUS_MANAGER (shell_ibus_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellIBusManager, shell_ibus_manager, SHELL, IBUS_MANAGER, GObject)

ShellIBusManager *shell_ibus_manager_get_default               (void);
void              shell_ibus_manager_restart_daemon            (ShellIBusManager    *self,
                                                                const char * const  *extra_args);
void              shell_ibus_manager_set_completion_enabled    (ShellIBusManager    *self,
                                                                gboolean             enabled,
                                                                GCancellable        *cancellable,
                                                                GAsyncReadyCallback  callback,
                                                                gpointer             user_data);
gboolean          shell_ibus_manager_set_completion_enabled_finish (ShellIBusManager  *self,
                                                                    GAsyncResult      *result,
                                                                    GError           **error);
void              shell_ibus_manager_candidate_clicked         (ShellIBusManager    *self,
                                                                guint                index);
void              shell_ibus_manager_set_keyboard_visible      (ShellIBusManager    *self,
                                                                gboolean             visible);

#define SHELL_TYPE_INPUT_SOURCE (shell_input_source_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputSource, shell_input_source, SHELL, INPUT_SOURCE, GObject)

const char   *shell_input_source_get_source_type  (ShellInputSource *self);
const char   *shell_input_source_get_id           (ShellInputSource *self);
const char   *shell_input_source_get_display_name (ShellInputSource *self);
const char   *shell_input_source_get_short_name   (ShellInputSource *self);
int           shell_input_source_get_index        (ShellInputSource *self);
const char   *shell_input_source_get_xkb_id       (ShellInputSource *self);
IBusPropList *shell_input_source_get_properties   (ShellInputSource *self);
void          shell_input_source_activate         (ShellInputSource *self,
                                                   gboolean          interactive);

#define SHELL_TYPE_INPUT_SOURCE_MANAGER (shell_input_source_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputSourceManager, shell_input_source_manager,
                      SHELL, INPUT_SOURCE_MANAGER, GObject)

ShellInputSourceManager *shell_input_source_manager_get_default           (void);
void                     shell_input_source_manager_reload                (ShellInputSourceManager *self);
ShellInputSource        *shell_input_source_manager_get_current_source    (ShellInputSourceManager *self);
GList                   *shell_input_source_manager_get_input_sources     (ShellInputSourceManager *self);
void                     shell_input_source_manager_activate_input_source (ShellInputSourceManager *self,
                                                                           ShellInputSource        *source,
                                                                           gboolean                 interactive);
void                     shell_input_source_manager_set_overview_visible  (ShellInputSourceManager *self,
                                                                           gboolean                 visible);

#define SHELL_TYPE_INPUT_SOURCE_INDICATOR (shell_input_source_indicator_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputSourceIndicator, shell_input_source_indicator,
                      SHELL, INPUT_SOURCE_INDICATOR, ShellPanelButton)

ShellInputSourceIndicator *shell_input_source_indicator_new (void);

G_END_DECLS
