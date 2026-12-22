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

`lockHotplug` and `greeterHotplug` are written, listed in `automation-modules`, and pass plain and under ASan, UBSan and LSan. The one fault they found is fixed: a space that wakes the lock screen was typed into the password (`shell-unlock-dialog.c` `on_key_press`, `isprint` where GNOME has `isgraph`). The code is on `wip/lock-greeter-hotplug`, waiting for a critic before it goes to `main`.

## Settled

- Stubs for GDM live in test headers (`test-gdm.h`), with the monitor helpers (`test-monitors.h`, shared with `hotplug`) and stage helpers (`test-stage.h`).
- The greeter runs with `--mode gdm`. Its module makes the shield from `_init`, sets `disable-user-list` (AccountsService has no users headless) and turns switchable authentication off as `nix/nixos/greeter.nix` does.
- The headless-boot check runs no modules. Both modules ride the automation check and `sanitize.sh`, which boot the shell headless per module.

## Handover

What's left only the owner's machine shows: real monitors waking under the lock screen and the greeter, a docked laptop's lid at the login screen. The user-list path of the greeter isn't driven headless, because AccountsService needs a seat.
