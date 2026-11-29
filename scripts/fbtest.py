#!/usr/bin/env python3
"""Minimal mtkfb pan test: fill /dev/fb0 and latch it with FBIOPAN_DISPLAY.

On MediaTek's mtkfb writing pixels into the framebuffer does nothing until you
issue the pan ioctl. This is the smallest thing that proves the display path.

usage: fbtest.py [r g b]
"""
import fcntl, mmap, os, struct, sys

FB = "/dev/fb0"
FBIOGET_VSCREENINFO = 0x4600
FBIOPAN_DISPLAY = 0x4606

rgb = tuple(int(x) for x in sys.argv[1:4]) if len(sys.argv) >= 4 else (0x20, 0x40, 0xC0)

fd = os.open(FB, os.O_RDWR)
var = bytearray(160)
fcntl.ioctl(fd, FBIOGET_VSCREENINFO, var)

xres, yres, xvirt, yvirt = struct.unpack_from("IIII", var, 0)
bpp = struct.unpack_from("I", var, 24)[0]
stride = xvirt * 4
print("mode %dx%d virt %dx%d bpp %d stride %d" % (xres, yres, xvirt, yvirt, bpp, stride))

# pixel order on this panel is RGBA (red byte first)
m = mmap.mmap(fd, stride * yvirt, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
row = bytes([rgb[0], rgb[1], rgb[2], 0xFF]) * (stride // 4)
for y in range(yvirt):
    m[y * stride:(y + 1) * stride] = row
# no m.flush(): fbdev mmap is uncached and flush() returns EINVAL

struct.pack_into("I", var, 20, 0)          # yoffset
fcntl.ioctl(fd, FBIOPAN_DISPLAY, var)      # this is what makes it visible
m.close()
os.close(fd)
print("panned")
