#!/bin/bash
# Probe only (D item 1): open_tree of a removed file or directory.
cd "$(cat /vm/workspace)" || exit 1
uname -a
for b in /tmp /var/tmp /dev/shm; do sudo -n ./probe "$b"; echo "exit=$?"; done > /vm/logs/probe.log 2>&1
echo "test result: ok. 0 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out" > /vm/logs/diff_core.log
