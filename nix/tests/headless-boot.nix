# Starts the real shell with a virtual monitor and no screen (Mesa software rendering),
# with empty system and session buses, then stops it with SIGTERM as a session's end
# does. Fails if the shell exits or crashes during startup, doesn't exit cleanly within
# 20 s of SIGTERM, or logs, at any point up to its exit, a CRITICAL from any library, a
# Clutter warning (an actor allocated outside the stage or changed mid-layout) or a
# GObject warning (a bad property or signal), or a shell warning other than those the
# empty session explains. Services a full session would provide
# (logind, accounts, dconf, the calendar server, the Settings app, ...) are missing on
# purpose; most log at debug, and the warnings they do cause are listed in `expected` below. The shell runs
# under the session's desktop names (session/data/nitronic.desktop.in.in), and the
# check fails if GNOME's window-manager defaults (the shell's schema override) don't
# hold there: they once went missing for every login when the desktop name changed.
# While the shell runs, each of its D-Bus activated helpers is stopped and then
# started by a call, which must succeed: a helper that took its name before its
# object was up answered that call "Object does not exist", and the record button
# failed that way on the owner's desktop.
{ runCommand, dbus, glib, mesa, procps, nitronic-shell }:

runCommand "nitronic-headless-boot" { nativeBuildInputs = [ dbus procps ]; } ''
  export HOME=$PWD/home XDG_RUNTIME_DIR=$PWD/run
  mkdir -p $HOME $XDG_RUNTIME_DIR $PWD/sys
  for bus in system:$PWD/sys session:$XDG_RUNTIME_DIR; do
    cat > ''${bus%%:*}.conf <<CONF
  <busconfig><type>''${bus%%:*}</type><listen>unix:tmpdir=''${bus#*:}</listen>
  <policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>
  CONF
  done
  sed -i "s|<listen>.*</listen>|<listen>unix:path=$XDG_RUNTIME_DIR/bus</listen><servicedir>${nitronic-shell}/share/dbus-1/services</servicedir>|" session.conf
  export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --config-file=system.conf --fork --print-address=1)
  export __EGL_VENDOR_LIBRARY_FILENAMES=${mesa}/share/glvnd/egl_vendor.d/50_mesa.json
  export LIBGL_DRIVERS_PATH=${mesa}/lib/dri LIBGL_ALWAYS_SOFTWARE=1
  # As GDM sets them for the Nitronic session
  export XDG_CURRENT_DESKTOP=Nitronic XDG_SESSION_DESKTOP=nitronic DESKTOP_SESSION=nitronic

  # The shell's compiled schemas, read under the session's desktop names
  for key in dynamic-workspaces edge-tiling attach-modal-dialogs workspaces-only-on-primary \
             focus-change-on-pointer-rest; do
    value=$(GSETTINGS_BACKEND=memory GSETTINGS_SCHEMA_DIR=${glib.getSchemaPath nitronic-shell} \
      ${glib.bin}/bin/gsettings get io.github.bagel55.Nitronic.Compositor $key)
    [ "$value" = true ] || { echo "FAIL: compositor $key is $value under XDG_CURRENT_DESKTOP=$XDG_CURRENT_DESKTOP, GNOME's default is true"; exit 1; }
  done

  dbus-run-session --config-file=session.conf -- \
    ${nitronic-shell}/bin/nitronic-shell --headless --virtual-monitor 1280x720 > log 2>&1 &
  shell=$!
  sleep 30
  alive=1; kill -0 $shell 2>/dev/null || alive=0
  if [ $alive = 0 ]; then cat log; echo "FAIL: shell exited during startup"; exit 1; fi

  # name, object path, method and its arguments, for each activated helper
  activated=0
  while read -r name path method args; do
    binary=$(sed -n 's|^Exec=.*/||p' ${nitronic-shell}/share/dbus-1/services/$name.service)
    pattern="[''${binary:0:1}]''${binary:1}"
    for round in 1 2 3 4 5; do
      pkill -f "$pattern" || true
      for i in $(seq 50); do pgrep -f "$pattern" > /dev/null || break; sleep 0.1; done
      # an error the helper itself sends back (the screensaver's, with no lock
      # screen in this session) is an answer; these mean nothing answered
      DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus \
        dbus-send --session --print-reply --reply-timeout=10000 --dest=$name $path $method $args \
        > reply 2>&1 || true
      if grep -qE 'UnknownMethod|UnknownObject|UnknownInterface|ServiceUnknown|NoReply|Timeout|Spawn' reply; then
        cat log reply; echo "FAIL: $name didn't answer the call that started it (round $round)"; exit 1
      fi
    done
    activated=$((activated + 1))
  done <<CALLS
  io.github.bagel55.Nitronic.Shell.Screencast /io/github/bagel55/Nitronic/Shell/Screencast org.freedesktop.DBus.Properties.Get string:io.github.bagel55.Nitronic.Shell.Screencast string:ScreencastSupported
  io.github.bagel55.Nitronic.Shell.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications.GetServerInformation
  org.gnome.ScreenSaver /org/gnome/ScreenSaver org.gnome.ScreenSaver.GetActive
  CALLS
  [ $activated = 3 ] || { echo "FAIL: only $activated of 3 helpers checked"; exit 1; }

  # SIGTERM the shell itself (dbus-run-session's other child is the bus)
  pkill -TERM -P $shell -f nitronic-shell
  for i in $(seq 40); do kill -0 $shell 2>/dev/null || break; sleep 0.5; done
  stopped=1; kill -0 $shell 2>/dev/null && { stopped=0; kill -KILL $shell; }
  status=0; wait $shell || status=$?
  cat log

  if [ $stopped = 0 ]; then echo "FAIL: shell didn't exit within 20 s of SIGTERM"; exit 1; fi
  if [ $status != 0 ]; then echo "FAIL: shell exited with status $status after SIGTERM"; exit 1; fi
  fatal='CRITICAL \*\*|Clutter-WARNING|GLib-GObject-WARNING|Segmentation|Aborted'
  expected='Status indicators: missing required core component Settings'
  { grep -E -e "$fatal" log; grep 'nitronic-shell-WARNING' log | grep -vE "$expected"; } > bad || true
  if [ -s bad ]; then echo "FAIL: errors during startup or shutdown:"; cat bad; exit 1; fi
  grep -q 'Added virtual monitor' log || { echo "FAIL: no monitor"; exit 1; }
  cp log $out
''
