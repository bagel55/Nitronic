# Xwayland frame sync (Unity's hover flicker)

## Goal

X11 apps under Xwayland never show a frame that pairs a window's new size or state with its old buffer. The owner's Unity editor (GTK 3 on X11, GLX per X window, tooltips destroyed and recreated on every hover change, popups mapped then resized) flickers and shows artifacts on most hovers on their desktop (AMD RX 7900, radeonsi).

## Why

GTK 3 frames its drawing with the extended `_NET_WM_SYNC_REQUEST` counter: odd while drawing, even when done. While it's odd the compositor freezes the window's actor and tells Xwayland to hold commits (`_XWAYLAND_ALLOW_COMMITS`). When it goes even, mutter thawed the actor (new geometry shown) and allowed commits in the same step, so the next paint could show the new geometry with the old buffer before Xwayland's commit of the finished frame arrived; a resize's own commit freeze (`thaw_after_paint`) guaranteed at least one such paint. KWin fixed the same race by waiting for the commit (kwin!6406, xserver#1743); mutter upstream hasn't.

## What's built

- `meta_window_actor_set_held ()` (`compositor/src/compositor/meta-window-actor.c`): a subclass, while thawing, keeps the actor showing its frozen content and geometry until it releases the hold; releasing completes the thaw (geometry sync, THAWED). A new freeze or a new surface drops the hold.
- `meta-window-actor-x11.c` `set_frozen`: commits and the surface's frozen state are separate. On thaw, an Xwayland window whose client finished a frame (extended counter moved to a new even value) while frozen gets its commits allowed, its resize commit freeze released, and a hold until Xwayland commits a buffer (`meta_window_actor_x11_frame_committed ()`, called from `meta-xwayland-surface.c` pre_apply_state) or 100 ms pass.
- Tests: `compositor/src/tests/x11-test-clients/xwayland-sync-frames.c` (a GTK-style sync-counter client, modes `resize` and `paced`) and `/x11/client/sync-frame-resize`, `/x11/client/sync-frame-clone-pacing` in `x11-tests.c`.

## State

On `wip/xwayland-sync`, not on main. Tested in the dev build (x11-tests: the resize race paints the 300x300 window with its 100x100 buffer once without the fix, never in four runs with it); package build and flake checks: see the branch's last commit message. Next: a critic on the diff (code-review lens), then merge to `main` once it passes, and the owner's check on the desktop: hover around Unity's editor (menus, Inspector, tooltips) and open the overview with a Play-mode scene running.

## Overview pacing

The overview's previews don't starve a GTK-style client here: through a clone it keeps the pace it had when shown (`/x11/client/sync-frame-clone-pacing`, the same with and without this branch), because upstream already counts clones (`meta_surface_actor_is_effectively_obscured`) and a hidden actor keeps the stage views it was last on. A dispatch rewrite that counted only clone-shown views was tried and dropped: it starved hidden windows, whose assigned frames never completed. The empty Game view the owner sees in the overview is most likely Unity's own editor throttling once its window loses focus (it renders the Game view on focus or interaction unless told otherwise); not confirmed. The test stays as a guard.

## Not covered

- The first frame of a brand-new tooltip is GTK's background paint (Unity's `#141414`) until Unity's GL swap lands a moment later. That's the client's own order of drawing, the same on Xorg; holding for it would need a guess about which commit is the "real" one.
- Present flips and Xwayland's surface_window path (child-window buffers) don't run in the headless container (no GPU render node).
