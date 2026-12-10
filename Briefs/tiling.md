# Tiling: one model for where a tile lives (critic round 11)

## Goal
Super+arrow tiling whose tiles survive monitor changes the way GNOME's windows do, and better. After rounds 7–10 each patched the monitor-home logic and opened a new hole (critic11: a stand-in moved to a third monitor flew back when its own monitor returned), that logic is redesigned as one model.

## Model (built, not yet pushed)
A tile's home is its window's preferred monitor in the compositor (new `meta_window_get_preferred_monitor`, -1 while gone). User moves change it: drags, Super+Shift, the window menu and the overview through the compositor; drops and Super+arrow onto another monitor through `meta_window_set_shell_preferred_monitor`. A change of monitors never changes it. The tile lives on home, or while home is gone on the monitor the window stands in on. `tile_home()` in `shell-tiling-manager.c` is the one decision. `set_tile` and `tile_now` call it; the connector and stand-in fields, `still_standing_in`, `same_identity` and adopt are deleted. Critic11 3.1 is fixed too: a late answer at the size of the tile it was sent to (`sent_late`) is not its own size.

## State
- Pushed: 9857203, the wrong-x Wayland fix (an acked move places an unplaced window).
- Uncommitted in the checkout: `compositor/src/core/window.c`, `compositor/src/meta/window.h`, `shell/src/shell-tiling-manager.c`, `shell/tests/shell/tiling.c`, `shell/tests/shell/automation-modules` (third `--virtual-monitor 800x600`), `shell/PARITY.md`. The checkout also holds other workers' edits; commit through a temporary index.
- The tiling module passed on this code before the merge (150 steps). The new stand-in-dropped and stand-in-moved steps fail on the old code. The conventions, headless-boot, automation, waste and VM checks have not run on it.
- Weak: two identical monitors now behave like GNOME's (a window goes to the first of them). A self-moving X11 client keeps a stale home. 3.1 has no test.

## Next step
Commit those six files on origin/main through a temporary index, using the drafted message in the worker scratchpad (`r11msg`; otherwise describe the model above). Run tiling, conventions, headless-boot, automation, waste and the VM test on it, then push. Delete this brief once it is kept.
