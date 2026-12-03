# Audit P3-T: main-loop sources and deferred work (shell/src, St excluded)

Method: enumerated every g_timeout_add*/g_idle_add*/clutter_threads_add_*/meta_laters_add,
shell_deferred_work_*, ShellHold/ShellBatch, idle-monitor watches and ref-carrying ease callbacks
(178 call sites + watches). Two scripts (scratchpad/tools/chk.py, chk2.py) checked that every
stored id is zeroed by its callback on the REMOVE path and that every re-arm is guarded or
preceded by removal; each hit was then read in context. Teardown (destroy/dispose/finalize)
read for every non-singleton owner.

## Findings, ranked by harm

### 1. Timed-login countdown hold is dropped, never released: cancelled batch + holds leak (low)
- shell-login-dialog.c:175-188 (user_list_item_hide/show_timed_login_indicator), 531-571
  (indicator_tick / indicator_tick_free / timed_indicator_hold), 2124-2135 (timed_task_countdown),
  2150-2179 (start_timed_login); same pattern shell-auth-prompt.c:965-1020.
- shell-batch.c:207-212: a consecutive batch waits on the task's hold via on_task_released,
  holding a ref on the hold and on the batch until "release".
- Path: greeter with GDM timed login; countdown running (task 6 of 7). Any click or key ->
  on_timed_login_click/_key -> start_timed_login: shell_batch_cancel(old) + unref, new batch runs
  timed_task_pick_item -> user_list_item_hide_timed_login_indicator (or
  shell_auth_prompt_hide_timed_login_indicator) -> g_clear_handle_id removes the tick source ->
  indicator_tick_free g_object_unref(t->hold) without shell_hold_release. The old batch's
  "release" never comes: ShellBatch + its GArray + its own hold + the countdown ShellHold leak,
  once per interrupted countdown. stop_timed_login_idle (2008-2015) already does this right for
  the idle-wait hold; the countdown hold has no equivalent.
- Owner sees nothing; small leak in the greeter process only. GNOME's JS drops the hold the same
  way but GC reclaims it.
- Fix: keep the countdown hold on the dialog (like timed_login_idle_hold) and, in
  start_timed_login after shell_batch_cancel, release it if still acquired. Do NOT release it from
  the hide function in general: on the item-destroyed path that would let a live batch reach
  timed_task_login for a removed user.

### 2. Camera monitor never zeroes delayed_disable_id when it fires (low; inherited from GNOME 51)
- shell-camera-monitor.c:82-89 delayed_disable_state sets cameras_in_use=FALSE but leaves
  monitor->delayed_disable_id holding the dead source id (identical in upstream
  gnome-shell/src/shell-camera-monitor.c at aaab0ba).
- Path: an app opens the camera, closes it; DISABLE_DELAY_MS later the source fires (camera
  indicator hides). Next time any app opens the camera, shell_camera_monitor_update_state:113
  g_clear_handle_id -> g_source_remove(dead id) -> GLib-CRITICAL "Source ID N was not found when
  attempting to remove it". Same on PipeWire restart via disconnect_core:298.
- Owner sees a critical in the journal on every camera reuse; fatal under G_DEBUG=fatal-criticals
  (test runs). No functional change (the re-arm gate at :121-122 is only reachable after the clear).
- Fix: `monitor->delayed_disable_id = 0;` first thing in delayed_disable_state.

## Checked and sound (no report)
Overview (window-switch timeout, workspace add_later weak refs, layout_frozen, thumbnails laters,
window-preview idle hide), top bar (activities xdnd, a11y sync, recording tick, sharing hide),
quick settings offset later, Wi-Fi scan polls (weak toggle, dispose detaches), notifications
(tray timeouts, left timeout dedup by notification_hovered, datetime idle), lock (shield lock
timeout guarded by long-lightbox visibility and cleared in complete_deactivate; unlock/clock
idle watches), login (conflict dialog data, user-list idle ref, idle-threshold hold), user
verifier (pending/fingerprint/web-login/message timeouts all cleared via klass->clear/free),
Alt+Tab (popup/app-switcher/thumbnail timers cleared on destroy; dispose runs on actor destroy),
app grid (delayed move, drag page switch, folder preview, popdown, scroll), icon grid laters,
dash (label/hover timeouts, remove/apply favorite laters own their data), OSDs (hide timeout,
fade handler connect/disconnect), workspace switcher popup, screenshot tooltip/picker idle,
deferred work (ids survive actor destroy safely; run_all cannot spin on destroyed works),
shell-ease (done always runs exactly once incl. replace/destroy; ref-carrying callers balance),
ShellHold/ShellBatch core, break/time-limits dispatchers and managers, polkit dialog/agent,
end-session, display-change, close dialog, automount, background (refs on every idle/async),
blur manager, keyboard/OSK, input method, magnifier, tiling drag timer, tray item, xembed.

Parity notes, not reported: check_workspaces returning CONTINUE while paused re-runs each frame
(GNOME same); auth-widgets/login user list re-queue a later every frame while focus can't move
(GNOME same); message tray adds one user-active watch per banner shown while idle (GNOME same).

## Not covered
GTask/async D-Bus completion callbacks (not main-loop sources), ClutterTimeline/transition
lifetimes outside shell-ease, St (out of scope), separate helper processes (dbus-services,
hotplug-sniffer, calendar-server, portal helper) only skimmed, shell-automation (test-only).
