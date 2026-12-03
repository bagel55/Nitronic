# Audit E — app system, a11y helpers, small widgets, ease/util, duplicated helpers

Ranked by harm. JS refs are `git show <h>^:shell/js/<path>`.

## 1. Workspace switcher popup vanishes on a quick second switch (behaviour regression)
- C: shell/src/shell-workspace-switcher-popup.c:92 `on_faded` destroys whether or not the fade finished. It's armed at :100 (`on_timeout`).
- JS: ui/workspaceSwitcherPopup.js:113-120 (72b1c5d^) uses `onComplete: () => this.destroy()`, so GNOME doesn't destroy a fade that was interrupted.
- Trigger: Super+PgDn, wait about 1 s (DISPLAY_TIMEOUT) so the 100 ms fade-out starts, then Super+PgDn again. shell-window-manager.c:2985-2994 reuses the live popup, then `shell_workspace_switcher_popup_display()` (:111-129) calls `clutter_actor_set_opacity(actor, 0)`. Clutter removes the running opacity transition; shell-ease.c `on_transition_removed` calls `ease_complete(FALSE)`, and `on_faded` destroys the popup in the middle of display(). The WM's destroy handler clears its pointer and unblocks workspace updates. ease_complete's idle ref keeps the memory alive, so it doesn't crash.
- What the owner sees: the popup disappears instead of showing the new workspace. GNOME keeps it up.
- Fix: `if (finished) clutter_actor_destroy (actor);`, or pass `shell_ease_destroy_actor`-style logic that does nothing when the ease is stopped.

## 2. Ripples don't show when replayed during a running ripple (behaviour regression)
- C: shell/src/shell-ripples.c:32 `on_scaled` hides the ripple unconditionally. It's armed at :63.
- JS: ui/ripples.js:78 (72b1c5d^) uses `onComplete: () => (ripple.visible = false)`.
- Trigger: the ripple timings are 0/830, 50/1000 and 350/1000 ms. A replay inside about 1.35 s hits it: Ctrl pressed twice for locate pointer (shell-locate-pointer.c:57), or a hot-corner re-hit (shell-layout-manager.c:609). In anim_ripple, `clutter_actor_set_scale` (:48) removes the running scale-x transition, so `on_scaled(FALSE)` hides the ripple. The eases that follow see an unmapped actor, run with duration 0, and call `on_scaled(TRUE)`, which hides it again.
- What the owner sees: the second locate-pointer press, or a hot-corner retrigger, shows no ripple, or only some of the three rings.
- Fix: `if (finished) clutter_actor_hide (ripple);`

## 3. Entry context menu: use-after-free on the clipboard reply (crash, narrow window)
- C: shell/src/shell-entry-menu.c:35-43 `on_paste_text` writes to `self->paste_item` after an async `st_clipboard_get_text`, which `update_items` (:51) starts when the menu opens.
- JS: ui/shellEntry.js:72-76 (52e0a55^). In GJS, a late `setSensitive` on a disposed actor only warns.
- Trigger: right-click opens the menu on a password entry (unlock, polkit, network dialog). If the selection owner is slow or hung and the dialog closes before the reply, `on_entry_destroy` (:249) calls `shell_popup_menu_base_destroy`, which destroys the item actors. The menu GObject survives on the callback's ref, but `paste_item` dangles. The reply then calls `st_widget_set_*` on freed memory.
- What the owner sees: a shell crash, rarely.
- Fix: `if (!self->entry) return;` at the top. The weak pointer is cleared when the entry is disposed, the same as `on_paste_ready` already guards.

## 4. Destroy-on-fade done callbacks re-implement shell_ease_destroy_actor without its stopped-early deferral (lifetime / behaviour)
These are other areas' files, but they're the ease API, which is mine:
- shell-switcher-popup.c:823 `on_fade_out_done`. JS ui/switcherPopup.js:342-354 (4d5b9ac^) is onComplete.
- shell-switcher-popup.c:1899 `on_thumbnails_hidden`. JS :551/574 are onComplete.
- shell-system-dialogs.c:184 `hidden_done`.
- shell-workspace-switcher-popup.c:92 (finding 1).

Each destroys inside a stopped/removed callback. Commit 814a78b made shell_ease_destroy_actor defer exactly this case to an idle, because Clutter is still iterating its transitions table. These copies don't. Of the three that run on onComplete in JS, interruption also changes behaviour (a destroy GNOME wouldn't do).

Fix: route them through `shell_ease_destroy_actor` where JS used onStopped. Where JS used onComplete, check `finished`.

The full list of 50 done callbacks that ignore `finished` is in scratchpad/tools/donecb3.txt. The window-manager ones are correct onStopped ports. The rest should each be checked against their JS onComplete/onStopped, which is the owning areas' job. In my files:
- shell-screen-transition.c:75 hides regardless. JS is onComplete, but run() returns early while visible, so only destroy interrupts it: harmless.
- shell-pointer-a11y-timeout.c:132: JS is onStopped, so this is correct.

## 5. Wiggle step 1 bypasses shell_ease (minor behaviour drift)
- C: shell/src/shell-ease.c ~:375-391 adds a raw ClutterPropertyTransition with `clutter_actor_add_transition`.
- JS: misc/animationUtils.js wiggle (ba25061^) uses actor.ease for every leg.
- Effect: the slow-down factor isn't applied to the middle legs. On an unmapped actor the 390 ms runs invisibly, because the timeline picks the stage frame clock through the parent. JS would complete at once.
- Caller: shell-auth-prompt.c:833 delays `shell_user_verifier_message_shown` by about 0.4 s when the prompt is hidden.
- I traced no stall: an on-stage actor always gets a frame clock. A detached actor would never finish, but no caller wiggles a detached actor.
- Fix: build step 1 from three shell_ease_property legs, or check `clutter_actor_is_mapped` and the adjusted time first.

## 6. Duplicated helpers (whole of shell/src; scratchpad/tools/dups.txt)
Ranked by value of merging:
- GDBusProxy cached-property getters, about 47 call sites, with divergent type checks:
  - shell-bluetooth.c:61-89
  - shell-mpris.c:67-90
  - shell-status-indicators.c:70-102
  - shell-thunderbolt.c:62
  - shell-auth-widgets.c:1639 `session_bool` (no `g_variant_is_of_type` before `g_variant_get_boolean`)
  - shell-login-dialog.c:1814 `session_prop_is` (no type check; a wrong type would give `g_str_equal(NULL)`)
  - Proposed: `shell_util_proxy_get_boolean/_string/_int` in shell-util.c, which type-check and take defaults.
- The destroy-on-fade done callbacks in finding 4 duplicate `shell_ease_destroy_actor`.
- `use_motion`: 4 files, 2 different bodies (shell-box-pointer.c:163, shell-screen-shield.c:128, shell-unlock-dialog.c:76, shell-window-manager.c). The reduced-motion decision differs by caller. Move it to shell-ease as `shell_ease_use_motion()`.
- Identical copies:
  - `lerp` ×5: overview-controls, panel, workspace-thumbnail, workspace, workspaces-view.
  - `laters` ×6: app-menu, dash, dialog, icon-grid, quick-settings, search.
  - `compositor` ×5.
  - `scale_factor` ×3–4 (3 bodies).
  - `session_bool` ×3: layout-manager:60, screenshot-ui:2246, window-manager:163.
  - `wrapping_label` ×3: dialog, mount-dialogs, polkit-dialog.
  - CoglColor→cairo `set_source_color` ×2–6.
  - `on_grid_style_changed` ×2: date-menu:70, quick-settings:41.
  - `get_adjusted_workarea` ×2: screenshot-ui:1810, workspace:250.
  - `format_date` ×2: calendar:632, date-menu:49.
  - `is_critical` ×2: message-list:53, message-tray:215.
  - `is_rtl` ×5 (3 bodies).
  - `workspace_is_active` ×2.
  - `item_get_app` ×2.

## 7. Doc
shell/PARITY.md:129 says C animations "honour reduced motion via shell_ease_adjust_time". That function, like JS adjustAnimationTime, handles only enable-animations and slow-down. Reduced motion is the per-caller `use_motion` copies.

## Read and found faithful
- shell-search.c (3310 lines; search/searchController/remoteSearch): cancellables are right, and the weak provider/view are safe.
- shell-magnifier.c, shell-focus-caret-tracker.c
- shell-app-menu.c, shell-app-favorites.c
- shell-deferred-work.c, shell-sender-checker.c
- shell-pad-osd.c, shell-monitor-labeler.c
- shell-screen-transition.c, shell-slider.c, shell-switch.c, shell-spinner.c
- shell-locate-pointer.c, shell-pointer-a11y-timeout.c
- shell-ease.c: the replace and ref-through-idle logic is sound.

## Upstream-identical C (diffed against gnome-shell main, not audited in depth)
- shell-app.c, shell-window-tracker.c, shell-app-system.c, shell-app-cache.c, shell-perf-log.c
- shell-app-usage.c: only the X11 includes differ.
- shell-util.c: only additions.

## Not reached in depth
- shell-check-box.c (skimmed)
- shell-blur-manager.c (new code, skimmed)
