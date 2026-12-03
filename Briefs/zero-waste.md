# Zero waste

**Goal:** every piece of logic in the shell (shell/src, St, the helpers) does exactly what it needs to, only exactly when it needs to: event-driven, nothing done while hidden, idle or locked that nobody sees, only what changed recomputed, updates coalesced, built lazily, freed when unused, the cheapest correct way. Not only the worst offenders: every wakeup, redraw, relayout, allocation, D-Bus call, file read, process and byte loaded earns its place.

**Why:** ROADMAP.md phase 1 → Zero waste. The bar is better than any desktop has done (CLAUDE.md); GNOME wastes plenty, so its numbers are only a floor check. Phase 2 doesn't start until this is done.

**What good looks like:** at rest the shell does nothing: no timer fires, no frame is drawn, no thread wakes. Each daily path (overview, app grid, Alt+Tab, workspace switch, quick settings, a notification) touches only what changed and rebuilds nothing it built before. Startup does only what the first frame needs. Each cut is proved by a count before and after (the performance skill: counts, not times, are what's meaningful under llvmpipe) and by running the path the owner hits; the counts become checks so waste can't creep back. Done when a fresh pass looking only for waste finds none worth more than a nit.

**Context:** `.claude/skills/performance/` holds the craft: the eight questions, the instruments that work in this container (bpftrace with GLib's USDT probes, perf software events, heaptrack, the compositor's `--profile` marks), pitfalls, and `references/audit.md`, the ranked plan with grep patterns per question and a subsystem order. The research found ten sources to start with (the plan's top): GLib polling missing `desktop-directories` every 4 s, wall clocks ticking unseen, the overview rebuilding its views every open, throwaway theme nodes per style lookup, ~3,450 file opens and sync D-Bus calls at startup, icon rescans, repeating timeouts, `g_object_get` and CSS lookups in allocate and pick, panel relayouts during the overview open.

**State:** the measurement pass is done; nothing cut yet. `checks.x86_64-linux.waste` (the performance skill → The waste check) holds these baseline counts (`shell/tests/waste-baseline.json`, headless 1280x720, llvmpipe, two test windows for the paths), ranked by what the user pays:

| Where | Count today | Reading |
|---|---|---|
| Idle, per minute | gmain thread: 15 dispatches, 330 syscalls (GLib's 4 s missing-path poll) | the worst idle cost; app cache's `desktop-directories` monitors |
| Idle, per minute | main thread: 3 wall-clock ticks (libgnome-desktop), 1 frame drawn, 956 mallocs, 58 objects | three clocks tick, one redraws the panel label |
| Idle, per minute | llvmpipe threads ~65 context switches, main 18 | renderer handoffs around that one frame |
| Overview open+close | 16,949 mallocs, 1,869 objects (483 StThemeNode, 24 CoglOffscreen), 146 allocates, 387 paints, 3 frames | rebuilt per open |
| App grid open+close | 17,910 mallocs, 1,986 objects (591 StThemeNode, 35 CoglOffscreen), 159 allocates, 393 paints | |
| Alt+Tab cycle | 9,836 mallocs, 1,127 objects (211 StThemeNode, 26 CoglOffscreen), 475 paints, 5 frames | |
| Quick settings open+close | 11,470 mallocs, 1,288 objects (432 StThemeNode), 3 SessionManager calls (CanReboot, CanShutdown, CanSuspend) per open | |
| Notification shown+dismissed | 12,052 mallocs, 1,193 objects (148 StThemeNode, 25 CoglOffscreen) | |
| Workspace switch and back | 8,454 mallocs, 924 objects (24 StThemeNode, 14 CoglOffscreen), 484 paints, 6 frames | |
| Startup to leisure | 5,999 files opened on the main thread (+453 on others), 207 libraries, 250 D-Bus calls (90 AddMatch, 70 GetNameOwner, 24 StartServiceByName), 17 sync (4 Setenv, 4 UpdateActivationEnvironment, 7 sync proxies), 18,902 objects (1,346 StThemeNode, 66 CoglOffscreen), 1.21 M mallocs | paid once |

Counts with a tolerance (the baseline's `why` says each reason): the gmain poll's phase, futex contention in context switches, the minute's glyphs, and startup's frames before leisure (its Cogl objects and mallocs wobble about 1%). Next: subsystem passes in the plan's order, each cut lowering the baseline in its commit, each closed by a critic looking only for waste.

**Settled:** none yet.
