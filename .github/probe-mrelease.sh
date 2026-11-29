#!/bin/bash
# Probe: diff_processes' processes_mrelease with PALUDARIUM_TEST_JIT=1, ROUNDS times, one at a time.
# One ordinary run builds the guests; then each round runs the case as the isolated child that
# `support::bounded` starts (PALUDARIUM_PROCESSES_CHILD), which skips the build. A round past 20 s
# gets its tasks' states and gdb stacks of every thread, then is killed; stop after 3.
set -u
bin=$(cargo test --locked -p paludarium-harness --test diff_processes --no-run 2>&1 | sed -n 's/.*Executable .*(\(.*\))/\1/p' | tail -1)
[ -x "$bin" ] || { echo "no binary"; exit 9; }
name=linux::processes_mrelease
PALUDARIUM_TEST_JIT=1 "$bin" --exact "$name" --nocapture 2>&1 | tail -5
mkdir -p probe
stacks() {
  local p=$1
  ps -o pid,ppid,pgid,etimes,stat,wchan:32,args -g "$p" || true
  for q in $(pgrep -g "$p"); do
    echo "=== $q: $(tr '\0' ' ' < /proc/$q/cmdline | cut -c1-200)"
    for t in /proc/$q/task/*; do
      echo "  task ${t##*/} state=$(cut -d' ' -f3 $t/stat) wchan=$(cat $t/wchan) syscall=$(sudo cat $t/syscall | cut -d' ' -f1-3)"
    done
    sudo timeout 120 gdb -p "$q" -batch -ex 'set pagination off' -ex 'thread apply all bt 30' 2>&1 | grep -E '^Thread|^#' | head -800
  done
}
hangs=0; fails=0
for i in $(seq 1 "${ROUNDS:-200}"); do
  setsid env PALUDARIUM_TEST_JIT=1 PALUDARIUM_PROCESSES_CHILD="$name" "$bin" --exact "$name" --nocapture > probe/out 2>&1 &
  p=$! start=$SECONDS
  while kill -0 "$p" 2>/dev/null && [ $((SECONDS - start)) -lt 20 ]; do sleep 0.05; done
  if kill -0 "$p" 2>/dev/null; then
    hangs=$((hangs + 1))
    echo "::group::round $i: past 20 s"
    stacks "$p"
    echo "--- output so far"; cat probe/out
    echo "::endgroup::"
    echo "round $i: HANG"
    kill -KILL -- "-$p" 2>/dev/null; wait "$p" 2>/dev/null
    [ "$hangs" -ge 3 ] && break
    continue
  fi
  wait "$p"; status=$?
  if [ "$status" != 0 ]; then fails=$((fails + 1)); echo "round $i: status $status"; grep -E "panicked|differs|native:|emulated:" probe/out; fi
  echo "$((SECONDS - start))" >> probe/secs
done
echo "rounds $i, hangs $hangs, failures $fails; seconds per round:"; sort -n probe/secs | uniq -c
