#!/bin/sh
# Run a shell build headless with a test module, on private buses, and print the run's folder (its log is <folder>/log).
#   run-module.sh SHELL_OUT MODULE.so [-- extra shell args]
# SHELL_OUT is a nitronic-shell store path (nix build --print-out-paths .#nitronic-shell). Environment:
#   TMO=seconds (default 120), MESA=<mesa store path> (default: built from $NIXPKGS, default nixpkgs),
#   GDB=0 to run without gdb; any variable a module reads (e.g. SMOKE_LIBEXEC) is passed through when named in PASS.
set -eu
SH=$1; MOD=$2; shift 2; [ "${1:-}" = "--" ] && shift
MESA=${MESA:-$(nix build --no-link --print-out-paths "${NIXPKGS:-nixpkgs}#mesa" | head -1)}
R=$(mktemp -d "${TMPDIR:-/tmp}/nitronic-run.XXXX"); mkdir "$R/home" "$R/run" "$R/sys" "$R/out"
for t in system:sys session:run; do
  printf '<busconfig><type>%s</type><listen>unix:tmpdir=%s</listen><policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>' \
    "${t%:*}" "$R/${t#*:}" > "$R/${t%:*}.conf"
done
SA=$(dbus-daemon --config-file="$R/system.conf" --fork --print-address=1 | head -1)
PASSENV=""; for v in ${PASS:-}; do eval "PASSENV=\"\$PASSENV $v=\${$v:-}\""; done
DBG=""; if [ "${GDB:-1}" != 0 ] && command -v gdb >/dev/null; then DBG="gdb -batch -ex run -ex bt -ex 'info threads' --args"; fi
eval env -i PATH=/usr/bin:/bin HOME="$R/home" XDG_RUNTIME_DIR="$R/run" GSETTINGS_BACKEND=memory \
  DBUS_SYSTEM_BUS_ADDRESS="$SA" OSD_TEST_OUT="$R/out" $PASSENV \
  __EGL_VENDOR_LIBRARY_FILENAMES="$MESA/share/glvnd/egl_vendor.d/50_mesa.json" LIBGL_DRIVERS_PATH="$MESA/lib/dri" \
  LIBGL_ALWAYS_SOFTWARE=1 G_DEBUG=fatal-criticals \
  timeout "${TMO:-120}" dbus-run-session --config-file="$R/session.conf" -- \
  $DBG "$SH/bin/nitronic-shell" --headless --virtual-monitor 1280x720 --automation-module "$MOD" "$@" > "$R/log" 2>&1 || echo "exit status $?" >> "$R/log"
pkill -f "$R/system.conf" || true
echo "$R"
