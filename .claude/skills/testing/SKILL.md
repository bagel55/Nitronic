---
name: testing
description: "Use when you need to see Nitronic work before the owner does: building a component, booting the shell headless, writing or running a C test module (--automation-module), screenshots of shell UI, the shell's meson tests, unit tests, and knowing what only the owner's machine can confirm."
---

# Seeing it work

The owner sees a change only after `update` on their machine, so a fault you didn't see reaches their daily desktop. Run the path they'll hit, on the build Nix makes, before you show anything. Tests are instruments for finding faults: they never end the work, and a report says what you saw work and what you couldn't try, never a count of passes.

## The ladder, cheapest first

0. **Conventions** (shell changes): `nix build .#checks.x86_64-linux.conventions` before pushing; seconds, no build (`.claude/rules/shell.md` says what it checks).
1. **Compile the piece** in the dev tree (`nix develop`, then meson/ninja in a scratch build dir). Fast; catches type and link errors. For the shell: `meson setup <scratch>/bt shell && ninja -C <scratch>/bt src/libshell-51.so`.
2. **Unit tests** (`shell/tests/unit-c/`, other components' `tests/`): pure C, run with `meson test -C <dir> <name>`. For shell changes, `nix build .#checks.x86_64-linux.unit-tests` before pushing: the shell built with tests on, running `meson test --suite unit` (desktop schemas on the schema path; a missing schema fails, never skips). Out of CI like conventions.
3. **The package build**: `nix build --no-link --print-out-paths .#nitronic-<name>` (the packaging skill covers inputs and logs). This is what the owner gets; a change that builds in the dev tree can still fail here (wrapping, install paths, missing files from `git add`).
4. **Headless boot**: `nix build --no-link .#checks.x86_64-linux.headless-boot`, the same check CI runs. It starts the shell with a virtual monitor, stops it with SIGTERM after 30 s, and fails on an unclean exit, a CRITICAL from any library, any Clutter or GObject warning, or a shell warning the empty session doesn't explain (its `expected` list), read over startup and shutdown; a new expected warning goes on that list with its cause.
5. **Automation check** (shell changes, before pushing): `nix build --no-link -L .#checks.x86_64-linux.automation` (`nix/tests/automation.nix`, about 5 minutes after the shell build). Each module in its `modules` list runs in its own headless shell, with fake NetworkManager (wired, Wi-Fi with access points) and UPower on the system bus (`nix/tests/system-mocks.py`) and the session's fonts and icon theme; the shell exits by itself when the module ends, through the same teardown as a logout. A module fails on its run failing, an unclean exit or signal, a shell that doesn't exit, or the same log faults as the boot check over the whole run. It prints `ok <module>` or `FAIL <module>` with the faults and the log's tail; with `--keep-failed` the logs stay in the build folder. Out of CI like conventions, so a flaky run never mails the owner. A new module goes on `shell/tests/shell/automation-modules`; the build and the check follow it.
6. **A test module** driving the shell: the shell loads a compiled C module with `--automation-module` and runs it after startup. This is how you see a feature behave: open the overview, call a D-Bus method, wait for a signal, take a screenshot, measure frames.
7. **Screenshots** for UI work: a module calls the shell's screenshot API and writes PNGs to `$OSD_TEST_OUT`; put them beside GNOME's at the same size and look. Light and dark, scale 1 and 2, the longest translated string you can find.

## Test modules

The API is `shell/src/shell-automation.h`. A module exports `nitronic_shell_test_run (GError **)`, and optionally `_init`, `_event` and `_finish`. Inside run, `shell_automation_wait_for`, `wait_signal`, `wait_leisure` and `sleep` iterate the main loop, so the shell keeps drawing while you wait. `examples/smoke.c` is a worked module: overview, `Eval` refusing, the notifications service forwarding Notify and Close, the screencast service answering with its named error.

Compile a module against the dev tree: `-shared -fPIC`, `-I shell/src -I shell/src/st -I <bt> -I <bt>/src -I <bt>/src/st`, plus `pkg-config --cflags` for `gio-2.0 json-glib-1.0 pango gdk-pixbuf-2.0 gtk4 libmutter-51 mutter-clutter-51 mutter-cogl-51 mutter-mtk-51`. Run it with `run-module.sh <shell store path> <module.so>`: private system and session buses, software GL, `G_DEBUG=fatal-criticals`, gdb if present; it prints the run's folder, whose `log` holds the output and a backtrace on a crash. Name extra variables the module reads in `PASS`.

The repo's own shell tests (`shell/tests/shell/*.c`) are modules too, listed once in `shell/tests/shell/automation-modules` (a name, then any shell options, e.g. multiMonitor's second `--virtual-monitor`): meson builds them into the package's `tests` output (`lib/nitronic-shell/tests`, with the list and `theme.css`), and the automation check and `sanitize.sh` read the list from there. `theme` is St's CSS test, run on the shell's own theme context. Monitor hotplug has no module: adding a monitor after startup needs mutter's test library, which no Nix build has. `shell/PARITY.md` names the module that tests each feature; a feature checked only by a scratch module is marked a one-off headless run there until a module is kept.

## Sanitizers

`.#nitronic-shell-sanitized` is the shell built with ASan and UBSan, frame pointers and no stripping, with the test modules in its `tests` output. `sanitize.sh [module ...]` builds it and runs each module under ASan, UBSan and LSan, one line per module, reports in the folder it prints; it exits nonzero when any module logged a fault or a sanitizer reported. Run it after any change to object lifetimes, signal handlers, eases or teardown: it finds use-after-free and leaks at the line that causes them, which on the owner's machine show only as a crash with a heap-corruption signature.

- `tour` walks the shell by keys (overview, search, app grid, Alt+Tab, workspaces, window states, run dialog, screenshot UI, notifications, quick settings, OSDs, end session dialog). Extend it when a feature gains a path a key or call can reach; it found three crashes on daily paths the first time it ran.
- Leaks: LSan reports only unreachable memory, so a leak is a lost pointer, never a cache. `shell/tests/sanitizers/lsan.supp` holds only other libraries' process-lifetime allocations (fontconfig, pango's font map, Mesa), each with why; a leak through our code is fixed, not suppressed.
- Two processes report: the shell and the perf helper (GTK test windows). The helper quits after 30 s without a call; a long module closes its test windows early.

## The VM session test

`nix/tests/vm-session.nix` (`.#vm-session-test`) boots a NixOS VM with only Nitronic, the real greeter and session, user `alice` / `foobar`, and drives what the headless check can't: picking the user in the greeter and checking the next prompt is a password one (OCR), signing in, plugging and unplugging a FAT USB stick through QEMU's monitor (checking it automounts, the user shell keeps its PID and nothing dumps core), then `loginctl lock-session` and unlocking by password. USB comes before the lock because the shell mounts nothing while locked. Each step takes a screenshot; OCR reads the greeter's text but not grey placeholder text, so the prompt checks also read GDM's debug journal (`queuing setup for user: alice`, `starting conversation gdm-password`). Findings are collected, both shells' journals, the PAM lines and `coredumpctl info` are printed, then it fails listing them. Not in CI.

Run the driver outside the sandbox, so screenshots survive a failing run: `nix build -o <scratch>/driver .#vm-session-test.driver`, then `TMPDIR=/tmp/vmt <scratch>/driver/bin/nixos-test-driver -o <scratch>/out --no-interactive > <scratch>/run.log 2>&1` (a short `TMPDIR`: the monitor socket's path must fit a Unix socket name). Grep the log's driver lines (`FINDING`, `subtest`, `shell pid`), not the guest's. To build with another session's uncommitted `shell/` edits kept out, build from a commit: `git+file://<repo>?rev=<sha>#vm-session-test.driver`. Without KVM, QEMU emulates (TCG): the greeter is up about 2 minutes after boot and a whole run takes about 10 minutes on 4 cores, plus the driver build. A locked screen screenshot taken 30 s after locking came out black (blanked); the step shoots at 15 s. Under emulation GDM takes 10 to 30 s to open a PAM conversation, so the test types only after the journal shows `Emitting conversation-started signal`; keys typed before it are lost, which once read as a lock screen that wouldn't unlock. Likewise the greeter's user list fills only once AccountsService's user manager has loaded, 40 s or more of emulated time after the greeter's shell starts; the test waits for the user's name by OCR before pressing Return, since an early Return selects nothing and once read as an empty user list.

## What only the owner's machine shows

Real GPUs and multiple monitors, PipeWire screen recording, fingerprint and smartcard readers, a captive portal login, suspend and resume, the login screen on a real seat, touchpads and tablets. Say which of these a change touches and what to try; `shell/PARITY.md` lists the manual checks per feature.

## Known noise in headless runs

Core's FPS readings are `nan` headless (no real frame clock).

## Lessons

- A format string with one `s` too many in the notifications service crashed it on the first notification; only a module that sent a real Notify caught it. Drive new D-Bus code with a real call before showing it.
- Code that ends a sequence in an ease's done callback must not touch the sequence after starting that ease: an ease on an unmapped actor, or with no animation time, finishes inside the call. The workspace switch crashed this way on Super+Page Down.
- The headless session renders in software, which inhibits animations (as GNOME did), so every ease there is instant. A module that tests a fade or a cut-short animation lifts the inhibit for its run (`st_settings_uninhibit_animations`, then inhibit again; `fadeInterrupt.c`), else it passes without testing anything. Break the code once to see the test fail.
- A fake system service a library calls synchronously (libgdm's session connection) must run on its own thread and main context, or the call deadlocks the shell's loop until it times out (`loginReauth.c`).
- A `destroy` vfunc can run twice (a later dispose); clear every pointer it frees, as Alt+Tab's app popup now does.
- A virtual key reaches the shell through the backend's input thread, so neither `wait_leisure` nor any main loop condition means it has landed: a test gives each key time (`tour.c`'s `KEY_LANDING_MS`) and waits on conditions for everything else. A key that landed after the test function returned once read a dead stack variable.
- Code that runs inside an allocation must not change the scene graph: the overview's startup step, run from its own allocate, destroyed an actor the stage was still allocating ("Spurious clutter_actor_allocate" at boot, and on some boots "Can't update stage views actor keyboardBox", the box it showed mid-layout). Defer it to an idle, as GNOME's awaited promise was.
- A check's sandbox has no fonts or icon theme unless it provides them; without them text and icons are 0×0, and the message header's desaturated source icon logged cogl criticals that no real session has. The automation check points fontconfig and `XDG_DATA_DIRS` at what the NixOS module installs.
- A module that ends before the perf helper's GTK has connected used to deadlock the shell in a synchronous Exit call (the helper waits on the compositor); calls from the shell to a client it hosts are asynchronous.
- `clutter_layout_manager_layout_changed ()` or anything that queues a relayout from inside an allocation leaves ancestors the stage already laid out needing allocation: "Can't update stage views actor ... because it needs an allocation" (the app grid's mode and indicator padding did this on the first Super+A). Apply the value for the pass under way, and queue the relayout from a `META_LATER_BEFORE_REDRAW` later.
- A libexec helper the package doesn't wrap starts without GStreamer plugins or GSettings schemas: test helpers from the package build, not the dev tree.
- A headless session starts in the overview with the pointer in the hot corner: a module that leaves the overview and then moves a virtual pointer reopens it, unless it moves the pointer out first (`tiling.c`). `shell_overview_show_apps ()` while the overview is up does nothing (as GNOME's `showApps()`): hide it first (`shutdownMidEase.c`).
- A test that only fires actions passes when they silently do nothing (an app grid with one page, a banner held behind startup's own): assert each effect started (`shutdownMidEase.c` checks every ease's transition).
