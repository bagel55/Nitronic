---
name: write-brief
description: "Use when starting work of more than an hour or so without a brief, or when handing work to a subagent, workflow agent or another session: how to write the brief one Claude gives another, with two worked briefs."
---

# Writing a brief

A brief is the prompt one Claude writes for another: everything the next one needs to make excellent work, and nothing it can find for itself. The reader knows only what you hand it. Write it the way a lead briefs a strong engineer or designer: the goal and why, a picture of success, where to look, what to learn, what's theirs to decide.

## The form

`Briefs/<task>.md`, 300 to 1,500 words, plain prose with these parts:

- **Goal:** what is being made, in a sentence or two.
- **Why:** what it's for on the owner's desktop and what using it should feel like; the reason lets the reader make good calls you didn't foresee.
- **What good looks like:** the same thing in GNOME and in the best reference desktops, named; how it behaves in the cases that matter. A picture of success, never a checklist to pass.
- **Context:** pointers to the code, `shell/PARITY.md` lines, the skill, earlier work. Point; don't paste.
- **Learn first:** the skill to read, what to research (GNOME's code and history for this piece, the spec, how others did it).
- **Scope lines it touches,** and what is the reader's to decide (usually everything inside the design).
- **State:** at most 150 words, rewritten, never appended: where it stands and the next step. A run in flight (a fork, a long build) is written as launched at a time, with where its output lands and how to resume it.
- **Settled:** a line each for what's been decided or done since the work began, so memory can let it go: the hooks show State, Settled and Handover after a compaction.
- **Handover:** what you'd do next and what you're unsure of.

For a subagent, the same parts in the prompt, plus what to return and in what form, and the scratch file for long output.

When the work is kept or dropped, move what lasts (lessons into the skill, the feature's state into `ROADMAP.md` or `shell/PARITY.md`) and delete the brief.

## Worked brief 1: a settings row

**Goal:** a row in the settings app that turns on the top bar shown only in the overview.

**Why:** the behaviour exists (the shell's `panel-only-in-overview` key) but only a NixOS option reaches it; a user should find it where they'd look, with the other top bar settings.

**What good looks like:** COSMIC's panel settings and GNOME Tweaks' top bar page for where such switches live; libadwaita's switch row with a subtitle that says what it does. Changing it shows on the desktop at once, and it reads back what the config or another tool set.

**Context:** the shell's schema (`shell/data/io.github.bagel55.Nitronic.Shell.gschema.xml.in`), `shell/src/shell-panel-autohide.c` for what the key does, the settings app's sidebar (`settings/shell/cc-groups.c`), which has no Panel page yet (`ROADMAP.md` phase 3: Panel and Dock pages).

**Learn first:** the interface skill; how the settings app's existing pages bind a key to a row.

**Yours to decide:** the page (likely a new Panel page holding autohide too), the wording.

## Worked brief 2: a code task

**Goal:** the notifications service hands the shell its notifications even when the shell restarts mid-session.

**Why:** a notification lost to a shell restart is lost for good; apps don't resend.

**What good looks like:** GNOME's behaviour as the floor; nothing dropped across a restart.

**Context:** `shell/src/dbus-services/nitronic-shell-notifications-service.c`; the shell's daemon side in `shell-notification-daemon.c`.

**Yours to decide:** the approach. Drive it with a test module that restarts the shell's side (the testing skill), build the package, boot it headless.
