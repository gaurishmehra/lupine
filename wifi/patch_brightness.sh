#!/bin/sh
# Boot hook: restore the last brightness instead of forcing 160 (3%).
set -e
P=/home/gaurish/.local/var/pmbootstrap/chroot_rootfs_realme-rmx2193/usr/share/initramfs/init_2nd.sh

python3 - "$P" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old_a = "echo 160 > /sys/devices/platform/leds-mt65xx/leds/lcd-backlight/brightness 2>/dev/null"
new_a = "chroot /sysroot /usr/local/bin/lupine-display on >/dev/null 2>&1"
old_b = "\techo 160 > /sys/devices/platform/leds-mt65xx/leds/lcd-backlight/brightness 2>/dev/null"
new_b = "\tchroot /sysroot /usr/local/bin/lupine-display on >/dev/null 2>&1"

if new_a in s:
    print('already patched')
    sys.exit(0)
if old_a in s:
    s = s.replace(old_a, new_a)
elif old_b in s:
    s = s.replace(old_b, new_b)
else:
    sys.exit('brightness line not found')
open(p, 'w').write(s)
print('patched')
PY

grep -n "lupine-display on" "$P"
