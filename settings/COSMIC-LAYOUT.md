# COSMIC Settings page layouts (reference)

Nitronic Settings follows COSMIC Settings' organization at every level (ROADMAP.md, phase 4).
This is COSMIC's layout as read from its source (pop-os/cosmic-settings, master), per page:
sections in order, then their controls. Every GNOME setting stays available: where COSMIC has no
counterpart, the GNOME setting goes in the closest section.

## Desktop
- **Wallpaper**: preview; same wallpaper on all displays (toggle); wallpaper fit (Fill, Fit to
  screen); slideshow (toggle) + change image every (5 min – 2 h); category (Wallpapers, Colors,
  folders) with Add image / Add color; grid.
- **Appearance**: Mode (auto light/dark at sunset toggle; Dark/Light segmented); Dark theme and
  Light theme (theme cards, Edit, Import theme); Interface density (Compact, Comfortable,
  Spacious); Frosted glass; Window management (active window hint size, gaps); Toolkit theming
  (apply theme to GNOME apps).
- **Window management**: (untitled) Super key action (Launcher, Workspaces, Applications, None),
  floating windows gravitate to edges, system window headers; Window controls (active window
  hint, maximize button, minimize button); Focus navigation (focus follows cursor + delay,
  cursor follows focus).
- **Workspaces**: Workspaces overview (action on typing); Multi-monitor behavior (span displays /
  separate workspaces); Workspaces orientation (vertical / horizontal); Navigation (wrap around).

## Input devices
- **Keyboard**: Input Sources (list, move up/down/remove, Add input source); Special Character
  Entry (alternate characters key, compose key, caps lock key); Keyboard shortcuts (View and
  customize shortcuts); Typing (repeat delay, repeat rate); Numlock (state on boot).
- **Mouse**: (untitled) Primary button (Left/Right), Mouse speed, Enable mouse acceleration;
  Scrolling (scrolling speed, natural scrolling).
- **Touchpad**: (untitled) Primary button, Touchpad speed, Enable touchpad acceleration, Disable
  while typing; Click Behavior (two-finger secondary click / corner secondary click radios, Tap to
  click, Tap and drag, Drag lock); Scrolling (two fingers / edge radios, scrolling speed, natural
  scrolling); Gestures (read-only: four-finger swipe switches workspaces).

## Others
- **Displays**: Display arrangement (drag canvas, when >1 display); per-display tabs: enable,
  mirroring, Resolution, Refresh rate, Variable refresh rate, Scale, Orientation; keep-changes
  dialog.
- **Sound**: Output (volume + mute, device, balance, amplification); Input (volume + mute, device,
  amplification); Applications (sub-page); Device profiles (sub-page).
- **Power & battery**: Battery; Connected devices; Power mode (radios); Power saving options
  (turn off screen after, automatic suspend plugged in / on battery).
- **Date & time**: Date & time (automatic, current time); Time zone (searchable list); Date & time
  format (24-hour, first day of week, applet: date, day of week, seconds).
- **Region & language**: Preferred languages (ordered list, Add language); Formatting (samples,
  Region).
- **Bluetooth**: Bluetooth (toggle, visible-as text); Previously connected devices; Nearby devices.
- **Network & wireless**: Wi-Fi, Wired, VPN rows with state; Wi-Fi: toggle, Known networks, Visible
  networks; Wired: connections; VPN: connections, Add network.
- **Accessibility**: Vision (screen reader, magnifier, high contrast, invert colors, color filters,
  shake to find pointer, pointer size); Hearing (mono audio); Mobility (on-screen keyboard).
