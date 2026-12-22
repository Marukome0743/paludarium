#!/bin/bash
# Probe only: deadline admission, perf and the CPU a thread is on, with a CPU
# offline.
D="$(cat /vm/workspace)/deadline"
one=/sys/devices/system/cpu/cpu1/online
all() {
  echo "online $(cat /sys/devices/system/cpu/online) of $(cat /sys/devices/system/cpu/possible)"
  "$D" fill 0
  for m in f d 2 3f; do "$D" mask "$m"; done
  for c in 0 1 5 6; do "$D" perf "$c"; done
}
turn() { if echo "$1" > "$one"; then echo "cpu1 $1: ok"; else echo "cpu1 $1: refused"; fi; }
uname -r
grep . /proc/sys/kernel/sched_rt_{runtime,period}_us
echo "## all online"; all
echo "## one offline"; turn 0; all
echo "## online again"; turn 1; all
echo "## offline with the capacity taken"
"$D" fill 4 & sleep 2; turn 0; cat /sys/devices/system/cpu/online; wait; turn 0; turn 1
echo "## offline under a thread on it alone"
"$D" move 2 & sleep 2.5; turn 0; sleep 2; turn 1; wait
echo "## offline under a thread on it and cpu 2"
"$D" move 6 & sleep 2.5; turn 0; sleep 2; turn 1; wait
echo "## end"
