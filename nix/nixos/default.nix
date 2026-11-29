# Nitronic desktop. Started from nixpkgs 26.11's GNOME module
# (nixos/modules/services/desktop-managers/gnome.nix and
# nixos/modules/services/desktops/gnome/gnome-settings-daemon.nix), keeping the
# session, shell and services and leaving app selection to the user.
{ overlay }:
{
  config,
  lib,
  pkgs,
  utils,
  ...
}:

let
  inherit (lib) mkDefault mkEnableOption mkOption types;

  cfg = config.services.desktopManager.nitronic;

  removeExcluded = pkgList: utils.removePackagesByName pkgList config.environment.nitronic.excludePackages;

  background-light = pkgs.nixos-artwork.wallpapers.simple-blue;
  background-dark = pkgs.nixos-artwork.wallpapers.simple-dark-gray;

  # Compiled schemas with Nitronic's and NixOS' defaults, read via NIX_GSETTINGS_OVERRIDES_DIR.
  gsettingsOverrides =
    let
      packages = [
        pkgs.gsettings-desktop-schemas
        pkgs.nitronic-shell
      ]
      ++ cfg.extraGSettingsOverridePackages;
    in
    pkgs.runCommand "nitronic-gsettings-overrides" { preferLocalBuild = true; } ''
      schema_dir="$out/share/gsettings-schemas/nixos-gsettings-overrides/glib-2.0/schemas"
      mkdir -p "$schema_dir"
      ${lib.concatMapStringsSep "\n" (
        pkg: ''cp -rf "${pkgs.glib.getSchemaPath pkg}"/*.xml "${pkgs.glib.getSchemaPath pkg}"/*.gschema.override "$schema_dir"''
      ) packages}
      chmod -R u+w "$schema_dir"
      cat - > "$schema_dir/zz-nixos-defaults.gschema.override" <<- EOF
      [org.gnome.desktop.background]
      picture-uri='file://${background-light.gnomeFilePath}'
      picture-uri-dark='file://${background-dark.gnomeFilePath}'

      [org.gnome.desktop.screensaver]
      picture-uri='file://${background-dark.gnomeFilePath}'

      ${cfg.extraGSettingsOverrides}
      EOF
      ${pkgs.glib.dev}/bin/glib-compile-schemas --strict "$schema_dir"
    '';
in
{
  imports = [ ./greeter.nix ];

  options = {
    services.desktopManager.nitronic = {
      enable = mkEnableOption "the Nitronic desktop";

      sessionPath = mkOption {
        default = [ ];
        type = types.listOf types.package;
        description = "Extra packages added to the session's data, schema and typelib search paths.";
      };

      extraGSettingsOverrides = mkOption {
        default = "";
        type = types.lines;
        description = "Additional gsettings overrides.";
      };

      extraGSettingsOverridePackages = mkOption {
        default = [ ];
        type = types.listOf types.path;
        description = "Packages whose gsettings schemas get the overrides applied.";
      };

      debug = mkEnableOption "session debug messages";
    };

    environment.nitronic.excludePackages = mkOption {
      default = [ ];
      type = types.listOf types.package;
      description = "Optional packages to leave out of the Nitronic desktop.";
    };
  };

  config = lib.mkIf cfg.enable {
    nixpkgs.overlays = [ overlay ];

    services.displayManager.nitronic-greeter.enable = mkDefault true;
    services.displayManager.sessionPackages = [ pkgs.nitronic-session.sessions ];
    # Also makes the greeter store "nitronic" as the user's session in AccountsService;
    # without it a session remembered from before (e.g. "gnome") breaks autologin.
    services.displayManager.defaultSession = mkDefault "nitronic";

    # session search paths for sessionPath packages
    environment.extraInit = ''
      ${lib.concatMapStrings (p: ''
        if [ -d "${p}/share/gsettings-schemas/${p.name}" ]; then
          export XDG_DATA_DIRS=$XDG_DATA_DIRS''${XDG_DATA_DIRS:+:}${p}/share/gsettings-schemas/${p.name}
        fi
        if [ -d "${p}/lib/girepository-1.0" ]; then
          export GI_TYPELIB_PATH=$GI_TYPELIB_PATH''${GI_TYPELIB_PATH:+:}${p}/lib/girepository-1.0
          export LD_LIBRARY_PATH=$LD_LIBRARY_PATH''${LD_LIBRARY_PATH:+:}${p}/lib
        fi
      '') ([ pkgs.nitronic-shell ] ++ cfg.sessionPath)}
    '';
    environment.sessionVariables = {
      GNOME_SESSION_DEBUG = lib.mkIf cfg.debug "1";
      # Nitronic's settings backend: io.github.bagel55.Nitronic.* settings live in
      # ~/.config/nitronic, everything else stays in dconf.
      GIO_EXTRA_MODULES = [ "${pkgs.nitronic-settings-backend}/lib/gio/modules" ];

      # XDG_CURRENT_DESKTOP is just "Nitronic". Software that picks behaviour by desktop
      # name and doesn't know Nitronic falls back to these, and gets what it got under GNOME:
      # - Chromium, Electron apps (Brave, VS Code, Vesktop) and xdg-open treat any session
      #   with this variable set as GNOME, so they keep their passwords in the keyring
      #   (gnome-session used to set it with this value)
      GNOME_DESKTOP_SESSION_ID = "this-is-deprecated";
      # - Qt and LibreOffice keep using GTK's theme
      QT_QPA_PLATFORMTHEME = mkDefault "gtk3";
      SAL_USE_VCLPLUGIN = mkDefault "gtk3";
      NIX_GSETTINGS_OVERRIDES_DIR = "${gsettingsOverrides}/share/gsettings-schemas/nixos-gsettings-overrides/glib-2.0/schemas";
    };

    # operating system services
    hardware.bluetooth.enable = mkDefault true;
    i18n.inputMethod.enable = mkDefault true;
    i18n.inputMethod.type = mkDefault "ibus";
    programs.dconf.enable = true;
    security.polkit = {
      enable = true;
      enablePkexecWrapper = mkDefault true;
    };
    security.rtkit.enable = mkDefault true;
    services.accounts-daemon.enable = true;
    services.power-profiles-daemon.enable = mkDefault true;
    services.gnome.at-spi2-core.enable = true;
    services.gnome.evolution-data-server.enable = true; # shell calendar
    services.gnome.gnome-keyring.enable = mkDefault true;
    services.gnome.gcr-ssh-agent.enable = mkDefault true;
    services.gnome.localsearch.enable = mkDefault true;
    services.gnome.tinysparql.enable = mkDefault true;
    services.gnome.glib-networking.enable = true;
    services.hardware.bolt.enable = mkDefault true;
    services.udisks2.enable = true;
    services.upower.enable = config.powerManagement.enable;
    services.libinput.enable = mkDefault true;
    services.colord.enable = mkDefault true;
    services.gvfs.enable = true;
    services.avahi.enable = mkDefault true;
    services.geoclue2 = {
      enable = mkDefault true;
      enableDemoAgent = false; # the shell has its own geoclue agent
      appConfig = {
        gnome-datetime-panel = { isAllowed = true; isSystem = true; };
        gnome-color-panel = { isAllowed = true; isSystem = true; };
        "org.gnome.Shell" = { isAllowed = true; isSystem = true; };
      };
    };
    services.system-config-printer.enable = lib.mkIf config.services.printing.enable (mkDefault true);
    networking.networkmanager.enable = mkDefault true;
    services.xserver.updateDbusEnvironment = true;

    xdg.mime.enable = true;
    xdg.icons.enable = true;
    xdg.portal = {
      enable = true;
      extraPortals = [
        pkgs.nitronic-portal
        pkgs.xdg-desktop-portal-gtk
      ];
      configPackages = mkDefault [ pkgs.nitronic-session ];
    };

    # session, shell, settings daemon
    systemd.packages = [
      pkgs.nitronic-session
      pkgs.nitronic-shell
      pkgs.nitronic-daemon
    ];
    systemd.user.services.nitronic-session-monitor = {
      restartIfChanged = false;
      overrideStrategy = "asDropin";
      enableDefaultPath = false;
    };
    # GNOME's names stay as aliases: outside units order themselves against them
    # (ibus: gnome-session-initialized.target, localsearch: gnome-session.target).
    systemd.user.targets."nitronic-session".aliases = [ "gnome-session.target" ];
    systemd.user.targets."nitronic-session-initialized".aliases = [ "gnome-session-initialized.target" ];
    systemd.user.targets."nitronic-session-x11-services".wants = [ "io.github.bagel55.Nitronic.Daemon.XSettings.service" ];
    systemd.user.targets."nitronic-session-x11-services-ready".wants = [ "io.github.bagel55.Nitronic.Daemon.XSettings.service" ];
    services.udev.packages = [
      pkgs.nitronic-compositor
      pkgs.nitronic-daemon
    ];

    fonts.packages = removeExcluded [ pkgs.adwaita-fonts ];

    environment.pathsToLink = [ "/share" ];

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
    environment.systemPackages = [
      pkgs.nitronic-shell
      pkgs.nitronic-daemon
      pkgs.nitronic-settings
    ]
    ++ removeExcluded [
      pkgs.adwaita-icon-theme
      pkgs.glib # gsettings
      pkgs.gtk3.out # gtk-launch
      pkgs.glycin-thumbnailer
      pkgs.gst-thumbnailers
      pkgs.gnome-bluetooth
      pkgs.gnome-menus
      pkgs.sound-theme-freedesktop
      pkgs.xdg-user-dirs
      pkgs.xdg-user-dirs-gtk
    ];
  };
}
