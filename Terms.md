# Terms

The words for the desktop's parts, so an ask can be restated in words both sides mean the same way. Add one when a thing keeps needing a description.

- **Top bar** (the panel, `ShellPanel`): the bar along the top: activities, clock, status icons, quick settings. Autohide is built in.
- **Panel**: in the finished layouts, the one kind of bar a user can have any number of; the top bar and a dock are both panels (`ROADMAP.md` → Layouts).
- **Widget**: one interchangeable part that goes in a panel, on the desktop, in the overview or in a scene: clock, tray, workspaces, launchers, weather, a custom command.
- **View** and **stage**: the overview's parts (window picker, app grid, workspaces, search, launcher) and the screens they're arranged on.
- **Overview**: the view Super opens: window picker, workspaces, search, the dash.
- **Dash**: the strip of favourite and running apps in the overview.
- **App grid**: all apps, the overview's second page.
- **Quick settings**: the menu from the top bar's status area: toggles, sliders, power.
- **Message tray / notifications**: banners at the top, and the list in the clock's menu.
- **OSD**: the on-screen popups for volume, brightness, keyboard layout.
- **Lock screen** (the screen shield): the clock and unlock prompt.
- **Login screen** (the greeter, `nitronic-greeter`): the shell in login mode, run by the display manager.
- **Tiling**: windows snapped into layouts; the snap assistant offers them while dragging.
- **Tray**: app indicator icons in the top bar.
- **Blur**: the optional blurred backgrounds behind the top bar, overview and dialogs.
- **Devkit**: `nix run .#devkit`, the shell from a checkout running in a window inside the owner's session.
- **Headless boot**: the shell started with a virtual monitor and no display, as CI does.
- **Test module**: a compiled C module the shell loads with `--automation-module` to drive and measure itself.
- **Update**: the command on the owner's machines that builds `bagel55/nixos` main and switches to it.
