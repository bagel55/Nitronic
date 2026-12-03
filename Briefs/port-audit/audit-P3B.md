# Audit P3 / AREA B: behaviour parity with GNOME on the owner's daily paths

Method: for each area, the C file read side by side with the JS it replaced
(`git show <deleting-commit>^:shell/js/...`), traced through the handlers that
the user's action reaches. Only differences a user would see are listed.

## Findings, ranked by what the owner would notice

### 1. Queued banners show newest-first instead of oldest-first (equal urgency)
- C: shell/src/shell-message-tray.c:659 (`on_request_banner`)
  `self->queue = g_list_insert_sorted (self->queue, ref, compare_urgency);`
  with `compare_urgency (a, b) = urgency(b) - urgency(a)` (line 636).
- JS (messageTray.js `_onNotificationRequestBanner`): `push` then a stable
  `sort((n1, n2) => n2.urgency - n1.urgency)` -> FIFO within an urgency.
- `g_list_insert_sorted` walks while `cmp(new, item) > 0` and inserts *before*
  the first item where cmp <= 0; for equal urgency cmp == 0, so the new
  notification goes in front of the ones already waiting -> LIFO.
- Path: chat app (or mail) sends A, B, C within ~4 s while banners are on.
  A shows; B queues; C is inserted before B. After A: C, then B. The queue
  holds up to 2 behind the shown banner (MAX_NOTIFICATIONS_IN_QUEUE 3), so
  every burst of three normal notifications arrives out of order. GNOME shows
  A, B, C.
- Fix: keep FIFO among equals: `g_list_sort (g_list_append (queue, ref),
  compare_urgency)` (g_list_sort is a stable merge sort), or a comparator
  that returns > 0 on ties.

### 2. Alt+Tab: Up in the window strip keeps the strip and the chosen window
- C: shell/src/shell-switcher-popup.c:2088
  `app_popup_select_full (self, selected, self->current_window, TRUE);`
- JS (altTab.js `_keyPressHandler`): `this._select(this._selectedIndex, null, true)`
  -> window null: thumbnails destroyed, `_currentWindow = -1`, no re-open timer.
- Path: Alt+Tab, Down (into the window strip), Right (2nd window), Up, release
  Alt. GNOME: strip closes; release raises the app's most recent window
  (`app.activate_window (cachedWindows[0])`). Nitronic: strip stays open with
  the 2nd window outlined; release raises the 2nd window.
- Fix: pass -1 for the window there (keep force_app_focus), as GNOME does.

### 3. Calendar events that start at the same moment list in hash order
- C: shell/src/shell-calendar.c:559-575 `shell_event_source_get_events` fills
  from a GHashTable (`self->events`) and sorts by start/end only.
- JS: `this._events` was a Map (insertion = calendar-server order) and
  `Array.sort` is stable, so ties kept server order.
- Path: two all-day events on one day (holiday + birthday), or two 09:00
  meetings. Their order in the date menu's events list is the hash order and
  can swap after the table grows/rehashes (an event added elsewhere in the
  6-week range), so the list reorders itself between openings.
- Fix: break ties deterministically (e.g. by summary, then id) in
  `compare_events`, or keep an insertion sequence on ShellCalendarEvent.

## Checked and found faithful (no user-visible difference traced)
- OSD windows (show/hide timing, fade, level ease, per-monitor, ShowOSD
  connector handling - same as the fork's JS).
- Workspace switch keybindings, prepend-on-move, popup display/fade/destroy,
  overview PageUp/PageDown/Home/End, overview scroll.
- Alt+Tab / window switcher / cycler: key handling, initial selection,
  modifier-release race, hover delay, thumbnails timing, q / w / F4, scroll.
- Banner state machine: hover/expand, left/longer timeouts, idle-active
  watch, busy presence, fullscreen limit, Escape expiry, focus grab.
- Message list: group add/move/urgent ordering, clear-all staggering,
  focus hand-off on removal, expand/collapse, messages indicator (DND).
- fdo notification server: hints, actions/default action, replaces_id,
  resident/transient, privacy scope, source per app/pid.
- Search: remote provider loading, enabled/disabled/sort-order, app result
  order (groups by match, usage within), grid max results, keyboard
  (Tab/Shift+Tab/Down/Right, Escape chain), find-as-you-type.
- Dash: redisplay diff, label hover timing; app menu items and visibility.
- Date menu: events time formatting/title, world clocks (sort, offsets,
  Clocks sync), calendar grid (6 weeks, week numbers, month shift clamping,
  scroll, focus), open-resets-to-today.
- Lock screen: clock/date/hint, notifications box (detailed vs count,
  critical style, wake-up), key/scroll/click to prompt.
- Dialogs: default button keys, initial focus; popup menus: source key
  toggling, submenu Left/Right, keynav flags; quick settings menu open/close
  animation, keynav flags.

## Not covered
- Overview state machine / gestures (Super, swipe, three-finger) beyond
  workspace keys; window picker arrow-key geometry.
- App grid drag-and-drop, folders, page indicators beyond page-key bindings.
- Quick settings individual toggles (network, Bluetooth, power) behaviour.
- Screenshot UI, input-source switcher, on-screen keyboard, login dialog.
- Top bar app menu / activities button / hot corner.
- MPRIS media message controls.
