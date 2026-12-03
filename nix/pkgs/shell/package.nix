{
  libnitronic,
  fetchurl,
  replaceVars,
  lib,
  stdenv,
  docutils,
  meson,
  ninja,
  pkg-config,
  gnome,
  json-glib,
  gettext,
  libsecret,
  python3,
  polkit,
  networkmanager,
  gi-docgen,
  at-spi2-core,
  unzip,
  shared-mime-info,
  libgweather,
  libjxl,
  librsvg,
  webp-pixbuf-loader,
  geoclue2,
  libpulseaudio,
  libical,
  gobject-introspection,
  wrapGAppsHook4,
  libxslt,
  gcr_4,
  accountsservice,
  gdk-pixbuf,
  gdm,
  upower,
  ibus,
  libnma-gtk4,
  gnome-desktop,
  gsettings-desktop-schemas,
  glib,
  mutter,
  evolution-data-server-gtk4,
  gtk4,
  libadwaita,
  sassc,
  systemdLibs,
  pipewire,
  libgudev,
  gst_all_1,
  adwaita-icon-theme,
  glycin-loaders,
  gnome-bluetooth,
  gnome-clocks,
  gnome-settings-daemon,
  lcms2,
  libgbm,
  libGL,
  libxi,
  libx11,
  libxkbcommon,
  libsoup_3,
  libxml2,
  webkitgtk_6_0,
  cairo,
  libglycin,
  # ASan+UBSan build with the automation test modules installed (the testing skill)
  sanitize ? false,
}:

let
  pythonEnv = python3.withPackages (ps: with ps; [ pygobject3 ]);
in
stdenv.mkDerivation (finalAttrs: {
  pname = "nitronic-shell" + lib.optionalString sanitize "-sanitized";
  version = "51.1";

  outputs = [
    "out"
    "devdoc"
  ];

  src = ../../../shell;

  patches = [
    # Use absolute path for libshew installation to make our patched gobject-introspection
    # aware of the location to hardcode in the generated GIR file.
    ./shew-gir-path.patch

    # Detect profile switches even when icon directory mtimes are unchanged.
    ./icon-theme-directory-identity.patch
  ];

  nativeBuildInputs = [
    docutils # for rst2man
    meson
    python3
    ninja
    pkg-config
    gettext
    gi-docgen
    wrapGAppsHook4
    sassc
    libxslt.bin
    gobject-introspection
  ];

  buildInputs = [
    libnitronic
    systemdLibs
    gsettings-desktop-schemas
    glib
    gcr_4
    accountsservice
    libsecret
    polkit
    gdk-pixbuf
    librsvg
    networkmanager
    mutter
    libpulseaudio
    evolution-data-server-gtk4
    libical
    gtk4
    libadwaita
    gdm
    geoclue2
    adwaita-icon-theme
    gnome-bluetooth
    gnome-clocks # schemas needed
    at-spi2-core
    upower
    ibus
    gnome-desktop
    gnome-settings-daemon
    lcms2 # required by mutter-clutter
    libgbm
    libGL # for egl, required by mutter-clutter
    libxi # required by libmutter
    libx11
    libxkbcommon
    libsoup_3
    libxml2
    cairo
    json-glib
    libglycin

    # recording
    pipewire
    gst_all_1.gstreamer
    gst_all_1.gst-plugins-base
    gst_all_1.gst-plugins-good

    # not declared at build time, but typelib is needed at runtime
    libgudev
    libgweather
    libnma-gtk4
    webkitgtk_6_0 # for nitronic-shell-portal-helper

    # for tools
    pythonEnv
  ];

  mesonFlags = [
    "-Dgtk_doc=true"
    "-Dtests=false"
  ]
  ++ lib.optionals sanitize [
    "-Db_sanitize=address,undefined"
    "-Db_lundef=false"
    "-Dautomation_tests=true"
  ];

  # Frame pointers and no stripping keep sanitizer stacks readable.
  env = lib.optionalAttrs sanitize { NIX_CFLAGS_COMPILE = "-fno-omit-frame-pointer -g"; };
  dontStrip = sanitize;

  postPatch = ''
    patchShebangs \
      src/data-to-c.py \
      build-aux/generate-app-list.py

    # We can generate it ourselves.
    rm -f man/gnome-shell.1
    rm data/theme/gnome-shell-{light,dark}.css
  '';

  preInstall = ''
    # gnome-shell contains GSettings schema overrides for Mutter.
    schemadir="$out/share/glib-2.0/schemas"
    mkdir -p "$schemadir"
    cp "${glib.getSchemaPath mutter}/io.github.bagel55.Nitronic.Compositor.gschema.xml" "$schemadir"
  '';

  postInstall = ''
    # GNOME's settings ids stay installed as aliases (same paths) for outside software
    for d in $(find $out -path '*glib-2.0/schemas' -type d); do
      python3 ${../schema-aliases.py} "$d" io.github.bagel55.Nitronic.Shell org.gnome.shell
      glib-compile-schemas "$d"
    done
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

  preFixup = ''
    gappsWrapperArgs+=(
      --prefix XDG_DATA_DIRS : ${
        lib.makeSearchPath "share" [
          # Until glib’s xdgmime is patched
          # Fixes “Failed to load resource:///org/gnome/shell/theme/noise-texture.png: Unrecognized image file format”
          shared-mime-info
          # For background images https://gitlab.gnome.org/GNOME/mutter/-/merge_requests/4554
          glycin-loaders
        ]
      }
    )
  '';

  postFixup = ''
    # GStreamer plugins, GIO modules (TLS for the portal helper) and schemas.
    for helper in nitronic-shell-screencast-service nitronic-shell-portal-helper; do
      wrapGApp $out/libexec/$helper
    done

    # Cannot be in postInstall, otherwise _multioutDocs hook in preFixup will move right back.
    moveToOutput "share/doc" "$devdoc"
  '';

  separateDebugInfo = !sanitize;

  passthru = {
    mozillaPlugin = "/lib/mozilla/plugins";
    updateScript = gnome.updateScript {
      packageName = "gnome-shell";
    };
  };

  strictDeps = true;

  meta = {
    description = "Core user interface for the GNOME desktop";
    homepage = "https://gitlab.gnome.org/GNOME/gnome-shell";
    changelog = "https://gitlab.gnome.org/GNOME/gnome-shell/-/blob/${finalAttrs.version}/NEWS?ref_type=tags";
    license = lib.licenses.gpl2Plus;
    identifiers.cpeParts = lib.meta.cpeFullVersionWithVendor "gnome" finalAttrs.version;
    teams = [ lib.teams.gnome ];
    platforms = lib.platforms.linux;
  };

})
