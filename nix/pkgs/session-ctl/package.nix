{
  lib,
  stdenv,
  fetchFromGitHub,
  meson,
  ninja,
  pkg-config,
  glib,
  systemdLibs,
  wrapGAppsHook3,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "nitronic-session-ctl";
  version = "50.0";

  src = ../../../session-ctl;

  nativeBuildInputs = [
    meson
    ninja
    pkg-config
    wrapGAppsHook3
  ];

  buildInputs = [
    glib
    systemdLibs
  ];

  meta = {
    description = "Nitronic session control helper";
    homepage = "https://github.com/bagel55/nitronic";
    license = lib.licenses.gpl2Plus;
    teams = [ lib.teams.gnome ];
    platforms = lib.platforms.linux;
  };
})
