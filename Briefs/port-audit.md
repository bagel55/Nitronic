# Port audit

**Goal:** every module of the C shell read against the JavaScript it replaced, and what the port got wrong fixed: behaviours dropped, signal handlers left connected after their objects die, reference leaks and use-after-free, timeouts and idles that outlive their owner, duplicated helpers that should be one.

**Why:** ~150,000 lines of C were ported from GNOME Shell's JS in a short burst. Headless tests cover the happy paths, but the owner's two crashes this week (a dash icon animated out twice; eased actors freed inside their done callback) were lifetime bugs the tests never walked. GNOME is the floor: a behaviour the JS had and the C lost is a regression the owner will meet. ROADMAP.md phase 1, second item.

**What good looks like:** each finding names the C location, the JS it should match (`git show ba25061^:shell/js/<path>` or the commit that deleted that file: `git log --diff-filter=D -- shell/js/<path>`), the realistic path that triggers it and what the owner would see. A finding is a real path from a real caller, not a pattern that looks risky. Fixes keep GNOME's behaviour, come with a test module where one is cheap, and land after the memory-checked shell work (Briefs/sanitizers.md) has finished with the same files.

**Context:** shell/PARITY.md maps each JS module to its C replacement. The `.claude/rules/` shell rules hold the C conventions (ShellEaseDone semantics etc.). St was already C in GNOME and is out of scope.

**State:** the read-through is done (2026-12-03); findings with traces are in `Briefs/port-audit/audit-{A..E}.md`, and `done-callbacks.txt` lists the ~50 ease done callbacks that ignore `finished`. Fix in this order, once the sanitizer fork has pushed its shell/src changes:
1. Login: `shell-user-verifier.c` clears `user_name` on GDM's AccessDenied reauth fallback, so PAM asks "Username:" under the chosen user, one wrong password returns to the list, fingerprint never starts (D1). Then the two use-after-frees with animations off: the session-conflict dialog and `shell_auth_prompt_reset` (D).
2. Tray menu stays open and clickable over the lock screen (B1); mount password dialog left over the lock screen (C2).
3. The `finished` sweep: every done callback ported from a JS `onComplete` checks `finished` or goes through `shell_ease_destroy_actor`. Worst: modal dialog reopened mid-fade sticks the shell modal (C1), overview swipe (A3), app grid swipe (A4), workspace switcher popup (A2), ripples (E).
4. Slideshow wallpaper animation freed under another monitor (A1); entry menu paste after destroy (E).
5. Super+S/Super+V reveal an autohidden top bar (B2); mic slider icon (B3); tray menu refetch (B4); urgency as int32 (C5); small leaks.
6. Cleanups: one type-checked proxy property helper in shell-util, one `use_motion` in shell-ease, PARITY.md's reduced-motion claim.

**Settled:**

**Reported on the owner's desktop:** the shell crashed (session ended) when a USB device was plugged in, on a build older than 044fb53. Suspects: `shell-automount.c` / `shell-autorun*` / the hotplug sniffer, and the mount dialogs. Trace it in the next pass with a test that adds a volume through a fake GVolumeMonitor (or a loop-mounted image) under the sanitized build; the owner's `coredumpctl info` for that crash would name the frame.

**Passes:** after the fix order below lands, run a fresh pass over the whole shell (new reviewers, no access to earlier findings, the files earlier reviewers didn't reach first), fix, and repeat until a pass finds nothing of ours worse than a nit. Then the quality pass: duplication, dead code, naming and style made uniform.

**Handover:** rank all findings together, drop the speculative ones, fix the crash- and regression-class first.
