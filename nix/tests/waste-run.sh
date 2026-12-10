# waste-run.sh RUNS: runs the waste modules, each in its own headless shell with
# waste-counters preloaded, private buses watched by waste.py's monitor and the
# fake system services, writing each run's counts, bus log and strace log
# under RUNS/<module>, then RUNS/report.json. Run by nix/tests/waste.nix (the
# check) and the waste-report app, which set the environment: NITRONIC_SHELL,
# WASTE_TESTS (the shell's tests dir), WASTE_PY, SYSTEM_MOCKS, and the session's
# fonts and icons. WASTE_MODULES, if set, runs only those modules (no report).
runs=$1
fatal='CRITICAL \*\*|Clutter-WARNING|GLib-GObject-WARNING|Segmentation|Aborted|AddressSanitizer'
# A session's services the test buses lack; outside the sandbox (the report app) the
# container's /run/systemd/seats makes the shell look for a logind that isn't there
expected='Status indicators: missing required core component Settings|org.freedesktop.login1 was not provided'
failed=""

for m in ${WASTE_MODULES:-wasteStartup wasteIdle wastePaths}; do
  R=$runs/$m; mkdir -p $R/home $R/run $R/sys $R/out
  # The user's Nix profile folder, which GLib watches as on a NixOS system, and
  # the config folder every home has: made by the shell at its start in an empty
  # home, it reads to GLib's app info monitor as apps changed, firing an app
  # cache reload, icon rescans and an app grid rebuild that no real login has
  mkdir -p $R/home/.local/state/nix/profiles $R/home/.config
  for bus in system:$R/sys session:$R/run; do
    echo "<busconfig><type>${bus%%:*}</type><listen>unix:tmpdir=${bus#*:}</listen><policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>" > $R/${bus%%:*}.conf
  done
  export HOME=$R/home XDG_RUNTIME_DIR=$R/run
  export DBUS_SYSTEM_BUS_ADDRESS=$(dbus-daemon --config-file=$R/system.conf --fork --print-pid=3 --print-address=1 3>$R/sys.pid)
  export DBUS_SESSION_BUS_ADDRESS=$(dbus-daemon --config-file=$R/session.conf --fork --print-pid=3 --print-address=1 3>$R/session.pid)
  [ -n "$DBUS_SYSTEM_BUS_ADDRESS" ] && [ -n "$DBUS_SESSION_BUS_ADDRESS" ] || { echo "FAIL: the buses didn't start (a socket path over 108 bytes?)"; exit 1; }
  python3 $SYSTEM_MOCKS > $R/mocks.out 2> $R/mocks.log &
  mocks=$!
  python3 $WASTE_PY monitor $R/bus.jsonl session=$DBUS_SESSION_BUS_ADDRESS system=$DBUS_SYSTEM_BUS_ADDRESS 2> $R/monitor.log &
  monitor=$!
  for i in $(seq 100); do grep -q ready $R/mocks.out && [ -e $R/bus.jsonl.ready ] && break; sleep 0.2; done
  grep -q ready $R/mocks.out || { cat $R/mocks.log; echo "FAIL: the fake system services didn't start"; exit 1; }
  [ -e $R/bus.jsonl.ready ] || { cat $R/monitor.log; echo "FAIL: the bus monitor didn't start"; exit 1; }

  shell="$NITRONIC_SHELL/bin/nitronic-shell --headless --virtual-monitor 1280x720 --automation-module $WASTE_TESTS/$m.so"
  preload="LD_PRELOAD=$WASTE_TESTS/waste-counters.so"
  if [ $m = wasteStartup ]; then
    # Files opened from exec, the dynamic linker's searches included; seccomp
    # stops only on the traced calls, so the rest of startup runs untouched
    strace -f -Y --seccomp-bpf -e trace=open,openat,openat2,execve,clone,clone3,fork,vfork \
      -E $preload -E WASTE_FROM_START=1 -E WASTE_OUT=$R/out -o $R/startup.strace $shell > $R/log 2>&1 &
  else
    # The idle module keeps its test window through minutes with no call to the helper
    env $preload WASTE_OUT=$R/out NITRONIC_SHELL_PERF_HELPER_IDLE_TIMEOUT=900 $shell > $R/log 2>&1 &
  fi
  pid=$!

  strace_pid=""
  for i in $(seq 1800); do
    kill -0 $pid 2>/dev/null || break
    # The idle module asks for strace for its syscall window, and says when to let go
    if [ -e $R/out/strace-attach ] && [ -z "$strace_pid" ]; then
      strace -f -Y -o $R/idle.strace -p $(cat $R/out/strace-attach) 2> $R/strace.err &
      strace_pid=$!
      for j in $(seq 100); do grep -q attached $R/strace.err && break; sleep 0.1; done
      sleep 1; touch $R/out/strace-attached
    fi
    if [ -e $R/out/strace-detach ] && [ -n "$strace_pid" ] && [ -e $R/out/strace-attached ]; then
      kill -INT $strace_pid; wait $strace_pid 2>/dev/null || true
      rm $R/out/strace-attached
    fi
    sleep 0.5
  done
  if kill -0 $pid 2>/dev/null; then
    echo "the shell didn't exit after the module; SIGTERM" >> $R/bad
    pkill -TERM -P $pid || true; kill -TERM $pid 2>/dev/null || true
    sleep 5; kill -KILL $pid 2>/dev/null || true
  fi
  status=0; wait $pid || status=$?
  kill $mocks $monitor 2>/dev/null; wait $mocks $monitor 2>/dev/null || true
  kill $(cat $R/sys.pid) $(cat $R/session.pid) 2>/dev/null || true

  [ $status = 0 ] || echo "exit status $status" >> $R/bad
  grep -E -e "$fatal" $R/log >> $R/bad || true
  grep 'nitronic-shell-WARNING' $R/log | grep -vE "$expected" >> $R/bad || true
  if [ -s $R/bad ]; then
    echo "FAIL $m:"; sed 's/^/  /' $R/bad; echo "  log tail:"; tail -n 30 $R/log | sed 's/^/  /'
    failed="$failed $m"
  else
    echo "ok $m"
  fi
done

[ -z "$failed" ] || { echo "FAILED:$failed"; exit 1; }
# WASTE_MODULES picks some modules for a quick look; the report needs all three
[ -n "$WASTE_MODULES" ] || python3 $WASTE_PY report $runs $runs/report.json
