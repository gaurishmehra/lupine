#!/bin/sh
# install.sh — put the GPU chroot on lupine. Run there as root.
#
#   scp android-chroot.tar.gz lupine:/tmp/
#   ssh lupine 'sh /tmp/install.sh /tmp/android-chroot.tar.gz'
#
# Everything lives in one directory. Removing it undoes the whole thing:
#   umount /opt/android/dev /opt/android/proc /opt/android/sys; rm -rf /opt/android
set -eu

TAR=${1:-/tmp/android-chroot.tar.gz}
A=${2:-/opt/android}

[ -r "$TAR" ] || { echo "no tarball at $TAR" >&2; exit 1; }

for m in dev proc sys; do
    umount "$A/$m" 2>/dev/null || true
done
rm -rf "$A"
mkdir -p "$A"
tar xzf "$TAR" -C "$A"
chmod 755 "$A/run.sh"

printf 'installed %s (%s)\n' "$A" "$(du -sh "$A" | cut -f1)"
printf 'smoke test: %s\n' "$A/run.sh /system/bin/cltest"
