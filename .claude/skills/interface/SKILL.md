---
name: interface
description: "Use when designing, building or judging anything the owner sees: shell UI (top bar, overview, quick settings, notifications, OSDs, lock and login screens, dialogs), the settings app, Nitronic's own apps, animations, themes. The bar, the references, how to look at your own work, and the faults reviewers name."
---

# Interface

## The bar

The owner judges on their own screen against the desktops they know. Stand each piece beside:
- **GNOME 51**, the floor: whatever it did right (keyboard reach, accessibility, restraint) stays.
- **macOS** for polish: spacing rhythm, motion that explains where things come from, materials.
- **KDE Plasma** for what power users expect to be able to set.
- **COSMIC** for a modern take on GNOME's layout in a new codebase, and for its settings app, the model for Nitronic's.

The aim is better than GNOME at what made people leave it: settings that exist, one place to configure, things that don't need an extension.

## Method

1. **Find the references first:** screenshots of the same piece in GNOME and the best reference, at the same size. GNOME's look is in this repo's theme (`shell/data/theme/`, built from sass) and its HIG (developer.gnome.org/hig); read libadwaita's style classes before inventing one.
2. **Design in the existing system:** the shell's St widgets and CSS, GTK4 and libadwaita for apps. Use their spacing, radius and colour tokens; a one-off value is a fault unless it's the point.
3. **Build it finished** in the states a user meets: hover, focus, pressed, disabled, empty, error, a long translated string, light and dark, scale 1 and 2, high contrast.
4. **Look at it** headless (the testing skill: a module takes screenshots) beside the references, at the size the user sees it. Then motion: time the animation against GNOME's and macOS's (GNOME's shell uses 250 ms ease-out-quad for most moves).
5. **Critic** with the interface lens (`.claude/agents/critic.md`), then show it (the show-work skill).

## Faults reviewers name

- Misaligned baselines and edges between neighbouring widgets; spacing that isn't on the system's rhythm.
- A state forgotten: no focus ring, hover without pressed, an empty list with no message.
- Contrast that passes in dark and fails in light, or the reverse.
- Motion that moves things the user didn't ask to move, or arrives from the wrong place.
- A setting added without a home that a user would look in first.

## Lessons

- The theme's sass compiles with sassc at build time; no CSS is checked in (`shell/data/theme/README.md`). To try a CSS pass without a rebuild, compile it with sassc and load it from a test module with `st_theme_new` and `st_theme_context_set_theme`.
