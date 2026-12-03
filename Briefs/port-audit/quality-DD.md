# Quality pass, area DD: duplicated helpers and dead code across shell/src

Scope: shell/src excluding st/ (tray/, gtkaction*, calendar-server/, hotplug-sniffer/ are upstream GNOME C and ranked last).
Method: Python extraction of all 7,870 C function definitions (6,417 static), exact and fuzzy body hashing across files,
repo-wide reference counts (all .c/.py/.js incl. shell/tests, comments stripped, token-pasted COMPONENT() names removed),
property/signal name literal counts over shell/ (src+tests). -Wunused is on, so no unused *static* functions exist; dead code is
all public API, properties, signals, fields. Scripts and raw outputs: $S/qdd/.

Ranked by improvement per line changed.

## 1. Dead JS-era public surface (pure deletion, ~2,300 lines, zero behaviour risk)

1a. 126 public functions nothing calls (no caller in any .c/.py/.js in the repo, incl. shell/tests): ~1,065 lines of body,
    ~370 lines of gtk-doc, ~150-250 header lines. Full list at the end (section A). Worst clusters:
    shell-layout-manager.c (9), shell-brightness-manager.c (8 getters), shell-system-actions.c (7 get_can_* getters),
    shell-popup-menu.c (6), shell-popup-menu-item.c (5), shell-dnd.c (5), shell-util.c (5), shell-tray-manager.c
    (manage_screen/unmanage_screen/new/get_bg_color), shell-tray-icon.c (4), shell-keyboard.c (4), shell-app.c (4),
    shell-main.c (get_screenshot_ui/monitor_labeler/break_manager/time_limits_manager: 4 of the 8 accessors the rules note
    names are never called; callers use *_get_default () instead), shell-perf-log.c (event_x/event_s/update_statistic_x),
    shell-session-mode.c:633 switch_mode, shell-screenshot-ui.c:5095 shell_screenshot_service_get_default.
    Change: delete each with its header prototype and doc comment. The gtkaction* ones are vendored GTK; leave them.

1b. 91 GObject properties whose name no code reads, binds, sets or listens to (section B). Biggest bags:
    shell-global.c:558-673 (14: screen-width, backend, display, compositor, workspace-manager, window-group,
    top-window-group, settings, datadir, focus-manager, frame-timestamps, frame-finish-timestamp, modal-count),
    shell-layout-manager.c:198-2272 (18: overview-group, panel-box, primary-index, bottom-monitor, focus-index, ...),
    shell-overview.c (5), shell-mpris.c (5), shell-modal-dialog.c (5), shell-popup-menu.c (5), shell-dnd.c (4),
    shell-input-sources.c (4), shell-brightness-manager.c (4). Several are still notified (e.g. primary-index,
    shell-layout-manager.c:736) to nobody. Change: drop the pspec, PROP_ enum, get/set_property case and the
    notify; keep the C getter where C calls it. ~8 lines each, ~700 lines.

1c. 10 signals no code connects (section B): shell-wm.c:167 filter-keybinding (filtering is done in C right after the
    emit, shell-wm.c:422-436; the signal is only an extension hook), shell-layout-manager.c:2276 hot-corners-changed,
    shell-screen-shield.c:1201 locked-changed, shell-box-pointer.c:906 arrow-side-changed, shell-break-manager.c:554/557
    break-due/break-finished, shell-time-limits-manager.c:1392 daily-limit-reached, shell-brightness-manager.c:1186
    user-update, shell-dash.c:1511 icon-size-changed, shell-message.c:1113 unexpanded. Delete with their emits.

1d. ShellMountOperation exists for a gjs limitation (comment shell-mount-operation.c:24-35): the show-processes-2 signal,
    the three get_show_processes_* getters and pids/choices/message fields (~110 lines) only re-expose what the
    standard "show-processes" signal already passes to C. Keep the two empty vfunc overrides (they stop GIO's
    UNHANDLED auto-reply); connect shell-automount.c:366 to "show-processes" and read the GArray directly.

1e. shell-util.c gjs wrappers with no caller: shell_util_regex_escape (:186), shell_get_file_contents_utf8_sync (:223),
    shell_util_wifexited (:315), shell_util_get_uid (:500), shell_util_spawn_async_with_fds (:1020). Their doc comments
    still explain gjs (:181, :198, :310, :494).

1f. Dead fields: shell-app-usage.c:84 idle_focus_change_id, shell-magnifier.c:359 idle_monitor, shell-screen-shield.c:76
    saver_info (never touched); written never read: shell-break-dispatcher.c enabled (:746/:763),
    shell-keyboard.c:2293 have_focus_window_start_y, shell-network.c initialized (:5369), shell-global.c imagedir
    (:424-432, JS's global.imagedir), shell-pad-osd.c:1167 monitor_index, shell-tiling-manager.c:130 resize_op.
    shell-input-sources.c:2486 reloading is write-only in GNOME's keyboard.js too.
    Dead #defines: shell-app-usage.c:45 USAGE_CLEAN_DAYS, shell-perf-helper.c:16 BUS_NAME,
    gnome-shell-plugin.c:49 GNOME_TYPE_SHELL_PLUGIN, shell-invert-lightness-effect.c:34-35 and .h:29 class macros.
    Known: #include <girepository.h> in shell-global.c and shell-tray-manager.c, then gi_dep (Briefs/port-audit.md).

## 2. 68 per-file singleton wrappers (Main.x transliterated), ~435 lines in ~40 files

`global ()`, `display ()`, `stage ()`, `layout ()`/`layout_manager ()`, `overview ()`, `compositor ()`/`get_compositor ()`,
`laters ()`/`get_laters ()`, `ui_group ()`, `backend ()`, `scale_factor ()`/`get_scale_factor ()`/`stage_scale_factor ()`,
`theme_context ()`, `workspace_manager ()`, `current_time ()`, `shell_settings ()`/`settings ()`, `session_mode ()`,
`stage_backend ()`, `get_seat ()`... (section C lists all 79 zero-arg accessors). The same chains are spelled inline elsewhere
(`shell_global_get_display (shell_global_get ())` 75x in 45 files, `..._get_stage (...)` 54x in 32 files), so the codebase does
both. The four `compositor ()` copies (shell-box-pointer.c:62, shell-break-dispatcher.c:179, shell-system-dialogs.c:26,
shell-workspace-switcher-popup.c:37) and shell-message-tray.c:133 re-derive what public shell_global_get_compositor () returns.
Change: add the two chains that are genuinely long and repeated to shell-global.h, `shell_global_get_laters ()` (18 sites in
16 files: shell-app-menu.c:49, shell-dash.c:44, shell-icon-grid.c:40, shell-search.c:104, shell-workspace-thumbnail.c:54,
shell-dialog.c:440, shell-quick-settings.c:1605, shell-audio-device-selection.c:107, shell-auth-widgets.c:82,
shell-deferred-work.c:80, shell-layout-manager.c:1044/1060, shell-login-dialog.c:285, shell-magnifier.c:1293/1319,
shell-screen-shield.c:851, shell-status-indicators.c:1170, shell-window-manager.c:426) and `shell_global_get_scale_factor ()`
(~18 sites); delete every per-file wrapper and spell the rest inline (or cache `ShellGlobal *global` locally, GNOME's C style).

## 3. Cached-property getters (known item, sized)

47 g_dbus_proxy_get_cached_property sites in 22 files; 11 file-local generic helpers (107 lines in 8 files):
shell-bluetooth.c:61 proxy_get, shell-mpris.c:67 proxy_get, shell-status-indicators.c:70/79/93 proxy_get_boolean/int/string,
shell-thunderbolt.c:52/62 manager_get_bool/proxy_get_string, shell-tray-item.c:175 get_string, shell-auth-devices.c:190
token_bool, shell-auth-widgets.c:1639 session_bool, shell-login-dialog.c:1844 session_prop_is. 8 check type with
g_variant_is_of_type, 3 don't; of the 36 inline sites roughly half check. Change: shell_util_dbus_proxy_get_property
(proxy, name, const GVariantType *) returning a type-checked owned GVariant or NULL, plus _get_boolean/_get_string/_get_int32
wrappers with defaults. ~-150 lines, 22 files touched.

## 4. Interface XML defined twice (drift hazard on COMPAT names), ~280 lines

The shell's dbus-interfaces gresource already ships these, yet the shell embeds them again as C strings:
shell-notification-daemon.c:49/90 (59 lines: org.freedesktop.Notifications, org.gtk.Notifications), shell-search.c:46/68
(46), shell-mount-dialogs.c:557 (32), shell-permission-dialogs.c:251/268 (20), shell-introspect.c:35 (15),
shell-brightness-manager.c:38 (12), shell-location.c:85 (11), shell-end-session-dialog.c:51 (11),
shell-audio-device-selection.c:27 (7). And four sites re-implement shell_util_lookup_dbus_interface by hand:
shell-calendar.c:355-368, shell-pad-osd.c:1883-1894, shell-screenshot-ui.c:3683 and :5054.
Change: shell_util_lookup_dbus_interface () everywhere in the shell process; add the missing XML files
(org.kde.StatusNotifierWatcher, the auth token XML) to the resource. The out-of-process services can't read the shell's
gresource; leave their inline XML or give dbus-services/ its own small resource.

## 5. dbus-services skeleton written three times, ~180 lines

on_name_acquired (20 lines, identical) at dbus-services/nitronic-shell-notifications-service.c:343,
nitronic-shell-screencast-service.c:1430, screensaver-service/nitronic-shell-screensaver-service.c:99; on_name_lost (:365,
:1452, :121); on_shell_vanished (:387, :1474, :131); on_shell_appeared (:375, :1462); unwatch (:398, :1000); and the
same ~45-line main () (option --replace, g_bus_get_sync, node info, own name, watch org.gnome.Shell, run, tear down).
GNOME's JS had one base (js/dbusServices/dbusService.js). Change: dbus-services/service.{c,h} static library
(ServiceBase with loop/connection/interface_info/object_id + nitronic_service_run (argc, argv, info, vtable, data)),
and move screensaver-service/ into dbus-services/ (the shell rules already say it lives there) so the meson foreach makes
its .service file too. screencast_error_quark is also copied (screencast-service.c:62 and shell-screenshot-ui.c:77):
one shared header.

## 6. Small duplicated helpers (each a few lines; together ~150 lines and ~40 inline sites)

- ShellEaseDone that hides when finished, 5 identical copies: shell-auth-widgets.c:1113, shell-lightbox.c:226,
  shell-screenshot-ui.c:527 and :2400, shell-window-preview.c:310; destroys when finished, 2: shell-dash.c:363,
  shell-workspace-switcher-popup.c:92. Add shell_ease_hide_when_finished / shell_ease_destroy_when_finished next to
  shell_ease_destroy_actor.
- lerp x5: shell-overview-controls.c:56, shell-panel.c:55, shell-workspace-thumbnail.c:40, shell-workspace.c:43,
  shell-workspaces-view.c:40 -> shell-util.h static inline.
- is_rtl x5: shell-calendar.c:661, shell-date-menu.c:59, shell-slider.c:44 (actor), shell-window-manager.c:174,
  shell-workspace-thumbnail.c:995 (default direction).
- cairo color from CoglColor x3 + 4 inline: shell-bar-level.c:42, shell-slider.c:168, shell-switcher-popup.c:179;
  inline shell-box-pointer.c:554/561, shell-pointer-a11y-timeout.c:90/95.
- wrapping_label x3: shell-dialog.c:402, shell-mount-dialogs.c:418, shell-polkit-dialog.c:63; the same
  ellipsize-none + line-wrap pair is inline 14 more times in 13 files.
- format_date x2: shell-calendar.c:642, shell-date-menu.c:50 (belongs beside shell_util_format_time).
- on_grid_style_changed x3: shell-date-menu.c:71, shell-quick-settings.c:42, shell-search.c:2001.
- get_adjusted_workarea x2: shell-screenshot-ui.c:1811, shell-workspace.c:251.
- session_bool/session_has x3 read ShellSessionMode by string with g_object_get: shell-layout-manager.c:61,
  shell-screenshot-ui.c:2247, shell-window-manager.c:164 (plus shell-network.c:118, shell-switcher-popup.c:3559,
  shell-screen-shield.c:254/582). Add typed getters (has-windows, has-workspaces, has-wm-menus, allow-screencast,
  unlock-dialog) like the four that exist.
- "launching-from-menu" emitted by name on ShellGlobal 11x (shell-background-apps.c:110, shell-date-menu.c:38,
  shell-input-sources.c:3865, shell-message.c:1849, shell-network.c:4632, shell-notification-daemon.c:127,
  shell-popup-menu.c:1266, shell-screenshot-ui.c:170, shell-status-indicators.c:1141, ...): one typed
  shell_global_launching_from_menu ().
- auth_list_item_set_selected / user_list_item_set_selected (shell-auth-widgets.c:106, shell-login-dialog.c:124) and
  select_auth_mechanism (shell-login-dialog.c:1041, shell-unlock-dialog.c:1059): ~70% alike; one shared copy in
  shell-auth-widgets.
- Schema IDs: "io.github.bagel55.Nitronic.Shell.keybindings" #defined in 5 files (shell-brightness-manager.c:30,
  shell-main.c:66, shell-message-tray.c:25, shell-overview-controls.c:39, shell-screenshot-ui.c:45) and literal in
  shell-overview.c:762; org.gnome.desktop.interface/lockdown mix literals and defines. One schema header.

## 7. Stale comments about JS/gjs (delete or rewrite for C)

shell-mount-operation.c:24-35, shell-util.c:181/198/310/494, shell-ease.c:2 and :7 ("Not exported to GObject
introspection"), shell-modal-dialog.c:5 ("JS dialogs subclass it"), shell-global.c:424 ("the JS won't have"),
shell-window-preview.c:812, shell-workspaces-view.c:583, shell-workspace.c:1187 ("JS may keep us alive past
destruction": the guards may still matter for C refs, the reason given doesn't).

## Kept as is

Upstream GNOME C (calendar-server print_debug duplicated with hotplug-sniffer, calendar_sources_has_clients, tray/na-*
signals, gtkaction* vendored functions); break vs time-limits dispatcher notification classes mirror GNOME's two JS files.

## A. Unused public functions (file line name body-lines)
```
shell-app-display.c 771 shell_app_view_item_scale_in 14
shell-app-usage.c 367 shell_app_usage_get_most_used 26
shell-app.c 1745 shell_app_compare_by_name 4
shell-app.c 270 shell_app_get_description 7
shell-app.c 790 shell_app_get_n_windows 6
shell-app.c 798 shell_app_is_on_workspace 25
shell-auth-devices.c 409 shell_smartcard_manager_has_inserted_login_token 4
shell-auth-devices.c 734 shell_fido2_token_manager_has_inserted_tokens 4
shell-blur-effect.c 829 shell_blur_effect_get_radius 6
shell-blur-effect.c 855 shell_blur_effect_get_brightness 6
shell-blur-effect.c 881 shell_blur_effect_get_mode 6
shell-box-pointer.c 747 shell_box_pointer_set_arrow_actor 9
shell-box-pointer.c 794 shell_box_pointer_get_padding 6
shell-box-pointer.c 802 shell_box_pointer_get_arrow_height 4
shell-brightness-manager.c 1254 shell_brightness_manager_get_global_scale 6
shell-brightness-manager.c 1269 shell_brightness_manager_get_scales 11
shell-brightness-manager.c 1282 shell_brightness_manager_get_dimming 6
shell-brightness-manager.c 1301 shell_brightness_manager_get_auto_brightness_target 6
shell-brightness-manager.c 219 shell_brightness_scale_get_name 6
shell-brightness-manager.c 227 shell_brightness_scale_get_value 6
shell-brightness-manager.c 253 shell_brightness_scale_get_n_steps 6
shell-brightness-manager.c 267 shell_brightness_scale_get_monitor 6
shell-calendar.c 1113 shell_calendar_get_date 4
shell-camera-monitor.c 463 shell_camera_monitor_get_cameras_in_use 5
shell-dnd.c 1643 shell_draggable_new 4
shell-dnd.c 1655 shell_draggable_get_actor 4
shell-dnd.c 408 shell_drag_event_get_drag_actor 4
shell-dnd.c 524 shell_drop_event_get_drop_actor 4
shell-dnd.c 548 shell_drop_event_get_clutter_event 4
shell-global.c 1795 shell_global_get_frame_timestamps 4
shell-global.c 1812 shell_global_get_frame_finish_timestamp 4
shell-icon-grid.c 1737 shell_icon_grid_get_page_width 4
shell-icon-grid.c 1743 shell_icon_grid_get_page_height 4
shell-icon-grid.c 210 shell_base_icon_get_icon_size 4
shell-input-sources.c 1994 shell_input_source_get_short_name 4
shell-input-sources.c 2000 shell_input_source_get_index 4
shell-keyboard.c 4389 shell_keyboard_manager_get_keyboard_actor 6
shell-keyboard.c 4402 shell_keyboard_manager_open 9
shell-keyboard.c 4417 shell_keyboard_manager_close 7
shell-keyboard.c 783 shell_input_method_get_current_focus 6
shell-keyring-dialog.c 264 shell_keyring_dialog_get_prompt 4
shell-layout-manager.c 1261 shell_layout_manager_track_chrome_full 8
shell-layout-manager.c 128 shell_layout_monitor_get_geometry_scale 4
shell-layout-manager.c 1331 shell_layout_manager_remove_chrome 8
shell-layout-manager.c 1635 shell_layout_manager_get_bottom_index 4
shell-layout-manager.c 1641 shell_layout_manager_get_keyboard_index 4
shell-layout-manager.c 1833 shell_layout_manager_find_monitor_for_point 6
shell-layout-manager.c 1895 shell_layout_manager_get_modal_dialog_group 4
shell-layout-manager.c 1931 shell_layout_manager_get_dummy_cursor 4
shell-layout-manager.c 1948 shell_layout_manager_set_dummy_cursor_geometry 9
shell-login-dialog.c 2557 shell_login_dialog_close 8
shell-magnifier.c 1619 shell_magnifier_get_active 4
shell-main.c 171 shell_main_get_screenshot_ui 4
shell-main.c 193 shell_main_get_monitor_labeler 4
shell-main.c 204 shell_main_get_break_manager 4
shell-main.c 215 shell_main_get_time_limits_manager 4
shell-message-list.c 1455 shell_message_view_get_expanded_group 4
shell-message-tray.c 1005 shell_message_tray_add 5
shell-message-tray.c 1012 shell_message_tray_contains 5
shell-message.c 1715 shell_notification_message_get_notification 4
shell-message.c 357 shell_scale_layout_get_scaling_enabled 4
shell-mpris.c 374 shell_mpris_player_get_can_play 4
shell-notification.c 1352 shell_notification_get_gicon 9
shell-notification.c 515 shell_notification_policy_get_id 5
shell-overview.c 119 shell_overview_adjustment_get_gesture_in_progress 4
shell-overview.c 973 shell_overview_get_visible_target 4
shell-overview.c 991 shell_overview_get_is_dummy 4
shell-page-indicators.c 110 shell_page_indicators_get_n_pages 4
shell-panel-button.c 499 shell_panel_button_new 10
shell-panel-button.c 567 shell_panel_button_set_sensitive 7
shell-panel.c 1388 shell_panel_get_autohide 6
shell-perf-log.c 434 shell_perf_log_event_x 11
shell-perf-log.c 455 shell_perf_log_event_s 11
shell-perf-log.c 571 shell_perf_log_update_statistic_x 13
shell-polkit-dialog.c 375 shell_polkit_dialog_get_password_entry 4
shell-popup-menu-item.c 1042 shell_popup_switch_menu_item_get_label 6
shell-popup-menu-item.c 1080 shell_popup_switch_menu_item_set_status 21
shell-popup-menu-item.c 456 shell_popup_base_menu_item_get_ornament 6
shell-popup-menu-item.c 509 shell_popup_base_menu_item_get_activatable 6
shell-popup-menu-item.c 523 shell_popup_base_menu_item_get_parent_menu 6
shell-popup-menu.c 1083 shell_popup_menu_base_get_n_menu_items 8
shell-popup-menu.c 1099 shell_popup_menu_base_get_first_menu_item 8
shell-popup-menu.c 1663 shell_popup_menu_set_arrow_origin 7
shell-popup-menu.c 609 shell_popup_menu_base_get_focus_actor 4
shell-popup-menu.c 648 shell_popup_menu_base_get_parent_menu 4
shell-popup-menu.c 686 shell_popup_menu_base_get_active_item 4
shell-quick-settings.c 319 shell_quick_toggle_menu_set_header_gicon 8
shell-run-dialog.c 394 shell_run_dialog_get_entry 4
shell-screen-shield.c 856 shell_screen_shield_get_locked 4
shell-screen-shield.c 862 shell_screen_shield_get_active 4
shell-screen-shield.c 868 shell_screen_shield_get_activation_time 4
shell-screenshot-ui.c 3123 shell_screenshot_ui_get_screencast_in_progress 6
shell-screenshot-ui.c 5095 shell_screenshot_service_get_default 9
shell-session-mode.c 633 shell_session_mode_switch_mode 13
shell-swipe-tracker.c 826 shell_swipe_tracker_get_enabled 6
shell-system-actions.c 759 shell_system_actions_get_can_power_off 4
shell-system-actions.c 765 shell_system_actions_get_can_restart 4
shell-system-actions.c 771 shell_system_actions_get_can_suspend 4
shell-system-actions.c 783 shell_system_actions_get_can_switch_user 4
shell-system-actions.c 789 shell_system_actions_get_can_logout 4
shell-system-actions.c 795 shell_system_actions_get_can_lock_orientation 4
shell-system-actions.c 801 shell_system_actions_get_orientation_lock_icon 4
shell-tray-icon.c 288 shell_tray_icon_get_pid 6
shell-tray-icon.c 296 shell_tray_icon_get_title 6
shell-tray-icon.c 304 shell_tray_icon_get_wm_class 6
shell-tray-icon.c 323 shell_tray_icon_click 5
shell-tray-item.c 633 shell_tray_item_get_key 4
shell-tray-item.c 639 shell_tray_item_get_title 4
shell-tray-manager.c 174 shell_tray_manager_new 4
shell-tray-manager.c 185 shell_tray_manager_get_bg_color 5
shell-tray-manager.c 247 shell_tray_manager_manage_screen 22
shell-tray-manager.c 271 shell_tray_manager_unmanage_screen 16
shell-util.c 1020 shell_util_spawn_async_with_fds 15
shell-util.c 186 shell_util_regex_escape 4
shell-util.c 223 shell_get_file_contents_utf8_sync 19
shell-util.c 315 shell_util_wifexited 12
shell-util.c 500 shell_util_get_uid 4
shell-window-preview.c 1002 shell_window_preview_get_window_container 6
shell-window-preview.c 1022 shell_window_preview_get_in_drag 4
shell-window-preview.c 1028 shell_window_preview_get_overlay_enabled 4
shell-workspace-background.c 225 shell_workspace_background_get_monitor_index 6
shell-workspace-background.c 233 shell_workspace_background_get_state_adjustment_value 6
shell-workspace.c 1343 shell_workspace_get_monitor_index 4
shell-workspace.c 1361 shell_workspace_is_empty 4
shell-workspace.c 639 shell_workspace_layout_get_state_adjustment 4
shell-workspaces-view.c 1538 shell_workspaces_display_active_workspace_has_maximized_windows 11
```

## B. Properties and signals no code names
```
PROPS 361 name literal used nowhere else: 91
  shell-app.c 1854 action-group
  shell-background.c 1576 background-actor
  shell-bar-level.c 310 overdrive-start
  shell-box-pointer.c 897 bin
  shell-brightness-manager.c 163 n-steps
  shell-brightness-manager.c 1172 global-scale
  shell-brightness-manager.c 1175 dimming
  shell-brightness-manager.c 1178 auto-brightness-target
  shell-dash.c 1503 show-apps-button
  shell-dialog.c 329 initial-key-focus
  shell-dialog.c 682 list
  shell-dnd.c 375 drag-actor
  shell-dnd.c 503 drop-actor
  shell-dnd.c 507 clutter-event
  shell-dnd.c 1607 start-gesture
  shell-global.c 558 screen-width
  shell-global.c 563 screen-height
  shell-global.c 568 backend
  shell-global.c 578 display
  shell-global.c 583 compositor
  shell-global.c 588 workspace-manager
  shell-global.c 598 window-group
  shell-global.c 603 top-window-group
  shell-global.c 623 settings
  shell-global.c 628 datadir
  shell-global.c 638 focus-manager
  shell-global.c 643 frame-timestamps
  shell-global.c 648 frame-finish-timestamp
  shell-global.c 673 modal-count
  shell-input-sources.c 2103 source-type
  shell-input-sources.c 2105 display-name
  shell-input-sources.c 2108 xkb-id
  shell-input-sources.c 2109 properties
  shell-keyring-prompt.c 395 password-actor
  shell-keyring-prompt.c 405 confirm-actor
  shell-layout-manager.c 198 geometry-scale
  shell-layout-manager.c 200 in-fullscreen
  shell-layout-manager.c 2242 overview-group
  shell-layout-manager.c 2244 screen-shield-group
  shell-layout-manager.c 2245 panel-box
  shell-layout-manager.c 2247 modal-dialog-group
  shell-layout-manager.c 2248 keyboard-box
  shell-layout-manager.c 2250 screenshot-ui-group
  shell-layout-manager.c 2251 dummy-cursor
  shell-layout-manager.c 2252 primary-index
  shell-layout-manager.c 2253 bottom-index
  shell-layout-manager.c 2255 keyboard-index
  shell-layout-manager.c 2257 focus-index
  shell-layout-manager.c 2261 bottom-monitor
  shell-layout-manager.c 2263 keyboard-monitor
  shell-layout-manager.c 2265 focus-monitor
  shell-layout-manager.c 2267 current-monitor
  shell-layout-manager.c 2272 screen-transition
  shell-login-manager.c 182 preparing-for-sleep
  shell-message-list.c 1250 highlight-actor
  shell-message-tray.c 919 queue-count
  shell-message-tray.c 922 banner-alignment
  shell-message-tray.c 926 banner-blocked
  shell-modal-dialog.c 591 shell-reactive
  shell-modal-dialog.c 600 should-fade-in
  shell-modal-dialog.c 601 should-fade-out
  shell-modal-dialog.c 603 dialog-layout
  shell-modal-dialog.c 606 background-stack
  shell-mpris.c 327 track-artists
  shell-mpris.c 328 track-title
  shell-mpris.c 330 track-cover-url
  shell-mpris.c 332 can-go-next
  shell-mpris.c 334 can-go-previous
  shell-notification.c 393 enable-sound
  shell-notification.c 1930 narrowest-privacy-scope
  shell-overview.c 91 gesture-in-progress
  shell-overview.c 871 visible-target
  shell-overview.c 873 animation-in-progress
  shell-overview.c 877 is-dummy
  shell-overview.c 878 controls
  shell-page-indicators.c 167 n-pages
  shell-popup-menu-item.c 313 select-on-hover
  shell-popup-menu.c 382 focus-actor
  shell-popup-menu.c 398 box
  shell-popup-menu.c 409 is-open
  shell-popup-menu.c 421 length
  shell-popup-menu.c 1617 box-pointer
  shell-run-dialog.c 499 entry
  shell-session-mode.c 507 current-mode
  shell-swipe-tracker.c 1009 distance
  shell-tray-manager.c 168 bg-color
  shell-window-preview.c 894 window-container
  shell-window-preview.c 897 meta-window
  shell-window-preview.c 900 overlay-enabled
  shell-workspace.c 596 layout-frozen
SIGNALS 278 name literal used nowhere else: 13
  shell-box-pointer.c 906 arrow-side-changed
  shell-break-manager.c 554 break-due
  shell-break-manager.c 557 break-finished
  shell-brightness-manager.c 1186 user-update
  shell-dash.c 1511 icon-size-changed
  shell-layout-manager.c 2276 hot-corners-changed
  shell-message.c 1113 unexpanded
  shell-screen-shield.c 1201 locked-changed
  shell-time-limits-manager.c 1392 daily-limit-reached
  shell-wm.c 167 filter-keybinding
```

## C. Zero-arg singleton accessor wrappers
```
backend                shell-input-sources.c:65
backend                shell-unlock-dialog.c:61
clutter_context        shell-background.c:60
compositor             shell-box-pointer.c:62
compositor             shell-break-dispatcher.c:179
compositor             shell-system-dialogs.c:26
compositor             shell-workspace-switcher-popup.c:37
current_time           shell-switcher-popup.c:81
current_time           shell-window-manager.c:158
default_seat           shell-screenshot-ui.c:110
display                shell-background.c:54
display                shell-layout-manager.c:49
display                shell-screenshot-ui.c:96
display                shell-window-manager.c:140
favorites_writable     shell-dash.c:52
get_compositor         shell-message-tray.c:133
get_controller         shell-panel-indicators.c:445
get_display            shell-switcher-popup.c:75
get_laters             shell-dialog.c:440
get_laters             shell-quick-settings.c:1605
get_monitor_manager    shell-switcher-popup.c:2938
get_scale_factor       shell-switcher-popup.c:102
get_seat               shell-keyboard.c:69
get_stage              shell-keyboard.c:53
get_stage              shell-message-tray.c:121
global                 shell-layout-manager.c:43
global                 shell-screenshot-ui.c:90
global                 shell-window-manager.c:134
has_primary_monitor    shell-message-tray.c:512
idle_monitor           shell-screen-time-clock.c:74
is_rtl                 shell-window-manager.c:174
is_rtl                 shell-workspace-thumbnail.c:995
laters                 shell-app-menu.c:49
laters                 shell-dash.c:44
laters                 shell-icon-grid.c:40
laters                 shell-search.c:104
laters                 shell-workspace-thumbnail.c:54
layout                 shell-keyboard.c:2347
layout                 shell-login-dialog.c:55
layout                 shell-overview.c:277
layout                 shell-screen-shield.c:111
layout                 shell-unlock-dialog.c:55
layout                 shell-window-manager.c:152
layout_manager         shell-overview-controls.c:50
layout_manager         shell-workspace.c:37
layout_manager         shell-workspaces-view.c:52
overview               shell-app-display.c:142
overview               shell-dash.c:38
overview               shell-overview-controls.c:44
overview               shell-search.c:98
scale_factor           shell-window-preview.c:97
scale_factor           shell-workspaces-view.c:73
session_mode           shell-screen-shield.c:123
settings               shell-app-favorites.c:37
shell_settings         shell-app-display.c:148
shell_settings         shell-run-dialog.c:52
stage                  shell-dnd.c:30
stage                  shell-layout-manager.c:55
stage                  shell-login-dialog.c:61
stage                  shell-search.c:2821
stage_backend          shell-pad-osd.c:30
stage_backend          shell-screenshot-ui.c:102
stage_height           shell-screen-shield.c:130
stage_scale_factor     shell-screenshot-ui.c:116
theme_context          shell-user-widgets.c:31
ui_group               shell-auth-widgets.c:28
ui_group               shell-dnd.c:24
workspace_manager      shell-workspaces-view.c:46
```
