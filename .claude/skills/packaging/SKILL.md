---
name: packaging
description: "Use for anything Nix: a component's recipe in nix/pkgs, the NixOS module in nix/nixos, the flake's packages, checks and devkit, building in the container, bumping flake.lock in bagel55/nixos so the owner's machines pick up Nitronic, and building their system configurations before a push."
---

# Packaging and getting it to the owner

## How a change reaches the owner

1. A commit on Nitronic's `main`.
2. `bagel55/nixos`'s `flake.lock` moved to that commit (`nix flake update nitronic` in the nixos checkout), committed and pushed to its `main`.
3. The owner runs `update` on a machine: it pulls `/etc/nixos`, runs `nixos-rebuild switch --flake /etc/nixos#<hostname>` (`modules/automation/update-command.nix`) and lists what changed.

So step 2 is the release. Push it only once the Nitronic commit builds and boots headless; then say `flake.lock pushed: nixos <sha>` in your message. The hosts are `bagel-desktop-nixos` and `bagel-laptop-nixos`; Nitronic's module is enabled from `modules/desktopEnvironments/nitronic.nix`, and nixos's nixpkgs is what Nitronic builds against (`nitronic.inputs.nixpkgs.follows`).

## Building in the container

- One package: `nix build --no-link --print-out-paths -L .#nitronic-<name> > <scratch>/build.log 2>&1; echo EXIT $?`, then read the log's tail and grep for `error`. Never print a whole Nix log into your context.
- The boot check: `nix build --no-link .#checks.x86_64-linux.headless-boot`.
- The owner's system, before pushing nixos: `nix build --no-link .#nixosConfigurations.<host>.config.system.build.toplevel` for each host that the change touches. A full system build is large; run it in a fork or worker and wait on it there, or build the changed derivations and evaluate the rest (`nix eval .#nixosConfigurations.<host>.config.system.build.toplevel.drvPath`).
- New files must be in git before a flake build sees them (`git add -f` in component folders, whose own `.gitignore`s hide files).
- If fetching a flake input is slow or refused through the proxy, fetch the locked revision with a shallow git clone into scratch (`git init; git fetch --depth 1 https://github.com/NixOS/nixpkgs <rev>; git checkout FETCH_HEAD`) and pass `--override-input nixpkgs path:<dir> --no-write-lock-file`. Use the revision nixos's lock pins, so you build what the owner will. The proxy refuses GitHub archive downloads for repos not attached to the session, so nixos's `home-manager` and `nix-flatpak` inputs need the same treatment: shallow-clone each at its locked rev and pass `--override-input home-manager 'git+file://<dir>?rev=<rev>&shallow=1'` (without `&shallow=1` Nix refuses a shallow repository).
- The disk allowance is small: delete scratch build trees when done, and run `nix-collect-garbage` only when a build hits "no space left" (it drops the store paths of earlier builds, which then rebuild).

## Recipes

- `nix/pkgs/<name>/package.nix`, started from nixpkgs 26.11's recipe for the GNOME component. They build from this checkout's folders, never fetch upstream sources.
- Programs that load GSettings schemas, GStreamer plugins or GI typelibs at run time need wrapping: `wrapGAppsHook4` covers `bin/`; libexec helpers need an explicit `wrapGApp` in `postFixup`. An unwrapped helper starts in the test and fails on the owner's machine.
- `overlays.default` adds `nitronic-*` packages and replaces nothing in nixpkgs.
- The NixOS module (`nix/nixos/`) replaces GNOME's and GDM's: `services.desktopManager.nitronic.enable` and `services.displayManager.nitronic-greeter`. Compatibility settings (`org.gnome.*` names, environment for apps that know only GNOME) live in `nix/nixos/compat.nix`.

## CI

`.github/workflows` builds every package on each push and weekly against the newest nixos-26.11, and runs the boot check. It mails the owner when it goes red, so the container checks above come before a push, not after.
