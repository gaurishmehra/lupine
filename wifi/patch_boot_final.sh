#!/bin/sh
# Final boot hook for lupine:
#   - battd, fbstatus on boot (if not already in the initramfs hook)
#   - NTP sync once WiFi is up
#   - static WiFi address instead of DHCP (the MAC is randomised each boot, so
#     a DHCP reservation is impossible)
set -e
P=/home/gaurish/.local/var/pmbootstrap/chroot_rootfs_realme-rmx2193/usr/share/initramfs/init_2nd.sh
IP=192.168.29.222
GW=192.168.29.1

python3 - "$P" "$IP" "$GW" <<'PY'
import sys
p, ip, gw = sys.argv[1], sys.argv[2], sys.argv[3]
s = open(p).read()
changed = []

# 1. battery daemon + status panel
if 'pmOS minboot battd' not in s:
    anchor = 'log "minboot up; PID 1 holding"'
    if anchor not in s:
        sys.exit('anchor missing')
    block = '''# pmOS minboot battd
if [ -x /sysroot/usr/local/bin/battd ]; then
	chroot /sysroot /usr/local/bin/battd >/sysroot/var/log/battd.log 2>&1 &
fi

# pmOS minboot fbstatus
if [ -x /sysroot/usr/local/bin/fbstatus ]; then
	echo 160 > /sys/devices/platform/leds-mt65xx/leds/lcd-backlight/brightness 2>/dev/null
	chroot /sysroot /usr/local/bin/fbstatus >/sysroot/var/log/fbstatus.log 2>&1 &
fi

'''
    s = s.replace(anchor, block + anchor, 1)
    changed.append('battd+fbstatus')

# 2. static IP + NTP after the supplicant starts
if 'pmOS minboot ntp' not in s:
    old = '''			chroot /sysroot /sbin/udhcpc -i wlan0 -b -q \\
				>/sysroot/var/log/udhcpc.log 2>&1
			log "wifi supplicant started"'''
    new = f'''			# fixed address: the MAC is randomised per boot
			chroot /sysroot /sbin/ip addr replace {ip}/24 dev wlan0 \\
				>/dev/null 2>&1
			chroot /sysroot /sbin/ip route replace default via {gw} \\
				dev wlan0 >/dev/null 2>&1
			log "wifi address {ip}"
			# pmOS minboot ntp: real time once the network is up
			i=0
			while [ $i -lt 10 ]; do
				chroot /sysroot /bin/busybox ntpd -q -p pool.ntp.org >/dev/null 2>&1 && break
				sleep 2
				i=$((i + 1))
			done'''
    if old not in s:
        sys.exit('anchor missing (udhcpc block)')
    s = s.replace(old, new, 1)
    changed.append('static-ip+ntp')

if not changed:
    print('nothing to do')
else:
    open(p, 'w').write(s)
    print('patched:', ', '.join(changed))
PY

grep -n "minboot battd\|minboot fbstatus\|wifi address\|minboot ntp" "$P" | head
