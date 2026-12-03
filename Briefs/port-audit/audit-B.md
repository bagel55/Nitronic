# Port audit, area B (top bar, menus, quick settings, indicators, tray)

Read-only review of shell/src against the JS each file replaced. Ranked by harm.

## 1. The tray's app menu stays open, on top and clickable through the lock screen (security)

- C: shell/src/shell-tray-area.c:412-458 (open_menu), 390-410 (close_menu); nothing in the file closes the menu on lock or when a system modal opens. It also doesn't override hide().
- Why it shows: open_menu adds the menu actor with `clutter_actor_add_child (ui_group, menu)` (line 434), so it ends up as the topmost child of uiGroup, above screenShieldGroup (shell-layout-manager.c:2051-2059 adds that group with add_chrome, below the top window group) and above modalDialogGroup.
- Why it still takes clicks: the shield's grab is `shell_global_push_modal (ui_group (), LOCK_SCREEN)` (shell-screen-shield.c:222). A grab on uiGroup still delivers events to everything inside uiGroup, and that includes the tray menu.
- Other parts of the shell already close their menus on a session-mode change: ShellPopupMenuBase does it in on_session_updated (shell-popup-menu.c:116-132, which matches popupMenu.js:537-540 `_sessionUpdated() { ...; this.close(); }`). On a system modal, PopupMenu closes through system_modal_id (shell-popup-menu.c:1399-1426). The tray menu is hand-built, so it gets neither.
- How it happens: right-click a tray icon (Discord, Steam, Nextcloud). The menu opens with its own modal grab. Then leave the machine until idle lock fires. The shield locks and ShellPanel::update hides the tray buttons (shell-panel.c:1144), but the menu actor stays.
- What the owner sees: the app's menu (recent files, status, Quit and so on) is drawn over the lock screen. Clicking an item sends dbusmenu Event "clicked" to the app (shell_tray_item_menu_clicked) while the session is locked. After unlock the menu is still open.
- Smaller version of the same fault: when a polkit or end-session dialog opens while a tray menu is up, the menu covers the dialog.
- Fix: in shell_tray_area_new, connect ShellSessionMode "updated" and ShellGlobal "system-modal-opened" to close_menu, with g_signal_connect_object. Also override ClutterActor::hide to call close_menu, as ShellPanelButton does at shell-panel-button.c:322-330. Better still, build the menu on ShellPopupMenu and get all of this for free. Test module: open a tray menu, lock with the session mode, assert the menu actor is gone.

## 2. With "panel-only-in-overview" on, Super+S and Super+V do nothing outside the overview

- C: shell/src/shell-panel.c:961-979 (shell_panel_toggle_menu returns early when `!clutter_actor_is_mapped (indicator)`), and shell/src/shell-panel-autohide.c:65-69 (slide_done calls `clutter_actor_hide (panel_box)` once the bar has slid away).
- How it happens: the keybindings go toggle_quick_settings / toggle_message_tray (shell-main.c:739-757) → shell_panel_toggle_quick_settings / _calendar. The bar is hidden, so the indicator is unmapped and the call returns without opening anything. The autohide header (lines 10-12) says the bar "slides back in ... while one of its menus is open (e.g. opened from the keyboard)", but that reveal only runs on open-state-changed, which never fires.
- The JS (panel.js:579-584, `_toggleMenu`) had the same mapped check and the same blind spot. This is a Nitronic feature that replaced the Hide Top Bar extension, and that extension does reveal the bar on these shortcuts.
- What the owner sees: the quick settings and calendar shortcuts are dead whenever the bar is hidden.
- Fix: in toggle_menu (and close_menu), when the autohide is active and the indicator's container is in one of the panel boxes, show panel_box first. For example, add a shell_panel_autohide_reveal() that clutter_actor_show()s the box and bumps menus_open. Or check `clutter_actor_is_mapped` against the panel's own session-mode visibility rather than the slid-away box.

## 3. The microphone slider's icon never changes (GNOME behaviour lost)

- C: shell/src/shell-volume.c:153-164. stream_slider_update_icon returns early for input ("the microphone keeps its icon"), so the input slider always shows audio-input-microphone-symbolic.
- JS: ui/status/volume.js. StreamSlider._updateIcon sets `this.iconName = this.getIcon()` and InputStreamSlider doesn't override it. In GNOME the slider therefore shows microphone-sensitivity-{muted,low,medium,high}-symbolic, following level and mute.
- The line came in with f5d45fc (the port).
- How it happens: open quick settings while an app records, then click the mic slider's icon to mute. Nothing changes on the icon. The top bar mic icon (input_stream_updated) does switch to the muted icon, so the two disagree.
- Fix: drop the `if (self->is_input) return;` and let the input slider use stream_slider_get_icon. Keep the headphones case output-only.

## 4. Tray menus go stale: dbusmenu updates that arrive during a GetLayout are dropped

- C: shell/src/shell-tray-item.c:476-497 (load_menu returns when `menu_loading`), 446-474 (on_layout clears menu_loading but never reloads).
- How it happens: an app emits LayoutUpdated or ItemsPropertiesUpdated (on_menu_signal → load_menu) while a GetLayout is in flight. The most common trigger is the AboutToShow that open_menu sends (line 457), after which the app fills or changes its menu asynchronously; Electron apps work this way. The update is skipped and the earlier reply, which may be the old layout, wins. Check and radio state changes made from the app side are lost the same way.
- A related path: if the item's Menu property changes while a load is in flight, update_from_properties unsubscribes, and load_menu returns before it subscribes again or loads the new path. The new menu is never fetched or watched until another property change.
- What the owner sees: a tray menu with missing or outdated items until it is opened again, or never if the app sends nothing more.
- Fix: keep a `menu_dirty` flag. load_menu sets it when called while loading, and on_layout calls load_menu again when it is set. Move the subscription ahead of the menu_loading early return.
- There is no JS counterpart; the tray is a Nitronic addition.

## 5. Small leak in power profiles

- C: shell/src/shell-status-indicators.c:619. `if (g_variant_lookup_value (changed, "Profiles", NULL))` leaks the returned GVariant every time Profiles changes. That's rare (the daemon restarting, or a driver change). Use g_autoptr, or the `changed_has` helper in shell-modem.c:316.

## Checked and fine (lifetime)

These all have their cancellables, weak refs, timeouts and handlers cleared on dispose or destroy:

- tray-item and watcher async calls (they hold a ref and pass a cancellable)
- modem
- bluetooth client and device toggle
- location agent
- weather client
- calendar event source
- thunderbolt
- background apps proxy
- power profiles proxy
- quick settings menu laters and dim
- box pointer anim data
- panel autohide slide data
- screen recording and sharing timers
- volume notify timer
- brightness scales (backlight handlers are disconnected in scale_destroy)
- network items (active connection, active AP, network device handlers)
- popup menu manager (matches popupMenu.js PopupMenuManager)
- panel.js parity: _updatePanel, allocate, drag-from-bar, toggle and close
- OSK destroy (all external handlers disconnected)

## Shared with GNOME (not regressions; noted for completeness)

- Wi-Fi scan poll (shell-network.c:3980-4016) never ends if the device disappears mid-scan, because last-scan never changes. The spinner then runs and a 1.5 s timer polls for as long as the toggle exists. network.js:1848-1862 has the same loop.
- Turning the OSK off while it's shown (shell-keyboard.c:4263-4271) never calls meta_compositor_enable_unredirect, because only on_hide_complete does. keyboard.js _onDestroy has the same gap. The effect is direct scanout lost for fullscreen apps until restart.

## Not traced to a crash (hardening only)

- shell-bluetooth.c:1239 and shell-background-apps.c:126 attach their per-item state with g_object_set_data_full, so it is freed at the menu item's finalize, not at destroy. That state is the BtDevice notify handlers and the 5 s spinner timeout, and both touch child actors. This is only safe while nothing holds an extra ref on a destroyed item. Freeing on "destroy" would remove the doubt.

## Not reached or only skimmed

- shell-input-sources.c: read MRU, per-window and switcher only; not IBus engine handling, properties menu or keymap groups.
- shell-keyboard.c: ShellInputMethod and most of the OSK layout and emoji code.
- shell-network.c: VPN, secret agent, captive portal, mobile toggles.
- shell-popup-menu-item.c
- shell-calendar.c: the grid.
- shell-date-menu.c: world clocks, messages indicator.
- shell-status-indicators.c: backlight, rfkill, night light, dark mode.
- shell-brightness-manager.c: D-Bus method handlers.
- shell-panel-button.c
- shell-camera-monitor.c: this was already C in GNOME.
