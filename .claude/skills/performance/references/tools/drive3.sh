#!/bin/sh
# drive3.sh RUNDIR: once the idle module writes its pid, counts the shell's scheduling, syscalls and CPU for 60 s.
cd /tmp/claude-0/-home-user/08e351a1-7a3c-5329-9a47-31b76501652a/scratchpad/idle; D=$1; PF=$D/pid
for i in $(seq 1 400); do [ -s $PF ] && break; sleep 1; done
PID=$(cat $PF); echo "pid $PID" > $D/m.txt
grep -E "ctxt" /proc/$PID/status > $D/before.txt
/nix/store/xg14v105w77ysjcq3xvfqfxbli2fw74k-perf-linux-7.3.7/bin/perf stat --per-thread -e sched:sched_switch,sched:sched_wakeup,raw_syscalls:sys_enter,task-clock -p $PID -o $D/perfstat.txt -- sleep 60 &
/nix/store/xg14v105w77ysjcq3xvfqfxbli2fw74k-perf-linux-7.3.7/bin/perf trace -s -p $PID -o $D/trace.txt -- sleep 60 2>/dev/null &
wait
grep -E "ctxt" /proc/$PID/status > $D/after.txt
cat /proc/$PID/smaps_rollup > $D/smaps.txt
ls /proc/$PID/fd | wc -l > $D/fds.txt
