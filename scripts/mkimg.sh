#!/bin/sh
# Assemble an RMX2193 boot image.
#
#   KERNEL_SRC=~/android_kernel CHROOT=~/.local/var/pmbootstrap/chroot_rootfs_realme-rmx2193 \
#       sh mkimg.sh dto.dtb boot.img
#
# KERNEL is the in-tree Image.gz if it exists, otherwise the kernel installed in
# the pmOS chroot (whose /boot/initramfs is always used).

KERNEL_SRC="${KERNEL_SRC:-$HOME/android_kernel}"
CHROOT="${CHROOT:-$HOME/.local/var/pmbootstrap/chroot_rootfs_realme-rmx2193}"

DTB="${1:?usage: mkimg.sh <dto.dtb> <out.img>}"
OUT="${2:?usage: mkimg.sh <dto.dtb> <out.img>}"

if [ -f "$KERNEL_SRC/out/arch/arm64/boot/Image.gz" ]; then
	KERNEL="$KERNEL_SRC/out/arch/arm64/boot/Image.gz"
else
	KERNEL="$CHROOT/boot/vmlinuz"
fi

echo "kernel: $KERNEL"
echo "dtb:    $DTB"

exec mkbootimg --header_version 2 --os_version 11.0.0 --os_patch_level 2022-09 \
	--kernel "$KERNEL" --ramdisk "$CHROOT/boot/initramfs" --dtb "$DTB" \
	--pagesize 2048 --base 0x00000000 --kernel_offset 0x40080000 \
	--ramdisk_offset 0x47c80000 --second_offset 0x00000000 \
	--tags_offset 0x4bc80000 --dtb_offset 0x4bc80000 \
	--cmdline "bootopt=64S3,32N2,64N2 buildvariant=user" \
	--output "$OUT"
