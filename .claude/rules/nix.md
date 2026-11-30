---
paths:
  - "nix/**"
  - "flake.nix"
  - "flake.lock"
---

# Nix

How a change reaches the owner, building in the container, recipes and wrapping: the packaging skill. A recipe change is checked by building that package and the headless boot check (`nix/tests/headless-boot.nix`) before it's pushed, since `bagel55/nixos` follows this repo's `main` once its lock moves.
