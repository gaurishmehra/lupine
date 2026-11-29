#!/bin/sh
# Bring WiFi up at boot: launcher daemon, chip power-on, supplicant, DHCP.
# Everything it needs is already on the rootfs (/lib/firmware, /vendor/firmware,
# /usr/local/bin/wmt-launcher, /etc/wpa_supplicant/wpa_supplicant.conf).
set -e
P=/home/gaurish/.local/var/pmbootstrap/chroot_rootfs_realme-rmx2193/usr/share/initramfs/init_2nd.sh

python3 - "$P" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if 'pmOS minboot wifi' in s:
    print('already patched'); sys.exit(0)
anchor = 'log "minboot up; PID 1 holding"'
if anchor not in s:
    sys.exit('anchor missing')
block = '''# pmOS minboot wifi: launcher + power-on + supplicant + dhcp
if [ -x /sysroot/usr/local/bin/wmt-launcher ]; then
	chroot /sysroot /usr/local/bin/wmt-launcher >/sysroot/var/log/wmt-launcher.log 2>&1 &
	i=0
	while [ $i -lt 20 ]; do
		[ -c /dev/wmtWifi ] && break
		sleep 1
		i=$((i + 1))
	done
	if [ -c /dev/wmtWifi ]; then
		echo 1 > /dev/wmtWifi
		log "wifi powered on"
		sleep 3
		if [ -c /dev/wlan0 ] || [ -e /sys/class/net/wlan0 ]; then
			chroot /sysroot /usr/sbin/wpa_supplicant -B -i wlan0 \\
				-c /etc/wpa_supplicant/wpa_supplicant.conf \\
				>/sysroot/var/log/wpa_supplicant.log 2>&1
			sleep 6
			chroot /sysroot /sbin/udhcpc -i wlan0 -b -q \\
				>/sysroot/var/log/udhcpc.log 2>&1
			log "wifi supplicant started"
		fi
	fi
fi

'''
block = block + '''# battery coulomb counter daemon
if [ -x /sysroot/usr/local/bin/battd ]; then
	chroot /sysroot /usr/local/bin/battd >/sysroot/var/log/battd.log 2>&1 &
fi

'''
s = s.replace(anchor, block + anchor, 1)
open(p, 'w').write(s)
print('patched')
PY

grep -n "minboot wifi" -A4 "$P" | head -8
