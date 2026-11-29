#!/bin/busybox sh
# pmOS minboot: no systemd (kernel 4.14 < systemd's 5.4 baseline).
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
log() { echo "[pmOS-min]" "$@" > /dev/kmsg; }

log "minimal boot: preparing rootfs"
if ! mountpoint -q /sysroot; then
	mount -t ext4 -o rw /dev/mmcblk0p45 /sysroot || log "ERROR: root mount failed"
fi

mkdir -p /sysroot/proc /sysroot/sys /sysroot/dev /sysroot/run /sysroot/tmp
mountpoint -q /sysroot/proc || mount -t proc proc /sysroot/proc
mountpoint -q /sysroot/sys  || mount -t sysfs sysfs /sysroot/sys
mountpoint -q /sysroot/dev  || mount -t devtmpfs dev /sysroot/dev
mkdir -p /sysroot/dev/pts
mountpoint -q /sysroot/dev/pts || mount -t devpts devpts /sysroot/dev/pts
mountpoint -q /sysroot/run  || mount -t tmpfs run /sysroot/run
mkdir -p /sysroot/run/sshd
chmod 1777 /sysroot/tmp 2>/dev/null

if [ ! -s /sysroot/etc/ssh/ssh_host_ed25519_key ]; then
	log "generating host keys"
	chroot /sysroot /usr/bin/ssh-keygen -A
fi

# pmOS minboot swap: zram + swapfile
if [ -x /sysroot/usr/local/bin/swapup ]; then
	chroot /sysroot /usr/local/bin/swapup >/dev/kmsg 2>&1
	log "swap entries: $(grep -c '^/' /proc/swaps)"
fi

log "starting sshd from rootfs on :22"
# pmOS minboot sshd respawn
( while :; do
	chroot /sysroot /usr/sbin/sshd.pam -D -e >>/sysroot/var/log/sshd.log 2>&1
	sleep 2
  done ) &

# pmOS minboot extra: sudo + network defaults
mkdir -p /sysroot/etc/sudoers.d
printf 'user ALL=(ALL) NOPASSWD: ALL\n' > /sysroot/etc/sudoers.d/10-pmos-nopasswd
chmod 440 /sysroot/etc/sudoers.d/10-pmos-nopasswd
printf 'nameserver 1.1.1.1\n' > /sysroot/etc/resolv.conf
ip route replace default via 172.16.42.2 dev rndis0 2>/dev/null || ip route add default via 172.16.42.2 dev rndis0 2>/dev/null
log "default route and DNS configured"

# pmOS minboot hostname
HN="$(cat /sysroot/etc/hostname 2>/dev/null)"
[ -n "$HN" ] && hostname "$HN" && log "hostname set to $HN"

log "minboot up; PID 1 holding"
# pmOS minboot netwatch
while :; do
	ip -4 addr show rndis0 2>/dev/null | grep -q 172.16.42.1 ||
		ifconfig rndis0 172.16.42.1 2>/dev/null
	if [ "$(grep -c '^/' /proc/swaps)" -lt 2 ] && [ -x /sysroot/usr/local/bin/swapup ]; then
		chroot /sysroot /usr/local/bin/swapup >/dev/kmsg 2>&1
		log "swap retry: $(grep -c '^/' /proc/swaps) entries"
	fi
	sleep 10
done
