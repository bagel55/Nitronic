# Port audit

**Goal:** every module of the C shell read against the JavaScript it replaced, and what the port got wrong fixed: behaviours dropped, signal handlers left connected after their objects die, reference leaks and use-after-free, timeouts and idles that outlive their owner, duplicated helpers that should be one.

**Why:** ~150,000 lines of C were ported from GNOME Shell's JS in a short burst. Headless tests cover the happy paths, but the owner's two crashes this week (a dash icon animated out twice; eased actors freed inside their done callback) were lifetime bugs the tests never walked. GNOME is the floor: a behaviour the JS had and the C lost is a regression the owner will meet. ROADMAP.md phase 1, second item.

**What good looks like:** each finding names the C location, the JS it should match (`git show ba25061^:shell/js/<path>` or the commit that deleted that file: `git log --diff-filter=D -- shell/js/<path>`), the realistic path that triggers it and what the owner would see. A finding is a real path from a real caller, not a pattern that looks risky. Fixes keep GNOME's behaviour, come with a test module where one is cheap, and land after the memory-checked shell work (Briefs/sanitizers.md) has finished with the same files.

**Context:** shell/PARITY.md maps each JS module to its C replacement. The `.claude/rules/` shell rules hold the C conventions (ShellEaseDone semantics etc.). St was already C in GNOME and is out of scope.

**State:** batch 1 is on the owner's machines (nixos 95983c6 → Nitronic 43171ce), after the VM session test passed every step. Pass 2 read the files pass 1 didn't reach; findings with traces in `Briefs/port-audit/audit-P2{A..D}.md`. Batch 2, in this order:
1. Keyboard-shortcut inhibit dialog freed inside its own "response" emission: setting a shortcut in Settings, or Allow/Deny for virt-manager, Boxes, a browser's keyboard lock, crashes the shell (P2C1).
2. Alt+F6 (cycle group) unrefs a borrowed focus app: crash after a few presses (P2A1).
3. Screenshot: flash done on a freed Request when the write fails; ScreenshotWindow with nothing focused passes NULL user_data (P2D1, P2D2).
4. App grid drag: freed folder icon read after dragging an app out (hold the drag source across accept_drop); unowned source appended to ordered_items (P2A2, P2A3).
5. Sub-menu items never destroy their submenu: memory grows with IBus engines that have property menus (P2B1).
6. Alt+Tab window thumbnails act on a closed window (P2A4); access portal stuck after a failed open (P2C3, GNOME shares it); IBus fallback cancellable; time-limits task tagging; pick-color leaks; the wasted first GDM begin with no mechanism.
7. Left from pass 1: one type-checked proxy property helper, login leaks 8b/8c, the background "loaded" handler.

**Settled:**
- Login reauth fallback keeps the user (`shell-user-verifier.c`), with `loginReauth` test (a fake GDM on its own thread: libgdm's session connection blocks).
- Session-conflict dialog and auth prompt reset hold their objects across close/emissions; NULL user names in the user list; -1 `disable_user_list` reads as false; opacity bindings unref'd; timed-login item weak; `on_service_started` reads only its own data.
- Tray menu closes on lock, system modals and hide; mount password dialog closes on a cancelled mount, and `on_volume_mounted` now gets the manager (it got the volume and cast it).
- `finished` sweep: every listed callback checked against the JS. Fixed where GNOME used onComplete (modal dialog, lightbox, dash label, ripples, workspace switcher popup, the overview gesture end (animating into the overview is onStopped), app grid swipe and folder zoom, screen shield, login fades, unlock notifications, auth list). Kept as is: onStopped ports (window manager, keyboard slide, dnd end, pointer a11y pie, message tray hide, workspace pivot, quick settings dim), serial-guarded or idempotent ones (message list, app grid `hide_when_faded`, dnd scale, layout startup, auth message wiggle ack, caps-lock height, screen transition), the panel autohide slide (by design), and the screenshot area picker's ungrab (a cut-short fade still releases its grab, safer than GNOME). Popups and dialogs that are gone either way destroy through `shell_ease_destroy_actor`. `fadeInterrupt` test covers the dialog and the popup.
- Slideshow animations are refcounted; the entry menu's items are weak.
- Super+S/Super+V reveal an autohidden top bar (`shell_panel_autohide_hold`); mic slider icons follow level and mute; tray menus refetch when changed mid-load; urgency accepts int32/uint32; power profiles leak.
- Destroying a verifier while GDM's answer to a service start is queued no longer reads freed services (the start task carries the cancellable); `loginReauth` found it.
- Headless runs on software rendering, which inhibits animations as GNOME did: a test of a fade must lift the inhibit (`fadeInterrupt` does), or every fade is instant and the test passes vacuously.
- `shell_ease_use_motion` replaces four copies. D10 (FinishData firing from the prompt's dispose) is GNOME's behaviour too: not a port fault.

**Reported on the owner's desktop:** the shell crashed (session ended) when a USB device was plugged in, on a build older than 044fb53. The likeliest cause is fixed in this batch: `on_volume_mounted` read the volume as the automount manager after every automount. Unconfirmed until the owner plugs a stick in on this build; if it still crashes, their `coredumpctl info` names the frame, and a test with a fake GVolumeMonitor under the sanitized build would trace it.

**Untested here:** Super pressed twice quickly (or Super then Super+A) while the overview animates in. `animate_to_overview` must finish showing however its ease ends (GNOME's onStopped); the first batch gated it on `finished` and left the overview covered and unhideable, fixed by its own done callback. The headless shell starts no transition on the controls' adjustment that a second press could cut short, so a test module can't reach it; the VM session test could, with real key presses.

**Next pass, login:** every greeter sign-in and every unlock begins verification once with no mechanism selected (the password service's `legacy_can_start_service` refuses), opens a GDM channel that starts nothing, then the deferred mechanisms-changed selects the default and a reset begins again. One wasted GDM round trip each time (10-20 s under VM emulation, small on hardware); check GNOME's authServicesLegacy for whether the default is selected before the first begin.

**Passes:** run a fresh pass over the whole shell (new reviewers, no access to earlier findings, the files earlier reviewers didn't reach first), fix, and repeat until a pass finds nothing of ours worse than a nit. Then the quality pass: duplication, dead code, naming and style made uniform.

**Handover:** rank all findings together, drop the speculative ones, fix the crash- and regression-class first.
