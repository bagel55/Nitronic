{
  libnitronic,
  stdenv,
  lib,
  fetchurl,
  fontconfig,
  glib,
  gnome,
  gnome-desktop,
  gsettings-desktop-schemas,
  gtk4,
  libadwaita,
  libjxl,
  librsvg,
  meson,
  ninja,
  pkg-config,
  wayland,
  wayland-scanner,
  webp-pixbuf-loader,
  wrapGAppsHook4,
  xdg-desktop-portal,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "nitronic-portal";
  version = "51.0";

  src = ../../../portal;

  nativeBuildInputs = [
    meson
    ninja
    pkg-config
    wayland-scanner
    wrapGAppsHook4
  ];

  buildInputs = [
    libnitronic
    fontconfig
    glib
    gsettings-desktop-schemas # settings exposed by settings portal
    gtk4
    libadwaita
    gnome-desktop
    xdg-desktop-portal
    wayland # required by GTK 4
  ];

  mesonFlags = [
    "-Dsystemduserunitdir=${placeholder "out"}/lib/systemd/user"
  ];

  postInstall = ''
    # Pull in WebP and JXL support for gnome-backgrounds.
    # In postInstall to run before gappsWrapperArgsHook.
    export GDK_PIXBUF_MODULE_FILE="${
      gnome._gdkPixbufCacheBuilder_DO_NOT_USE {
        extraLoaders = [
          libjxl
          librsvg
          webp-pixbuf-loader
        ];
      }
    }"
  '';

  passthru = {
    updateScript = gnome.updateScript {
      packageName = "xdg-desktop-portal-gnome";
    };
  };

  meta = {
    description = "Backend implementation for xdg-desktop-portal for the GNOME desktop environment";
    homepage = "https://gitlab.gnome.org/GNOME/xdg-desktop-portal-gnome";
    teams = [ lib.teams.gnome ];
    platforms = lib.platforms.linux;
    license = lib.licenses.lgpl21Plus;
  };
})
