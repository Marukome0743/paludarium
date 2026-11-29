#!/bin/bash
# Probe: the mrelease guest, natively and under the emulator's binary with --jit=1
# (as PALUDARIUM_TEST_JIT=1), many times. A run past 15 s gets its tasks' states and gdb
# stacks of every thread, then is killed; stop after 3 such runs.
set -u
out=target/guests/processes
bash tests/guests/processes/build.sh "$out" || exit 9
cargo build --locked -p paludarium || exit 9
emu=target/debug/paludarium
guest=$out/process
mkdir -p probe
stacks() {
  local p=$1
  ps -o pid,ppid,pgid,etimes,stat,wchan:32,args --ppid "$p" -p "$p" || true
  for q in $p $(pgrep -P "$p"); do
    echo "=== $q: $(tr '\0' ' ' < /proc/$q/cmdline | cut -c1-200)"
    for t in /proc/$q/task/*; do
      echo "  task ${t##*/} state=$(cut -d' ' -f3 $t/stat) wchan=$(cat $t/wchan) syscall=$(sudo cat $t/syscall | cut -d' ' -f1-3)"
    done
    sudo timeout 120 gdb -p "$q" -batch -ex 'set pagination off' -ex 'thread apply all bt 30' 2>&1 | grep -E '^Thread|^#' | head -600
  done
}
run() { # label, runs, command...
  local label=$1 runs=$2; shift 2
  local hangs=0
  for i in $(seq 1 "$runs"); do
    "$@" > probe/out 2>&1 &
    local p=$! start=$SECONDS
    while kill -0 "$p" 2>/dev/null && [ $((SECONDS - start)) -lt 15 ]; do sleep 0.05; done
    if kill -0 "$p" 2>/dev/null; then
      hangs=$((hangs + 1))
      echo "::group::$label run $i: past 15 s"
      stacks "$p"
      echo "--- output so far"; cat probe/out
      echo "::endgroup::"
      echo "$label run $i: HANG"
      kill -KILL -- "$p" $(pgrep -P "$p") 2>/dev/null; wait "$p" 2>/dev/null
      [ "$hangs" -ge 3 ] && break
      continue
    fi
    wait "$p"; local status=$?
    echo "status=$status $(md5sum < probe/out | cut -c1-12)" >> "probe/$label.sums"
  done
  echo "$label: $i runs, $hangs hangs; outputs:"; sort "probe/$label.sums" | uniq -c
}
cat "$guest" > /dev/null
run native 500 "$guest" mrelease "$guest"
"$guest" mrelease "$guest"
run jit 3000 "$emu" --jit=1 "$guest" mrelease "$guest"
"$emu" --jit=1 "$guest" mrelease "$guest"
