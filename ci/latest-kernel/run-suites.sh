#!/bin/bash
# Measuring only: a netlink dump beside mq_notify's reservations.
cd "$(cat /vm/workspace)" || exit 1
g=target/guests/processes/netlink-dump-full
uname -r | sed 's/^/VM74 /' > /dev/console
probe() { timeout 20 sudo -n env "$@" 2>&1 | sed "s/^/VM74 /"; }
{
probe "$PWD/$g" netlink-dump-full
probe SMALL=1 "$PWD/$g" netlink-dump-full
probe "$PWD/$g" netlink-dump-full-latest
for s in 1 1200 1500 1800 2000 2500 3000 4000 8000 16000; do echo "VM74 SIZE $s"; probe SIZE=$s "$PWD/$g" x | tail -1; done
} > /dev/console
timeout 20 target/debug/paludarium "$g" netlink-dump-full 2>&1 | sed "s/^/EMUL /" > /dev/console
timeout 20 target/debug/paludarium "$g" netlink-dump-full-latest 2>&1 | sed "s/^/EMUL /" > /dev/console
touch /vm/logs/probe.txt
