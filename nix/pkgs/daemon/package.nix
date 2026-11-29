{
  libnitronic,
  alsa-lib,
  bashNonInteractive,
  buildPackages,
  colord,
  cups,
  fetchurl,
  fontconfig,
  gcr_4,
  geoclue2,
  geocode-glib_2,
  gettext,
  glib,
  gnome,
  gnome-desktop,
  nitronic-session-ctl,
  gsettings-desktop-schemas,
  lib,
  libcanberra,
  libgudev,
  libgweather,
  libnotify,
  libpulseaudio,
  libx11,
  libxfixes,
  meson,
  modemmanager,
  networkmanager,
  ninja,
  perl,
  python3,
  pkg-config,
  polkit,
  replaceVars,
  stdenv,
  systemdLibs,
  tzdata,
  udevCheckHook,
  upower,
  wrapGAppsNoGuiHook,
  withSystemd ? lib.meta.availableOn stdenv.hostPlatform systemdLibs,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "nitronic-daemon";
  version = "51.1";

  __structuredAttrs = true;
  strictDeps = true;

  src = ../../../daemon;

  patches = [
    # https://gitlab.gnome.org/GNOME/gnome-settings-daemon/-/merge_requests/202
    ./add-session-ctl-option.patch

    (replaceVars ./fix-paths.patch {
      inherit tzdata;
    })
  ];

  depsBuildBuild = [
    buildPackages.stdenv.cc
    pkg-config
  ];

  nativeBuildInputs = [
    gettext
    glib
    meson
    ninja
    perl
    pkg-config
    python3
    udevCheckHook
    wrapGAppsNoGuiHook
  ];

  postInstall = ''
    # GNOME's settings ids stay installed as aliases (same paths) for outside software
    for d in $(find $out -path '*glib-2.0/schemas' -type d); do
      python3 ${../schema-aliases.py} "$d" io.github.bagel55.Nitronic.Daemon org.gnome.settings-daemon
      glib-compile-schemas "$d"
    done
  '';

  buildInputs = [
    libnitronic
    alsa-lib
    bashNonInteractive
    colord
    cups
    fontconfig
    gcr_4
    geoclue2
    geocode-glib_2
    glib
    gnome-desktop
    gsettings-desktop-schemas
    libcanberra
    libgudev
    libgweather
    libnotify
    libpulseaudio
    libx11
    libxfixes
    modemmanager
    networkmanager
    polkit
    upower
  ]
  ++ lib.optionals withSystemd [
    systemdLibs
  ];

  mesonFlags = [
    "-Dudev_dir=${placeholder "out"}/lib/udev"
    (lib.mesonBool "systemd" withSystemd)
  ]
  ++ lib.optionals withSystemd [
    "-Dgnome_session_ctl_path=${nitronic-session-ctl}/libexec/nitronic-session-ctl"
  ];

  # Default for release buildtype but passed manually because
  # we're using plain
  env.NIX_CFLAGS_COMPILE = "-DG_DISABLE_CAST_CHECKS";

  postPatch = ''
    for f in plugins/power/gsd-power-constants-update.pl; do
      chmod +x $f
      patchShebangs $f
    done
  '';

  doInstallCheck = true;

  passthru = {
    updateScript = gnome.updateScript {
      packageName = "gnome-settings-daemon";
    };
  };

  meta = {
    description = "GNOME Settings Daemon";
    homepage = "https://gitlab.gnome.org/GNOME/gnome-settings-daemon/";
    license = lib.licenses.gpl2Plus;
    teams = [ lib.teams.gnome ];
    platforms = lib.platforms.linux;
  };
})
