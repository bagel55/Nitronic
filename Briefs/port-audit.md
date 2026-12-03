# Port audit

**Goal:** every module of the C shell read against the JavaScript it replaced, and what the port got wrong fixed: behaviours dropped, signal handlers left connected after their objects die, reference leaks and use-after-free, timeouts and idles that outlive their owner, duplicated helpers that should be one.

**Why:** ~150,000 lines of C were ported from GNOME Shell's JS in a short burst. Headless tests cover the happy paths, but the owner's two crashes this week (a dash icon animated out twice; eased actors freed inside their done callback) were lifetime bugs the tests never walked. GNOME is the floor: a behaviour the JS had and the C lost is a regression the owner will meet. ROADMAP.md phase 1, second item.

**What good looks like:** each finding names the C location, the JS it should match (`git show ba25061^:shell/js/<path>` or the commit that deleted that file: `git log --diff-filter=D -- shell/js/<path>`), the realistic path that triggers it and what the owner would see. A finding is a real path from a real caller, not a pattern that looks risky. Fixes keep GNOME's behaviour, come with a test module where one is cheap, and land after the memory-checked shell work (Briefs/sanitizers.md) has finished with the same files.

**Context:** shell/PARITY.md maps each JS module to its C replacement. The `.claude/rules/` shell rules hold the C conventions (ShellEaseDone semantics etc.). St was already C in GNOME and is out of scope.

**State:** the fault passes are done: batches 1-3 are on the owner's machines (nixos 74fd0de). The quality pass is mapped in `Briefs/port-audit/quality-DD.md` (duplication, dead code) and `quality-CS.md` (consistency, comments, structure). Apply in this order, one commit per step, each step building:
1. Dead surface left from JS: public functions with no caller (grep shell/tests and the whole repo first; keep any outside software or `.claude/` tooling calls), unread GObject properties, unhandled signals, `show-processes-2`, gjs-only shell-util wrappers, dead fields/defines/includes (incl. `girepository.h`, then `gi_dep`).
2. Shared helpers: one type-checked cached-property getter in shell-util; `shell_global_get_laters` and a scale-factor helper replacing the per-file singleton wrappers; D-Bus interface XML loaded once via `shell_util_lookup_dbus_interface`; one base for the D-Bus service skeletons, screensaver-service into dbus-services/.
3. Logging: `G_LOG_DOMAIN="nitronic-shell"`, prefixes on bare error logs, levels settled (missing optional service g_debug; a broken part g_warning).
4. Names and comments: GTypes into `Shell<Area><Name>` (no CSS or test looks them up; check again), stale JS/GJS/extension comments, one header form saying what each file replaces.
5. Split shell-network.c, shell-screenshot-ui.c, shell-user-verifier.c along GNOME's old file boundaries.
6. The batch 3 critic's test gaps (below) and the app grid placeholder drop.
Then a fresh critic read of the whole result; phase 1 is done when it finds nothing worse than a nit.

**Settled:**
- Login reauth fallback keeps the user (`shell-user-verifier.c`), with `loginReauth` test (a fake GDM on its own thread: libgdm's session connection blocks).
- Session-conflict dialog and auth prompt reset hold their objects across close/emissions; NULL user names in the user list; -1 `disable_user_list` reads as false; opacity bindings unref'd; timed-login item weak; `on_service_started` reads only its own data.
- Tray menu closes on lock, system modals and hide; mount password dialog closes on a cancelled mount, and `on_volume_mounted` now gets the manager (it got the volume and cast it).
- `finished` sweep: every listed callback checked against the JS. Fixed where GNOME used onComplete (modal dialog, lightbox, dash label, ripples, workspace switcher popup, the overview gesture end (animating into the overview is onStopped), app grid swipe and folder zoom, screen shield, login fades, unlock notifications, auth list). Kept as is: onStopped ports (window manager, keyboard slide, dnd end, pointer a11y pie, message tray hide, workspace pivot, quick settings dim), serial-guarded or idempotent ones (message list, app grid `hide_when_faded`, dnd scale, layout startup, auth message wiggle ack, caps-lock height, screen transition), the panel autohide slide (by design), and the screenshot area picker's ungrab (a cut-short fade still releases its grab, safer than GNOME). Popups and dialogs that are gone either way destroy through `shell_ease_destroy_actor`. `fadeInterrupt` test covers the dialog and the popup.
- Slideshow animations are refcounted; the entry menu's items are weak.
- Super+S/Super+V reveal an autohidden top bar (`shell_panel_autohide_hold`); mic slider icons follow level and mute; tray menus refetch when changed mid-load; urgency accepts int32/uint32; power profiles leak.
- Destroying a verifier while GDM's answer to a service start is queued no longer reads freed services (the start task carries the cancellable); `loginReauth` found it.
- Headless runs on software rendering, which inhibits animations as GNOME did: a test of a fade must lift the inhibit (`fadeInterrupt` does), or every fade is instant and the test passes vacuously.
- The first sign-in or unlock's begin with no mechanism selected is GNOME's too (authServicesLegacy.js gates `_canStartService` on a selected mechanism the same way): not changed.
- One type-checked proxy property helper for the ~47 cached-property getters is a refactor, not a fault: it belongs to the quality pass.
- Overview startup completes through its own call (`shell_overview_startup_animation_done`), not the transition slot, so a hide or show during it can't take its completion (GNOME's startup task had its own promise).
- OSD fade-out resets on `finished` from `shell_ease_opacity` (onComplete in GNOME); a show during the fade sets opacity directly, which stops the fade unfinished, so no reset races the new show.
- `shell_ease_use_motion` replaces four copies. D10 (FinishData firing from the prompt's dispose) is GNOME's behaviour too: not a port fault.

**Reported on the owner's desktop:** the shell crashed (session ended) when a USB device was plugged in, on a build older than 044fb53. The likeliest cause is fixed in this batch: `on_volume_mounted` read the volume as the automount manager after every automount. Unconfirmed until the owner plugs a stick in on this build; if it still crashes, their `coredumpctl info` names the frame, and a test with a fake GVolumeMonitor under the sanitized build would trace it.

**Untested here:** Super pressed twice quickly (or Super then Super+A) while the overview animates in. `animate_to_overview` must finish showing however its ease ends (GNOME's onStopped); the first batch gated it on `finished` and left the overview covered and unhideable, fixed by its own done callback. The headless shell starts no transition on the controls' adjustment that a second press could cut short, so a test module can't reach it; the VM session test could, with real key presses.

**Greeter user list sometimes empty (VM timing, not a fault):** traced with logging in the greeter: its AccountsService user manager reports `is-loaded` about 40 s of emulated time after the shell starts (a second or two on real hardware), and the list fills from `list_users` at once, as GNOME's does. The failing runs pressed Return a fixed 90 s after the shell came up, sometimes before the load, so Return selected nothing. The VM test now waits for the user's name by OCR and records a list that never fills as a finding.

**App grid drop of a folder app or dash favourite** on the page arrow, or within 200 ms of reaching a slot, lands at the placeholder's last slot without turning the page (`view_move_item` returns early when the source isn't in the grid). GNOME threw there, so not a regression; moving the placeholder instead would honour the drop. For the quality pass.

**Test gaps the batch 3 critic named** (for the quality pass): an OSD case in `fadeInterrupt` with animations on (show, let the fade start, show again: still up at 255, hidden ~1.5 s later), a real check after Alt+Tab Down/Right/Up in `tour` (no window list; on release the app's most recent window has focus), and `completions` destroying its three critical notifications before unblocking banners. Also: drop the unused `#include <girepository.h>` in shell-global.c and shell-tray-manager.c, then `gi_dep` in shell/src/meson.build.

**Passes:** run a fresh pass over the whole shell (new reviewers, no access to earlier findings, the files earlier reviewers didn't reach first), fix, and repeat until a pass finds nothing of ours worse than a nit. Then the quality pass: duplication, dead code, naming and style made uniform.

**Handover:** rank all findings together, drop the speculative ones, fix the crash- and regression-class first.
