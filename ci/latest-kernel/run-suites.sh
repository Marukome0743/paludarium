#!/bin/bash
# Measuring only: where the freebind case stops in the emulator.
cd "$(cat /vm/workspace)" || exit 1
g=target/guests/processes/freebind
for mode in "" --no-jit; do
  echo "== emulated $mode" > /dev/console
  # shellcheck disable=SC2086
  timeout -k 5 20 target/debug/paludarium $mode "$g" freebind > /tmp/out 2>&1 < /dev/null &
  sleep 15
  for q in $(pgrep -x paludarium); do
    for t in /proc/"$q"/task/*; do echo "thread $(cat "$t/comm") $(cat "$t/wchan") $(cut -d' ' -f1 "$t/syscall")"; done
  done > /tmp/threads
  wait $!
  echo "ended $?" > /dev/console
  tail -n 6 /tmp/out | cut -c1-400 | sed 's/^/OUT /' > /dev/console
  cat /tmp/threads > /dev/console
done
touch /vm/logs/probe.txt
