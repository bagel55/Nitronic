# Starts the real shell with a virtual monitor and no screen (Mesa software rendering),
# with empty system and session buses. Fails if the shell exits or crashes, logs a
# CRITICAL from any library, a Clutter warning (an actor allocated outside the stage or
# changed mid-layout) or a GObject warning (a bad property or signal), or a shell warning
# other than those the empty session explains. Services a full session would provide
# (logind, accounts, dconf, the calendar server, the Settings app, ...) are missing on
# purpose; their warnings are expected and listed in `expected` below.
{ runCommand, dbus, mesa, nitronic-shell }:

runCommand "nitronic-headless-boot" { nativeBuildInputs = [ dbus ]; } ''
  export HOME=$PWD/home XDG_RUNTIME_DIR=$PWD/run
  mkdir -p $HOME $XDG_RUNTIME_DIR $PWD/sys
  for bus in system:$PWD/sys session:$XDG_RUNTIME_DIR; do
    cat > ''${bus%%:*}.conf <<CONF
  <busconfig><type>''${bus%%:*}</type><listen>unix:tmpdir=''${bus#*:}</listen>
  <policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>
  CONF
  done
  export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --config-file=system.conf --fork --print-address=1)
  export __EGL_VENDOR_LIBRARY_FILENAMES=${mesa}/share/glvnd/egl_vendor.d/50_mesa.json
  export LIBGL_DRIVERS_PATH=${mesa}/lib/dri LIBGL_ALWAYS_SOFTWARE=1

  dbus-run-session --config-file=session.conf -- \
    ${nitronic-shell}/bin/nitronic-shell --headless --virtual-monitor 1280x720 > log 2>&1 &
  shell=$!
  sleep 30
  alive=1; kill -0 $shell 2>/dev/null || alive=0
  cp log early
  kill $shell 2>/dev/null || true; wait $shell 2>/dev/null || true
  cat log

  if [ $alive = 0 ]; then echo "FAIL: shell exited during startup"; exit 1; fi
  fatal='-CRITICAL \*\*|Clutter-WARNING|GLib-GObject-WARNING|Segmentation|Aborted'
  expected='Status indicators: missing required core component Settings|Calendar: failed to set the calendar time range'
  { grep -E -e "$fatal" early; grep 'nitronic-shell-WARNING' early | grep -vE "$expected"; } > bad || true
  if [ -s bad ]; then echo "FAIL: errors during startup:"; cat bad; exit 1; fi
  grep -q 'Added virtual monitor' early || { echo "FAIL: no monitor"; exit 1; }
  cp early $out
''
