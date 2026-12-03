# Port audit P2A (code review, read-only)

Files: shell-edge-drag-gesture.c, shell-window-layout-strategy.c, shell-workspace-background.c,
shell-page-indicators.c, shell-wm.c, shell-switcher-popup.c, shell-icon-grid.c,
shell-app-display.c (folder view, redisplay, DnD), shell-swipe-tracker.c (640-end),
shell-tiling-manager.c, shell-window-preview-layout.c.
JS references are the files deleted in 0d9a858 / 4d5b9ac (`git show <h>^:shell/js/ui/...`).

## 1. Crash: Alt+F6 over-unrefs the focused app (shell-switcher-popup.c:2866-2875)

`cycler_popup_new (TRUE)` takes `shell_window_tracker_get_focus_app ()` (transfer none,
shell-window-tracker.c:716-724; the tracker owns that ref via g_set_object at :501) and ends
with `g_clear_object (&app)`. Every cycle-group / cycle-group-backward press (GNOME default
<Alt>F6 / <Shift><Alt>F6, routed by shell-window-manager.c:2863) drops one ref the tracker
owns. After as many presses as the app has refs (app system, tracker focus + one per window,
dash/app-grid icons: a handful), the ShellApp is finalized while the tracker, app system and
icons still point at it; the next focus change, notify::state or Alt+F6 reads freed memory:
shell crash, session ends. Someone cycling a terminal's windows with Alt+F6 hits it in
seconds. JS: altTab.js GroupCyclerPopup._getWindows (:645) took no ownership.
Fix: drop the g_clear_object (the other one at :2391 is correct: get_window_app is transfer
full). Test: a module pressing cycle-group 20 times with two windows of one app, under the
sanitized build.

## 2. Use-after-free when an app is dragged out of a folder onto the grid
## (shell-app-display.c:4764-4788; root at shell-dnd.c:1374)

Path, folder keeps >=1 app after the drag (the normal case): drag an app out of an open
folder, the dialog pops down, drop on the app grid. The drop walks to the view's
`shell_app_display_accept_drop (source = the folder view's icon I)`:
- :4778 `shell_folder_view_remove_app` writes the folder's "apps" key; GSettings emits
  "changed" synchronously -> folder_icon_sync (:3352) -> "apps-changed" ->
  on_folder_apps_changed (:4506) -> shell_app_display_redisplay (:4613) -> view_redisplay
  of the folder view -> base redisplay (:2486) removes I from the folder view and destroys
  it; its last ref (the old_apps copy) goes at the end of that redisplay, so I is finalized.
- :4784 then reads `shell_app_view_item_get_id (SHELL_APP_VIEW_ITEM (source))` from the
  freed icon (cast check + priv->id). Silent most of the time, an ASan abort under the
  sanitized build, a crash when the block is reused (the redisplay and save_pages allocate
  in between).
Nothing holds the source: shell-dnd.c's `source_delegate()` is borrowed (:851-854, delegates
are weak refs :228-260) and the draggable's actor is a weak pointer (:1519).
JS: appDisplay.js:1684-1700 reads `source.id`, a JS field that outlives destroy.
Fix: in drag_actor_dropped (shell-dnd.c:1374) hold `g_object_ref (source)` across the
accept_drop loop (every accept_drop may destroy its source: folder icon accept_drop and
create_folder do too); and in accept_drop copy the id before remove_app.

## 3. Foreign, unowned pointer inserted into the app grid's ordered_items
## (shell-app-display.c:1948-1958, :2357-2389; JS appDisplay.js:994-1020, iconGrid.js:875-877)

`shell_base_app_view_real_accept_drop` moves `source`, but in the app display the item in
the grid is the placeholder (maybe_move_item uses it, :4694-4702), not the source. When the
source is a folder icon or a dash favorite (both get a placeholder, :4706-4726) and either
(a) the drop lands on the next/previous page hint (drop_target branch, :2370-2377) or
(b) the drop comes within DELAYED_MOVE_TIMEOUT (200 ms) of the pointer reaching a new slot
(delayed_move branch, :2378-2384), `view_move_item (self, source, ...)` runs with an item
the grid doesn't hold: shell_icon_grid_move_item fails its g_return_if_fail, then
`get_linear_position` only warns and returns len, and the source is appended to
`ordered_items` (no ref; the hash owns refs). JS threw at iconGrid.js:877 *before* touching
_orderedItems, so GNOME logged an error and the drop failed harmlessly.
In C: for a folder source, finding 2 frees it during the same accept_drop, and the very next
statement chain (on_folder_apps_changed -> base redisplay :2488) does
`g_ptr_array_copy (ordered_items, g_object_ref)` on the freed icon: heap corruption/crash.
For a dash favorite, the dash destroys its icon after removing the favorite; the app grid's
next redisplay (next drag, app install, favorites change) refs freed memory: a delayed crash
nobody will tie to the drag. Visible even before the crash: dropping on the page hint jumps
to page 0 (`get_item_page (source)` is -1, :2377).
Fix: view_move_item returns early when the item isn't in the grid (JS's throw); the
app display's accept_drop moves the placeholder (when present) rather than the source,
which also makes those drops work where GNOME's failed.

## 4. Alt+Tab window list: W and Alt-release target the closed window
## (shell-switcher-popup.c:1774-1800, :1659-1676, :1844-1852, :2172-2186, :2074-2080)

JS ThumbnailSwitcher kept the app icon's own cachedWindows array (altTab.js:383, :919) and
spliced it on removal (:985), so _windowRemoved (:269), _closeAppWindow (:157) and _finish
(:283-285) saw the live list. thumbnail_switcher_new copies the windows into its own array,
so icon->cached_windows never shrinks. Trigger: Alt+Tab, Down to open an app's window list,
W closes the highlighted window. on_thumbnail_removed reselects MIN (n, stale_len - 1) = n,
so current_window still indexes the closed window: a second W calls meta_window_delete on an
unmanaging window (critical, nothing closes), releasing Alt calls meta_window_activate on it
("Trying to activate unmanaged window", focus doesn't go to the highlighted thumbnail),
clicking a thumbnail after a removal activates the wrong window (on_thumbnail_activated
indexes cached_windows with the thumbnail index). GNOME closes window after window with W.
Fix: share the array (thumbnail switcher takes g_ptr_array_ref of cached_windows and removes
from it), or remove the window from icon->cached_windows in on_thumbnail_removed.

## Lower / noted, not ranked as findings

- shell-app-display.c:310-347 update_multiline: g_signal_handlers_disconnect_by_func removes
  every pending allocation handler on the leader, so two pending saves get one restore; JS
  disconnected per closure. Only differs from GNOME when a leader's allocation didn't change
  between two toggles (GNOME leaks the easing state then too). Not traced to a sure path.
- shell-app-display.c:1597-1623, :1639-1650: the grid layout's adjustment notify handler is
  never disconnected and the show-indicators ease holds no ref on the layout (hide does);
  a view destroyed within 150 ms of a drag start would run sync_page_indicators on a freed
  layout. No real path found; noted for the fix pass.
- shell-app-display.c:4049-4090: DropData refs the dialog from inside its own
  popdown_callbacks; if the dialog is destroyed before a zoom-out completes the pair leaks.
  Needs the folder icon destroyed during a 200 ms zoom-out; rare.
- shell-edge-drag-gesture.c:364: "side" pspec uses CLUTTER_TYPE_GESTURE_STATE (upstream C,
  harmless: values 0-3 validate).
- shell-window-layout-strategy.c:381-385: with one row a capped-scale clone is centered on
  its own height, GNOME centered the cell (clone sits a few px lower than GNOME's).

## Checked, matching JS
shell-wm.c (keybinding filter, allow/add/remove), shell-workspace-background.c (bg manager,
work area, destroy), shell-page-indicators.c (whole), shell-icon-grid.c (layout add/remove/
move, pages, laters, dispose), shell-app-display.c (items/drag/drop on items, folder view
load/add/remove/accept, folder icon, dialog popup/popdown/drag monitor/timeouts, app display
load/redisplay/pages/placeholder/create_folder/default folders, destroy paths),
shell-switcher-popup.c (base popup keys/modifiers/no-mods/hover/destroy, app switcher hover
delay and arrows, window switcher unmanaged, cycler highlight, monitor, input source,
Ctrl+Alt+Tab items and refs), shell-swipe-tracker.c 640-end, shell-tiling-manager.c
300-600 and 1120-end.

## Not reached
shell-window-preview-layout.c (upstream C, unchanged since the fork), shell-icon-grid.c
BaseIcon (1-370) only skimmed, shell-tiling-manager.c 1-300 and 600-700, shell-swipe-tracker.c
before 640 (not in scope).
