# Audit P3, area S: signal connections in shell/src

How it was done: every plain g_signal_connect / _swapped / _after / _data (766 sites) was parsed into
(emitter, signal, callback, data). Each site whose emitter isn't the receiver or a child it owns
(about 360) was checked for a disconnect on the receiver's teardown path. The 628
g_signal_connect_object sites were checked where the receiver differs from `self`. Stored handler ids
were checked for being zeroed without a disconnect, and for being disconnected on a different instance
than they were connected to. Closing signals (closed/destroy/activate/response) were checked for code
that touches the emitter after a handler may have destroyed it. Raw transition "stopped" waits were
checked for the zero-duration case.

Result: the receiver-outlives-emitter class is clean. Every long-lived emitter (display, stage, overview,
dnd, session mode, notification manager, D-Bus proxies, MetaWindows) is disconnected in dispose/destroy
or connected with g_signal_connect_object, and the close/destroy-mid-emission paths hold refs
(shell-ease.c ease_complete, modal dialog, notification destroy, login conflict dialog). Two real faults
remain, both where a C helper diverges from GNOME's JS.

## 1. OSD fade-out waits for a transition that never exists when animations are off (harm: high)

shell-osd-window-manager.c:180-190 (osd_hide) connects "transition-stopped::opacity" and then sets
opacity 0 under an easing state of shell_ease_adjust_time (FADE_TIME_MS). With animations disabled,
shell_ease_adjust_time returns 0 (shell-ease.c:28). Clutter then sets the property directly and makes no
transition, so "transition-stopped" never fires and on_fade_out_stopped (:163) never runs. When
animations are disabled:
- Reduce Animation is on (enable-animations=false),
- the backend is software rendered, or
- a remote-access session is running (shell-main.c:464-485 inhibits animations).

Trigger: press a volume or brightness key. 1.5 s later osd_hide runs.

What the owner gets:
- The OSD window is never hidden (it stays visible at opacity 0) and osd_reset never runs.
- meta_compositor_disable_unredirect (:213) is never balanced; only window dispose (:254) re-enables it.
  From the first OSD on, fullscreen unredirect and direct scanout stay inhibited for the whole session:
  games and video pay an extra composite, with more latency and power.
- Every later hide adds one more handler. The next show drops them all (:230), so the count stays bounded.

GNOME: osdWindow.js _hide uses this.ease({... onComplete: reset + enable_unredirect}), and
environment.js _easeActor calls callback(true) immediately when no transition was created. The C
version loses that.

Fix: hide with shell_ease_opacity (self, 0, FADE_TIME_MS, CLUTTER_EASE_OUT_QUAD, done, NULL). Its
zero-duration path calls done(actor, TRUE) synchronously. `done` resets and re-enables unredirect when
finished. Drop the raw transition-stopped handler; osd_show's "updated while fading out" branch then
just re-eases opacity to 255, which replaces the fade and calls done with finished=FALSE.

## 2. App-icon title expand: one allocation notify disconnects every pending restore (harm: low, rare)

shell-app-display.c:310-316 on_layout_allocation_done restores the easing state once, then calls
g_signal_handlers_disconnect_by_func (leader, on_layout_allocation_done, NULL). Every handler is
connected with data NULL (:347), so this removes all of the leader's pending handlers. GNOME
disconnects only its own id.

Trigger: expand toggles T->F->T before the next layout, from hover in/out/in on an icon edge with a
high-rate mouse, or hover plus a key-focus change. The icon (the leader when expanding) gets two
save_easing_state calls and two handlers. The first notify::allocation restores once and kills both.
One easing state of APP_ICON_TITLE_EXPAND_TIME stays pushed on that icon for good. Its later
allocation, position and opacity changes then animate implicitly: icons lag behind grid reflows,
page moves and drag reorders.

Fix: store the handler id per leader (or pass the leader as data with a per-connection struct) and
disconnect only that id, as GNOME does. Or count saves and restore once per notify.

## Checked and clean (representative, not exhaustive)
- Overview: workspaces-view overview signals, workspace layout transitions and size-changed,
  skip-taskbar table, thumbnails dnd, window-preview-layout.
- Dash and app grid: dnd drag-motion/drop ids, delayed move source destroy, folder dialog
  source_mapped_id, overview item-drag ids.
- Top bar and quick settings: panel-button set_menu/destroy, quick-settings layout container,
  date menu proxies and gclue, bluetooth device items, network portal handler and agent notifications.
- Notifications: message/notification-message/media-message, message-list urgency, tray focus
  grabber, fdo daemon actions, source/notification destroy refs.
- Lock and login: screen shield dialog, unlock-dialog lock notifications and clock, auth prompt
  dispose, user verifier services, login conflict dialog, polkit agent and dialog.
- Alt+Tab: switcher popup key, modifier and long-press destroy paths, cycler, ctrl-alt-tab.
- Screenshot: window-selector layout workareas id, picker grab, D-Bus requests (shooter
  screenshot-taken, interactive taken/closed).
- Window manager: window menu unmanaged and open-state, dialog-parent unmanaged; tiling-manager resize
  neighbours; blur manager targets; window attention.

## Not covered
- GNOME-origin C files (shell-app.c, shell-global.c, shell-window-tracker.c, tray manager/icon,
  gtkactionmuxer.c, shell-app-system/usage) were only swept by heuristic, not read in full.
- shell-keyboard.c and shell-input-sources.c (100+ sites) were checked only for teardown symmetry, not
  path by path.
- calendar-server/, dbus-services/ and nitronic-shell-portal-helper.c were not read.
- connect_object safety assumes the receiver's dispose chains up (closures are invalidated in
  g_object_real_dispose). An emission on a half-disposed receiver, between its destroy vfunc and the
  chain-up, was not traced generally.
