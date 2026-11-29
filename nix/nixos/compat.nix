# Compatibility with software that knows GNOME but not Nitronic.
#
# Everything here exists only so outside software keeps working; Nitronic itself
# doesn't need it. COMPAT.md lists every such name, including the ones that live in
# the components (D-Bus names, settings ids, folders).
{ config, lib, ... }:

let
  inherit (lib) mkDefault mkIf;
  cfg = config.services.desktopManager.nitronic;
in
{
  config = mkIf cfg.enable {
    # XDG_CURRENT_DESKTOP is just "Nitronic". Software that picks behaviour by desktop
    # name and doesn't know Nitronic falls back to these, and gets what it got under GNOME.
    environment.sessionVariables = {
      # Chromium, Electron apps (Brave, VS Code, Vesktop) and xdg-open treat any session
      # with this set as GNOME, so they keep their passwords in the keyring
      # (gnome-session used to set it with this value)
      GNOME_DESKTOP_SESSION_ID = "this-is-deprecated";
      # Qt and LibreOffice keep using GTK's theme
      QT_QPA_PLATFORMTHEME = mkDefault "gtk3";
      SAL_USE_VCLPLUGIN = mkDefault "gtk3";
    };

    # Outside units order themselves against GNOME's session targets
    # (ibus: gnome-session-initialized.target, localsearch: gnome-session.target).
    systemd.user.targets."nitronic-session".aliases = [ "gnome-session.target" ];
    systemd.user.targets."nitronic-session-initialized".aliases = [ "gnome-session-initialized.target" ];

    # Desktop entries limited to GNOME (OnlyShowIn=GNOME, NotShowIn=GNOME) get Nitronic added
    # next to it, so autostart and app menus behave as they did under GNOME: Tweaks stays
    # visible, disk-failure warnings still start, the network tray applet and a second ibus
    # still don't.
    environment.extraSetup = ''
      for dir in share/applications etc/xdg/autostart; do
        [ -d "$out/$dir" ] || continue
        if [ -L "$out/$dir" ]; then
          target=$(readlink -f "$out/$dir")
          rm "$out/$dir"
          mkdir -p "$out/$dir"
          ln -s "$target"/* "$out/$dir/"
        fi
        for f in "$out/$dir"/*.desktop; do
          [ -e "$f" ] || continue
          grep -qE '^(OnlyShowIn|NotShowIn)=(.*;)?GNOME(;|$)' "$f" || continue
          grep -qE '^(OnlyShowIn|NotShowIn)=(.*;)?Nitronic(;|$)' "$f" && continue
          sed -E '/^(OnlyShowIn|NotShowIn)=(.*;)?GNOME(;|$)/ s/;*$/;Nitronic;/' "$f" > "$f.nitronic"
          rm "$f"
          mv "$f.nitronic" "$f"
        done
      done
    '';
  };
}
