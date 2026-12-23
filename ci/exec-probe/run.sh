#!/bin/bash
# Probe only, as root in the virtual machine.
W="$(cat /vm/workspace)"
uname -r
for name in handle-mounts exec-lease-order; do
  for run in 1 2; do timeout 90 "$W/$name" > "/vm/$name.$run" 2>&1; echo "== $name run $run status $?"; done
  echo "== begin $name"
  cat "/vm/$name.1"
  echo "== end $name"
  cmp "/vm/$name.1" "/vm/$name.2" && echo "== $name both runs the same"
done
