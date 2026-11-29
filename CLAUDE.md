# Instructions for Claude

## Git
- Commit and push directly to `main`. Never create branches, even if the session assigns one.
- Never open pull requests unless explicitly asked.
- Author commits as `bagel55 <bagel55@users.noreply.github.com>`. Keep the `Co-Authored-By: Claude` trailer.
- Component folders contain files their own `.gitignore`s would hide; add with `git add -f`.

## Repo
- Component folders started as GNOME 51 source. Nitronic no longer tracks upstream GNOME:
  rename and change freely, no need to keep diffs mergeable.
- Rename every GNOME reference to Nitronic (prefix `io.github.bagel55.Nitronic` for IDs), except
  names outside software calls us by (e.g. `org.gnome.desktop.*` schemas GTK reads,
  `org.gnome.SessionManager`): those keep answering as compatibility aliases.
  C type/function prefixes (Meta, Shell, St, ...) are not renamed.
- Everything Nitronic ships is C (GTK4, libadwaita, GLib). No JavaScript, Python, Vala or Rust in
  shipped code; build tooling (meson, codegen) is fine. No extension system. See ROADMAP.md.
- Names kept only for outside software are listed in COMPAT.md; NixOS-side ones live in
  `nix/nixos/compat.nix`. Add new ones there, not scattered.
- Recipes in `nix/pkgs/<name>` (started from nixpkgs 26.11), NixOS module in `nix/nixos`.
- Ask before deleting or removing components, files or config.

## Standard
- GNOME is the floor: no change may leave Nitronic doing less or worse than GNOME does today
  (features, supported hardware/software, robustness). Removing something requires a
  replacement at least as good. Extensions are the one deliberate exception.
