#!/bin/bash
# The linker for the trial: links as asked, and then the same objects again once
# for every seed in $SEEDS, with the order of the functions shuffled by it.
set -eu
cc "$@" -fuse-ld=lld
out=; prev=
for a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; done
case ${out##*/} in paludarium | paludarium-*) ;; *) exit 0 ;; esac
for s in $SEEDS; do
  cc "$@" -fuse-ld=lld "-Wl,--shuffle-sections=.text.*=$s" -o "$OUT-$s.bin"
done
