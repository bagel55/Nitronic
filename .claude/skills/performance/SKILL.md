---
name: performance
description: "Use when cutting waste in the shell, St or the compositor (wakeups, redraws, relayouts, allocations, D-Bus calls, file reads, processes, bytes loaded), when a change could add work at idle or per frame, and when adding or reading a performance check: the logic audit, the instruments that work in this container, and what only the owner's machine can measure."
---

# Zero waste

## What good looks like

Every piece of logic does exactly what it needs to, only when it needs to. That is the bar, not GNOME: GNOME Shell wastes a lot (it polls missing directories every 4 s, rebuilds the overview's workspace views on every open, allocates a throwaway theme node object on every style lookup), so matching its numbers is only the floor check `Scope.md` asks for. A shell at rest does nothing at all: no timer fires, no frame is drawn, no thread wakes, until an event the user can see the result of. In use, each frame touches only what changed, and nothing built for one open is thrown away and rebuilt for the next.

Measurements are the instrument that finds waste and proves a cut, and later the check that keeps it out. They are not the method. The method is reading the code, subsystem by subsystem, and asking of each handler, timer, idle, later, notify, relayout, redraw, cache, D-Bus call and allocation the eight questions below. The numbers say where to read first and whether a fix worked.

## The eight questions

Ask each of every piece of work the code schedules or does. The plan (`references/audit.md`) has grep patterns for each.

1. **Event-driven?** Nothing polls or ticks when a signal, a file monitor, a D-Bus property change or a timerfd at the exact next deadline could tell it. A repeating `g_timeout_add` is a finding until proved otherwise.
2. **Only when its output can change and someone can see it?** Hidden, unmapped, offscreen, locked, blanked and idle states do nothing: a handler that updates a closed menu's label, a clock nobody shows, a list in an unmapped overview is waste. Defer to map, or connect on show and disconnect on hide. Beware the inverse fault, a dirty flag cleared only by a render that no longer happens (COSMIC 1.4's panel spun in relayout checks while the screen was locked).
3. **Incremental?** A change to one item updates that item. `destroy_all_children` then rebuild, a full re-sort on one insert, a full restyle on one class change, are findings.
4. **Coalesced?** Many events within a frame produce one update: queue it (a `META_LATER_BEFORE_REDRAW`, a dirty flag read once in allocate), never update per event. Animate transforms (`translation-*`, `scale-*`), never `x`/`y`/`width`, which relayout every frame (gnome-shell !936, !926).
5. **Lazy?** Built on first use, not at startup: menus, dialogs, D-Bus proxies for services shown only in a menu, libraries for rare features. Where first use must be instant, build at leisure (`shell_global_run_at_leisure`), once.
6. **Freed or stopped when unused?** Timers stop when their UI closes, caches have a bound or an owner, monitors and proxies go away with what used them, helper processes exit.
7. **Done once?** Cached, with an invalidation that is exact (the theme context's node cache, the texture cache). Never recomputed per frame what changes per session.
8. **Cheapest correct way?** No `g_strdup_printf`, `g_object_get`, GValue boxing, CSS lookup, quark-from-string, hash table or list copy in allocate, paint, pick or per-event paths. `g_object_notify_by_pspec`, not by name. A property set to its current value does nothing and notifies nothing.

## Method

1. **Measure the state first** with the instruments below: idle (60 s after leisure), startup (to leisure), and each daily path (overview open/close, app grid, Alt+Tab, workspace switch, quick settings, notification) as a count per open. Rank by what the user pays: wakeups at idle cost battery all day; per-frame work costs smoothness; per-open rebuilds cost latency; startup costs once.
2. **Audit the subsystem** with the eight questions, starting where the numbers point (the plan's order). Read the GNOME original beside it (`git log --follow`; the JS in gitlab.gnome.org/GNOME/gnome-shell) for why the code is shaped as it is: some waste is a workaround for a real fault (deferred app grid build exists so the first Super+A is instant).
3. **Fix from first principles**, not by tuning: remove the timer rather than lengthen it; watch the parent that exists rather than poll a path that doesn't; keep the overview's views and update them rather than rebuild faster.
4. **Prove it** with the same count before and after, on the Nix build, and run the path the owner hits (testing skill): a cut that breaks a feature is worse than the waste.
5. **Keep the count as a check** (The waste check, below) so it can't creep back: the cut lowers the baseline in its commit.

## Instruments that work here

The container has no GPU (Mesa llvmpipe), but the kernel's tracepoints, uprobes and USDT probes work, and GLib is built with its USDT probes. All of these need root outside the Nix sandbox; they were run against the headless shell with a module that marks a window by calling exported functions bpftrace hooks, as the waste modules' `waste_begin` / `waste_end` do for `nix/tests/waste.bt`.

- **bpftrace + GLib's USDT probes** (`nix build nixpkgs#bpftrace`; run as root): `glib:main__after_dispatch` gives every main-loop dispatch with its GSource name (why the shell names its sources `[nitronic-shell] ...`); `gobject:object__new` with `gobject:type__new` gives objects created by type name; `gobject:signal__emit` with `signal__new` gives signal emissions by name. Start bpftrace before the shell so it sees types and signals register. This is the wakeup-attribution tool and replaces `GOBJECT_DEBUG=instance-count`, which does nothing here: nixpkgs' GLib is built without `G_ENABLE_DEBUG`, so `g_type_get_instance_count` returns 0.
- **perf** (`nixpkgs#perf`): software events and tracepoints only (no `cycles`). `perf stat --per-thread -e sched:sched_switch,sched:sched_wakeup,raw_syscalls:sys_enter,task-clock -p PID -- sleep 60` counts wakeups, syscalls and CPU per thread; `perf trace -s -p PID` summarises syscalls; `perf record -e cpu-clock -g` samples (frame pointers: the sanitized build has them).
- **bpftrace on syscalls** for paths: `tracepoint:syscalls:sys_enter_openat` / `_inotify_add_watch` with `str(args.filename)` (perf trace shows only pointers here).
- **uprobes on libc and GIO** for counts: `malloc`/`calloc` on the main thread (allocations per open), `g_dbus_connection_call_sync`/`g_dbus_proxy_new_for_bus_sync` (blocking calls, with interface and method names), `g_dbus_connection_call`/`g_dbus_proxy_call`.
- **The compositor's profiler**: `nitronic-shell --profile=FILE.syscap` writes a Sysprof capture of Cogl/Clutter trace marks from startup (frame clock dispatch, stage relayout, paint view, Meta::Later, events). With `CLUTTER_DEBUG=detailed-trace` it adds one mark per actor allocate and paint, named by actor. A 30-line reader against `libsysprof-capture-4.a` prints the marks (`references/tools/syscap-marks.c`); count allocates and paints between `Clutter::FrameClock::dispatch()` marks for per-frame work.
- **heaptrack** works (`heaptrack --record-only`, then `heaptrack_print`): temporary allocations and peak by call stack; it can attach to a running PID. valgrind's dhat and massif work but are far too slow for the shell under llvmpipe beyond a short path.
- **/proc**: `voluntary_ctxt_switches` per task, `smaps_rollup` (Pss_Anon is the shell's own heap plus llvmpipe's), fd count.
- **sysprof-cli** runs (`--no-sysprofd --use-trace-fd`) but its perf sampler fails here; GLib's `GSource.dispatch` marks need the GUI or the reader. The bpftrace route is simpler headless. On the owner's machine `sysprof-cli --gnome-shell` drives the compositor's `org.gnome.Sysprof3.Profiler` (unchecked against Nitronic).

### Pitfalls that cost a run

- Other sessions leave headless shells running in the container (twenty were up during this research). Target your own PID (the module writes `getpid ()` to a file, or a uprobe on the module's window function sets `@target`); `pgrep nitronic-shell` finds someone else's.
- strace inflates context switches by an order of magnitude: never count wakeups while it is attached.
- The automation harness enables the perf log, whose statistics timer fires every 5 s (`shell-perf-log.c`); an idle window turns it off (`shell_perf_log_set_enabled (..., FALSE)`, as `wasteIdle` does).
- Animations are inhibited headless, so an overview open is a few frames: per-open counts are stable, per-animation-frame counts need `st_settings_uninhibit_animations` and then depend on llvmpipe's speed.
- The bus marks' flush starts a GLib pool thread, which retires 30 s later, inside the window; `waste.py` leaves a pool thread's `rt_sigprocmask`, `madvise` and `exit` out of the idle syscalls. A window's begin mark writes its `openat` after the flush, so the harness's own gdbus and pool-spawner work stays outside.
- Tracing slows the shell enough to change some counts: with the kept blur, untraced runs create more `CoglPipeline` on several paths than traced ones do. Confirm an attribution with an untraced count.
- bpftrace's `exit()` is asynchronous: events right after the window closes (shutdown) leak into the counts. Close the window, then sleep a second in the module before returning.
- A crash at the shell's teardown that one run shows and the next doesn't (the helper's window gone or not before teardown) reproduces every time with a SIGTERM to your own shell while a test window is open, which is a logout's path: run it with `G_DEBUG=fatal-criticals` and `ulimit -c unlimited` (the core lands in the run's `home/`), then `gdb -batch -ex bt` from `nix build nixpkgs#gdb` on the wrapped binary and the core. Handlers that run while `meta_context_destroy` unmanages windows read the global, so it is released only after that.
- Startup's tail runs for 20 s and more (deferred work at 20 s, the app cache's 5 s rate limit, icon theme rescans every 2.5 s up to six times): an idle window must start 60 s after leisure.

## What is meaningful under llvmpipe

Counts are: dispatches, wakeups per thread, syscalls, objects created, signals emitted, allocations, actors allocated and painted per frame, frames drawn at idle, D-Bus calls, files opened, libraries mapped, fds. They don't depend on the renderer, so they are the checks. Times are not: frame times, FPS (`nan` headless), latency, and anything that scales with paint cost are llvmpipe's numbers, not a GPU's. RSS includes llvmpipe's buffers.

## The waste check

`nix build --no-link -L .#checks.x86_64-linux.waste` (`nix/tests/waste.nix`) holds the counts against `shell/tests/waste-baseline.json` and fails when one rose. Counts, never times, at the measured value, so new waste fails it. **A cut that lowers a count lowers the baseline in the same commit**: build `.#checks.x86_64-linux.waste.report` (the measurement alone; `--rebuild` to measure again), then `python3 nix/tests/waste.py baseline <report>/report.json shell/tests/waste-baseline.json`, which rewrites the counts and keeps the tolerances. A tolerance (the baseline's `tolerance`, glob → slack, with its reason under the same glob in `why`) is only for a count that is nondeterministic by nature; a count that wobbles otherwise is measuring something time-dependent: find it and take it out of the count.

The Nix sandbox has no root and no tracefs, so bpftrace and perf can't run there. The check counts from inside the shell instead (`nix/tests/waste-run.sh` runs three modules, each in its own headless shell, as the automation check does):

- `waste-counters.so` (`shell/tests/shell/waste-counters.c`), LD_PRELOADed: main-loop dispatches by thread and source name (it swaps each attached source's dispatch for a counting copy), GObjects by type, main-thread malloc and calloc, `clutter_actor_allocate` and `_paint` calls, synchronous D-Bus calls by interface and method, context switches per thread from `/proc`. Modules open and close windows with `waste_begin` / `waste_end`. GLib and GIO bind their own calls (`-Bsymbolic-functions`), so what they do inside themselves is missed: objects libgobject makes for itself, sources libglib attaches internally beyond the timeout/idle/child/fd adds the preload reimplements.
- `waste.py monitor`: a monitor on both buses records every method call with its caller's PID; the shell's own calls, windowed by its marks, are the D-Bus counts (async and sync alike, GIO's internal ones included).
- strace: from exec with `--seccomp-bpf` for files opened to leisure (the dynamic linker's searches included); attached for a second idle minute for syscalls per thread (ptrace stops inflate context switches, so never in the same minute).

The scenarios: `wasteIdle` (perf log's statistics timer off, 60 s rest after leisure, then a 60 s window in the overview a headless session starts in, `idle-overview`; then the overview hidden and one test window open, which the check keeps past the helper's 30 s idle timeout with `NITRONIC_SHELL_PERF_HELPER_IDLE_TIMEOUT`, and a 60 s window on that desktop, `idle`, the one the owner rests on), `wasteStartup` (exec to leisure), `wastePaths` (overview, app grid, Alt+Tab, workspace switch, quick settings, notification; each once to warm up, then once in its window). `nix run .#waste-report` (root, outside the sandbox) runs the same with `nix/tests/waste.bt` attached: every dispatch through GLib's USDT probes, signals by name, GIO's internal D-Bus calls, files by path, windowed on the preload's functions so other sessions' shells don't leak in. Out of CI like the automation check.

## What only the owner's machine shows

Real frame timings, dropped frames and GPU time; vblank-driven frame clocks per monitor; KMS cursor planes and direct scanout; power and package C-states (powertop, RAPL); wakeups the GPU driver causes; memory with textures in VRAM; the real `XDG_DATA_DIRS`, installed apps and icon themes (the inotify missing-path poll scales with them); real services on the buses (the mocks answer differently); an hour of use. Ask for `sysprof-cli --gnome-shell` captures or `perf stat` runs there only for these.

## Lessons

- Startup opens about 6,000 files on the shell's main thread before leisure in the waste check (fresh home, so fontconfig builds its cache): about 1,300 are icon lookups probing the hicolor and Adwaita theme directories, 630 libwacom's whole tablet database, and most of the rest the dynamic linker searching Nix RUNPATHs for the 207 libraries mapped by leisure (GTK 4, GStreamer, libsoup, CUPS among them).
- GLib polls every monitored path that doesn't exist every 4 s, forever, on its worker thread (`gio/inotify/inotify-missing.c`, `SCAN_MISSING_TIME 4`): monitor only what exists, or its nearest existing parent. `ShellAppCache` monitored `desktop-directories` under every XDG data dir (most lack it on NixOS); it now monitors only those that exist. nixpkgs' GLib (`glib-appinfo-watch.patch`) also watches four Nix profile folders unconditionally as soon as anything lists app infos (`/nix/var/nix/profiles`, `.../per-user/$USER`, `~/.local/state/nix/profiles`, `/etc/profiles/per-user`); the NixOS module makes them all, and the waste check runs in a mount namespace that has them (`waste.nix`). This container lacks them, so a shell run here outside the check still shows `gmain` waking 15 times a minute.
- A small damage draws only what's over it when three things hold: the redraw clip stays small, every ancestor culls, and nothing between paints offscreen. An offscreen-redirected ancestor (`CLUTTER_OFFSCREEN_REDIRECT_ALWAYS`, ClutterOffscreenEffect) repaints its whole subtree into its texture on any change inside, without culling (`clutter_paint_context_is_drawing_off_stage`); keep `ALWAYS` for things that move or fade as a whole far more often than their content changes, and `AUTOMATIC_FOR_OPACITY` otherwise. A blur that samples the framebuffer must widen damage from beneath it to its whole region plus the sampling margin, since the pixels beside a small damage are last frame's composited result; `MetaBackdropEffect` keeps the last blur it drew whole (`meta_background_blur_keep_result`) and widens only for damage from outside its actor (the stage views note which damage owner each redraw clip came from, `clutter_actor_set_damage_owner`), so the bar's clock tick redraws only the label over the kept blur. Client background blur still widens for all damage. `CLUTTER_DEBUG=detailed-trace` marks (`references/tools/syscap-marks.c`) show the paint tree with the redraw clip in `redraw_view_primary`'s message; the waste check's `actors_painted` and `actors_drawn` count it.
- Allocation stacks on a window: `references/tools/mstack.c` (an LD_PRELOAD recording `backtrace ()` for main-thread allocations between `waste_begin` and `waste_end`, ahead of `waste-counters.so`) with `mstack-sym.py` (`addr2line` against the compositor's and shell's `debug` outputs by build ID) attributes every allocation of a frame in seconds; heaptrack can't window.
- A glyph the label hasn't drawn yet is rasterized and uploaded in the frame that first shows it, so which minute a count runs over changed its mallocs; the clock readies its digits and both halves of the day once per font and format (`clutter_text_ensure_glyphs`), which makes the idle tick's count exact.
- Time on screen goes through `ShellWallClock` (`shell-wall-clock.c`): one time zone watch for the shell, one timerfd on the wall clock armed for the next displayed minute only while a following actor is mapped and the shield's curtain isn't up, cancelled on clock jumps. Follow the label's actor (`shell_wall_clock_follow`) rather than make a timer; listen to `timezone-changed` for time zone alone. GNOME's `GnomeWallClock` re-arms every minute whatever is listening and carries its own settings and file monitor per instance.
- With `TZ` unset, `g_date_time_new_now_local ()` re-resolves the zone's name on every call (`zone_identifier_unix`: a readlink of `/etc/localtime`, a file read on some systems) to see whether its cached zone is stale: in a per-tick or per-frame path, use `shell_wall_clock_get_timezone ()` with `g_date_time_new_now ()`.
- Each overview open-close cycle creates about 480 `StThemeNode` objects that the theme context's cache then discards (`st_widget_get_theme_node` builds a full node to use as the lookup key), 4 workspace views with their backgrounds, and about 24 offscreen framebuffers, and makes about 17,000 allocations on the main thread (the waste check's `overview` counts).

## References

How GNOME measured and fixed it:
- Christian Hergert, "How to use Sysprof to…" (2020): speedtrack finds main-loop stalls (one 22 ms `g_main_context_iteration` found), memprof found avoidable transform allocations in Clutter, frame pointers and `-fno-omit-frame-pointer`. https://blogs.gnome.org/chergert/?p=8843
- Hergert, "Keeping your fast code fast": LD_PRELOAD allocation tracker, `iobt` for blocking I/O on the compositor thread (GLib issue 2052). https://blogs.gnome.org/chergert/?p=8801
- Hergert, "How to use Sysprof (again)" (2023): `sysprof-cli --session-bus --gnome-shell capture.syscap`. https://blogs.gnome.org/chergert/2023/07/
- Daniel van Vugt, "Boosting the Real Time Performance of Gnome Shell 3.34": blocking ("cold spots") over hot spots; geometric picking (mutter !189); frame scheduling (!520, !281, !363). https://discourse.ubuntu.com/t/boosting-the-real-time-performance-of-gnome-shell-3-34-in-ubuntu-19-10/13095
- van Vugt, "GNOME Shell Performance Improvements in Ubuntu 20.04": translation instead of x/y to avoid relayouts (gnome-shell !936, !926), no JS on pointer motion (!925), wallpaper over-resolution (mutter !1004). https://discourse.ubuntu.com/t/gnome-shell-performance-improvements-in-ubuntu-20-04/15972
- Georges Stavracas, "The Art of (Not) Painting Pixels" and the shell-dev blog: regional damage (mutter !867, up to 44% less frame submit time), culling (!1326, !1334, !1335), clip frusta (!1489), skipping unchanged allocations (!1247), pick culling (!1520). https://blogs.gnome.org/shell-dev/author/feaneron/
- "Splitting up the Frame Clock" (mutter !1285): one frame clock per CRTC. https://blogs.gnome.org/shell-dev/2020/07/02/splitting-up-the-frame-clock/
- GNOME wiki, Initiatives/GnomePerformance/Sleep: the desktop should be completely idle without the user; `g_timeout_add_seconds` to batch; past offenders (cursor blink timers when unfocused, clocks ticking each second). https://wiki.gnome.org/Initiatives/GnomePerformance/Sleep
- St theme node history: `::style-changed` only on real changes, scroll-view's superfluous style-changed (gnome-shell !953), stylesheet changes invalidating cached nodes (!1218, !1223).

Other desktops:
- KWin's `RenderLoop` (src/core/renderloop.cpp): frames are scheduled only by `scheduleRepaint(item)`, starting at the predicted render time before the deadline (render journal plus safety margin); `KWIN_LOG_PERFORMANCE_DATA=1` writes a per-output CSV of target and actual pageflip, wakeup and render times. https://invent.kde.org/plasma/kwin/-/blob/master/src/core/renderloop.cpp
- emersion, "Intro to damage tracking" (wlroots): render nothing when nothing is damaged. https://emersion.fr/blog/2019/intro-to-damage-tracking
- COSMIC 1.4's locked-screen panel relayout loop (dirty flag cleared only in render callbacks), fixed in 1.5 (secondary source: byteiota, Phoronix). Unchecked against cosmic-comp's source.

Specs and code:
- GLib USDT probes: `glib/glib_probes.d`, `gobject/gobject_probes.d`; `main__after_dispatch(name, source, dispatch, need_destroy)`, `type__new(name, parent, gtype)`, `signal__new(id, name, gtype)`, `object__new(object, gtype)`.
- gnome-desktop `libgnome-desktop/gnome-wall-clock.c`: `update_clock` re-arms a datetime source each minute (each second with seconds) unconditionally; each instance monitors `/etc/localtime` and holds `org.gnome.desktop.interface` settings.
- GLib inotify missing-file poll: `gio/inotify/inotify-missing.c` (`SCAN_MISSING_TIME 4`).
- `g_type_get_instance_count` needs `G_ENABLE_DEBUG`: `gobject/gtype.c`.
- Compositor: `--profile` (`compositor/src/core/meta-context-main.c`), `CLUTTER_DEBUG` keys incl. `detailed-trace`, `frame-timings`, `layout` and `CLUTTER_PAINT` keys incl. `redraws`, `damage-region`, `disable-clipped-redraws`, `continuous-redraw` (`clutter/clutter/clutter-context.c`), `MUTTER_DEBUG` / `MUTTER_DEBUG_PAINT` (`src/core/util.c`), the D-Bus profiler (`src/core/meta-profiler.c`).
