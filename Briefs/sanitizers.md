# Memory-checked shell

**Goal:** the shell boots headless and runs its test modules under AddressSanitizer and UBSan with no leak or invalid access left that is ours; the devkit keeps a sanitizer build so any session can rerun it.

**Why:** the shell is ~240,000 lines of C ported in a burst, and the owner's last two desktop crashes were heap corruption (a dash icon animated out twice; eased actors freed inside their done callbacks). Each was found only after it took their session down. A sanitizer finds that class of bug at the line that causes it, before the owner hits it. ROADMAP.md phase 1, third item.

**What good looks like:** every headless test in `shell/tests` and the boot check run clean under ASan+UBSan, or each remaining report is named as upstream's (mutter, glib, mesa) with the reason. Leaks that are ours are fixed at their owner, not suppressed. A suppressions file holds only upstream noise, each line with why. The fixes behave exactly as before on the owner's path: nothing GNOME did is lost.

**Context:** `shell/meson.build` already knows `b_sanitize=address` (`have_asan_tests`, the libasan preloader from mutter). The testing skill (`.claude/skills/testing/SKILL.md`) has the headless ladder and `run-module.sh`; the packaging skill has the Nix recipes and the container's disk limits (garbage-collect before a big build; the store has a fixed allowance). `shell/src/shell-ease.c` and `shell/tests/shell/easeReplace.c` are the latest fix of this class, a model for a regression test.

**Learn first:** how mutter and gnome-shell run their own ASan CI (mutter's `.gitlab-ci.yml`, its `libasan-preloader`, LSan suppressions for glib/gobject type registration and fontconfig), so their known noise isn't re-diagnosed.

**Yours to decide:** everything: a Nix variant of the shell with `-Db_sanitize=address,undefined`, how it lands in the devkit, the order of fixes. Valgrind only where ASan can't reach.

**State:** the sanitizer build, the `tour` module and `sanitize.sh` are in; every installed module runs clean under ASan, UBSan and LSan (`shell/tests/shell/automation-modules` lists them; `dbusShell` and `dbusServices` walk the D-Bus API and the helper services; multiMonitor and closeWithActiveWindows now run without libmutter-test, the hotplug modules are gone). Next: monitor hotplug, if it's worth a compositor variant with mutter's test library for the sanitized shell only. The destroy sweep is done: every `*_destroy (ClutterActor` and actor `*_dispose` read for pointers used on the second destroy run, handlers, sources, weak pointers and ease callbacks. It found the pad OSD's double close, and review then found the same root under several actors: a modal popped from a destroy vfunc after `shell_global_push_modal ()`'s destroy handler had popped it (Alt+Tab under a system dialog; the app folder dialog only if its icon were destroyed while still in the grid, which no path does, since a removed folder's icon leaves the grid and pops the folder down first; the screenshot pickers never, as they are destroyed only after releasing their grab). The global now takes that pop quietly; `lifetimes` covers the switcher and the removed folder. Then the ROADMAP phase 1 line can be ticked.

**Settled:**
- `nitronic-shell-sanitized` (flake package, not in CI) with modules in `lib/nitronic-shell/tests`; runner `.claude/skills/testing/sanitize.sh`; suppressions `shell/tests/sanitizers/lsan.supp`.
- Fixed: workspace switch crash (Super+Page Down), Alt+Tab use-after-free on release, notification list use-after-free when a source goes, NaN overview layout with a zero-size window, global's modal handlers outliving it at exit, ibus restart at exit, leaked notifications (favorites undo, login timeout, network portal and secrets), app-system window list leak, perf helper node info leak, pad OSD closing its freed action editor on the second destroy run, modals popped twice from destroy vfuncs (action mode NORMAL and no focus under a system dialog).

**Handover:** the libmutter-test variant is the bigger step.
