# nitronic-settings-backend

GSettings backend (a GIO module) that stores Nitronic's own settings, the
`io.github.bagel55.Nitronic.*` schemas under `/io/github/bagel55/nitronic/`, as text
in `~/.config/nitronic/<component>.ini`. Every other path goes to dconf unchanged.

```ini
# ~/.config/nitronic/compositor.ini
[general]
edge-tiling=true

[keybindings]
toggle-tiled-left=['<Super>Left']
```

- Values are GVariant text, the same as `gsettings get` prints.
- Files are re-read when they change on disk, so hand edits apply live.
- On first use, existing values from GNOME's dconf paths (`/org/gnome/mutter/`,
  `/org/gnome/shell/`, ...) are imported once. The dconf copies are left alone;
  delete `~/.config/nitronic/.imported-from-dconf` to import again.
- Registered as `nitronic` with priority 200 (dconf is 100), so it is the default
  wherever it is on `GIO_EXTRA_MODULES`. `GSETTINGS_BACKEND=dconf` bypasses it (the
  login screen does, since NixOS writes its settings to dconf).
