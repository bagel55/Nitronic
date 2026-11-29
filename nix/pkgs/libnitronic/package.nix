{
  lib,
  stdenv,
  meson,
  ninja,
}:

stdenv.mkDerivation {
  pname = "libnitronic";
  version = "0.1.0";

  src = ../../../libnitronic;

  nativeBuildInputs = [
    meson
    ninja
  ];

  meta = {
    description = "Nitronic's shared definitions (D-Bus interfaces used by several components)";
    homepage = "https://github.com/bagel55/nitronic";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
