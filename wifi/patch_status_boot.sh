#!/bin/sh
# Boot-time extras for lupine:
#   - battd (coulomb-counter battery state)
#   - fbstatus (status panel on the panel)
#   - NTP sync once WiFi is up, so the clock is real IST
set -e
P=/home/gaurish/.local/var/pmbootstrap/chroot_rootfs_realme-rmx2193/usr/share/initramfs/init_2nd.sh

python3 - "$P" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
changed = []

# 1. battery daemon + status panel, right after the rootfs is up
if 'pmOS minboot battd' not in s:
    anchor = 'log "minboot up; PID 1 holding"'
    if anchor not in s:
        sys.exit('anchor missing (minboot up)')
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

# 2. NTP after the wifi block
if 'pmOS minboot ntp' not in s:
    anchor = 'log "wifi supplicant started"'
    if anchor not in s:
        sys.exit('anchor missing (wifi block)')
    block = '''log "wifi supplicant started"
			# pmOS minboot ntp: real time once the network is up
			i=0
			while [ $i -lt 10 ]; do
				chroot /sysroot /bin/busybox ntpd -q -p pool.ntp.org >/dev/null 2>&1 && break
				sleep 2
				i=$((i + 1))
			done'''
    s = s.replace(anchor, block, 1)
    changed.append('ntp')

if not changed:
    print('nothing to do')
else:
    open(p, 'w').write(s)
    print('patched:', ', '.join(changed))
PY

grep -n "minboot battd\|minboot fbstatus\|minboot ntp" "$P" | head
