# Now

Work in flight, one row per task. Claim a task here before working on it, with the files it may change; a claim is the lock no other session writes past. A short ask done in one sitting needs no row. Statuses: working, shown (built and shown to the owner), kept or dropped (the owner's calls). When a task is kept or dropped, its row and brief go, their lasting content moved to the skill, `ROADMAP.md` or `shell/PARITY.md`.

| Task | Brief | Session | Status | Files it may change | Since |
|---|---|---|---|---|---|
| Zero waste | Briefs/zero-waste.md | session_01AaNFgRtvQrscSmkiZ1QgA6 | working | shell/src/, shell/tests/, nix/tests/, flake.nix, .claude/skills/performance/ | 2026-12-03 |
| Shell density | Briefs/shell-density.md | session_01AaNFgRtvQrscSmkiZ1QgA6 | working | shell/data/theme/nitronic-shell-sass/, shell/src/shell-overview-controls.c | 2026-12-17 |
| Lock screen and greeter under hotplug | Briefs/lock-greeter-hotplug.md | session_01AaNFgRtvQrscSmkiZ1QgA6 | working | shell/tests/shell/, shell/src/shell-screen-shield.c, shell/src/shell-lock-dialogs.c, shell/src/shell-login-dialog*.c, shell/src/shell-layout-manager.c, nix/tests/automation.nix, nix/tests/headless-boot.nix, .claude/skills/testing/, shell/PARITY.md, ROADMAP.md | 2026-12-22 |

Open, for any session: a row in the settings app for the top bar shown only in the overview (the shell's `panel-only-in-overview` key exists; nothing in Settings shows it yet). It is the first piece of ROADMAP.md phase 4's Panels and dock.
