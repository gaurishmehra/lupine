#!/bin/sh
# build.sh — assemble the Android userspace chroot that gives lupine a GPU.
#
# Input : a raw super partition dump (the one mtkclient made before the port).
# Output: android-chroot.tar.gz, ~20 MB, installed by install.sh on the phone.
#
# Everything here is extracted from the phone's own Android images, which is the
# whole point: the userspace must match the kernel driver's UK version
# (mali_kbase r26p0, UK 11.27) or kbase refuses to open /dev/mali0. Panfrost
# would mean backporting modern DRM core to 4.14; this needs no kernel change.
#
# usage: SUPER=/path/super.img ./build.sh
set -eu

SUPER=${SUPER:-/home/gaurish/super.img}
WORK=${WORK:-$(pwd)/build}
OUT=${OUT:-$(pwd)/android-chroot.tar.gz}
CROSS=${CROSS:-aarch64-linux-gnu-gcc}
HERE=$(cd "$(dirname "$0")" && pwd)

# probes that get shipped in /system/bin
BINS="cltest gltest gpanel clfbtest rdtest clpanel"

log() { printf '== %s\n' "$*"; }

for t in lpunpack debugfs unzip python3 tar "$CROSS"; do
    command -v "$t" >/dev/null 2>&1 || { echo "missing: $t" >&2; exit 1; }
done
[ -r "$SUPER" ] || { echo "cannot read super image: $SUPER" >&2; exit 1; }

TREE=$WORK/tree
IMG=$WORK/img
rm -rf "$WORK"
mkdir -p "$TREE/system" "$TREE/vendor" "$IMG"

log "logical partitions from $SUPER"
lpunpack -p system "$SUPER" "$IMG" >/dev/null
lpunpack -p vendor "$SUPER" "$IMG" >/dev/null

log "framework libraries from system.img"
debugfs -R "rdump /system/lib64 $TREE/system" "$IMG/system.img" >/dev/null 2>&1

log "vendor libraries from vendor.img"
debugfs -R "rdump /lib64 $TREE/vendor" "$IMG/vendor.img" >/dev/null 2>&1

# bionic (libc, libm, libdl, linker64) moved into an APEX in Android 10; the
# files in /system/lib64 are symlinks into it, so unpack the APEX itself.
log "bionic runtime from com.android.runtime.apex"
debugfs -R "dump /system/apex/com.android.runtime.apex $WORK/runtime.apex" "$IMG/system.img" >/dev/null 2>&1
mkdir -p "$WORK/apex"
unzip -q -o "$WORK/runtime.apex" -d "$WORK/apex"
debugfs -R "rdump /lib64/bionic $TREE/system" "$WORK/apex/apex_payload.img" >/dev/null 2>&1
mv "$TREE/system/bionic/"*.so "$TREE/system/lib64/"
rmdir "$TREE/system/bionic"
# /system/lib64/bootstrap holds the pre-APEX copies; the APEX ones just landed in
# lib64 and are the ones the linker resolves. Leaving both invites shipping only
# the nested copy, which the linker never looks at.
rm -rf "$TREE/system/lib64/bootstrap"
mkdir -p "$TREE/system/bin"
debugfs -R "dump /bin/linker64 $TREE/system/bin/linker64" "$WORK/apex/apex_payload.img" >/dev/null 2>&1
chmod 755 "$TREE/system/bin/linker64"

log "building: $BINS"
for bin in $BINS; do
    "$CROSS" -O2 -fPIE -pie -nostdlib -nostartfiles -Wall \
        -Wl,--dynamic-linker=/system/bin/linker64 -Wl,-e,_start -Wl,--allow-shlib-undefined \
        -o "$WORK/$bin" "$HERE/start.S" "$HERE/$bin.c" \
        -L"$TREE/system/lib64" -L"$TREE/vendor/lib64/egl" -L"$TREE/vendor/lib64" \
        -l:libGLES_mali.so -l:libc.so -l:libm.so -l:libdl.so
done

log "pruning to the DT_NEEDED closure"
# libOpenCL.so is not needed to run anything here (it is broken, see docs/gpu.md),
# but shipping it keeps `cltest loader` usable as the diagnostic that proves it.
roots=""
for bin in $BINS; do roots="$roots $WORK/$bin"; done
python3 "$HERE/prune.py" "$TREE" "$WORK/ship" $roots libOpenCL.so

log "laying out the chroot"
mkdir -p "$WORK/ship/system/bin" "$WORK/ship/dev/__properties__"
for bin in $BINS; do
    cp "$WORK/$bin" "$WORK/ship/system/bin/$bin"
    chmod 755 "$WORK/ship/system/bin/$bin"
done
cp "$TREE/system/bin/linker64" "$WORK/ship/system/bin/linker64"
chmod 755 "$WORK/ship/system/bin/linker64"
cp "$HERE/run.sh" "$WORK/ship/run.sh"
chmod 755 "$WORK/ship/run.sh"

# A DT_NEEDED on the main executable only searches the system namespace, and the
# ICD lives under /vendor/lib64/egl. This symlink is load-bearing: drop it and
# the linker fails with `library "libGLES_mali.so" not found`.
ln -sf /vendor/lib64/egl/libGLES_mali.so "$WORK/ship/system/lib64/libGLES_mali.so"

log "packaging $OUT"
mkdir -p "$(dirname "$OUT")"
tar czf "$OUT" -C "$WORK/ship" .
ls -l "$OUT"
du -sh "$WORK/ship"
