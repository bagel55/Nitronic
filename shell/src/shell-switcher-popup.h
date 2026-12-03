/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <st/st.h>

G_BEGIN_DECLS

#define SHELL_TYPE_SWITCHER_POPUP (shell_switcher_popup_get_type ())
G_DECLARE_DERIVABLE_TYPE (ShellSwitcherPopup, shell_switcher_popup, SHELL, SWITCHER_POPUP, StWidget)

/**
 * ShellSwitcherPopupClass:
 *
 * The keyboard switchers (Alt+Tab and friends): a list of items shown while
 * the modifier of their shortcut is held.
 */
struct _ShellSwitcherPopupClass
{
  StWidgetClass parent_class;

  /*< private >*/
  gboolean (* show_popup)        (ShellSwitcherPopup *self,
                                  gboolean            backward,
                                  const char         *binding,
                                  guint               mask);
  int      (* get_n_items)       (ShellSwitcherPopup *self);
  void     (* initial_selection) (ShellSwitcherPopup *self,
                                  gboolean            backward,
                                  const char         *binding);
  gboolean (* key_press_handler) (ShellSwitcherPopup *self,
                                  guint               keysym,
                                  guint               action);
  void     (* scroll_handler)    (ShellSwitcherPopup *self,
                                  ClutterScrollDirection direction);
  void     (* item_activated)    (ShellSwitcherPopup *self,
                                  int                 n);
  void     (* item_entered)      (ShellSwitcherPopup *self,
                                  int                 n);
  void     (* item_removed)      (ShellSwitcherPopup *self,
                                  int                 n);
  void     (* select)            (ShellSwitcherPopup *self,
                                  int                 n);
  void     (* finish)            (ShellSwitcherPopup *self,
                                  guint32             timestamp);
  gboolean (* is_actor_outside)  (ShellSwitcherPopup *self,
                                  ClutterActor       *actor);
};

gboolean shell_switcher_popup_show             (ShellSwitcherPopup *self,
                                                gboolean            backward,
                                                const char         *binding,
                                                guint               mask);
void     shell_switcher_popup_fade_and_destroy (ShellSwitcherPopup *self);

#define SHELL_TYPE_APP_SWITCHER_POPUP (shell_app_switcher_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellAppSwitcherPopup, shell_app_switcher_popup,
                      SHELL, APP_SWITCHER_POPUP, ShellSwitcherPopup)
ShellAppSwitcherPopup *shell_app_switcher_popup_new (void);

#define SHELL_TYPE_WINDOW_SWITCHER_POPUP (shell_window_switcher_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellWindowSwitcherPopup, shell_window_switcher_popup,
                      SHELL, WINDOW_SWITCHER_POPUP, ShellSwitcherPopup)
ShellWindowSwitcherPopup *shell_window_switcher_popup_new (void);

#define SHELL_TYPE_CYCLER_POPUP (shell_cycler_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellCyclerPopup, shell_cycler_popup, SHELL, CYCLER_POPUP, ShellSwitcherPopup)
ShellCyclerPopup *shell_cycler_popup_new_for_windows (void);
ShellCyclerPopup *shell_cycler_popup_new_for_group   (void);
/* Signals: ::unminimizing (MetaWindow) before it unminimizes the chosen
 * window, ::move-window (MetaWindow, MetaWorkspace) to slide a window from
 * another workspace back there, for the window manager's animations. */

#define SHELL_TYPE_SWITCH_MONITOR_POPUP (shell_switch_monitor_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellSwitchMonitorPopup, shell_switch_monitor_popup,
                      SHELL, SWITCH_MONITOR_POPUP, ShellSwitcherPopup)
ShellSwitchMonitorPopup *shell_switch_monitor_popup_new (void);

#define SHELL_TYPE_INPUT_SOURCE_POPUP (shell_input_source_popup_get_type ())
G_DECLARE_FINAL_TYPE (ShellInputSourcePopup, shell_input_source_popup,
                      SHELL, INPUT_SOURCE_POPUP, ShellSwitcherPopup)
ShellInputSourcePopup *shell_input_source_popup_new (const char * const *short_names,
                                                     const char * const *display_names,
                                                     guint               action,
                                                     guint               action_backward);

/**
 * ShellCtrlAltTabSortGroup:
 * @SHELL_CTRL_ALT_TAB_SORT_GROUP_TOP: first (the top bar)
 * @SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE: in between, by position
 * @SHELL_CTRL_ALT_TAB_SORT_GROUP_BOTTOM: last
 */
typedef enum
{
  SHELL_CTRL_ALT_TAB_SORT_GROUP_TOP,
  SHELL_CTRL_ALT_TAB_SORT_GROUP_MIDDLE,
  SHELL_CTRL_ALT_TAB_SORT_GROUP_BOTTOM,
} ShellCtrlAltTabSortGroup;

/**
 * ShellCtrlAltTabFocusFunc:
 * @timestamp: the time of the event that chose the group
 * @user_data: user data
 *
 * Focuses a Ctrl+Alt+Tab group in its own way.
 */
typedef void (*ShellCtrlAltTabFocusFunc) (guint32  timestamp,
                                          gpointer user_data);

#define SHELL_TYPE_CTRL_ALT_TAB_MANAGER (shell_ctrl_alt_tab_manager_get_type ())
G_DECLARE_FINAL_TYPE (ShellCtrlAltTabManager, shell_ctrl_alt_tab_manager,
                      SHELL, CTRL_ALT_TAB_MANAGER, GObject)

ShellCtrlAltTabManager *shell_ctrl_alt_tab_manager_get_default (void);
void shell_ctrl_alt_tab_manager_add_group      (ShellCtrlAltTabManager   *self,
                                                ClutterActor             *root,
                                                const char               *name,
                                                const char               *icon_name,
                                                ShellCtrlAltTabSortGroup  sort_group);
void shell_ctrl_alt_tab_manager_add_group_full (ShellCtrlAltTabManager   *self,
                                                ClutterActor             *root,
                                                const char               *name,
                                                const char               *icon_name,
                                                ShellCtrlAltTabSortGroup  sort_group,
                                                ClutterActor             *proxy,
                                                ShellCtrlAltTabFocusFunc  focus_func,
                                                gpointer                  user_data,
                                                GDestroyNotify            destroy);
void shell_ctrl_alt_tab_manager_remove_group   (ShellCtrlAltTabManager   *self,
                                                ClutterActor             *root);
void shell_ctrl_alt_tab_manager_popup          (ShellCtrlAltTabManager   *self,
                                                gboolean                  backward,
                                                const char               *binding,
                                                guint                     mask,
                                                gboolean                  include_windows);

G_END_DECLS
