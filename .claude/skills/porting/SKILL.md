---
name: porting
description: "Use when replacing a GNOME piece with Nitronic's own: rewriting a piece in another language, folding processes or helpers together, moving a component onto libnitronic, dropping something with a replacement. How to keep GNOME as the floor: read what GNOME did, list its behaviours, port them all, fix its bugs on the way, test each, and keep outside software's names answering."
---

# Replacing a GNOME piece

GNOME is the floor (`Scope.md`): a replacement does everything the old piece did, as well or better, before the old one goes. The failure to fear is the quiet one: a behaviour nobody listed (a keyboard shortcut, a D-Bus method one outside app calls, a retry after a crash) that disappears and surfaces weeks later on the owner's desktop.

## Method

1. **Read the old piece whole,** in this repo's history if it's already deleted (`git log --diff-filter=D -- <path>` finds the commit; `git show <commit>^:<path>`). Not a summary: the code, its tests, and the issues its comments point to.
2. **List its behaviours** where the feature's checklist lives (`shell/PARITY.md` for the shell; a component's own list otherwise): every user-visible behaviour, every name outside software calls (bus names, interfaces, signals, schema keys, environment), every failure path it handled. This list is the floor.
3. **Port in the language that suits the piece best**, in the codebase's own style (for C, `docs/c-coding-style.md` in each component: GObject, `g_autoptr`, signals over callbacks). A rewrite only to change language isn't worth its risk. Keep a GNOME behaviour's semantics even where its code was odd, unless it was a bug.
4. **Fix GNOME's bugs on the way** and record each as a fix over GNOME in the parity list, so no one ports the bug back. Examples from the shell: a recording stopped while starting kept running with no way to stop it; the hardware perf test never redrew while timing redraws.
5. **Test each behaviour** (the testing skill): a test module or unit test for what can run headless, a manual check in the parity list for what needs the owner's hardware.
6. **Keep outside names answering:** anything in `COMPAT.md` keeps its exact name and contract. A new alias goes into `COMPAT.md` or `nix/nixos/compat.nix`, never scattered.
7. **Then delete the old piece** in the same push, with its build wiring, docs and leftovers (lint configs, CI jobs, translator comments pointing at it). Dead weight is deleted without asking; a dropped user-visible feature with no replacement is the owner's call.

## Choices that worked

- Separate processes stay separate when that's what keeps the desktop up: a helper whose crash would take the shell down (a GStreamer encoder), whose name must answer before the shell starts, or that would drag a large library in (WebKit) stays its own program. Fold a process in only when none of these hold.
- Where GNOME scripted itself (JS `Eval`, `--automation-script`), the C replacement is a compiled module (`--automation-module`); a scripting interface that can't run code any more keeps answering with a plain failure, so callers don't hang.

## Lessons

- A line-by-line port copied a JS test's missing expected value as a failure; read what the old test meant (it only checked the result parsed) and keep that meaning.
- Generated or mechanical port output gets read once by hand before building on it: a test generator merged two cases into one.
- Read a port's faults in passes: each a fresh read of the whole piece by reviewers who never saw earlier findings, files earlier readers didn't reach first. A finding names the C location, the JS it should match, a real path from a real caller and what the owner would see; a pattern that only looks risky is dropped. Rank them together and fix crashes and regressions first.
- Most of what the shell's port got wrong was lifetimes, not logic: handlers left connected after their objects died, idles and timeouts outliving their owner, and teardown run inside a caller that went on using what it freed (the lock screen's verifier, the eases freed inside their done callback). Where the JS awaited a promise or emitted from a callback, the C defers to an idle; one that must stay ordered with GTask completions runs at `G_PRIORITY_DEFAULT`.
- GNOME's `onComplete` and `onStopped` differ: the first runs only on a finished ease, the second on a cut-short one too. A port that runs either on both leaves the UI half-shown or acts twice; check each ease's done callback against which one the JS used.
- A behaviour GNOME shares is not a port fault: compare with the JS before fixing, and record it as kept, so later readers don't re-find it.
