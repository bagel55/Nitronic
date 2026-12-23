#!/usr/bin/env python3
# The waste check's tools (nix/tests/waste.nix):
#   waste.py monitor LOG BUS=ADDRESS...  records every method call on the buses, with the
#                                        caller's PID, and the shell's window marks
#   waste.py report RUNS_DIR OUT.json    merges the counters' windows, the bus logs and
#                                        the strace logs into one report
#   waste.py compare REPORT BASELINE     fails when a count rose above the baseline
#   waste.py baseline REPORT BASELINE    rewrites the baseline's counts from a report,
#                                        keeping its tolerances
import fnmatch
import json
import os
import re
import signal
import sys


def monitor(log_path, buses):
    import dbus
    import dbus.mainloop.glib
    from gi.repository import GLib

    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    log = open(log_path, "w", buffering=1)
    keep = []
    for spec in buses:
        name, address = spec.split("=", 1)
        resolver = dbus.bus.BusConnection(address)
        mon = dbus.bus.BusConnection(address)
        pids = {}

        def pid_of(sender, resolver=resolver, pids=pids):
            if sender not in pids:
                try:
                    pids[sender] = int(resolver.call_blocking(
                        "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                        "GetConnectionUnixProcessID", "s", (sender,)))
                except dbus.DBusException:
                    pids[sender] = None
            return pids[sender]

        def on_message(conn, msg, bus=name, pid_of=pid_of):
            kind = msg.get_type()
            if kind == 1:  # method call
                rec = {"bus": bus, "kind": "call", "pid": pid_of(msg.get_sender()),
                       "call": "%s.%s" % (msg.get_interface() or "?", msg.get_member())}
            elif kind == 4 and msg.get_interface() == "org.nitronic.Waste":
                rec = {"bus": bus, "kind": "mark", "pid": pid_of(msg.get_sender()),
                       "mark": str(msg.get_args_list()[0])}
            else:
                return
            log.write(json.dumps(rec) + "\n")

        mon.add_message_filter(on_message)
        mon.call_blocking("org.freedesktop.DBus", "/org/freedesktop/DBus",
                          "org.freedesktop.DBus.Monitoring", "BecomeMonitor", "asu", ([], 0))
        keep += [resolver, mon]

    loop = GLib.MainLoop()
    GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGTERM, loop.quit)
    open(log_path + ".ready", "w").close()
    loop.run()


def bus_windows(log_path, startup=False):
    """Method calls the shell made in each window, by interface.method: the
    startup window runs from the shell's first call to its startup-end mark."""
    recs = [json.loads(l) for l in open(log_path)]
    shell = {r["pid"] for r in recs if r["kind"] == "mark"}
    windows, open_windows = {}, set()
    seen_start = False
    for r in recs:
        if r["pid"] not in shell:
            continue
        if r["kind"] == "mark":
            m = r["mark"]
            # each mark arrives once per bus
            if m.endswith("-begin"):
                open_windows.add(m[:-6])
                windows.setdefault(m[:-6], {})
            elif m.endswith("-end"):
                open_windows.discard(m[:-4])
                windows.setdefault(m[:-4], {})
                if m == "startup-end":
                    seen_start = True
            continue
        targets = set(open_windows)
        if startup and not seen_start:
            targets.add("startup")
        for w in targets:
            calls = windows.setdefault(w, {})
            calls[r["call"]] = calls.get(r["call"], 0) + 1
    return windows


LINE = re.compile(r"^(\d+)(?:<([^>]*)>)? (.*)$")


def strace_lines(path):
    for line in open(path, errors="replace"):
        m = LINE.match(line.rstrip("\n"))
        if not m:
            continue
        tid, comm, rest = int(m.group(1)), m.group(2) or "?", m.group(3)
        if rest.startswith("<... ") or rest.startswith("+++") or rest.startswith("---"):
            continue
        yield tid, comm, rest


def startup_opens(path):
    """Files the shell's process opened from its exec to leisure, main thread
    apart from the others; the processes it spawns are left out."""
    tgid, shell, counts = {}, None, {"main": 0, "other threads": 0}
    for tid, comm, rest in strace_lines(path):
        if shell is None:
            shell = tid
            tgid[tid] = tid
        if "/waste-mark/startup-end" in rest:
            break
        m = re.match(r"(clone3?|fork|vfork)\(.*\) = (\d+)", rest)
        if m:
            tgid[int(m.group(2))] = tgid.get(tid) if "CLONE_THREAD" in rest else int(m.group(2))
            continue
        if tgid.get(tid) != shell:
            continue
        if rest.startswith("execve("):
            # the wrapper execs the shell: count from there
            counts = {"main": 0, "other threads": 0}
            continue
        if re.match(r"open(at2?)?\(", rest):
            counts["main" if tid == shell else "other threads"] += 1
    return counts


def thread_group(comm):
    """Numbered threads of one pool count together: llvmpipe's rasterizers
    (Mesa's software renderer; a GPU has none), GLib's pool threads."""
    return re.sub(r"-\d+$", "-N", comm) if re.match(r"(llvmpipe|pool)-\d+$", comm) else comm


def by_thread_group(counts):
    out = {}
    for comm, n in counts.items():
        out[thread_group(comm)] = out.get(thread_group(comm), 0) + n
    return out


def window_syscalls(path, name):
    counts, inside = {}, False
    for tid, comm, rest in strace_lines(path):
        if "/waste-mark/%s-begin" % name in rest:
            inside = True
            continue
        if "/waste-mark/%s-end" % name in rest:
            break
        # futex calls count lock contention between threads, which is timing
        if not inside or rest.startswith("futex("):
            continue
        comm = thread_group(comm)
        # A GLib pool thread retiring 30 s after its last job: the bus marks'
        # flush starts one, so it exits inside every window; its work would count
        if comm == "pool-N" and re.match(r"(rt_sigprocmask|madvise|exit)\(", rest):
            continue
        counts[comm] = counts.get(comm, 0) + 1
    return counts


def nest_dispatches(flat):
    out = {}
    for key, n in flat.items():
        thread, name = key.split("\t", 1)
        thread = thread_group(thread)
        # pointers in names (the frame clock's) differ per run
        name = re.sub(r"0x[0-9a-f]+", "0x...", name)
        names = out.setdefault(thread, {})
        names[name] = names.get(name, 0) + n
    return out


def object_summary(objects):
    return {"total": sum(objects.values()),
            "StThemeNode": objects.get("StThemeNode", 0),
            "CoglOffscreen": objects.get("CoglOffscreen", 0)}


def report(runs, out_path):
    rep = {}

    bus = bus_windows(os.path.join(runs, "wasteIdle/bus.jsonl"))
    # idle: the desktop with a window open; idle-overview: the overview a headless session starts in
    for name in ["idle", "idle-overview"]:
        w = json.load(open(os.path.join(runs, "wasteIdle/out/%s.json" % name)))
        rep[name] = {
            "frames": w["frames"],
            "dispatches": nest_dispatches(w["dispatches"]),
            "context_switches": by_thread_group(w["context_switches"]),
            "dbus_calls": bus.get(name, {}),
            "mallocs_main": w["mallocs_main"],
            "objects": w["objects"],
            "actors_allocated": w["allocate_calls"],
            "actors_painted": w["paint_calls"],
            "actors_drawn": w["draw_calls"],
            "styles_changed": w["styles_changed"],
        }
    rep["idle"]["syscalls"] = window_syscalls(os.path.join(runs, "wasteIdle/idle.strace"), "idle-syscalls")

    w = json.load(open(os.path.join(runs, "wasteStartup/out/startup.json")))
    bus = bus_windows(os.path.join(runs, "wasteStartup/bus.jsonl"), startup=True)
    rep["startup"] = {
        "files_opened": startup_opens(os.path.join(runs, "wasteStartup/startup.strace")),
        "libraries_mapped": w["libraries_mapped"],
        "dbus_calls": bus.get("startup", {}),
        "dbus_sync": w["dbus_sync"],
        "mallocs_main": w["mallocs_main"],
        "objects_summary": object_summary(w["objects"]),
        "objects": w["objects"],
    }

    bus = bus_windows(os.path.join(runs, "wastePaths/bus.jsonl"))
    for name in ["overview", "app-grid", "alt-tab", "workspace-switch", "quick-settings", "notification",
                 "favorite", "app-info-unchanged"]:
        w = json.load(open(os.path.join(runs, "wastePaths/out/%s.json" % name)))
        rep[name] = {
            "mallocs_main": w["mallocs_main"],
            "objects_summary": object_summary(w["objects"]),
            "objects": w["objects"],
            "actors_allocated": w["allocate_calls"],
            "actors_painted": w["paint_calls"],
            "actors_drawn": w["draw_calls"],
            "styles_changed": w["styles_changed"],
            "frames": w["frames"],
            "dbus_calls": bus.get(name, {}),
            "dbus_sync": w["dbus_sync"],
        }
    # A path with no frame to draw is wakeups: the main thread's are its cost
    # (GLib's monitor threads batch kernel events as they arrive)
    w = json.load(open(os.path.join(runs, "wastePaths/out/app-info-unchanged.json")))
    rep["app-info-unchanged"]["dispatches"] = nest_dispatches(
        {k: v for k, v in w["dispatches"].items() if k.startswith("main\t")})
    json.dump(rep, open(out_path, "w"), indent=1, sort_keys=True)


def flatten(tree, prefix=""):
    flat = {}
    for key, value in tree.items():
        path = prefix + "/" + key if prefix else key
        if isinstance(value, dict):
            flat.update(flatten(value, path))
        else:
            flat[path] = value
    return flat


def tolerance(base, key):
    return max([n for pat, n in base.get("tolerance", {}).items() if fnmatch.fnmatchcase(key, pat)],
               default=0)


def compare(report_path, baseline_path):
    counts = flatten(json.load(open(report_path)))
    base = json.load(open(baseline_path))
    rose, fell = [], []
    for key in sorted(set(counts) | set(base["counts"])):
        now, was, tol = counts.get(key, 0), base["counts"].get(key, 0), tolerance(base, key)
        if now > was + tol:
            rose.append("  %s: %d, baseline %d (tolerance %d)" % (key, now, was, tol))
        elif now < was - tol:
            fell.append("  %s: %d, baseline %d" % (key, now, was))
    if fell:
        print("Lower than the baseline (lower it in the same commit: waste.py baseline):")
        print("\n".join(fell))
    if rose:
        print("ROSE above the baseline:")
        print("\n".join(rose))
        return 1
    print("waste: no count rose above the baseline")
    return 0


def baseline(report_path, baseline_path):
    base = json.load(open(baseline_path)) if os.path.exists(baseline_path) else {"tolerance": {}}
    base["counts"] = {k: v for k, v in flatten(json.load(open(report_path))).items() if v}
    with open(baseline_path, "w") as f:
        json.dump(base, f, indent=1, sort_keys=True)
        f.write("\n")


if __name__ == "__main__":
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == "monitor":
        monitor(args[0], args[1:])
    elif cmd == "report":
        report(args[0], args[1])
    elif cmd == "compare":
        sys.exit(compare(args[0], args[1]))
    elif cmd == "baseline":
        baseline(args[0], args[1])
    else:
        sys.exit("unknown command " + cmd)
