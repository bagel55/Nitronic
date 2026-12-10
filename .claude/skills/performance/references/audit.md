# Zero waste: the plan for Nitronic's shell

## The frame

The target is first principles, not GNOME: every piece of logic does exactly what it needs to and only exactly when it needs to. GNOME, KDE and COSMIC are where the tools and techniques come from; GNOME's numbers are only the floor check (`Scope.md`), and GNOME wastes a lot. The work is a **logic audit**, run subsystem by subsystem over `shell/src` and `shell/src/st` (then the compositor parts the shell drives), asking of every handler, timer, idle, later, property notify, relayout, redraw, cache, D-Bus call and allocation:

1. Event-driven, not polled or periodic?
2. Runs only when its output can change and someone can see it (hidden, offscreen, unmapped, locked, idle do nothing)?
3. Recomputes only what changed?
4. Coalesced (one update per frame, not per event)?
5. Lazy (built on first use, not at startup)?
6. Freed or stopped when unused?
7. Done once (cached, with exact invalidation)?
8. The cheapest correct way (no formatting, lookups, allocations in hot paths)?

Measurements are the instrument that finds and proves cuts, and they become the regression checks. Everything measured below was run in this container on `/nix/store/8kncx5ckzcy59dmsi3qyhfddcxi4pjf3-nitronic-shell-51.1` (the newest shell build in the store on 2026-12-03, a few commits behind main), headless, 1280x720, llvmpipe.

## What the first measurements found (ranked by what the user pays)

1. **GLib polls missing directories every 4 s, forever** (idle, battery). GLib's worker thread `gmain` dispatched 15 times a minute at idle and used more CPU (22 ms/min) than the main thread (13 ms/min). Cause: `shell-app-cache.c` (`monitor_desktop_directories_for_data_dir`, kept from GNOME) calls `g_file_monitor_directory` on `<dir>/desktop-directories` for every XDG data dir; on NixOS almost none exist, and GLib's inotify backend re-tries every missing path every 4 s (`gio/inotify/inotify-missing.c`, `SCAN_MISSING_TIME 4`): 19 failed `inotify_add_watch` per poll here, plus stats. Others on the same list: `~/.local/state/nix/profiles`, `/etc/profiles/per-user` (GLib's own app-info monitoring, unchecked which caller), `~/.config/ibus/bus` (libibus). Fix shape: watch only existing dirs, and watch the nearest existing parent for creation where it matters; check whether `GAppInfoMonitor` already covers what `desktop-directories` needs. On the owner's machine the count scales with their `XDG_DATA_DIRS`.
2. **The overview rebuilds itself on every open** (latency, allocations). Per open-close cycle (after a warm-up open; animations inhibited, so 3 frames): 4 `ShellWorkspace` + 4 `ShellWorkspaceThumbnail` + 4 `ShellBackgroundManager`/`MetaBackgroundActor` created; ~28 `CoglOffscreen` FBOs and ~32 GL textures created; ~105 destroy signals; ~120 ATK state/relation sets; ~14,800 malloc/calloc on the main thread; 4 "background manager loaded" idles. GNOME does the same (WorkspacesDisplay builds views on show). First principles: keep the views, update them on window/workspace changes, unmap when hidden, and keep offscreen buffers for effects only while the effect is active.
3. **Every style lookup allocated a throwaway GObject** (done: `_st_theme_context_get_node` looks nodes up from the widget's strings; what remains is the restyles themselves, ~460 lookups per overview cycle). `st_widget_get_theme_node` (`st/st-widget.c`) builds a full `StThemeNode` with `st_theme_node_new` and a `g_strconcat`'d pseudo-class string as the key for `st_theme_context_intern_node`, then unrefs it on a cache hit: ~340 `StThemeNode` objects and ~215 `style-changed` emissions per overview cycle. Fix shape: a stack key (parent node, type, name, class, pseudo-class, inline style) hashed and compared without constructing a node. Also check `st_widget_style_changed_internal`: it notifies the whole subtree even when the widget's interned node is unchanged.
4. **Startup opens ~3,450 files on the main thread before leisure** (startup; partly done: libwacom loads on first use, the icon cache retries and the search providers' scans are gone, 3,992 opens left in the waste check, mostly the linker's library searches and icon dir listings; see the brief's Settled). 630 are libwacom `.tablet` files (the whole tablet database, loaded synchronously); most others are the dynamic linker probing Nix RUNPATHs for 181 shared libraries (128 MB of mapped library files: GTK 4, GStreamer x8, libsoup, CUPS, PulseAudio, libnma-gtk4, gcr, geoclue, gweather, ibus, NM, secret). Questions: which libraries can move behind `dlopen` on first use or into the helper processes; whether libwacom can load lazily (on first tablet) or per-device; prelinking RUNPATH order. GNOME pays the same, so this is beyond the floor.
5. **Synchronous D-Bus on the main thread at startup** (partly done: the three SessionManager proxies are gone; Accounts, ColorManager and PolicyKit are inside libraries, Setenv and UpdateActivationEnvironment feed the EI portal choice): `org.gnome.SessionManager.Setenv` and `org.freedesktop.DBus.UpdateActivationEnvironment` (several each), `ListActivatableNames`, `RequestName`, `Properties.Get`, `org.a11y.Bus.GetAddress`, plus sync proxy creation for SessionManager, PolicyKit1 Authority and ColorManager. Each blocks the first frame. (Counts in this run were doubled by a second shell that exec'd at the same time; read them as "several", unchecked exact numbers.) ~94 async `GetNameOwner` and ~48 `StartServiceByName`: check each proxy uses `DO_NOT_AUTO_START` unless it must start the service, and that a service only shown in a menu gets its proxy on first open.
6. **Steady idle is close to quiet on the main thread**: 18 context switches/min, of which 12 are the automation harness's own perf-statistics timer (5 s) and 1 its sleep; ~5 others, including 3 unnamed main-thread dispatches a minute, very likely the minute ticks of the `GnomeWallClock`s: each one (gnome-desktop `gnome-wall-clock.c`) re-arms a datetime source every minute (every second with seconds shown), formats its string, and holds its own GSettings and a file monitor on `/etc/localtime`, whether or not anyone reads `clock`. The shell makes one for the panel's date menu (visible, legitimate), one for world clocks (ticks with the menu closed and no world clocks set), one per `ShellBackground` only to hear `notify::timezone` (`shell-background.c:1018`; backgrounds are recreated per overview open), and one in the unlock dialog. The waste check confirms the 3 unnamed dispatches come from libgnome-desktop (its dispatch function's library), and that the minute tick draws one frame a minute at idle (the panel clock's label); its llvmpipe threads wake ~15 times a minute each. Target: zero main-thread wakeups a minute except the clock's minute tick while the clock is visible.
7. **Startup tail work**: the 20 s deferred work builds the app grid (folder views, icon grids) at leisure; then `installed-changed` triggers `rescan_icon_theme`, which polls every 2.5 s up to six times (`shell-app-system.c`, `RESCAN_TIMEOUT_MS`, `MAX_RESCAN_RETRIES`) with 720 failed `newfstatat` in that minute; and the app grid's folders were rebuilt (4 `ShellFolderView`, ~500 destroy signals) inside the minute after leisure. Done: it was the shell making `~/.config` in the check's empty home, which GLib's app info monitor reads as apps changed (the check's home now has one, as every home does), and the app system's init started the rescan poll with nothing changed (no longer). A real app change still polls six times; incremental folder updates remain.

## Audit order (per subsystem)

Ordered by where waste costs the user most and by the measurements above. For each, run all eight questions with the patterns below, read GNOME's JS for why, measure before/after.

1. **App cache, app system, app grid, folders** (`shell-app-cache.c`, `shell-app-system.c`, `shell-app-display.c`, `shell-app-favorites.c`, `shell-app-usage.c`, `shell-deferred-work.c`): directory monitors, icon-theme rescan polling, `installed-changed` fan-out (6 listeners: app display, favorites, app menu, dash, date menu x2), full redisplay vs incremental, usage save timers.
2. **St core** (`st/st-widget.c`, `st-theme-node*.c`, `st-theme-context.c`, `st-texture-cache.c`, `st-label.c`, `st-icon.c`, `st-viewport.c`, `st-scroll-view.c`, `st-bin.c`, `st-box-layout.c`): theme node construction, subtree style propagation, `style-changed` emissions, pseudo-class churn on hover, texture and icon cache keys and lifetimes, pick and allocate paths.
3. **Overview, workspaces, thumbnails, window previews, backgrounds** (`shell-overview*.c`, `shell-workspace*.c`, `shell-window-preview.c`, `shell-background*.c`, `shell-blur-effect.c`): rebuild per open, offscreen FBOs, background manager loads, relayout cascades, idle-hide timers on previews.
4. **Panel and status indicators** (`shell-panel*.c`, `shell-status-indicators.c`, `shell-date-menu.c`, clock, `shell-quick-settings.c`, `shell-network-*.c`, `shell-bluetooth.c`, `shell-volume.c`, power, `shell-tray-*.c`): what updates while menus are closed; the clocks (`GnomeWallClock` in the date menu button, world clocks, every `ShellBackground` for timezone alone, the unlock dialog; all tick each minute whether shown or not; timezone changes can come from one shared source); proxies created at startup for menu-only services; property handlers that rebuild items.
5. **Message tray, notifications, calendar** (`shell-message-*.c`, `shell-calendar*.c`, calendar server): per-notification work, timers per banner, calendar range refreshes.
6. **Window manager glue and layout** (`shell-window-manager.c`, `shell-layout-manager.c`, `shell-tiling-manager.c`, `shell-window-tracker.c`, `shell-global.c`): per-window signal handlers, focus and stack changes, `notify::allocation`/position handlers, struts and work-area recomputes, drag tick timers.
7. **Startup and session** (`shell-main.c`, `main.c`, session mode, `shell-input-sources.c`, keyboard, a11y, screen shield): sync D-Bus, eager construction, preload timers (`PRELOAD_ENGINES_DELAY_TIME`), libraries linked.
8. **Popups and dialogs** (switcher, OSD, end-session, polkit, run dialog, screenshot UI, keyring, login dialog): built at startup vs on first use; tick timers (end-session 1 s, permission dialogs 1 s, login 33 ms indicator) stopped when hidden.
9. **Helpers** (`dbus-services/`, portal helper, perf helper, hotplug sniffer, calendar server): process lifetime, idle exit, libraries.
10. **Compositor paths the shell triggers** (Clutter relayout propagation, `clutter_actor_queue_redraw` regions, cursor updates, frame clock wakeups): only after the shell's own waste is out.

## Patterns for each question

Run from `shell/src`. A hit is a lead, not a fault: read it and decide.

1. **Polled/periodic**
   - `rg -n 'g_timeout_add(_seconds)?(_full)? ?\(' --glob '*.c' | rg -v _once` (64 + 21 timeouts; the non-`_once` ones repeat unless their callback returns `G_SOURCE_REMOVE`), then `rg -n -B30 'G_SOURCE_CONTINUE|return TRUE;' ` inside timeout callbacks (27 `G_SOURCE_CONTINUE`).
   - Known repeating: `shell-app-system.c` icon rescan 2.5 s, `shell-network-toggles.c` scan poll 1.5 s and `WIFI_SCAN_FREQUENCY` (open menu only), `shell-system-dialogs.c` `check_alive`, `shell-tiling-manager.c` drag tick, `shell-panel-indicators.c` 1 s recording tick, `shell-break-dispatcher.c` 1 s countdown, `shell-end-session-dialog.c` 1 s, `shell-permission-dialogs.c` 1 s, login/auth 33 ms ticks, `shell-perf-log.c` 5 s (automation only).
   - Monitors on paths that may not exist: `rg -n 'g_file_monitor' ` (5) and anything built from `g_get_system_data_dirs`.
   - D-Bus property polling: `rg -n 'Get\"|\"GetAll\"|call_sync' ` inside timeouts.
2. **Runs when nobody can see it**
   - Handlers on global objects that touch actors: `rg -n 'g_signal_connect(_object)? \((shell_global|display|settings|self->settings|.*_get_default \(\)),'` then check the handler for `clutter_actor_is_mapped`/menu-open guards.
   - GSettings `"changed"` without a detail (18) wake on every key of the schema: `rg -n '"changed"' | rg -i settings`.
   - Clocks: `rg -n 'gnome_wall_clock_new|GNOME_TYPE_WALL_CLOCK'` (4 sites); each should exist only while its label is visible, and nothing should make one just for `notify::timezone`.
   - `"notify::allocation"` (5), `"notify::(x|y|position|size|width|height)"` (14): per-frame during animations.
   - Hidden menus: handlers in `shell-*-menu*.c`, `shell-quick-settings.c`, `shell-network-*.c` updating labels while `!menu->is_open`.
   - Locked/blanked: `rg -n 'screen_shield|is_locked|session_mode.*updated'` and check what keeps running under the lock.
3. **Rebuild instead of update**: `rg -n 'destroy_all_children|remove_all_children'` (20), `rg -n 'redisplay|rebuild|_reload|refresh_all|update_all'`, `items-changed` handlers that clear and refill, `g_list_sort|g_ptr_array_sort|g_sequence_sort` on single-item changes.
4. **Not coalesced**: `clutter_actor_queue_relayout` (44) and `clutter_layout_manager_layout_changed` called from per-event handlers; `st_widget_add_style_class_name|remove_style_class_name|add_style_pseudo_class|remove_style_pseudo_class` (199) in loops or motion handlers; `g_object_notify` inside loops; animations of `"x"|"y"|"width"|"height"|"position"|"size"` in `st_ease|shell_ease|clutter_actor_add_transition` (transforms instead).
5. **Eager, not lazy**: constructors called from `shell-main.c`/`*_init` for UI shown on demand; `g_dbus_proxy_new_for_bus` (4 sync) at init for menu-only services; `g_settings_new` (83, many per-instance instead of shared); libraries in `ldd .nitronic-shell-wrapped` used by one rare feature.
6. **Not freed or stopped**: timeouts whose id isn't cleared in `dispose` (`rg -n '_id = g_timeout_add' ` vs `g_clear_handle_id`); caches (`g_hash_table_insert` in `*cache*`, texture cache, icon cache) with no eviction; proxies and monitors held after the UI closes; helper processes without idle exit.
7. **Not done once**: `st_theme_node_lookup_*` (112) outside `style_changed`; `g_settings_get_*` (210) in allocate/paint/per-event code instead of cached on `changed::key`; `g_get_real_time|g_date_time_new_now` (32) per frame; pango layouts recreated (`pango_layout_new`).
8. **Expensive hot paths**: inside `*_allocate`, `*_paint*`, `*_pick`, `*_get_preferred_*`, motion/scroll handlers: `g_strdup_printf|g_strconcat|g_object_get \(|g_settings_get_|g_hash_table_new|g_ptr_array_new|g_list_copy|clutter_actor_get_children|st_theme_node_lookup|g_quark_from_string`. Found: `shell_message_view_allocate` (four `g_object_get` per allocate), `app_popup_allocate` (CSS lookup per allocate), `st_viewport_pick` (`g_object_get "allocation"` boxed copy per pick, i.e. per pointer motion). Also `g_object_notify (` by name (32) vs by pspec; setters that notify when the value is unchanged (`rg -n -A6 '^\w+_set_\w+ \(' | rg -L 'if \(.*==' `, read by hand).

An awk scan for (8) that respects GNU style function starts:
`awk 'FNR==1{f=0} /^[a-z_0-9]+_(allocate|paint|paint_node|get_preferred_width|get_preferred_height|pick) *\(/{f=1;n=$1} f&&/g_strdup_printf|g_strconcat|g_object_get \(|g_settings_get_|g_hash_table_new|g_ptr_array_new|g_list_copy|clutter_actor_get_children|st_theme_node_lookup|g_quark_from_string|pango_layout_new/{print FILENAME": "n": "$0} /^}/{f=0}' *.c st/*.c`

## Measurement commands (all run here)

Tools: `nix build --no-link --print-out-paths nixpkgs#{bpftrace,perf,heaptrack,sysprof,valgrind}` (all build; bpftrace and perf need root, which the container has outside the Nix sandbox). The waste check's modules and `nix run .#waste-report` (`nix/tests/waste.bt`) are the standing form of the idle, startup and per-path measurements below; `references/tools/syscap-marks.c` reads `--profile` captures.

- **Window marking**: a module calls exported functions around the measured section (`waste_begin` / `waste_end` in `waste-counters.so`); bpftrace uprobes them to set `@target` to the caller's PID, which avoids the stray shells other sessions leave running.
- **Idle**: `usdt:<glib>/libglib-2.0.so.0:glib:main__after_dispatch { @dispatch[tid == pid ? "main" : comm, str(arg0)] = count(); }`, `gobject:object__new` keyed by the name learned from `gobject:type__new` (`@tname[pid, arg2] = str(arg0)`), `gobject:signal__emit` keyed by `signal__new` names; `perf stat --per-thread -e sched:sched_switch,sched:sched_wakeup,raw_syscalls:sys_enter,task-clock -p PID -- sleep 60` and `perf trace -s -p PID` beside it.
- **Per open-close cycle**: the same probes plus `uprobe:<libc>:malloc /pid == @target && tid == pid/` and `calloc`, around one cycle after a warm-up.
- **Per frame**: add `-- --profile=$PWD/run/ov.syscap` and `CLUTTER_DEBUG=detailed-trace PASS=CLUTTER_DEBUG`; `syscap-marks ov.syscap` prints marks; count `Clutter::Actor::allocate()` and `paint()` (with actor names in the message) between `Clutter::FrameClock::dispatch()` marks. Whole run here: 22 frame dispatches, 601 allocates, 1,389 paints; `panelBox` was allocated in 14 of 18 painted frames (the panel shouldn't relayout when the overview opens: lead).
- **Startup**: uprobes on `g_dbus_connection_call_sync`, `g_dbus_proxy_call_sync`, `g_dbus_connection_call`, `g_dbus_proxy_new_for_bus(_sync)` (interface and method from the arguments), `sys_enter_openat` on main vs threads; `waste.bt` windows them from `waste_startup_begin`. Libraries: `ldd $S/bin/.nitronic-shell-wrapped | wc -l` (181).
- **Missing-path polls**: `bpftrace -e 'tracepoint:syscalls:sys_enter_inotify_add_watch /comm == "gmain"/ { @p[str(args.pathname)] = count(); }'`.
- **Memory**: `/proc/PID/smaps_rollup` (Rss 215 MB, Pss_Anon ~101 MB headless at idle, llvmpipe included), heaptrack attach (`heaptrack -p PID`, `--record-only`) across N cycles for growth.
- **GNOME Shell beside it** (floor check, not run): `nix build nixpkgs#gnome-shell`, `gnome-shell --headless --virtual-monitor 1280x720` under the same private buses, with `waste.bt`'s probes pointed at its GLib; gnome-shell's own perf framework is `--automation-script` with its `perf/core.js` (unchecked in nixpkgs' build).

## Checks to keep (counts, thresholds at the measured value)

As automation modules plus bpftrace scripts in a new out-of-CI check (like `automation`; it needs root for bpftrace, so check whether the Nix sandbox allows BPF: unchecked, likely not, in which case the check runs as a script outside the sandbox like `sanitize.sh`). In-process alternatives that work inside the sandbox: count actors and `StThemeNode`s by walking the stage and the theme context's hash table from the module; count main-loop wakeups with a `GSource` poll-func wrapper (`g_main_context_set_poll_func` counting returns); count allocations with glibc's `mallinfo2` deltas (the existing `usedAfterOverview` metric uses this kind of number); count dispatches by name in-process with an `LD_PRELOAD`-free trick: the module can install `g_main_context_set_poll_func` and diff `g_main_context_query` results (unchecked).

1. `idle`: main-thread dispatches a minute by name (allow only the clock tick when the clock is visible), worker-thread wakeups (target 0 after fix 1), frames drawn (0).
2. `overviewCycle`: objects created by type, `StThemeNode` created, `style-changed`, `queue-relayout`, offscreen FBOs, main-thread mallocs per cycle; actors allocated per frame.
3. `startup`: sync D-Bus calls on the main thread (target 0), files opened on the main thread, libraries mapped.
4. `growth`: anonymous Pss after 20 cycles minus after 1 (target 0 beyond noise; measure noise first).
Others as each subsystem's audit lands: app grid open, Alt+Tab, quick settings, notification banner, workspace switch.

## What only the owner's machine can measure

Frame times and dropped frames on a real GPU and refresh rate; GPU render time; multi-monitor frame clocks; KMS cursor plane and direct scanout behaviour; power (powertop wakeups/s, RAPL energy via `sysprof-cli --rapl`), package C-states; GPU driver wakeups; VRAM vs RAM; the real `XDG_DATA_DIRS` length (scales finding 1), installed apps and icon themes (scales the app grid work), real NetworkManager/UPower/BlueZ/PipeWire traffic; an hour of real use for memory growth. Ask only for those, with a ready command (e.g. `perf stat --per-thread -e sched:sched_switch -p $(pgrep -f .nitronic-shell-wrapped) -- sleep 60` at idle, or `sysprof-cli --gnome-shell --session-bus idle.syscap`, unchecked against Nitronic's bus names).

## Concept log

```
glib-usdt-probes: GLib/GObject USDT probes (main__after_dispatch, object__new, type__new, signal__emit) give wakeups by GSource name and objects/signals by type headless via bpftrace | glib/glib_probes.d, gobject/gobject_probes.d; bpftrace -l 'usdt:<glib>/lib/libglib-2.0.so.0:*' | learned 2026-12-03 | stale when nixpkgs builds GLib without dtrace probes or the container loses tracefs/BPF
instance-count-off: GOBJECT_DEBUG=instance-count returns 0 with nixpkgs GLib (no G_ENABLE_DEBUG) | gobject/gtype.c g_type_get_instance_count | learned 2026-12-03 | stale when GLib is built with glib_debug enabled
inotify-missing-poll: GLib re-tries each monitored missing path every 4 s forever; ShellAppCache monitors <datadir>/desktop-directories for every XDG data dir | gio/inotify/inotify-missing.c; shell/src/shell-app-cache.c | learned 2026-12-03 | stale when either changes
compositor-profile: nitronic-shell --profile=F.syscap records Cogl/Clutter marks from startup; CLUTTER_DEBUG=detailed-trace adds per-actor allocate/paint marks; read with a libsysprof-capture reader | compositor/src/core/meta-context-main.c, clutter-actor.c | learned 2026-12-03 | stale when the profiler option or HAVE_PROFILER changes
container-perf: perf has software events and tracepoints only (no cycles); bpftrace works as root, but not in the Nix sandbox (no root, no tracefs; strace works there); heaptrack works; sysprof-cli's sampler fails | try perf stat -e cycles true | learned 2026-12-03 | stale when the container's kernel or permissions change
stray-shells: other sessions leave headless shells running; target your own pid | pgrep -af nitronic-shell | learned 2026-12-03 | stale never (habit)
theme-node-throwaway: st_widget_get_theme_node built a full StThemeNode as the cache key and dropped it on a hit; now looked up by the widget's strings, a node made only on a miss | shell/src/st/st-widget.c, st-theme-context.c | learned 2026-12-03, fixed 2026-12-10 | stale when St's lookup changes
overview-rebuild: each overview open built workspace views, thumbnails, backgrounds, window previews and ~28 offscreen FBOs anew; views, thumbnails and previews are now kept, thumbnail clones still rebuilt | waste check `overview` objects; shell-workspace*.c, shell-window-preview.c | learned 2026-12-03, views kept 2026-12-10, previews kept 2026-12-10 | stale when thumbnail clones are kept
kwin-renderloop: KWin schedules frames only on item repaint requests, predicted render time + safety margin; KWIN_LOG_PERFORMANCE_DATA=1 writes per-output CSV | kwin src/core/renderloop.cpp | learned 2026-12-03 | stale when KWin rewrites RenderLoop
```

## Tools reference: the syscap mark reader

```c
/* syscap-marks FILE: prints each mark in a Sysprof capture as "time_ns duration_ns pid group\tname\tmessage". */
#include <stdio.h>
#include <sysprof-capture.h>
int main (int argc, char **argv)
{
  SysprofCaptureReader *r = sysprof_capture_reader_new (argv[1]);
  SysprofCaptureFrameType type;
  if (!r) return 1;
  while (sysprof_capture_reader_peek_type (r, &type))
    if (type == SYSPROF_CAPTURE_FRAME_MARK)
      { const SysprofCaptureMark *m = sysprof_capture_reader_read_mark (r); if (!m) break;
        printf ("%lld %lld %d %s\t%s\t%s\n", (long long) m->frame.time, (long long) m->duration, m->frame.pid, m->group, m->name, m->message); }
    else if (!sysprof_capture_reader_skip (r)) break;
  return 0;
}
```
Build inside `nix develop` (the host gcc links against an older glibc): `gcc -O2 -o syscap-marks syscap-marks.c -I<libsysprof-capture>/include/sysprof-6 <libsysprof-capture>/lib/libsysprof-capture-4.a -lpthread`.
