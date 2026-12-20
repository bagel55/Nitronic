# Runs each automation test module shell/tests/shell/automation-modules lists (installed
# with the list in the shell's `tests` output) in its own headless shell: virtual monitor, Mesa software
# rendering, private buses, with fake NetworkManager and UPower on the system bus
# (system-mocks.py) so the network and power items are built at startup and torn down
# at exit. The shell quits by itself once a module's run ends (meta_context_terminate,
# the path a logout takes); one that doesn't within the module's time gets SIGTERM and
# fails. A module fails on: its run failing, a nonzero exit or a signal, any CRITICAL,
# a Clutter or GObject warning, or a shell warning not in `expected` (read over the
# whole log, teardown included). Not in CI; run it before pushing shell changes.
{ lib, runCommand, makeFontsConf, adwaita-fonts, adwaita-icon-theme, hicolor-icon-theme, dbus, mesa, procps, python3, nitronic-shell }:

let
  python = python3.withPackages (ps: [ ps.python-dbusmock ps.dbus-python ]);
  tests = "${nitronic-shell.tests}/lib/nitronic-shell/tests";
  # Shell warnings the test session explains: services a full session has are absent.
  expected = lib.concatStringsSep "|" [
    "Status indicators: missing required core component Settings"
    # screenSaverLock's unlock prompt: the session has no GDM to verify with
    "User verifier: starting .* failed: Failed to open reauthentication channel"
  ];
in
runCommand "nitronic-shell-automation" { nativeBuildInputs = [ dbus procps python ]; } ''
  export __EGL_VENDOR_LIBRARY_FILENAMES=${mesa}/share/glvnd/egl_vendor.d/50_mesa.json
  export LIBGL_DRIVERS_PATH=${mesa}/lib/dri LIBGL_ALWAYS_SOFTWARE=1 GSETTINGS_BACKEND=memory
  # As GDM sets them for the Nitronic session, so the tested shell is the one the owner runs
  export XDG_CURRENT_DESKTOP=Nitronic XDG_SESSION_DESKTOP=nitronic DESKTOP_SESSION=nitronic
  # The session's fonts and icon theme, as the NixOS module installs them: without
  # them text and icons have no size (an empty icon's offscreen effect then logs criticals)
  export FONTCONFIG_FILE=${makeFontsConf { fontDirectories = [ adwaita-fonts ]; }}
  export XDG_DATA_DIRS=${adwaita-icon-theme}/share:${hicolor-icon-theme}/share
  fatal='CRITICAL \*\*|Clutter-WARNING|GLib-GObject-WARNING|Segmentation|Aborted|AddressSanitizer'
  failed=""
  mkdir -p $out

  # Each module with its extra shell options, as shell/tests/shell/automation-modules lists them
  while read -r m opts <&3; do
    [ -n "$m" ] || continue
    R=$PWD/$m; mkdir -p $R/home $R/run $R/sys
    for bus in system:$R/sys session:$R/run; do
      echo "<busconfig><type>''${bus%%:*}</type><listen>unix:tmpdir=''${bus#*:}</listen><policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>" > $R/''${bus%%:*}.conf
    done
    export HOME=$R/home XDG_RUNTIME_DIR=$R/run
    export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --config-file=$R/system.conf --fork --print-pid=3 --print-address=1 3>$R/sys.pid)
    python3 ${./system-mocks.py} > $R/mocks.out 2> $R/mocks.log &
    mocks=$!
    for i in $(seq 100); do grep -q ready $R/mocks.out && break; sleep 0.2; done
    grep -q ready $R/mocks.out || { cat $R/mocks.log; echo "FAIL: the fake system services didn't start"; exit 1; }

    dbus-run-session --config-file=$R/session.conf -- \
      ${nitronic-shell}/bin/nitronic-shell --headless --virtual-monitor 1280x720 $opts \
        --automation-module ${tests}/$m.so > $R/log 2>&1 &
    shell=$!
    # A module's own waits end within a few minutes; the shell exits right after.
    for i in $(seq 600); do kill -0 $shell 2>/dev/null || break; sleep 0.5; done
    if kill -0 $shell 2>/dev/null; then
      echo "the shell didn't exit after the module; SIGTERM" >> $R/bad
      pkill -TERM -P $shell -f nitronic-shell || true
      for i in $(seq 40); do kill -0 $shell 2>/dev/null || break; sleep 0.5; done
      kill -KILL $shell 2>/dev/null || true
    fi
    status=0; wait $shell || status=$?
    kill $mocks; wait $mocks 2>/dev/null || true
    kill $(cat $R/sys.pid) 2>/dev/null || true

    [ $status = 0 ] || echo "exit status $status" >> $R/bad
    grep -E -e "$fatal" $R/log >> $R/bad || true
    grep 'nitronic-shell-WARNING' $R/log | grep -vE '${expected}' >> $R/bad || true
    cp $R/log $out/$m.log
    if [ -s $R/bad ]; then
      echo "FAIL $m:"; sed 's/^/  /' $R/bad; echo "  log tail:"; tail -n 30 $R/log | sed 's/^/  /'
      failed="$failed $m"
    else
      echo "ok $m"
    fi
  done 3< <(grep -v '^#' ${tests}/automation-modules)

  if [ -n "$failed" ]; then echo "FAILED:$failed"; exit 1; fi
''
