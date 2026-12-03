# Port audit, area P2B (shell/src): code-review read

JS read from git: popupMenu.js and panelMenu.js (52e0a55^), network.js (578ad0e^), networkAgent.js (14d019b^),
status/keyboard.js, misc/ibusManager.js, misc/keyboardManager.js (2b66c64^), ui/keyboard.js, misc/inputMethod.js (8d8cbb9^),
ui/calendar.js, ui/dateMenu.js (121602f^), misc/brightnessManager.js + shellDBus.js BrightnessDBus (f670dc0^),
status/backlight.js, rfkill.js, nightLight.js, darkMode.js (d92eb7a^).

## 1. Sub-menu item never destroys its submenu: leak of the whole submenu on every IBus properties rebuild (regression vs JS)

C: shell/src/shell-popup-menu-item.c:1431-1436 (on_sub_menu_menu_item_destroy) and :1448-1455 (dispose).
JS: popupMenu.js:1309 `this.connect('destroy', () => this.menu.destroy());`

ClutterActor emits "destroy" from clutter_actor_dispose (compositor/clutter/clutter/clutter-actor.c:5431), which
runs after the subclass dispose chain-up. shell_popup_sub_menu_menu_item_dispose does g_clear_object(&self->menu)
first, so when "destroy" fires self->menu is already NULL and shell_popup_menu_base_destroy is never called.
The item held the only ref on the ShellPopupSubMenu (_shell_popup_sub_menu_new, shell-popup-menu.c:1866; every
other link is connect_object/weak), so the submenu finalizes without destroy: its ScrollView actor stays a child of
the parent menu's box (added at shell-popup-menu.c ~997, never removed: remove_all/get_menu_items skip it because
ShellPopupSubMenu is not a section), together with every item in it.

Trigger: an IBus engine with menu properties (Mozc, Anthy: "InputMode", "Tool"). Every property update
(mode switch, and engines re-send InputMode on focus-in) -> on_property_updated (shell-input-sources.c:3075-3087)
emits current-source-changed -> indicator_build_prop_section (shell-input-sources.c:3795-3804) ->
shell_popup_menu_base_remove_all -> clutter_actor_destroy(sub-menu item). Each rebuild leaves one hidden
ScrollView per PROP_TYPE_MENU plus its radio items, each holding a PropItem (IBusProperty ref + radio group).
Also on each input-source switch.
Owner sees: steady memory growth in the shell for anyone typing with such an engine; the keyboard indicator
menu's section box grows without bound (every get_menu_items/is_empty/keynav walks it).
Edge: a toggle inside a submenu toggled with Space (doesn't close the menu) rebuilds while the submenu is open:
the orphaned submenu stays expanded and visible in the menu, and with its handlers gone it no longer closes.
NetSectionItem (shell-network.c:674) is not affected in practice: its submenu actor dies with the whole item.

Fix: in shell_popup_sub_menu_menu_item_dispose, call shell_popup_menu_base_destroy (SHELL_POPUP_MENU_BASE
(self->menu)) before g_clear_object (it is idempotent via priv->destroyed) and drop the "destroy" handler.
Test module: build a section with a sub-menu item, remove_all, assert the section box has no children left.

## 2. Fallback engine set ignores the cancellable once IBus is cleared (low)

C: shell/src/shell-input-sources.c:1598-1600 (on_engine_set) passes data->self->cancellable, read at
completion time; ibus_manager_clear (around :1375) may already have cleared it after the daemon dropped, so
the fallback xkb:us::eng set runs uncancellable on a dead bus. JS (ibusManager.js _setEngine) captured the
cancellable once. Owner sees at most a logged error after an IBus restart. Fix: keep the cancellable in SetEngine.

## Checked and kept (faithful, or GNOME's own behaviour)

- shell-network.c: portal handler (4439-4719) matches network.js:1988-2090; agent (5079-5487) matches
  networkAgent.js; scan requests weak-pointer + timeout safe; indicator dispose cancels. NetSectionItem connects
  "menu-closed" per set_parent_menu without disconnecting the old parent, and NM cancel-request doesn't withdraw
  agent notifications: both as in GNOME.
- shell-keyboard.c: ShellInputMethod matches inputMethod.js; KeyEventData holds refs; CommitData uses GWeakRef;
  destroy disconnects by data and clears timers. Unredirect enable/disable imbalance on an interrupted hide is
  keyboard.js's too. on_virtual_key_done (2489) would call keyval_press with the NULL virtual_device cleared at
  4075 only if a destroyed keyboard outlives destroy with a commit chain in flight: not traced to a real holder.
- shell-brightness-manager.c: D-Bus contract (SetDimming, SetAutoBrightnessTarget, HasBrightnessControl,
  BrightnessChanged) matches BrightnessDBus exactly; dispose flushes the save.
- shell-status-indicators.c: night light, dark mode, rfkill, keyboard backlight: cancellables and
  connect_object throughout.
- shell-date-menu.c / shell-calendar.c: event source, world clocks, messages indicator, grid faithful; session
  "updated" replaces the event source by last unref where JS destroyed it explicitly; dispose cancels, so no leak.
- shell-panel-button.c: faithful to panelMenu.js. The ST_WIDGET cast of key focus (273) only sees the button or
  its menu's descendants (mapped to self), so no real non-StWidget path.
- shell-popup-menu-item.c: base, text, separator, switch items faithful (switch keeps refs to switch and status
  label across set_status swaps).

## Not reached in depth

- shell-network.c device/wireless/VPN/modem items (~680-3900), grep-skimmed only.
- shell-keyboard.c layout, emoji, pager and key building (~900-2400, 3000-3380).
- shell-date-menu.c weather (~830-1600).
