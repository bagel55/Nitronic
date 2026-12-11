# Tiling: one model for where a tile lives (critic round 11)

## Goal
Super+arrow tiling whose tiles survive monitor changes the way GNOME's windows do, and better. After rounds 7–10 each patched the monitor-home logic and opened a new hole (critic11: a stand-in moved to a third monitor flew back when its own monitor returned), that logic is redesigned as one model.

## Model (built, not yet pushed)
A tile's home is its window's preferred monitor in the compositor (new `meta_window_get_preferred_monitor`, -1 while gone). User moves change it: drags, Super+Shift, the window menu and the overview through the compositor; drops and Super+arrow onto another monitor through `meta_window_set_shell_preferred_monitor`. A change of monitors never changes it. The tile lives on home, or while home is gone on the monitor the window stands in on. `tile_home()` in `shell-tiling-manager.c` is the one decision. `set_tile` and `tile_now` call it; the connector and stand-in fields, `still_standing_in`, `same_identity` and adopt are deleted. Critic11 3.1 is fixed too: a late answer at the size of the tile it was sent to (`sent_late`) is not its own size.

## State
- Pushed: 9857203, the wrong-x Wayland fix (an acked move places an unplaced window); the home-monitor model above, with the tiling test on three monitors (stand-ins dropped on and Super+Shift-moved to the third stay there when their monitor returns; both steps fail on the previous code).
- Seen working on the Nix build: the tiling module on three monitors, conventions, headless boot, the automation and waste checks, the VM session test.
- Weak: two identical monitors behave like GNOME's (a window goes to the first of them). A self-moving X11 client keeps a stale home (GNOME-shared). The late-answer size fix (critic11 3.1) has no test. Real hotplug (a docked laptop with its lid closed) is only seen through virtual monitors.

## Next step
The owner's check on real monitors. Once kept, move the lessons into the interface or testing skill and delete this brief.
