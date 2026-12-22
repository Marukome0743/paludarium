#!/bin/bash
# Probe only: what the deadline capacity follows, one group for each boot
# (probe=<group> on the kernel's command line). No CPU goes offline here.
D="$(cat /vm/workspace)/deadline"
K=/proc/sys/kernel
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug
F=/sys/kernel/debug/sched/fair_server
group=$(sed -n 's/.*probe=\([a-z]*\).*/\1/p' /proc/cmdline)
put() { if echo "$2" > "$1"; then echo "put $1 $2: ok"; else echo "put $1 $2: refused"; fi; }
now() {
  echo "-- rt $(cat $K/sched_rt_runtime_us)/$(cat $K/sched_rt_period_us)"
  "$D" fill 0
  sleep 0.3
}
rt() { put $K/sched_rt_period_us "$2"; put $K/sched_rt_runtime_us "$1"; now; }
echo "## $group on $(uname -r), online $(cat /sys/devices/system/cpu/online)"
case $group in
  start) ls -d /sys/kernel/debug/sched/*server*; grep . $F/cpu*/{runtime,period}; now; now ;;
  runtime) for r in 950000 900000 500000 100000 60000; do rt $r 1000000; done ;;
  low) for r in 50000 40000 0; do rt $r 1000000; "$D" mask d; done ;;
  off) rt -1 1000000; "$D" mask d; "$D" mask f ;;
  period) rt 1000000 2000000; rt 500000 500000; rt 475000 500000 ;;
  tasks) "$D" fill 3 & sleep 1.5; put $K/sched_rt_runtime_us 950000; cat $K/sched_rt_runtime_us; wait ;;
  fair) for v in 0 100000000 50000000; do put $F/cpu1/runtime $v; grep . $F/cpu*/runtime; now; done ;;
esac
echo "## end of $group"
