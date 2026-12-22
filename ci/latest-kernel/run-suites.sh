#!/bin/bash
# Measuring only: what the socket options give here and in the emulator.
cd "$(cat /vm/workspace)" || exit 1
uname -a
g=target/guests/processes/socket-options
sed "s/^/early /" /early-sysctls > /vm/logs/probe-native.txt
sudo -n "$PWD/$g" buffers >> /vm/logs/probe-native.txt 2>&1
echo "native ended with $?" | tee /dev/console
timeout 300 target/debug/paludarium "$g" buffers > /vm/logs/probe-emulated.txt 2>&1
echo "emulated ended with $?" | tee /dev/console
