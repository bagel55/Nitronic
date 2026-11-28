# Instructions for Claude

## Git
- Commit and push directly to `main`. Never create branches, even if the session assigns one.
- Never open pull requests unless explicitly asked.
- Author commits as `bagel55 <bagel55@users.noreply.github.com>`. Keep the `Co-Authored-By: Claude` trailer.
- Component folders contain files their own `.gitignore`s would hide; add with `git add -f`.

## Repo
- Each top-level component folder is upstream GNOME source, version recorded in `upstream.json`.
  Update from upstream only with `scripts/upstream-update`, never by re-importing a tarball over our changes.
- Build recipes come from nixpkgs (`flake.nix` overlay only swaps `src`). Prefer that over writing
  our own derivations until a component's build actually diverges.
- When a component gets its first Nitronic change, remove it from the `checks` identity list.
- Ask before deleting or removing components, files or config.
