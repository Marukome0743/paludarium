#!/bin/bash
# Measuring only: what two cases print here and in the emulator.
cd "$(cat /vm/workspace)" || exit 1
uname -a
g=target/guests/processes/tcp-window-scale
: > /vm/logs/probe-native.txt
: > /vm/logs/probe-emulated.txt
for mode in tcp-window-scale; do
  sudo -n "$PWD/$g" $mode > /vm/logs/n 2>&1
  echo "native $mode ended with $?" | tee /dev/console
  timeout 300 target/debug/paludarium "$g" $mode > /vm/logs/e 2>&1
  echo "emulated $mode ended with $?" | tee /dev/console
  { echo "== $mode"; cat /vm/logs/n; } >> /vm/logs/probe-native.txt
  { echo "== $mode"; cat /vm/logs/e; } >> /vm/logs/probe-emulated.txt
done
