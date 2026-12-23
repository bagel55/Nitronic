# The waste check (the performance skill): counts, never times, of what the shell does
# at idle, from start to leisure and on each daily path, held against a committed
# baseline (shell/tests/waste-baseline.json) so waste can't creep back. `report` runs
# the waste modules (nix/tests/waste-run.sh) and writes report.json; the check compares
# it with the baseline and fails when a count rose. A cut that lowers a count lowers
# the baseline in the same commit (`python3 nix/tests/waste.py baseline <report.json>
# shell/tests/waste-baseline.json`). In the sandbox there is no bpftrace or perf (no
# root, no tracefs), so the counts come from inside the shell (waste-counters.c,
# preloaded), strace and a bus monitor; `nix run .#waste-report` adds bpftrace's view
# as root. Not in CI; run it before pushing shell changes.
{ lib, runCommand, makeFontsConf, adwaita-fonts, adwaita-icon-theme, hicolor-icon-theme,
  dbus, mesa, procps, strace, util-linux, python3, nitronic-shell }:

let
  python = python3.withPackages (ps: [ ps.python-dbusmock ps.dbus-python ps.pygobject3 ]);

  # A session has apps: the dash's defaults, the default Utilities and System
  # folders' apps, and a page and more of others, so the app cache, the dash
  # and the app grid with its folders do the work they do on a real login.
  # Icons are the theme's own (an app's would be its package's).
  apps = let
    icons = [ "audio-x-generic" "computer" "drive-harddisk" "folder-music" "folder-pictures"
              "font-x-generic" "image-x-generic" "input-gaming" "network-server" "package-x-generic"
              "printer" "scanner" "text-html" "text-x-generic" "text-x-script" "user-home"
              "video-x-generic" "x-office-document" "x-office-drawing" "x-office-presentation"
              "x-office-spreadsheet" "x-office-addressbook" "camera-web" "phone" ];
    named = [
      [ "org.gnome.Epiphany" "Web" "" ] [ "org.gnome.Calendar" "Calendar" "" ]
      [ "org.gnome.Nautilus" "Files" "" ] [ "org.gnome.Software" "Software" "" ]
      [ "org.gnome.TextEditor" "Text Editor" "" ] [ "org.gnome.Calculator" "Calculator" "" ]
      [ "org.gnome.FileRoller" "File Roller" "Utility;" ] [ "org.gnome.font-viewer" "Fonts" "Utility;" ]
      [ "org.gnome.Loupe" "Image Viewer" "Graphics;" ] [ "org.gnome.Papers" "Document Viewer" "Office;" ]
      [ "org.gnome.Decibels" "Audio Player" "AudioVideo;" ] [ "org.gnome.baobab" "Disk Usage" "System;" ]
      [ "org.gnome.SystemMonitor" "System Monitor" "System;" ] [ "org.gnome.Logs" "Logs" "System;" ]
      [ "org.gnome.DiskUtility" "Disks" "System;" ]
    ];
    others = lib.genList (i: [ "org.nitronic.WasteApp${toString i}" "App ${toString i}" "Utility;" ]) 32;
    entry = i: app: ''
      cat > $out/share/applications/${builtins.elemAt app 0}.desktop <<EOF
      [Desktop Entry]
      Type=Application
      Name=${builtins.elemAt app 1}
      Exec=true
      Icon=${builtins.elemAt icons (lib.mod i (builtins.length icons))}
      Categories=${builtins.elemAt app 2}
      EOF
    '';
  in runCommand "nitronic-waste-apps" { } ''
    mkdir -p $out/share/applications
    ${lib.concatStrings (lib.imap0 entry (named ++ others))}
  '';

  # What the runs need in their environment, as automation.nix sets it: software GL,
  # the Nitronic session's names, its fonts and icon theme
  env = ''
    export __EGL_VENDOR_LIBRARY_FILENAMES=${mesa}/share/glvnd/egl_vendor.d/50_mesa.json
    export LIBGL_DRIVERS_PATH=${mesa}/lib/dri LIBGL_ALWAYS_SOFTWARE=1 GSETTINGS_BACKEND=memory
    export XDG_CURRENT_DESKTOP=Nitronic XDG_SESSION_DESKTOP=nitronic DESKTOP_SESSION=nitronic
    export FONTCONFIG_FILE=${makeFontsConf { fontDirectories = [ adwaita-fonts ]; }}
    export XDG_DATA_DIRS=${apps}/share:${adwaita-icon-theme}/share:${hicolor-icon-theme}/share
    export NITRONIC_SHELL=${nitronic-shell} WASTE_TESTS=${nitronic-shell.tests}/lib/nitronic-shell/tests
    export WASTE_PY=${./waste.py} SYSTEM_MOCKS=${./system-mocks.py}
    export PATH=${lib.makeBinPath [ dbus procps strace util-linux python ]}:$PATH
  '';

  report = runCommand "nitronic-shell-waste-report" { } ''
    ${env}
    mkdir -p $out
    # A NixOS system has every Nix profile folder nixpkgs' GLib watches for apps
    # (nix/nixos makes them), and GLib polls a missing one every 4 s; the sandbox
    # has none. So the runs see them in a private mount namespace: a copy of /etc
    # with profiles/per-user, and a /nix with var/nix/profiles/per-user/<user>
    # beside the store. waste-run.sh makes each run's ~/.local/state/nix/profiles.
    ns=$PWD/ns
    mkdir -p $ns/etc/profiles/per-user $ns/nix/store $ns/nix/var/nix/profiles/per-user/$(id -un)
    cp -a /etc/. $ns/etc/
    status=0
    unshare --user --map-current-user --mount --keep-caps sh -c "
      mount --rbind /nix/store $ns/nix/store && mount --rbind $ns/nix /nix && mount --bind $ns/etc /etc &&
      exec setpriv --inh-caps=-all --ambient-caps=-all bash ${./waste-run.sh} $PWD/runs" || status=$?
    for m in runs/*/; do
      n=$(basename $m); mkdir -p $out/$n
      cp $m/log $m/bus.jsonl $m/*.strace $m/out/*.json $out/$n/ 2>/dev/null || true
    done
    [ $status = 0 ] || exit $status
    cp runs/report.json $out/
  '';
in
runCommand "nitronic-shell-waste" {
  nativeBuildInputs = [ python3 ];
  passthru = { inherit report env; };
} ''
  python3 ${./waste.py} compare ${report}/report.json ${../../shell/tests/waste-baseline.json}
  mkdir -p $out
  cp ${report}/report.json $out/
''
