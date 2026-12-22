#!/bin/bash
# Measuring only: what two guests print here and in the emulator.
cd "$(cat /vm/workspace)" || exit 1
uname -a
for g in net-core-files buffer-force; do
  echo "== $g" | tee -a /vm/logs/probe-native.txt >> /vm/logs/probe-emulated.txt
  sudo -n "$PWD/target/guests/processes/$g" >> /vm/logs/probe-native.txt 2>&1
  echo "native ended with $?" | tee /dev/console
  timeout 300 target/debug/paludarium --allow-net 127.0.0.1 "target/guests/processes/$g" >> /vm/logs/probe-emulated.txt 2>&1
  echo "emulated ended with $?" | tee /dev/console
done
