# Shell density

**Goal:** take back the padding GNOME added to the shell between 42 and 51, so menus, quick settings, notifications, dialogs, the top bar, the switchers and the overview read at about GNOME 41/42 density, or tighter where it still reads well.

**Why:** the owner finds the shell far too padded. Part of that is GNOME's growth (popup menu items in 42, quick toggles in 44, notifications, dialogs and overview spacing in 46 to 51), part is their 12pt TeX Gyre Heros font: St sizes em against `font-name`, so every em length is 9% larger than the theme's 11pt design, and the font's line box is tall (about 22.9px a row). The font is theirs and stays; the padding is ours to remove. It should feel like macOS menus and Control Center: compact, never cramped.

**What good looks like:** GNOME 41/42's menus and message list, macOS Sonoma's Control Center tiles and menu rows. Pointer targets stay comfortable (no touch use). Lengths stay em-based where they were, so Large Text still scales the shell. The accessibility changes GNOME made (focus rings, contrast, the ones listed under "leave alone" in the research) stay.

**Context:** the theme in `shell/data/theme/nitronic-shell-sass/` (`_common.scss` for menu items and dialog buttons, `widgets/_message-list.scss`, `_quick-settings.scss`, `_panel.scss`, `_switcher-popup.scss`, `_dialogs.scss`); the overview's gap in `shell/src/shell-overview-controls.c` (`VERTICAL_SPACING_RATIO`). The theme compiles with sassc at build time; no CSS is checked in.

**Learn first:** the interface and testing skills. Screenshots come from a test module that sets `font-name` to the owner's font and can swap the theme at runtime (`st_theme_new` + `st_theme_context_set_theme`), so a CSS pass needs no rebuild.

**Scope lines it touches:** none; GNOME stays the floor. The densities are the session's to choose. Login and lock screen sizes are left as they are (no screen shield headless to judge them on).

## State
Built on `wip/shell-density` and seen headless at scale 1 with TeX Gyre Heros 12, before and after, and at text scale 1.25 (nothing clipped). The critic's first round is acted on (switcher arrows, calendar, dialog top, shots of subtitled toggles and an icon notification). Next: its second look, then main. Not yet seen: the switcher's scroll arrows (needs more apps than fit), the keyboard menu (no input sources headless), the login and lock screens.

## Settled
- Menu items 9px 12px → 6px 12px; dialog buttons 12px → 9px 12px.
- Notifications: icon 48 → 32, card padding 6 → 2/6/6, header padding-bottom removed, gaps 12 → 6, expand/close buttons 24px targets with a 2px margin off the card corner.
- Quick settings: padding 18 → 12, radius 36 → 32 (concentric), grid gaps 12 → 8, toggles 48px → 40px (em), menu gaps 12 → 8.
- Top bar 2.2em → 2em, button hpadding 12 → 9.
- Switchers: padding 12 → 8 (bottom 12, room for the more-windows arrow), spacing 24 → 12, item spacing 12 → 6. The arrows are a fixed 4 × 8 px times the scale, centred in the padding; they were a third of the padding, which shrank them with it.
- Calendar: days 3em → 2.5em (GNOME 41), pager buttons 2.6em → 2.2em, month label padding 8 → 6, day headings margin 4 → 2, padding 3/6 → 2. With few notifications the calendar sets the date menu's height.
- Dialogs: padding 24 → 18, spacing 18 → 12, content padding-top 12 → 0 (the title's line box already adds about 9px above its caps).
- Overview vertical gap: 2% of height → 1%, never under 12px times the scale.

## Handover
After the critic: act on it, merge to main through the usual checks, then move these lessons into the interface skill and delete this brief. Unsure: whether 40px toggles want more with subtitles on the owner's font (they fit headless); check on their machine.
