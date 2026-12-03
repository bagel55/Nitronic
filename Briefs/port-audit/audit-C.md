# Port audit, area C (notifications and dialogs): findings

JS sources extracted to scratchpad/js/ (ui_modalDialog.js, ui_accessDialog.js, ui_components_automountManager.js, ...).

## 1. Reopening a dialog while it fades out leaves it hidden but "open", with the shell stuck in SYSTEM_MODAL (regression; desktop loses its shortcuts until logout)
- C: shell/src/shell-modal-dialog.c:346-353 `closed_done` calls `close_complete` whatever `finished` is. `shell_modal_dialog_open` (:316-329) lets the CLOSING state through, then `fade_open` (:218-236) runs `clutter_actor_set_opacity (actor, 0)` (with no easing, Clutter removes the running opacity transition: compositor/clutter/clutter/clutter-actor.c:16839-16846) and then `shell_ease_opacity`, whose `replace_transition` (shell-ease.c:166-200) calls the old done with finished=FALSE. So `close_complete` runs *after* `push_modal` has taken the grab: state CLOSED, `clutter_actor_hide`, "closed" emitted. Hiding unmaps the dialog, so Clutter unlinks its grab (clutter-actor.c:1553-1574, 1626), but the ShellGlobal modal record stays (shell-global.c:1920-1955): the action mode stays SYSTEM_MODAL and modal_count > 0. The new ease then runs at duration 0 on the hidden actor, so `opened_done` sets the state to OPENED.
- JS: ui/modalDialog.js:191 closes with `onComplete: () => this._closeComplete()`, which doesn't run when open() (:158-166) interrupts the fade, so the dialog just fades back in.
- Trigger: any dialog that isn't destroyed on close and gets reopened within OPEN_AND_CLOSE_TIME (100 ms times the slow-down factor). Run dialog: Escape or Enter, then Alt+F2 right away (`shell_run_dialog_present`, shell-run-dialog.c:376-385; the grab is already popped while CLOSING, so the keybinding fires). The same happens with the end-session dialog (Open again after Cancel; shell-end-session-dialog.c:875) and the inhibit-shortcuts dialog (shell-system-dialogs.c:434/441/464 after hide :481; an app that drops and re-requests its inhibit on focus change).
- Owner sees: nothing appears. From then on `_shell_wm_filter_keybinding` (shell-wm.c:415-436) blocks every keybinding not allowed in SYSTEM_MODAL (Super/overview, Alt+Tab, Alt+F2, workspace switching, built-in WM bindings), panel drag stops working (shell-panel.c:944), and fullscreen unredirect stays off. Alt+F2 is blocked, and the dialog says OPENED anyway, so nothing recovers it short of a shell restart.
- Fix: return early from `closed_done` when `!finished` (match onComplete). Better still, in `open()` treat CLOSING by removing the close ease first. Check `fade_out_dialog`'s `faded_out_done` (:382-389) the same way (see 4).

## 2. Encrypted-volume password dialog left dead above the lock screen and after unlock (regression and leak)
- C: shell/src/shell-automount.c:489-494. `on_volume_mounted` returns on G_IO_ERROR_CANCELLED without calling `automount_close_operation` (:459). `shell_automount_manager_disable` (:686) cancels the cancellable but closes no active operation. `on_password_response` (:149-170) with response -1 only replies ABORTED; the dialog closes only through `mount_op_close` (:314), on mount finished, "aborted" or drive disconnect.
- JS: ui/components/automountManager.js:190-221. `_onVolumeMounted` catches every error, CANCELLED included, and calls `_closeOperation(volume)` (:220).
- Trigger: plug in a LUKS USB stick, the password dialog opens, then lock (Super+L or idle). The "unlock-dialog" session mode has no automountManager (shell-session-mode.c ~53-93), so the component manager disables it, the mount is cancelled, and gvfs's proxy volume returns CANCELLED at once and drops the proxy op, so "aborted" never arrives.
- Owner sees: the password dialog stays in the modal-dialog layer above the lock screen. After unlock its Unlock and Cancel buttons do nothing, and it holds the modal grab until the stick is pulled out. MountOp and dialog leak.
- Fix: on CANCELLED, still call `automount_close_operation (self, volume)` (keep the self ref valid), and/or close all `active_operations` in `disable()`.

## 3. Latent use-after-free in the polkit dialog when open fails
- C: shell/src/shell-polkit-dialog.c:216-217. `ensure_open (self); clutter_actor_grab_key_focus (CLUTTER_ACTOR (self->password_entry));`. If the open fails, `ensure_open` emits done, the agent's complete_request (shell-polkit-agent.c) dismisses the dialog (destroy plus the g_autoptr unref), and `self` is freed before the next line.
- JS: ui/components/polkitAgent.js checks `this.open()` and returns early. It also points to the "sleep 3; pkexec bash; open a popup menu" reproducer.
- Unreachable today: `shell_modal_dialog_push_modal` always returns TRUE (shell-modal-dialog.c:247-278), unlike GNOME's pushModal, which fails when `grab.get_seat_state() !== ALL`. That missing check is itself a lost behaviour, and restoring it makes this UAF live. Fix: return when `ensure_open` fails (have it return a gboolean), or hold a ref across it.

## 4. Minor: done callbacks that ignore `finished` where JS used onComplete
- shell-modal-dialog.c:382-389 `faded_out_done` sets FADED_OUT even when open() interrupts the fade (end-session dialog: confirm, then reopen). It overwrites OPENING, and for ~100 ms `fade_out_dialog` refuses to run. JS modalDialog.js:263.
- shell-lightbox.c:219-230 `light_on_done`/`light_off_done` flip the active state on interruption: light_on then a quick light_off emits notify::active TRUE then FALSE. JS lightbox.js lightOn/lightOff use onComplete.
- Fix: `if (!finished) return;` in each.

## 5. Minor: the FDO urgency hint is accepted only as a byte
- shell-notification-daemon.c:692 `g_variant_dict_lookup (&hints, "urgency", "y", &urgency)`. JS deep-unpacked any integer type. Clients that send urgency as int32/uint32 (some Electron and Qt builds) get normal urgency, so critical ones don't persist or show over fullscreen. Fix: accept y/i/u.

## Checked, nothing traceable found
shell-message-tray.c, shell-notification.c, shell-message.c, shell-message-list.c, shell-mpris.c, shell-end-session-dialog.c, shell-network-dialogs.c, shell-keyring-dialog.c, shell-mount-dialogs.c, shell-window-attention.c, shell-osd-window-manager.c (fixes JS's unredirect imbalance), shell-run-dialog.c, shell-audio-device-selection.c, shell-dialog.c, shell-polkit-agent.c, shell-notification-daemon.c (apart from 5), dbus-services/nitronic-shell-notifications-service.c. In shell-permission-dialogs.c, the access portal (AccessRequest :279-480) matches ui/accessDialog.js (and it answers Close, which JS never did); choices are read at "closed" rather than at response, which makes no difference.

## Not reached or only skimmed
shell-system-dialogs.c (only the inhibit and welcome open/close paths), the rest of shell-permission-dialogs.c, shell-mount-operation.c, shell-keyring-prompt.c, shell-polkit-authentication-agent.c and shell-network-agent.c (GNOME's own C, not ports), dbus-services/nitronic-shell-screencast-service.c and the screensaver service.
