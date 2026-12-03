# The shell's theme

The stylesheets are SCSS, compiled with sassc on every build into the theme
resource; no CSS is kept in the tree. The entry points are
`nitronic-shell-{light,dark,high-contrast}.scss`. The resource keeps GNOME's
names (`/org/gnome/shell/theme/gnome-shell-{light,dark,high-contrast}.css`),
which session modes' `stylesheetName` and user themes refer to (`COMPAT.md`).

In `nitronic-shell-sass/`:

| File | Holds |
| --- | --- |
| `_palette.scss` | the named colours everything else draws from |
| `_default-colors.scss` | the base, accent and state (destructive, success, warning, error) colours per variant |
| `_colors.scss` | the colours widgets use, derived from those two per variant |
| `_high-contrast-colors.scss` | the same for high contrast |
| `_drawing.scss` | mixins for buttons, entries, focus rings and the like |
| `_common.scss` | the shared sizes (font, padding, radii, icons) and the stage's base style |
| `widgets/_*.scss` | one file per part of the shell (panel, dash, quick settings, ...) |

A change to a widget's look goes in its `widgets/` file; a colour goes in the
palette or the colour files, so light, dark and high contrast stay in step.
`ninja` in a dev build regenerates the CSS; `meson.build`'s `theme_sources`
lists every SCSS file so an edit to any of them does.
