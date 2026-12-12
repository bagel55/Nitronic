# Xwayland frame sync (Unity's hover flicker)

## Goal

X11 apps under Xwayland never show a frame that pairs a window's new size or state with its old buffer. The owner's Unity editor (GTK 3 on X11, GLX per X window, tooltips destroyed and recreated on every hover change, popups mapped then resized) flickers and shows artifacts on most hovers on their desktop (AMD RX 7900, radeonsi).

## Why

Mutter shows an Xwayland window's new geometry as soon as it knows it, but Xwayland's buffer of the new size arrives a frame or more later, so a paint pairs the new size with the old buffer (stretched, cut or stale content). Three paths do it:
- A finished GTK 3 frame: the extended `_NET_WM_SYNC_REQUEST` counter goes even, mutter thawed the actor and allowed commits in one step, before Xwayland sent the frame.
- A size change with no sync request (maximize, tiling, keyboard resize, a client's own configure): `move_resize_internal` syncs the actor at once, and the resize commit freeze (`thaw_after_paint`) then guaranteed one paint with the old buffer. GTK 3 lays a new size out with its counter even and paints it a frame later, so this is most resizes.
- An interactive drag: each step is paced only on the sync counter, so both of the above happen on every step.
KWin waits for the buffer (kwin!6406, xserver#1743); mutter upstream doesn't.

## What's built

- `meta_window_actor_set_held ()` and the `hold_geometry` class hook (`compositor/src/compositor/meta-window-actor.c`): when `meta_window_actor_sync_actor_geometry ()` would apply a new size, the subclass may keep the old geometry; the hold counts as frozen. Releasing it syncs the geometry and completes a thaw it delayed. A freeze drops the hold, and the thaw after it asks again.
- `meta-window-actor-x11.c` `meta_window_actor_x11_hold_geometry ()`: an Xwayland window that has shown a buffer holds when the new size differs from its last committed buffer, until a buffer of the window's current size is committed (`meta_window_actor_x11_buffer_committed ()`, from `meta-xwayland-surface.c` pre_apply_state) or 100 ms after the hold began. Sizes compare in stage space (the committed protocol size scaled up), since at Xwayland scale 2 an odd protocol size doesn't survive the trip to stage and back. A stale commit in flight, or a further size change during the hold, leaves it waiting to its first deadline. It releases a pending `thaw_after_paint` so the buffer can come. Holds start only on size changes, so animating same-size windows never touch it.
- Animated size changes (`shell/src/shell-window-manager.c`): the clone's ease and the actor's scale/translation start from a one-shot `thawed` handler (`on_size_change_thawed`) connected before the thaw, since a held actor emits THAWED only when the new size shows; set up at the thaw, the transform for the new rect scaled the old buffer.
- Drags: `meta_window_x11_is_awaiting_sync_response ()` is TRUE while the actor holds, and releasing the hold queues the drag's next step (`continue_resize`, a before-redraw later) as the sync timeout does.
- Tests (`compositor/src/tests/x11-tests.c`, client `x11-test-clients/xwayland-sync-frames.c`, modes `resize`, `paced`, `popup`): `sync-frame-resize`, `sync-frame-maximize`, `sync-frame-resize-during-hold`, `sync-frame-drag` (left edge: size and position follow, no stall), `popup-resize` (override-redirect resized after map), `sync-frame-clone-pacing`.

## State

On `wip/xwayland-sync`, not on main. Critic rounds 1 and 2 addressed (drag stall, coverage beyond the sync path, per-frame cost; animated size changes, stage-space size compare, size change during a hold). Not tested here: Xwayland scale 2 (the harness has no way to set it) and the shell's size-change animation with a held window (the x11 tests run without the shell; the headless boot and VM test run the shell but resize no X11 window). Without the fix: resize 2 of 5 paints wrong, maximize 1 of 3, drag 4 of 12; popup and pacing pass both ways. With it: 0 wrong in every run. `allow-commits-race` failed 2 of 8 runs with this branch on one container (0 of 8 without) and 20 of 20 passed on the next; the test finds its window by title while the old window's unmap may still be queued, so it's timing-sensitive; watch it. Next: critic round 2 on the diff, then main, then the owner's check on the desktop: hover around Unity's editor (menus, Inspector, tooltips), drag-resize it from the left edge, maximize it.

## Overview pacing

The overview's previews don't starve a GTK-style client here: through a clone it keeps the pace it had when shown (`/x11/client/sync-frame-clone-pacing`, the same with and without this branch), because upstream already counts clones (`meta_surface_actor_is_effectively_obscured`) and a hidden actor keeps the stage views it was last on. A dispatch rewrite that counted only clone-shown views was tried and dropped: it starved hidden windows, whose assigned frames never completed. The empty Game view the owner sees in the overview is most likely Unity's own editor throttling once its window loses focus (it renders the Game view on focus or interaction unless told otherwise); not confirmed. The test stays as a guard.

## Not covered

- The first frame of a brand-new tooltip is GTK's background paint (Unity's `#141414`) until Unity's GL swap lands a moment later. That's the client's own order of drawing, the same on Xorg; holding for it would need a guess about which commit is the "real" one.
- Present flips and Xwayland's surface_window path (child-window buffers) don't run in the headless container (no GPU render node).
