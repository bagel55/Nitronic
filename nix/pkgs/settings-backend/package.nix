{
  lib,
  stdenv,
  meson,
  ninja,
  pkg-config,
  glib,
  dconf,
}:

stdenv.mkDerivation {
  pname = "nitronic-settings-backend";
  version = "1.0";

  src = ../../../settings-backend;

  nativeBuildInputs = [
    meson
    ninja
    pkg-config
  ];

  buildInputs = [
    glib
    dconf
  ];

  meta = {
    description = "Nitronic settings backend: Nitronic's settings as text in ~/.config/nitronic";
    homepage = "https://github.com/bagel55/nitronic";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
