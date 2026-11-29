# Display on the RMX2193

Good news: nobody has to port a display stack. The vendor kernel's `mtkfb`
already brings the panel up, and it needs no DRM, no GPU and no fbcon.

## What is already there

```
/sys/class/graphics/fb0/name           mtkfb
/sys/class/graphics/fb0/bits_per_pixel 32
/sys/class/graphics/fb0/stride         2944      <- 736 x 4, not 720 x 4
/sys/class/graphics/fb0/virtual_size   736,4800  <- 3 frames of 1600
modes                                  U:720x1600p-0
```

The panel is 720x1600. mtkfb pads each line to 736 pixels, so **use the stride
from `FBIOGET_VSCREENINFO`** (2944). Assume 2880 and the image comes out
sheared.

Backlight is a LED class device:

```
/sys/class/leds/lcd-backlight/brightness
```

`CONFIG_VT` is not set in this kernel, so there is no virtual terminal and no
`fbcon`. A text console would need a kernel rebuild.

## The one quirk: you must pan

Writing to the framebuffer does nothing until you issue `FBIOPAN_DISPLAY`
(0x4606) with a fresh `fb_var_screeninfo`. `scripts/fbtest.py` is the minimal
proof: fill the mmap, pack `yoffset = 0` at byte offset 20 of the var struct,
rewrite the var, ioctl. That is the whole trick.

Two traps that cost time:

- `mmap.flush()` returns `EINVAL` on fbdev. Drop it; the mapping is uncached.
- Pixel order is RGBA, red byte first.

## What we run on it

`scripts/fbstatus.py` draws a status panel with Pillow: battery from `battd`,
WiFi SSID/IP/signal, uptime, load, RAM, ssh sessions, and an IST clock. Render
to a 720x1600 RGB image, blit row by row into the mmap at the real stride, pan,
repeat every five seconds. It runs from the initramfs boot hook.

That is enough for a dedicated appliance screen. If you want more:

- **Text UI**: any TUI drawn with Pillow works the same way, no terminal needed.
- **X11**: `xf86-video-fbdev` on `/dev/fb0` works, but it never pans, so you need
  a small daemon issuing `FBIOPAN_DISPLAY` at ~45 Hz (the Galaxy A31 port does
  exactly this with a Python loop).
- **No Wayland**: it wants `/dev/dri`, and there is no DRM device here.

## Touch

Not done and not attempted. The panel's touch controller sits on I2C and has its
own vendor driver (`drivers/input/touchscreen/mediatek/...`). The display work
above is output-only.

## Reference

The Galaxy A31 port hit the same mtkfb behaviour on the same kernel generation
and documented it first:
`Sabslgs/galaxy-a31-postmarketos/docs/display.md`. Their "pan daemon" trick for
X is worth reading if you go that route.
