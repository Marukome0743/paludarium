#!/bin/bash
# In the virtual machine: run every differential suite, each with a limit, and
# leave in /vm/logs what it printed (<suite>.log), the cases it has
# (<suite>.cases) and those of them it ignores (<suite>.ignored). The console
# shows how far it is. differences.py judges.
cd "$(cat /vm/workspace)" || exit 1
root="$PWD"
export CARGO_MANIFEST_DIR="$root/crates/paludarium-harness" CARGO=/usr/local/bin/cargo
export PALUDARIUM_PERF_SAMPLE_RATE_WRITES=1
# The cases marked `latest` must match here (tests/diff_processes.rs).
export PALUDARIUM_LATEST_KERNEL=1
uname -a
grep -m1 'model name' /proc/cpuinfo
say() { echo "$(date +%T) $*" | tee /dev/console; }
# What every process is doing, for a suite that has stopped.
dump() {
  # shellcheck disable=SC2009
  ps -eo pid,ppid,pgid,user,stat,etimes,wchan:30,args --sort=pid | grep -v '\]$'
  for pid in $(pgrep -u runner; pgrep -f target/guests); do
    echo "== $pid $(tr '\0' ' ' < "/proc/$pid/cmdline" | cut -c1-120)"
    sudo -n cat "/proc/$pid/stack"
  done
}
cp tests.list /vm/logs/
# Trial: the cases of links, slashes, exe and mounts alone, one at a time.
binary="$(awk '$1 == "diff_processes" { print $2 }' tests.list)"
"./$binary" --list 2> /dev/null | sed -n 's/: test$//p' |
  grep -E 'deadline_|processes_socket_timeouts|proc_ring$' > /vm/logs/diff_processes.cases
 > /vm/logs/diff_processes.cases
say "$(wc -l < /vm/logs/diff_processes.cases) cases"
# shellcheck disable=SC2016,SC2046
(cd crates/paludarium-harness && exec perl -e '$SIG{INT} = $SIG{QUIT} = "DEFAULT"; exec @ARGV or die' \
  env PALUDARIUM_TASK_LIMITS=1 timeout -k 10 900 "$root/$binary" --test-threads=1 --nocapture --exact $(cat /vm/logs/diff_processes.cases) \
  < /dev/null > /vm/logs/diff_processes.log 2>&1)
say "ended with $?: $(grep -aE '^test result:' /vm/logs/diff_processes.log | tail -1)"
