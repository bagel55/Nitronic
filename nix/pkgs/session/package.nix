{
  libnitronic,
  fetchurl,
  lib,
  stdenv,
  replaceVars,
  meson,
  ninja,
  pkg-config,
  gnome,
  gobject-introspection,
  glib,
  gsettings-desktop-schemas,
  gnome-desktop,
  gnome-settings-daemon,
  gnome-shell,
  dbus,
  xmlto,
  docbook_xsl,
  docbook_xml_dtd_45,
  libxslt,
  gettext,
  systemdLibs,
  nitronic-session-ctl,
  wrapGAppsNoGuiHook,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "nitronic-session";
  version = "51.0";

  outputs = [
    "out"
    "sessions"
  ];

  src = ../../../session;

  patches = [
    # https://github.com/NixOS/nixpkgs/pull/48517
    ./nixos_set_environment_done.patch
  ];

  nativeBuildInputs = [
    gobject-introspection.setupHook
    meson
    ninja
    pkg-config
    gettext
    xmlto
    libxslt
    docbook_xsl
    docbook_xml_dtd_45
    dbus # for DTD
    wrapGAppsNoGuiHook
  ];

  buildInputs = [
    libnitronic
    glib
    gnome-desktop
    gnome-settings-daemon
    gsettings-desktop-schemas
    systemdLibs
  ];

  postPatch = ''
    # Use nitronic-session-ctl from its own package (see session-ctl/README.md)
    original="@libexecdir@/nitronic-session-ctl"
    replacement="${nitronic-session-ctl}/libexec/nitronic-session-ctl"

    find data/ -type f -name "*.service.in" -exec sed -i \
      -e s,$original,$replacement,g \
      {} +
  '';

  # We move the GNOME sessions to another output since gnome-session is a dependency of
  # GDM itself. If we do not hide them, it will show broken GNOME sessions when GDM is
  # enabled without proper GNOME installation.
  postInstall = ''
    mkdir $sessions
    moveToOutput share/wayland-sessions "$sessions"

    # Our provided one is being used
    rm -rf $out/libexec/nitronic-session-ctl
  '';

  preFixup = ''
    gappsWrapperArgs+=(
      --suffix XDG_DATA_DIRS : "${gnome-shell}/share"
      --suffix XDG_CONFIG_DIRS : "${gnome-settings-daemon}/etc/xdg"
    )
  '';

  separateDebugInfo = true;

  passthru = {
    updateScript = gnome.updateScript {
      packageName = "nitronic-session";
    };
    providedSessions = [
      "nitronic"
    ];
  };

  meta = {
    description = "GNOME session manager";
    homepage = "https://gitlab.gnome.org/GNOME/gnome-session";
    changelog = "https://gitlab.gnome.org/GNOME/gnome-session/-/blob/${finalAttrs.version}/NEWS?ref_type=tags";
    license = lib.licenses.gpl2Plus;
    teams = [ lib.teams.gnome ];
    platforms = lib.platforms.linux;
  };
})
