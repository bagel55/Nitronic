# Shell parity checklist

The shell's UI is being rewritten from JavaScript to C (ROADMAP.md, phase 4). GNOME is the floor:
a JS module is deleted only when its C replacement covers every item it owns below, each tested
as described. Tick an item when the C version ships and has passed its test on real hardware.

Tests marked **auto** run in the headless boot test (`nix build .#checks.x86_64-linux.headless-boot`)
or a unit test; the rest are manual, on a real session.

Columns: feature — JS today — test.

## Shared foundations
- [x] Modal stack and action mode (input grab, focus restore, keybinding filter) — C: `shell_global_push_modal`/`pop_modal`, `global.action_mode` (was `Main.pushModal`/`popModal`) — nested modals pop in any order, focus and mode come back (headless test)
- [x] User avatar, caps-lock warning, check box, wiggle — C: `ShellAvatar`, `ShellCapsLockWarning`, `ShellCheckBox`, `shell_ease_wiggle` (were in `userWidget`, `shellEntry`, `checkBox`, `animationUtils`)
- [x] Dialog framework: modal dialog, vignette shade, dialog box, buttons with Enter/Escape and per-button keys, message/list content, fade-out-keeping-shade, lightbox, monitor constraint — C: `ShellModalDialog`, `ShellDialog`, `ShellMessageDialogContent`, `ShellListSection(Item)`, `ShellLightbox`, `ShellMonitorConstraint` (were `modalDialog`, `dialog`, `lightbox`, `Layout.MonitorConstraint`) — open, Enter, Escape, reopen, fade out, nested, Run dialog, lock fade (headless test with screenshots). The dialogs built on it are still JS and listed below.

## Built in (were extensions)
- [x] Blur behind the top bar, menus, quick settings, calendar, notification banners, OSDs, switchers, dialogs and app folders, and behind the overview each monitor's wallpaper blurred and dimmed within that monitor; a switch per group, off in high contrast — C: `ShellBlurManager` on the compositor's `MetaBackdropEffect` (same blur and damage tracking as client background blur, so partial redraws never sample stale pixels) — headless test with screenshots; manual: open menus over a moving video
- [x] Top bar only in the overview (`panel-only-in-overview`): slides away and frees its space, back for the overview, its menus and the lock screen — C: `ShellPanelAutohide` — headless test (work area, overview, menu)
- [x] Tiling with layouts: Ctrl-drag over the layout (Alt spans tiles), screen edges (halves, quarters, whole work area; replaces the compositor's edge tiling while on), snap assistant near the top, Super+arrows between tiles (Up maximizes, Down restores), gaps, own size back when dragged out, tiled neighbours resize together — C: `ShellTilingManager`, settings in `...Shell.tiling`; compositor hooks `meta_window_set_drag_restore_size`, `meta_prefs_set_shell_handles_edge_tiling` — headless test with real drags, keys and two windows; manual: tile a few apps, resize one
- [x] Tray for app indicators: StatusNotifierWatcher (or host of another watcher until its name is free), icons by name, theme path or pixmap, attention state, left click activates (or opens the menu when the app asks), right click menu, middle click secondary action, scroll; app menus from dbusmenu with submenus, check and radio items, icons, keyboard and blur — C: `ShellTrayArea`, `ShellTrayItem`, `ShellTrayWatcher` — headless test against a fake app (activate, menu events, icon change); manual: Steam, Discord

## Top bar and menus
- [x] Menu frame (box with arrow) under every popup menu and the input method candidate popup — C: `ShellBoxPointer`, `ShellPopupAnimation` (was `boxpointer`): placed by its source, kept in the work area, flips to the other side when there's no room, arrow follows the source, slide/fade honouring reduced motion, input muted while closing (headless test: quick settings, calendar, desktop menu flipping near the bottom)
- [x] On/off switch in menus and network rows — C: `ShellSwitch` (was `Switch` in `popupMenu`): click, drag the handle, on/off shapes with show-status-shapes (headless test)
- [x] Popup menus: plain, image, switch, separator (with heading) and submenu items, sections, ornaments (check, radio dots), sensitivity that follows the parent menu, hover and keyboard selection, Space/Return, Right/Left into and out of submenus, one open submenu per menu, separators that hide when there is nothing to separate, Settings items hidden when the session mode forbids Settings; the menu manager: modal grab, click outside or Escape closes, hovering or focusing another source switches menus — C: `ShellPopupMenuBase`, `ShellPopupMenu`, `ShellPopupSubMenu`, `ShellPopupMenuSection`, `ShellPopupDummyMenu`, the `ShellPopup*MenuItem`s, `ShellPopupMenuManager` (was `popupMenu`) — headless test: own menu with every item kind, quick settings and calendar switching by hover, desktop menu, window menu, app menu with a real window
- [x] Top bar buttons: padding that shrinks when the bar is crowded, menu toggling by click and keyboard, Left/Right along the bar from inside menus, menu height kept within the work area — C: `ShellPanelButtonBox`, `ShellPanelButton` (was `panelMenu`) — headless test (quick settings, calendar)
- [x] Quick Settings framework: toggles (title, subtitle, icon), toggles with a menu arrow, sliders with an icon button and menu arrow, menus that expand below their toggle with a header and dim the rest, the column grid that leaves room under the open menu's row, the Quick Settings menu, and the top bar indicators that feed it — C: `ShellQuickToggle`, `ShellQuickMenuToggle`, `ShellQuickSlider`, `ShellQuickSettingsItem`, `ShellQuickToggleMenu`, `ShellQuickSettingsMenu`, `ShellSystemIndicator` (was `quickSettings`); the individual toggles are still JS (`status/*`) — headless test: dark style toggles the real setting, power-off menu expands and dims, menu toggle and slider
- [x] Quick Settings items: camera in use, Do Not Disturb, Night Light, Dark Style (with a cross-fade), Airplane Mode, power profiles (menu, last profile remembered), keyboard backlight (slider or off/low/high) — C: `ShellCameraIndicator`, `ShellDoNotDisturbIndicator`, `ShellNightLightIndicator`, `ShellDarkModeIndicator`, `ShellRfkillIndicator`, `ShellPowerProfilesIndicator`, `ShellBacklightIndicator`, `ShellScreenTransition` (were `status/camera`, `doNotDisturb`, `nightLight`, `darkMode`, `rfkill`, `powerProfiles`, `backlight`, and `ScreenTransition` in `layout`) — headless test against fake rfkill, power-profiles and keyboard services; manual: each on real hardware
- [x] Background apps in Quick Settings: apps running without a window, their status message, a button to quit each (quit action, else `flatpak kill`) — C: `ShellBackgroundAppsIndicator` (was `status/backgroundApps`) — headless test against a fake background portal
- [x] Volume and microphone: sliders with mute on the icon, device menus, over-amplification setting, headphones icon, feedback sound, microphone shown only while an app records (privacy color unless muted), scrolling on the top bar icons — C: `ShellVolumeOutputIndicator`, `ShellVolumeInputIndicator` (were `status/volume`) — headless test against a real PulseAudio with null devices
- [x] Screen brightness: a scale per monitor with a backlight plus a global one that keeps their ratios, brightness keys (all monitors or the one under the pointer, step and cycle), brightness saved per monitor across restarts, idle dimming and auto brightness bias, the Brightness D-Bus service (SetDimming, SetAutoBrightnessTarget, HasBrightnessControl, BrightnessChanged) and the Quick Settings slider with per-monitor sliders in its menu — C: `ShellBrightnessManager`, `ShellBrightnessScale`, `ShellBrightnessIndicator` (were `misc/brightnessManager`, `BrightnessDBus` in `shellDBus`, `status/brightness`) — headless test: D-Bus methods and property, slider hidden without a backlight; manual: laptop panel and an external DDC monitor
- [x] Keybinding action-mode filter (which shell keybindings run in overview, lock screen, menus, ...) — C: `shell_wm_add_keybinding`, `shell_wm_allow_keybinding` (was the table in `windowManager`) — headless test: Super+S opens quick settings and closes it from inside the menu
- [x] Text entry context menu: Copy, Paste, Show/Hide Text for passwords, on secondary click or the menu key — C: `shell_entry_add_context_menu` (was `shellEntry`) — headless test (search entry)
- [ ] Top bar: activities button, clock, status area; fullscreen hides it — `panel`, `panelMenu` — overview button opens overview; fullscreen video hides bar
- [ ] Clock and calendar menu: calendar, events (evolution-data-server), world clocks, weather, notifications list, Do Not Disturb — `dateMenu`, `calendar`, `messageList`, `misc/weather` — add an event in a calendar app, it shows; DND silences banners
- [ ] Media controls (MPRIS) in the calendar menu — `mpris` — play in a browser, controls appear and work
- [x] Slider and level bar under every quick settings slider and the OSD — C: `ShellSlider`, `ShellBarLevel` (were `slider`, `barLevel`) — drag, scroll, arrow keys, snap to 100%, overdrive above 100% (headless test: values and rendering)
- [ ] Audio device selection prompt (combo jack) — C: `ShellAudioDeviceSelection` (was `audioDeviceSelection`), D-Bus Open/Close/DeviceSelected (headless test) — plug headphones into a combo jack
- [ ] Quick settings: volume (output and input, device selection), brightness, network (Wi-Fi list, wired, VPN, hotspot), Bluetooth, power profiles, night light, dark style, airplane mode, location, camera in use, keyboard brightness, auto-rotate, screen sharing indicator, background apps, Thunderbolt, DND, accessibility toggles — `quickSettings`, `status/*` — each toggle changes the real setting and reflects outside changes (Thunderbolt is C: `ShellThunderboltIndicator`, headless test against a fake boltd: probing icon, notification for an unauthorized device; Bluetooth is C: `ShellBluetoothIndicator`, speaking BlueZ D-Bus itself with gnome-bluetooth's rules for the default adapter, device icons (including phone vendor icons from the hwdb) and which devices can connect, headless test against a fake BlueZ: list, connect/disconnect, removal, turning off and on through rfkill; still JS: network, keyboard; network can now post notifications from C)
- [x] System menu: battery (level, charging, plugged-in icons, percentage in the bar), screenshot, Settings, lock, power off / restart / log out / suspend, user switching, with availability from session mode, lockdown settings, polkit and accounts; the same actions in search; Auto Rotate toggle — C: `ShellSystemActions`, `ShellSystemMenuIndicator`, `ShellAutoRotateIndicator` (were `misc/systemActions`, `status/system`, `status/autoRotate`; headless test against fake UPower and session manager services: battery icons, menu items appear once polkit answers, Suspend and Log Out reach the session manager and close the menu, search matching); the log out / power off / restart dialog is C: `ShellEndSessionDialog` (was `endSessionDialog`; countdown, Cancel/Escape, confirm signals, D-Bus Close, unknown type error, inhibiting apps, other sessions, offline updates, Alt for Boot Options; headless test over D-Bus) — each action works; inhibitors (unsaved apps) are listed on log out
- [ ] Input source indicator and switching (Super+Space), IBus candidate popup, input-method preedit — `status/keyboard`, `ibusCandidatePopup`, `misc/ibusManager`, `misc/inputMethod`, `misc/keyboardManager` — type Japanese/Chinese with IBus; switch layouts per window if set
- [ ] App indicators / tray (built in, was an extension) — C: `ShellTrayArea` (see Built in) — Steam, Discord tray icons appear and their menus work
- [x] Accessibility menu (top bar), and the same switches on the login screen — C: `ShellAccessibilityIndicator`, `shell_accessibility_add_toggles` (were `status/accessibility`) — shown when enabled in Settings or any feature is on; each switch follows its setting, Large Text writes 1.25 or resets (headless test)

## Overview and apps
- [ ] Overview: window previews, workspaces, search, drag windows between workspaces — `overview`, `overviewControls`, `workspace`, `workspacesView`, `workspaceThumbnail`, `windowPreview` — Super opens; drag a window to another workspace
- [ ] Dash (favorites, running apps, drag to reorder, drop to add) — `dash`, `appFavorites` — pin, unpin, reorder
- [ ] App grid with user folders (no default folders), pages, drag to reorder and into folders — page dots are C: `ShellPageIndicators` (was `pageIndicators`, also the emoji keyboard's; headless test); still JS: `appDisplay`, `iconGrid` — create a folder by dragging; rename it
- [ ] App context menu: new window, pin, app details, quit, actions from .desktop, discrete/dGPU launch — `appMenu` — right-click an app
- [ ] Search: apps, settings, files (localsearch), calculator, providers over D-Bus (SearchProvider2) — `search`, `searchController`, `remoteSearch` — Nautilus and Settings results appear; provider order follows Settings
- [ ] Touchpad gestures: 3-finger up (overview/app grid), left/right (workspaces), with swipe tracking — `swipeTracker`, `workspaceAnimation` — on the laptop touchpad
- [ ] Hot corner — `layout` — touch top-left corner; obeys the Settings switch
- [x] Run dialog (Alt+F2) — C: `ShellRunDialog` (was `runDialog`) — history Up/Down saved in settings, Tab completion, errors stay in the dialog, Ctrl+Enter in terminal, file fallback, lockdown key, internal commands gated (headless test); manual: run a command

## Windows
- [ ] Alt+Tab (apps), Alt+` (windows of app), Super+Tab, window switcher, Ctrl+Alt+Tab (shell areas) — `altTab`, `switcherPopup`, `ctrlAltTab` — keyboard only
- [ ] Window menu (Alt+Space): always on top, move to workspace/monitor, etc. — `windowMenu` — every entry works
- [ ] Window animations (open, close, minimize, maximize, tiling preview), edge tiling — `windowManager` — drag a window to an edge
- [ ] Workspace switcher popup and keyboard workspace switching — popup is C: `ShellWorkspaceSwitcherPopup` (was `workspaceSwitcherPopup`; per monitor or primary only, fades out and goes away, headless test); the switching itself is still `windowManager` — Super+PgUp/PgDn
- [x] "App is not responding" dialog — C: `ShellCloseDialog` (was `closeDialog`) — frozen-window shade, Force Quit / Wait (Escape), periodic alive check (headless test against a real app window); manual: kill -STOP an app, click close
- [ ] Window attention (demands-attention notifications) — `windowAttentionHandler` — app requests attention
- [x] Keyboard shortcuts inhibition dialog (VMs, remote desktop) — C: `ShellInhibitShortcutsDialog` (was `inhibitShortcutsDialog`), choice remembered in the permission store (headless test); manual: virt-manager grabs keyboard
- [ ] Xwayland: X11 apps, DnD between X11 and Wayland — `xdndHandler` — drag from an X11 app

## Notifications
- [ ] Notification server (org.freedesktop.Notifications, org.gtk.Notifications), banners, actions, inline reply, sounds, urgency, per-app settings — the data model is C: `ShellNotification`, `ShellNotificationSource`, `ShellNotificationPolicy` (per-app settings; a change to an app's sound setting now notifies, which GNOME missed), `ShellNotificationSound`, `ShellNotificationAction`, and `ShellNotificationManager` (which sources are enabled, the system source) — headless test: system source, actions, resident notifications, time stamp bumps, per-source cap, FDO notify/replace/close over D-Bus, per-app policy; still JS: banners and queue (`messageTray`), the list (`messageList`) and the two D-Bus servers (`notificationDaemon`) — `notify-send`, a GTK app notification with actions
- [ ] Do Not Disturb, notifications on lock screen per Settings — `status/doNotDisturb`, `screenShield` — enable DND; lock with a pending notification

## Lock and login
- [ ] Screen lock (Super+L, idle), unlock with password, fingerprint, smartcard; notifications and media on lock screen — `screenShield`, `unlockDialog`, `gdm/*` — each auth method on hardware that has it
- [ ] Login screen: user list, password, fingerprint, smartcard, web login, session chooser, accessibility menu, banner message, "not listed" user, conflicting session dialog — `gdm/loginDialog`, `gdm/*` — log in as each user; switch session type
- [ ] User switching while logged in — `gdm/*`, `status/system` — switch user and back
- [ ] Polkit authentication dialog — dialog is C: `ShellPolkitDialog` (was in `components/polkitAgent`; no endless retry when the helper fails, headless test); the small agent glue is still JS — `pkexec true`
- [ ] Keyring unlock / password prompts, network secrets (Wi-Fi, VPN passwords) — keyring is C: `ShellKeyringDialog`, `ShellKeyringPrompter` (was `components/keyring`, headless test: password returned to gcr); network secrets dialog and VPN auth helpers are C: `ShellNetworkSecretDialog`, `ShellVpnRequest` (Wi-Fi WPA/WEP/LEAP/802.1X, wired 802.1X, DSL, mobile PIN and password, VPN plugins old style and external UI; headless test of each dialog and its validation); the agent registration and notifications are still `components/networkAgent` — connect to a protected Wi-Fi and a VPN
- [ ] Mount/unmount, password-protected drives, autorun prompt — dialogs are C: `ShellMountQuestionDialog`, `ShellMountPasswordDialog` (TrueCrypt/VeraCrypt options, PIM, remember, keyfiles → Disks), `ShellProcessesDialog`, and the org.gtk.MountOperationHandler service GTK apps use, `ShellMountOperationHandler` (were in `shellMountOperation`; headless test over D-Bus: cancel, choices, replace, retry after a wrong password, which GNOME never showed); still JS: `components/automountManager`, `components/autorunManager` and the small `shellMountOperation` glue (unmount notifications) — plug in a USB stick and an encrypted drive

## Screenshots and recording
- [ ] Screenshot UI (PrtSc): area/screen/window, pointer toggle, screencast mode, copy to clipboard and Pictures — `screenshot` — each mode
- [ ] Screen recording (with and without audio), indicator, stop — `screenshot`, `dbusServices/screencast` — record 10 s, file plays
- [ ] Screenshot/screencast D-Bus APIs for portals and GTK color picker — `shellDBus`, `screenshot` — Firefox screen share, GTK color picker
- [x] Screen sharing and screen recording stop buttons, recording indicator — C: `ShellScreenSharingIndicator` (stays at least 5 s), `ShellScreenRecordingIndicator` (elapsed time; asks the screenshot UI to stop), `ShellRemoteAccessIndicator` (were `status/remoteAccess`) — headless test for the recording button; manual: share screen in a browser

## On-screen elements
- [x] OSD pop-ups: volume, brightness, keyboard layout, per-monitor levels — C: `ShellOsdWindowManager` (was `osdWindow`) — media keys, brightness keys, Super+Space (headless test: renders with icon, label, level)
- [x] Monitor labels (Settings → Displays "identify") — C: `ShellMonitorLabeler` (was `osdMonitorLabeler`) — labels per connector, one client at a time, removed when it hides or leaves the bus (headless test)
- [ ] Pad (tablet) OSD — `padOsd` — tablet pad buttons
- [ ] On-screen keyboard (touch and a11y), layouts, emoji — `keyboard` — enable in Accessibility, type in a text field
- [x] Ripples/locate pointer (Ctrl), pointer a11y timeouts — C: `ShellRipples` (also the hot corner), `ShellLocatePointer`, `ShellPointerA11yTimeout` (were `ripples`, `locatePointer`, `pointerA11yTimeout`); locate pointer animates even with animations off, as before (headless test with screenshots). Fixed on the way: the compositor declared the pointer a11y signals with an extra argument, so a dwell or gesture timeout could crash the shell — press Ctrl with locate pointer on; hold-to-secondary-click and dwell click
- [x] Welcome dialog / tour prompt (first login) — C: `ShellWelcomeDialog` (was `welcomeDialog`) — shown only with the tour installed (headless test); manual: new user
- [ ] Monitor switching (Super+P) — `switchMonitor` — with two displays

## Accessibility
- [ ] Screen reader (Orca) with every shell element labelled and keyboard-navigable — all `ui/*` — use the whole shell with Orca and keyboard only
- [ ] Magnifier (zoom, lens, color effects, follow focus/caret) — focus/caret tracking is C: `ShellFocusCaretTracker` (was `focusCaretTracker`); still JS: `magnifier` — enable zoom, type in an editor
- [ ] High contrast, large text, reduced motion, sticky/slow/bounce keys dialog — `animationUtils`; the sticky/slow keys prompt is C: `ShellKbdA11yDialog` (was `kbdA11yDialog`, headless test); C animations honour reduced motion via `shell_ease_adjust_time` — toggle each
- [x] Dwell click type menu — C: `ShellDwellClickIndicator` (was `status/dwellClick`) — headless test: shown in window mode, picking a type sets it; manual: enable and dwell

## System integration
- [ ] D-Bus APIs: org.gnome.Shell (Eval removed, ShowOSD, FocusSearch, ...), Introspect (window list for portals; C: `ShellIntrospect`, was `misc/introspect`, headless test: refused for strangers, windows/apps/properties for the portal), Screenshot, Screencast, Brightness, ScreenTime, PadOsd — `shellDBus` — portal screen sharing; xdg-desktop-portal window picker
- [ ] Session integration: inhibit, end session, presence (idle/busy) — `misc/gnomeSession`, `endSessionDialog` — inhibit logout from an app
- [ ] Parental controls and screen time limits, break reminders — `misc/parentalControlsManager`, `misc/timeLimitsManager`, `misc/breakManager` — set a limit in Settings → Wellbeing
- [ ] Location permission dialog (geoclue agent), app access dialogs (portals) — the agent is C: `ShellGeoclueAgent` and `ShellLocationIndicator` (were `status/location`; asks once per app, remembers in the permission store, caps at the allowed accuracy; registers again if Geoclue starts later; headless test against fake Geoclue and permission store); dialogs are C: `ShellGeolocationDialog`, `ShellAccessPortal` (Access portal backend with sender allowlist, choices, Request.Close; was `accessDialog`, headless test over D-Bus) — an app requesting location
- [ ] Captive portal helper — `portalHelper` — hotel/airport Wi-Fi login
- [ ] Wallpaper and background menu (right-click desktop), lock screen background blur — `background`, `backgroundMenu` — change wallpaper live
- [ ] Session modes: user, login screen, initial setup, unlock dialog — the mode stack and settings are C: `ShellSessionMode` (was `sessionMode`; built-in modes, JSON modes from `nitronic-shell/modes` and `gnome-shell/modes`, `--list-modes`; headless test) — each mode starts
- [x] "Keep these display settings?" countdown — C: `ShellDisplayChangeDialog` (was in `windowManager`) — revert/keep, Escape reverts (headless test); manual: change resolution in Settings
- [ ] Multi-monitor: panels on primary, workspaces on primary only or all, fractional scaling, hotplug — `layout` — plug/unplug a display
- [ ] RTL layout and all translations — all — run with `LANG=ar_EG.UTF-8` / `he_IL.UTF-8`
- [ ] Touch: tap, long press, edge swipes, OSK on focus — all — on a touchscreen

## Built in instead of extensions (new, not parity: they replace extensions people used)
- [ ] Tiling, panel autohide, tray, optional blur — see ROADMAP.md

## Dropped on purpose
- Extensions (`extensionSystem`, `extensionDownloader`, `extensions/*`): no extension system.
- Looking Glass (`lookingGlass`): a JS debugger; replaced by the devkit and normal C debugging.
- `scripting` (performance test harness in JS): replaced by C tests.
