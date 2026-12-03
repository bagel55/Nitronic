# Zero waste

**Goal:** every piece of logic in the shell (shell/src, St, the helpers) does exactly what it needs to, only exactly when it needs to: event-driven, nothing done while hidden, idle or locked that nobody sees, only what changed recomputed, updates coalesced, built lazily, freed when unused, the cheapest correct way. Not only the worst offenders: every wakeup, redraw, relayout, allocation, D-Bus call, file read, process and byte loaded earns its place.

**Why:** ROADMAP.md phase 1 → Zero waste. The bar is better than any desktop has done (CLAUDE.md); GNOME wastes plenty, so its numbers are only a floor check. Phase 2 doesn't start until this is done.

**What good looks like:** at rest the shell does nothing: no timer fires, no frame is drawn, no thread wakes. Each daily path (overview, app grid, Alt+Tab, workspace switch, quick settings, a notification) touches only what changed and rebuilds nothing it built before. Startup does only what the first frame needs. Each cut is proved by a count before and after (the performance skill: counts, not times, are what's meaningful under llvmpipe) and by running the path the owner hits; the counts become checks so waste can't creep back. Done when a fresh pass looking only for waste finds none worth more than a nit.

**Context:** `.claude/skills/performance/` holds the craft: the eight questions, the instruments that work in this container (bpftrace with GLib's USDT probes, perf software events, heaptrack, the compositor's `--profile` marks), pitfalls, and `references/audit.md`, the ranked plan with grep patterns per question and a subsystem order. The research found ten sources to start with (the plan's top): GLib polling missing `desktop-directories` every 4 s, wall clocks ticking unseen, the overview rebuilding its views every open, throwaway theme nodes per style lookup, ~3,450 file opens and sync D-Bus calls at startup, icon rescans, repeating timeouts, `g_object_get` and CSS lookups in allocate and pick, panel relayouts during the overview open.

**State:** skill and plan written; nothing cut yet. Next: a measurement pass that records the baseline counts (idle, startup, each daily path) as a check, then subsystem passes in the plan's order, each closed by a critic looking only for waste.

**Settled:** none yet.
