#!/bin/bash
# Probe only, as root in the virtual machine: what the kernel shows of its
# CPUs, of taking one offline, and of a cgroup v2 cpuset.
A=$(cat /vm/workspace)/affinity
C=/sys/devices/system/cpu
G=/sys/fs/cgroup
say() { echo "## $*"; }
# Runs a command and shows its status and what it printed.
try() { local out rc; out=$("$@" 2>&1); rc=$?; echo "\$ $* => $rc: $out" | sed 's#/vm/[^ ]*/affinity#affinity#g'; }
# Writes $2 to $1 with one write call, and shows the error if any.
put() { python3 -c '
import os, sys
try:
    fd = os.open(sys.argv[1], os.O_WRONLY)
    print("put %s %r => %d" % (sys.argv[1], sys.argv[2], os.write(fd, sys.argv[2].encode())))
except OSError as e:
    print("put %s %r => %s" % (sys.argv[1], sys.argv[2], e.strerror))
' "$1" "$2"; }
# Every file right in $1: mode, size, owner, and its first line.
files() { local f; for f in "$1"/*; do
  if [ -L "$f" ]; then echo "$f -> $(readlink "$f")"
  elif [ -d "$f" ]; then stat -c '%n/ %a %s' "$f"
  else echo "$(stat -c '%n %a %s %u' "$f") = $(head -c 200 "$f" 2>&1 | tr '\n' '|')"; fi; done; }
masks() { cat $C/{possible,present,online,offline,enabled,isolated} | tr '\n' '|'; echo; try $A conf; try nproc; try nproc --all; grep -c ^processor /proc/cpuinfo; grep -E '^cpu' /proc/stat | cut -d' ' -f1 | tr '\n' ' '; echo; grep -E 'allowed' /proc/self/status; }
uname -r; grep . /proc/cmdline
say tree; ls -la /sys /sys/devices /sys/devices/system | cut -c1-120
say cpu; files $C
say cpu0; files $C/cpu0
say cpu1; files $C/cpu1
say topology; files $C/cpu1/topology
for d in cache/index0 hotplug power crash_hotplug; do [ -d $C/cpu1/$d ] && { say "cpu1/$d"; files $C/cpu1/$d; }; done
for d in hotplug smt vulnerabilities power; do [ -d $C/$d ] && { say "cpu/$d"; files $C/$d; }; done
say node; files /sys/devices/system/node; files /sys/devices/system/node/node0 | head -60
say bus; ls -la /sys/bus/cpu /sys/bus/cpu/devices 2>&1 | cut -c1-120
say stat; stat -f -c '%T %t %s %b' /sys; stat -c '%n %h %a %s %i' /sys $C $C/online $C/cpu0
say online; masks
say errors
put $C/online 1; put $C/possible 0; put $C/cpu1/online 2; put $C/cpu1/online x; put $C/cpu1/online ''; put $C/cpu1/online y; put $C/cpu1/online 1
[ -e $C/cpu0/online ] && put $C/cpu0/online 1
try setpriv --reuid=1001 --regid=1001 --clear-groups python3 -c "open('$C/cpu1/online','w')"
try mkdir $C/x; try touch $C/x; try rm $C/online; try truncate -s 0 $C/possible
say offline
sleep 1000 & pinned=$!; $A set $pinned 2
sleep 1000 & some=$!; $A set $some 6
sleep 1000 & free=$!; $A get $free
try $A workers
put $C/cpu1/online 0
masks; ls $C/cpu1; try cat $C/cpu1/online
for p in $pinned $some $free; do try $A get $p; grep Cpus_allowed: /proc/$p/status; done
try $A set 0 2; try $A set 0 6; try $A set 0 f; try $A set 0 20; try $A set 0 100
try $A iowq 1; try $A iowq 2; try $A iowq 3; try $A iowq f; try $A iowq 10; try $A iowq 20; try $A iowq 40
try $A workers
put $C/cpu1/online 0
files $C/cpu1 | grep -E 'online|topology|node0|cache'; ls $C/cpu1/topology 2>&1 | head -30; cat /sys/devices/system/node/node0/cpulist
say online-again
put $C/cpu1/online 1; masks
for p in $pinned $some $free; do try $A get $p; done
say cgroup
grep cgroup /proc/mounts; cat /proc/cgroups; cat /proc/filesystems | tr '\n' ' '; echo
files $G | grep -E 'cgroup\.|cpuset'
try cat /proc/self/cgroup; try cat /proc/self/cpuset; try mkdir $G/a; files $G/a | grep -E 'cgroup\.|cpuset'
put $G/cgroup.subtree_control +cpuset; put $G/cgroup.subtree_control +nosuch; try cat $G/cgroup.subtree_control
files $G/a | grep cpuset; files $G | grep cpuset
say cpuset
S=$G/a/cpuset.cpus
for v in 0-1 1 '0,2' '2-1' 9 5 x '' '0-3:1/2' ' 1 ' '1,' N all 1; do put $S "$v"; echo "   $(cat $S)|$(cat $S.effective)"; done
put $S 0-1
put $G/a/cpuset.mems 0; put $G/a/cpuset.mems 1; put $G/a/cpuset.mems ''; echo "   $(cat $G/a/cpuset.mems.effective)"
in_a() { bash -c 'echo $$ > '$G'/a/cgroup.procs; exec "$@"' _ "$@"; }
try in_a $A get 0; try in_a $A conf; try in_a nproc; try in_a cat /proc/self/cpuset; try in_a cat /proc/self/cgroup; try in_a grep allowed /proc/self/status
for m in 1 2 3 4 5 f c; do try in_a $A set 0 $m; done
for m in 1 2 3 4 5 f 20 100; do try in_a $A iowq $m; done
try in_a $A iowq 4 1; try in_a $A iowq 0
say moves
$A set $free 6; echo $free > $G/a/cgroup.procs; try $A get $free
put $S 2-3; try $A get $free; put $S 0; try $A get $free; put $S ''; try $A get $free
echo $free > $G/cgroup.procs; try $A get $free
echo $some > $G/a/cgroup.procs; put $S 1; try $A get $some; put $C/cpu1/online 0; echo "   $(cat $S)|$(cat $S.effective)"; try $A get $some; put $C/cpu1/online 1; echo "   $(cat $S)|$(cat $S.effective)"; try $A get $some
say partition
put $S 2; put $G/a/cpuset.cpus.partition root; cat $G/a/cpuset.cpus.partition; cat $G/cpuset.cpus.effective $C/isolated; try $A set 0 4; try $A iowq 4; put $G/a/cpuset.cpus.partition isolated; cat $G/a/cpuset.cpus.partition $C/isolated; put $G/a/cpuset.cpus.partition member
say cgroupfs
try rmdir $G/a; try cat $G/a/cgroup.procs; put $G/a/cgroup.procs 999999; put $G/a/cgroup.procs x; try mkdir $G/a/b; put $G/a/cgroup.subtree_control +cpuset
kill $some $pinned $free; wait 2> /dev/null; put $G/a/cgroup.subtree_control +cpuset; put $G/a/b/cpuset.cpus 3; echo "   $(cat $G/a/b/cpuset.cpus.effective)"
try rmdir $G/a; try rmdir $G/a/b; try rmdir $G/a; try touch $G/x; try rm $G/cgroup.procs
mkdir -p /tmp/m; try mount -t cpuset none /tmp/m; try mount -t cgroup -o cpuset none /tmp/m; try mount -t cgroup2 none /tmp/m; try mount -t sysfs none /tmp/m
say end
