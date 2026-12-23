#!/bin/bash
# Probe only, as root in the virtual machine.
W="$(cat /vm/workspace)"
uname -r
for name in perf; do
  for run in 1 2; do timeout 40 "$W/$name" $([ $name = perf ] && echo perf-inherit) > "/vm/$name.$run" 2>&1; echo "== $name run $run status $?"; done
  cat "/vm/$name.1"
  cmp "/vm/$name.1" "/vm/$name.2" && echo "== $name both runs the same"
done
# Under load: more busy loops than processors, so that each program waits.
for i in $(seq $(($(nproc) * 3))); do (while :; do :; done) & done
same=0
for run in 1 2 3 4 5 6 7 8; do
  timeout 40 "$W/perf" perf-inherit > /vm/loaded 2>&1
  if cmp -s /vm/perf.1 /vm/loaded; then same=$((same + 1)); else echo "== loaded run $run differs"; cat /vm/loaded; fi
done
echo "== under load on $(nproc) processors: $same of 8 the same"
kill $(jobs -p) 2> /dev/null
