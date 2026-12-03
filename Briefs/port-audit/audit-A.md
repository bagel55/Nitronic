# Port audit, area A (overview and windows)

Read-only review of /home/user/nitronic/shell/src against the GNOME Shell JS it replaced.
JS copies used: /tmp/claude-0/-home-user/08e351a1-7a3c-5329-9a47-31b76501652a/scratchpad/js/
(background.js, workspaceSwitcherPopup.js, overviewControls.js, appDisplay.js, environment.js, ...).

Cross-cutting theme: ShellEaseDone runs once whether or not the ease finished (replace,
remove_transition, set_<prop> with duration 0, destroy; for adjustments, "stopped").
JS environment.js _makeEaseCallback runs onComplete only when isFinished. Several C ports
of a JS onComplete ignore `finished`, so an interrupted ease destroys the actor or commits
end state. The ones below are the ones where that reaches the user.

## 1. Use-after-free: slideshow Animation freed while a Background still points at it (crash)

- C: shell-background.c:541 `g_hash_table_replace (cache->animations, schema, request->animation)`
  frees any previous Animation for that schema (table destroy func animation_free, :475;
  struct/free :359-375). shell-background.c:860 `self->animation = animation;` keeps a raw,
  unowned pointer. Uses of self->animation after that: update timer / refresh / resolution
  paths at :646-654, :720-727, :821-849, :1026-1031.
- background_cache_get_animation (:551-583) starts a new Animation and a new async load
  whenever nothing is cached yet, so two requests in flight for one schema both load, and the
  second completion frees the first.
- JS: background.js:168-197 getAnimation does the same dict replace, but the old Animation
  stays alive because each Background holds its own JS reference (background.js:620
  `this._animation = animation`).
- Trigger: XML (slideshow / day-night) wallpaper and two or more monitors. Each monitor's
  Background calls get_animation at startup (per-monitor setup :1150-1155). Load A completes,
  its idle hands A to Background 1; load B completes, replace frees A. Same on a wallpaper
  file change while the old Background is still fading out.
- Owner sees: shell crash (compositor dies, session lost) at the next slide timer tick,
  resume from suspend, or monitor change.
- Fix: refcount Animation (g_atomic_rc_box or a GObject); the cache holds one ref, each
  Background takes its own in on_animation_loaded and drops it in its free/dispose. Or reuse
  an in-flight request for the same schema+file instead of starting a second load.

## 2. Workspace switcher popup destroyed when a second switch lands during its fade

- C: shell-workspace-switcher-popup.c:91-95 on_faded calls clutter_actor_destroy (actor)
  regardless of `finished`. display() (:114-128) does clutter_actor_set_opacity (actor, 0)
  then shell_ease_opacity; set_opacity with duration 0 removes the running fade transition,
  which runs on_faded with finished=FALSE and destroys the popup.
- JS: workspaceSwitcherPopup.js:113-120 _onTimeout uses `onComplete: () => this.destroy()`,
  so a re-display during the fade-out cancels the destroy.
- Trigger: Super+PgDn (or a touchpad workspace swipe / keyboard repeat) again within the
  100 ms fade-out after the 600 ms timeout. WM caller shell-window-manager.c:2983-2995;
  on_workspace_popup_destroyed (:2872) then clears the pointer.
- Owner sees: the workspace indicator vanishes mid-switch instead of updating; the next
  switch rebuilds it from scratch (flicker). ease_complete's ref keeps it from being a crash.
- Fix: `if (finished) clutter_actor_destroy (actor);`.

## 3. Overview hide/show committed when a new swipe interrupts the end-of-gesture ease

- C: shell-overview-controls.c:975-980 on_transition_done ignores `finished`; gesture_end
  (:1193-1210) eases the state adjustment with it as done. shell_ease_adjustment_full
  connects done to "stopped", and gesture_begin (:1145-1176) calls
  st_adjustment_remove_transition, which stops the timeline with finished=FALSE.
- JS: overviewControls.js:777-792 gestureEnd uses onComplete (only on finish);
  animateToOverview / animateFromOverview (:666-700) use onStopped and are correct in C.
- Trigger: three-finger swipe down to close the overview, then swipe up again before the
  close ease ends (common with quick touchpad gestures). The stale done runs
  shell_overview_transition_done -> hide_done (shell-overview.c:397-487): overview marked
  hidden, "hidden" emitted, workspace views/thumbnails torn down, while the new gesture is
  driving the adjustment. on_gesture_update (shell-overview.c:646-696) then re-shows.
- Owner sees: the overview flashes / rebuilds mid-gesture, windows jump, sometimes the
  gesture ends in the wrong state.
- Fix: in on_transition_done, return unless `finished`, matching JS onComplete.

## 4. App grid snaps back to the old page on a quick re-swipe

- C: shell-app-display.c:1882-1891 on_swipe_end_done calls
  view_go_to_page (data->view, data->page, FALSE) unconditionally; on_swipe_begin (:1851)
  removes the running transition, which fires it with finished=FALSE.
- JS: appDisplay.js:719-723 _swipeEnd uses onComplete.
- Trigger: two quick touchpad swipes across app grid pages. The second swipe's begin
  stops the first ease; the done snaps the grid to the first swipe's target page
  (shell-icon-grid.c:1462-1499 goes at BEFORE_REDRAW) while the user is dragging.
- Owner sees: the grid jumps under the fingers; the second swipe starts from a wrong offset.
- Fix: `if (!finished) return;` before view_go_to_page.

## 5. Lower

- shell-overview-controls.c:601-610 on_shift_done (from shift_state :612-642) runs its
  end-state commit on interruption too; JS uses onComplete. Visible only when the search
  shift is re-triggered during its ease (typing then Esc fast): a wrong-state frame.
  Fix: check `finished`.
- shell-app-display.c:3684 switch_actor_done sets reactive FALSE on any stop; JS
  appDisplay.js:2644-2660 _switchActor onComplete. An interrupted folder/grid switch can
  leave the incoming view non-reactive until the next switch. Fix: check `finished`.
- shell-background.c:1294-1296 the "loaded" handler for swap_background_actor
  (:1242-1259) is connected with the manager as lifetime, not the new actor; JS
  background.js:929-932, :971-989 disconnects in the new actor's destroy. If the manager
  replaces the actor twice before a load, the first handler still swaps a destroyed actor.
  Fix: disconnect in the new actor's destroy (g_signal_connect_object to the actor or an
  explicit handler id cleared on destroy).
- shell-workspaces-view.c:1365 display destroy calls shell_swipe_tracker_destroy without
  dropping the view's ref: one tracker leaked per teardown (rare: monitor/session change).
- shell-overview-controls.c:786-797 destroy NULLs fields that the fade done callbacks
  (:489-522) dereference; the destroy-time done run (ShellEaseDone runs on actor destroy)
  can read the NULLs. Teardown only (shell exit / overview rebuild). Fix: NULL-check in
  the callbacks or remove the transitions before clearing.
- shell-overview.c:1308-1331 shell_move_window_to_monitor_and_workspace leaves its
  handler connected if the window never enters the target monitor; JS did the same, so
  parity, but it leaks per call.

## Checked and matching JS (no finding)

shell-dash.c (whole), shell-workspace.c (200-1440), shell-window-preview.c (120-900),
shell-window-preview-layout.c (dispose, add/remove 260-470), shell-dnd.c (280-1640),
shell-window-manager.c (612-680, 1350-1680, 1700-2460, 3590-3640),
shell-workspace-thumbnail.c (clones, add-later, box destroy), shell-layout-manager.c
(chrome tracking 1176-1338), shell-switcher-popup.c (timeouts, fade, thumbnails),
shell-tiling-manager.c (drag/resize 700-1120, no JS counterpart), shell-swipe-tracker.c
(640-916), shell-workspaces-view.c switch_done / scrolled_to_active (check finished).

## Not reached or only skimmed

shell-edge-drag-gesture.c, shell-window-layout-strategy.c, shell-page-indicators.c
(skimmed), shell-wm.c (skimmed), shell-workspace-background.c, most of
shell-switcher-popup.c (alt-tab list/keyboard paths), most of shell-icon-grid.c and
shell-app-display.c (folder view, redisplay, DnD reorder), swipe tracker internals
(<640), remaining shell-tiling-manager.c.
