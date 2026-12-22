#!/bin/bash
# Probe only, as root in the virtual machine.
P="$(cat /vm/workspace)/unlinked-handle"
uname -r
timeout 25 "$P" > /vm/first 2>&1; echo "status $?"; cat /vm/first
timeout 25 "$P" > /vm/second 2>&1; echo "second status $?"
cmp /vm/first /vm/second && echo "both runs the same"
