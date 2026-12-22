#!/bin/bash
# Probe only: what the deadline capacity follows.
D="$(cat /vm/workspace)/deadline"
K=/proc/sys/kernel
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug
F=/sys/kernel/debug/sched/fair_server
put() { if echo "$2" > "$1"; then echo "put $1 $2: ok"; else echo "put $1 $2: refused"; fi; }
now() {
  echo "-- rt $(cat $K/sched_rt_runtime_us)/$(cat $K/sched_rt_period_us) online $(cat /sys/devices/system/cpu/online)"
  "$D" fill 0
}
rt() { put $K/sched_rt_period_us "$2"; put $K/sched_rt_runtime_us "$1"; now; "$D" mask d; }
uname -r
echo "## start"; ls -d /sys/kernel/debug/sched/*server* ; grep . $F/cpu*/{runtime,period}; now
echo "## runtime"
for r in 950000 900000 500000 50000 40000 0 -1; do rt "$r" 1000000; done
echo "## period"
rt 1000000 1000000; rt 1000000 2000000; rt 500000 500000
put $K/sched_rt_runtime_us 1000000; put $K/sched_rt_period_us 1000000; now
echo "## settings with deadline tasks there"
"$D" fill 3 & sleep 1.5; put $K/sched_rt_runtime_us 950000; cat $K/sched_rt_runtime_us; wait
put $K/sched_rt_runtime_us 1000000
echo "## fair server of one CPU"
for v in 0 100000000 50000000; do put $F/cpu1/runtime $v; grep . $F/cpu*/runtime; now; done
echo "## offline and back"
put /sys/devices/system/cpu/cpu1/online 0; now; put /sys/devices/system/cpu/cpu1/online 1; now
grep . $F/cpu*/runtime
grep -E "dl_bw" /sys/kernel/debug/sched/debug | head -12
echo "## end"
