#!/bin/bash
# Probe only, as root in the virtual machine.
W="$(cat /vm/workspace)"
uname -r
for name in handle-review removed-more nproc; do
  for run in 1 2; do timeout 40 "$W/$name" $([ $name = nproc ] && echo nproc-exec) > "/vm/$name.$run" 2>&1; echo "== $name run $run status $?"; done
  cat "/vm/$name.1"
  cmp "/vm/$name.1" "/vm/$name.2" && echo "== $name both runs the same"
done
