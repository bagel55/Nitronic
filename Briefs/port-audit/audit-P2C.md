# Port audit, area P2C (code-review lens)

Ranked by harm. Each traced from a real caller.

## 1. CRASH: every shortcut-inhibit response frees the dialog under its own feet
- C: shell/src/shell-system-dialogs.c:350-354 (`emit_response`), reached from `on_allow`/`on_deny` (356-368),
  `lookup_done` (443/445) and the allow-list branch of `shell_inhibit_shortcuts_dialog_show` (455-458).
- JS: inhibitShortcutsDialog.js `_emitResponse` (`this.emit('response'); this._dialog.close();`), safe there
  because the GJS wrapper kept the GObject alive.
- Path: `meta_inhibit_shortcuts_dialog_response` emits "response"; the compositor's handler
  (compositor/src/wayland/meta-wayland-inhibit-shortcuts-dialog.c:91-103) calls
  `surface_inhibit_shortcuts_data_destroy_dialog` -> hide -> `g_clear_object (&data->dialog)`. That is
  the only reference: `create-inhibit-shortcuts-dialog` hands back transfer-full, refcount 1 (checked with
  a small GLib program: an interface-typed signal return arrives with ref_count 1). So
  `shell_inhibit_shortcuts_dialog_dispose` runs inside the emission (destroys `self->dialog`, clears it) and
  the instance is freed. Back in `emit_response`, `shell_modal_dialog_close (self->dialog)` reads freed
  memory; the field holds NULL (g_clear_object) so `shell_modal_dialog_get_instance_private (NULL)` yields a
  negative address and `priv->state` (shell-modal-dialog.c:366-368) faults. Crash = session ends.
- Trigger: the first keyboard-shortcuts-inhibit request on any Wayland surface. Settings is on the allow
  list (org.gnome.Settings) and its shortcut editor inhibits system shortcuts
  (settings/panels/keyboard/cc-keyboard-shortcut-editor.c:249-261): Settings > Keyboard > set a shortcut
  crashes the shell. Also virt-manager/Boxes/Connections/Chromium keyboard lock: clicking Allow or Deny,
  or any later request answered from the permission store.
- Fix: hold a reference across the response (`g_autoptr (ShellInhibitShortcutsDialog) keep =
  g_object_ref (self);` at the top of `emit_response`), and close the dialog before emitting. In dispose,
  close with destroy-on-close rather than `clutter_actor_destroy` mid-fade. Test: a module that makes the
  dialog with `shell_inhibit_shortcuts_dialog_new` for an app-less window, connects "response" to a handler
  that drops the last ref (as the compositor does), shows it and activates Allow.

## 2. Access portal wedges after a failed open (GNOME's bug, kept)
- C: shell/src/shell-permission-dialogs.c:462-466. JS: accessDialog.js `AccessDialogAsync` (same flaw).
- If `shell_modal_dialog_open` fails (another grab holds the input, e.g. lock/greeter transitions or a
  client grab), `self->current` stays set, the invocation is never answered and the dialog floats unowned:
  every later AccessDialog call (remote-desktop handover, portal Access) gets LIMITS_EXCEEDED until the
  shell restarts. Not a regression; cheap to beat GNOME: on failure, reply CANCEL (or an error), destroy the
  dialog, free the request, clear `current`.

## Checked and fine (no finding)
- shell-layout-manager.c: hot corners/pressure barrier match layout.js (HotCorner/PressureBarrier); barriers
  rebuilt on panel allocation as in JS; struts identical to `_updateRegions`; monitors-changed order matches
  `_monitorsChanged` (`_updateFullscreen` folds into update_visibility + queue); monitor objects replaced on
  change, but every struct that keeps one refs it (shell-window-manager.c:865, 1185); background managers
  disconnected before destroy; startup done callback runs however the ease ends (JS `finally`).
- shell-message-tray.c vs messageTray.js: state machine, timeouts, focus grabber, queue refs all match;
  `update_pending` re-run instead of JS's dropped re-entry terminates.
- ShellCloseDialog vs closeDialog.js; display-change, geolocation, kbd-a11y, welcome dialogs; access
  Request.Close now replies (JS never did).
- Screencast service vs screencastService.js/dbusService.js: recorder refcounting covers every callback
  (bus watch, name watch, signal subscriptions unsubscribed at final unref, async calls hold refs);
  Error/stop semantics match; custom pipeline no longer writes "stem.undefined".
- Screensaver service vs screenSaverService.js: same methods/signals, same quit-on-shell-vanish.
- Portal helper vs portalHelper/main.js: request/window lifetimes, recheck timeout cleared in dispose.
- shell-batch.c vs gdm/batch.js; shell-bar-level.c vs barLevel.js; shell-check-box.c vs checkBox.js;
  shell-blur-manager.c (Nitronic's own): weak pointers, idle on a singleton, handlers dropped on destroy.
- ShellEaseDone callbacks in these files: none wrong.

## Not reached in depth
GNOME's own C, byte-identical apart from the f68a077 rename (and D-Bus names in 0bd4afd), so no port risk:
calendar-server/, hotplug-sniffer/, shell-keyring-prompt.c, shell-mount-operation.c, shell-tray-manager.c,
shell-tray-icon.c, shell-camera-monitor.c, shell-time-change-source.c, shell-stack.c,
shell-secure-text-buffer.c, shell-invert-lightness-effect.c, shell-blur-effect.c. Their ported callers
(shell-keyring-dialog.c, shell-mount-dialogs.c, tray/camera indicators) were outside this list.
