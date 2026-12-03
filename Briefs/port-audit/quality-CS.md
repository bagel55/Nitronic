# Quality pass, area CS: consistency, stale comments, naming, logging, headers, size (shell/src minus st/)

Ranked by improvement per line changed. Sizes are rough.

## 1. Logging: no log domain, context-free lines, ad-hoc prefixes (~45 lines)
- shell/src/meson.build:32 `gnome_shell_cflags` sets no G_LOG_DOMAIN, and no .c defines one. GNOME logged the
  same code (its JS) under the domain "GNOME Shell" (js/ui/environment.js:24 `setConsoleLogDomain('GNOME Shell')`),
  so `G_MESSAGES_DEBUG="GNOME Shell"` showed shell debug only. Here the shell's 53 g_debug lines
  (time-limits-manager 14, break-manager 9, global 5, break-dispatcher 4, ...) show only with
  G_MESSAGES_DEBUG=all, buried under GLib/GIO/Clutter/mutter debug; the journal can't filter shell lines.
  Fix: add `'-DG_LOG_DOMAIN="nitronic-shell"'` to gnome_shell_cflags (helpers already have their own
  domains: dbus-services/meson.build:7,17, screensaver-service, calendar-server). Note it in shell.md.
- 18 logs print only the GError text, so the journal says "GDBus.Error:...ServiceUnknown" with no clue who:
  shell-location.c:209,241,353,448,559; shell-end-session-dialog.c:327,921,1002; shell-modem.c:63;
  shell-input-sources.c:85; shell-system-actions.c:925; shell-user-verifier.c:3236; shell-main.c:412,537;
  shell-bluetooth.c:974; shell-mpris.c:464; shell-status-indicators.c:64; shell-auth-prompt.c:597.
  Fix: "What failed: %s".
- Prefixes are JS class names or ad hoc: "polkitAuthenticationAgent:" shell-polkit-dialog.c:96,168,455;
  "keyringPrompt:" shell-keyring-dialog.c:48; "sessionMode:" shell-session-mode.c:593,621;
  "TimeLimitsDispatcher:" shell-time-limits-dispatcher.c:235; "PadOsd:" shell-pad-osd.c:1886-1909;
  "Introspect:" shell-introspect.c:379; "thunderbolt: [%s]" shell-thunderbolt.c:231; JS method name
  "getCurrentSessionProxy()" shell-login-manager.c:456. Fix: plain sentence naming the part ("Polkit
  dialog: ..."), one style.
- Same failure, different levels: proxy/bus failures are g_message in shell-date-menu.c:752,993,1115,1193,
  shell-thunderbolt.c:298 ("error creating bolt proxy", lowercase), g_warning in shell-login-manager.c:94-394,
  shell-message-tray.c:761, shell-auth-prompt.c:73, g_debug in shell-global.c:199. Rule to apply: optional
  service absent -> g_debug; a part of the shell can't work -> g_warning; g_message only for state worth
  a line in a normal journal (main.c:544 shutdown, screen-shield.c:791 lockdown).
- Trailing "\n" inside g_warning (GLib adds one): shell-global.c:962,1506,1575; shell-perf-log.c:240-531 (9);
  shell-util.c:117.
- shell-polkit-authentication-agent.c:20-44 private print_debug compiled out unless SHOW_DEBUG (never set):
  replace its 7 calls with g_debug.

## 2. GType names outside the Shell namespace (72 types, ~1,500 mechanical lines)
GType names are process-global; 72 file-private types register without the Shell prefix, 31 with no
namespace at all: Background, BackgroundCache (shell-background.c:352,628), QuickSettings,
ActivitiesButton, WorkspaceIndicators, WorkspaceDot (shell-panel.c:85-575), KeyboardManager,
InputSourceSettings, CandidateArea, CandidatePopup, IndicatorContainer (shell-input-sources.c),
MessageGroup, MessageViewLayout, MessageFadeEffect, MessageGroupExpanderLayout (shell-message-list.c),
WindowContent, WindowSelector, WindowSelectorLayout, AreaSelector, AreaIndicator, ScreenshotTooltip,
SelectArea, RecolorEffect, PickPixel (shell-screenshot-ui.c), PadChooser, PadDiagram, ActionEditor,
ActionComboBox, KeybindingEntry (shell-pad-osd.c), PieTimer (shell-pointer-a11y-timeout.c:31),
UiActor (shell-layout-manager.c:232). Others use invented prefixes: Net* x18 (shell-network.c),
Osk* x7 (shell-keyboard.c), Date* x8 (shell-date-menu.c), Bt* (shell-bluetooth.c), while
shell-search.c/shell-switcher-popup.c prefix theirs Shell (ShellMaxWidthBox, ShellFocusTrap...).
Fix: rename the C type (keep the snake prefix) to Shell<Area><Name>, e.g. ShellNetToggle, ShellOskKey,
ShellScreenshotAreaSelector. Checked: the theme has no type selectors for these names and the only
g_type_from_name in tests is "ShellOsdWindow".

## 3. Stale comments about JS, GJS, extensions (~25 lines)
- shell-ease.c:2-7 "matching what JS actor.ease() ... Not exported to GObject introspection" -> describe the
  helpers on their own; :207 "(JS animationRequired)" -> "(required)".
- shell-window-preview.c:812, shell-workspaces-view.c:583, shell-workspace.c:1187 "JS may keep us alive past
  destruction" -> "a ref held elsewhere may outlive destroy".
- shell-modal-dialog.c:5 "JS dialogs subclass it" -> name the 11 C subclasses' kind (polkit, keyring, run...).
- shell-global.c:384 "user extensions keep loading from the old place": there are no extensions (Scope.md).
- shell-global.c:424-427 imagedir "since the JS won't have g_build_filename" (the field is also never read:
  dead-code pass).
- shell-global.c:1828 "(was Main.pushModal/popModal in JS)"; shell-monitor-labeler.c:150 and
  shell-osd-window-manager.c:387 "(Main.uiGroup)" -> shell_global_get_ui_group().
- shell-user-verifier.c:1456 "JS compared undefined?.token !== null" -> say the rule in C terms.
- shell-app-display.c:2229 "acceptDrop()" -> accept_drop.
- shell-mount-operation.c:24-35: the class exists because "gjs doesn't support type annotations for signals";
  the "show-processes-2" signal and its three getters (used by shell-automount.c:222-227,366) are that
  workaround; C can take GMountOperation::show-processes's GArray directly. Keep the empty vfunc overrides
  (GLib's defaults reply UNHANDLED). ~60 lines out.
- shell-util.c:181,198,310,494 docs say "for gjs/JS"; regex_escape, wifexited, get_uid have no callers
  (dead-code pass); write_string_to_stream has one: fix its doc.
- gnome-shell-plugin.c:25-31 "entry point for for GNOME Shell", "stubs ... in GnomeShellWm" (no such type:
  ShellWM); shell-wm-private.h:9 same. shell-polkit-authentication-agent.c:3 "Copyright (C) 20011".
- Keep: shell-time-limits-manager.c:614 (file format's 2^53 bound), the "GNOME's onComplete" notes (parity
  decisions from the port audit).

## 4. Header comments: five forms, shell.md's claim false for 104 of 145 files (~145 headers, 3-5 lines each)
Forms in use: (a) `/* SPDX */` + `/* description */` (most newer files); (b) description ... "Replaces js/..."
then SPDX last (shell-dialog.c, shell-lightbox.c, ~35 files); (c) `/* SPDX\n *\n * description */`
(shell-overview-controls.c, shell-app-display.c, shell-dash.c, shell-search.c, shell-icon-grid.c,
shell-deferred-work.c); (d) gtk-doc `/** ShellFoo: */` (shell-panel.c, shell-popup-menu*.c,
shell-tiling-manager.c, shell-session-mode.c); (e) emacs modeline only.
No description at all: main.c, shell-app.c, shell-app-system.c, shell-app-usage.c, shell-global.c,
shell-util.c, shell-perf-log.c, shell-screenshot.c, shell-tray-icon.c, shell-tray-manager.c,
shell-window-tracker.c, shell-wm.c, shell-square-bin.c, shell-window-preview-layout.c,
shell-workspace-background.c, shell-modem.c, shell-screen-time-clock.c.
.claude/rules/shell.md says each header names what it replaces; only 41 do. JS ports without it include
shell-network.c, shell-app-display.c, shell-dash.c, shell-panel.c, shell-overview.c, shell-search.c,
shell-message-tray.c, shell-switcher-popup.c, shell-window-manager.c, shell-keyboard.c, shell-screenshot-ui.c.
Fix: one form, (a): SPDX line, then a present-tense description ending "Replaces js/ui/x.js." where a JS
counterpart exists (it's how a parity session finds GNOME's file); drop emacs modelines; files kept from
GNOME's C keep their copyright block under the SPDX line.

## 5. Oversized files (split along boundaries GNOME already had)
- shell-network.c 5,491 lines, 20 types: items (NetMenuItem..NetWirelessDeviceItem, :267-3000) ->
  shell-network-items.c; toggles (NetToggle..NetModemToggle, :3002-4740) -> shell-network-toggles.c;
  indicator, agent component, portal stay.
- shell-screenshot-ui.c 5,103 lines, 11 types: selectors (:484-2180) -> shell-screenshot-selectors.c;
  the org.gnome.Shell.Screenshot service with SelectArea/RecolorEffect/PickPixel (:3999-5103) ->
  shell-screenshot-service.c.
- shell-user-verifier.c 3,544 lines, one type: GNOME had four files; the legacy family (:989-1595) and the
  SSSD switchable family (:1595-2520) split out as shell-auth-services-legacy.c / -sssd.c.
- Function length is not the problem: none over 230 lines; the longest (shell_screenshot_ui_new 227,
  gesture_recognized shell-dnd.c:990 197, draw_border shell-box-pointer.c:371 193) track GNOME's own.

## 6. GSource names (~20 lines)
Three prefixes: "[nitronic-shell]" x26, "[nitronic]" x8 (shell-app-display.c:2134, shell-window-preview.c:456,
shell-dnd.c:1220, shell-workspace-thumbnail.c:628, shell-workspace.c:927,1061, shell-overview.c:585,
shell-dash.c:809), "[gnome-shell]" x8 (shell-global.c:1379, shell-camera-monitor.c:359, shell-perf-log.c:218,
shell-app-usage.c:433, shell-polkit-authentication-agent.c:301, shell-perf-helper.c:107,
hotplug-sniffer/*.c:73,569); JS names "item.showLabel" shell-dash.c:809, "this._labelShowing" :822.
Fix: "[nitronic-shell] <what>" everywhere.

## 7. Naming that misleads a reader
- ShellWM (shell-wm.c: plugin vfuncs re-emitted as signals, GNOME's bridge for JS) vs ShellWindowManager
  (the window manager); the global's "window-manager" property returns ShellWM; ShellWindowManager keeps it
  in `shellwm`. Plugin type is still GnomeShellPlugin/gnome-shell-plugin.c and get_shell_wm()
  (gnome-shell-plugin.c:73) uses g_object_get + unref instead of shell_global_get_window_manager().
  Cheapest fix: rename GnomeShellPlugin -> ShellPlugin (file too), comment ShellWM as "the plugin's
  signals"; collapsing ShellWM is a design change, not this pass.
- Singletons reached three ways: shell_*_get_default() x33, shell_main_get_*() x8, shell_global_get_*()
  (app_system, app_cache, app_usage, window_tracker duplicate get_default). shell.md names
  shell_main_get_screenshot_ui/_osd_window_manager, but code uses shell_screenshot_ui_get_default (6) and
  shell_osd_window_manager_get_default (5). Pick get_default for singletons, keep shell_main_get_* for parts
  ShellMain owns, fix shell.md.
- Receiver: `self` everywhere except shell-notification.c (2,487 lines: notification/source/policy/manager,
  0 `self`), shell-modem.c (0), shell-mpris.c accessors :374-438 (`player`). Upstream C files (global, wm,
  app, perf-log, screenshot, tray) keep theirs: fine.
- Same D-Bus name inline though #defined: calendar-server/nitronic-shell-calendar-server.c:405,441,704,828,1053
  (BUS_NAME at :47); shell-automount.c:1098,1100.
