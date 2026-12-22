# Lock screen and greeter under hotplug

## Goal

Monitors added and removed at run time, and primary and scale changes, while the lock screen (screen shield with the unlock dialog) is up and while the shell runs as the greeter (session mode `gdm`), leave the shell working: no crash and no ASan, UBSan or LSan report; the shield and the login dialog cover every current monitor and only those; the unlock prompt and the login dialog stay on the primary and take input; nothing is left behind for a removed monitor. Every fault the tests find is fixed at its cause, in the shell or the compositor. This is the open item of `ROADMAP.md` phase 1.

## Why

The owner's screens sleep and wake while the desktop is locked (a monitor that powers down drops off the bus, a TV switched on comes in), and the login screen meets the same at boot when a dock or second screen comes up late. A shield that leaves a monitor uncovered shows the session behind a lock; a prompt stranded on a removed monitor locks the owner out of their own desktop; a crash in the greeter or the lock screen is the worst crash the shell can have. The normal session is already driven through hotplug (`multiMonitor`, `hotplug`); these two modes are not.

## What good looks like

GNOME as the floor: its `screenShield.js` and `unlockDialog.js` rebuild per-monitor backgrounds on `monitors-changed` and keep the dialog on the primary; the login dialog (`loginDialog.js`) follows the primary monitor through `Main.layoutManager`. A hotplug under the lock is invisible to the user except for the new monitor being covered at once, with the prompt keeping its focus and typed text. Same for the greeter: the user list and password entry move to the new primary without losing state.

## Context

- Hotplug machinery: `shell/tests/shell/hotplug.c` (virtual monitors through libmutter's exported `meta_monitor_manager_create_virtual_monitor`, primary and scale through DisplayConfig `ApplyMonitorsConfig`). The testing skill → Test modules, and its lesson on per-monitor idle work going stale.
- Lock screen in a headless test: `shell/tests/shell/screenSaverLock.c` makes the shield itself (no logind can-lock headless) and locks through org.gnome.ScreenSaver.
- Fake GDM on its own thread: `shell/tests/shell/loginReauth.c`.
- Greeter startup: `shell/src/main.c` (session mode from `GNOME_SHELL_SESSION_MODE` or `--mode`), `shell/src/shell-main.c` `initialize_ui ()` and `on_startup_prepared ()`.
- Checks: `nix/tests/automation.nix`, `nix/tests/headless-boot.nix`, `.claude/skills/testing/sanitize.sh`, the module list `shell/tests/shell/automation-modules`.

## Learn first

The testing skill. GNOME's `screenShield.js`, `unlockDialog.js`, `loginDialog.js` and `gdm/authPrompt.js` for how they follow monitors.

## Scope lines

None touched: this is testing and fixing existing behaviour. Everything inside is the reader's to decide.

## State

Brief written. Next: the lock-screen hotplug module, then the greeter's headless boot with stubbed GDM services, then fixes. Code goes to `wip/lock-greeter-hotplug` until a critic has read it.

## Settled

- Stubs for GDM and AccountsService live in test code only.

## Handover

Start with the lock-screen module; the greeter needs the most new machinery (what the login dialog calls on the system bus at startup).
