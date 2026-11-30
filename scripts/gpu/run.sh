#!/bin/sh
# run.sh — run an Android-linked binary inside the GPU chroot on lupine.
#
#   /opt/android/run.sh                      # cltest info
#   /opt/android/run.sh /system/bin/cltest test
#
# binder/gralloc services do not exist here, so this is compute and offscreen
# rendering only. Binds are torn down on exit, including on Ctrl-C.
set -e

A=${A:-/opt/android}
[ $# -eq 0 ] && set -- /system/bin/cltest

mkdir -p "$A/dev" "$A/proc" "$A/sys"
mountpoint -q "$A/dev"  || mount -o bind /dev  "$A/dev"
mountpoint -q "$A/proc" || mount -o bind /proc "$A/proc"
mountpoint -q "$A/sys"  || mount -o bind /sys  "$A/sys"
cleanup() { umount "$A/dev" "$A/proc" "$A/sys" 2>/dev/null || true; }
trap cleanup EXIT INT TERM

chroot "$A" /system/bin/linker64 "$@"
