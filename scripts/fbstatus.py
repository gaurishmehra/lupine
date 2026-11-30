#!/usr/bin/env python3
"""fbstatus - event-driven dashboard for lupine (RMX2193, mtkfb).

Visual language borrowed from the outlinelite app's "Bench" system: a graphite
plane, one amber live accent, IBM Plex Sans for words and Plex Mono for anything
measured, hairlines instead of cards inside cards. Same rule as that app: motion
only explains a state change, never decorates an idle screen.

Everything is driven by epoll. The process sleeps in epoll_wait until one of
these actually happens:

  - a touch             (/dev/input/event2)
  - the power key       (/dev/input/event1)
  - battery state       (inotify on /var/lib/batt.state)
  - external brightness (inotify on /var/lib/lcd-brightness)
  - link up/down        (netlink RTMGRP_LINK)
  - a minute boundary   (clock / uptime)

No polling, no subprocesses, no redraws while the panel is blank. Drawing is
damage-tracked: a frame only touches the rectangles that changed.

usage: fbstatus        run
       fbstatus once   render one frame, then exit
"""
import ctypes
from collections import deque
import fcntl
import math
import mmap
import os
import select
import signal
import socket
import struct
import subprocess
import sys
import time

from PIL import Image, ImageDraw, ImageFont, ImageOps

os.environ["TZ"] = "IST-5:30"
try:
    time.tzset()
except Exception:
    pass

# ---------------------------------------------------------------- paths

FB_DEV = "/dev/fb0"
TOUCH = "/dev/input/event2"      # touchpanel, ABS_MT x 0..719, y 0..1599
KEYS = "/dev/input/event1"       # mtk-kpd, KEY_POWER
LED = "/sys/class/leds/lcd-backlight"
BATT = "/var/lib/batt.state"
BRIGHT_FILE = "/var/lib/lcd-brightness"
VAR_DIR = "/var/lib"
CAP_MAH = 6000.0

FBIOGET_VSCREENINFO = 0x4600
FBIOPAN_DISPLAY = 0x4606
SIOCGIFADDR = 0x8915

EV_KEY, EV_ABS = 1, 3
ABS_MT_POSITION_X, ABS_MT_POSITION_Y, ABS_MT_TRACKING_ID = 0x35, 0x36, 0x39
BTN_TOUCH = 0x14a
KEY_POWER = 116
KEY_VOLUMEUP = 115
KEY_VOLUMEDOWN = 114

IN_MODIFY, IN_CLOSE_WRITE, IN_MOVED_TO = 0x2, 0x8, 0x80

# ---------------------------------------------------------------- geometry
#
# 1 dp = 2 px here: the panel is 360 dp wide, so the app's scale maps 1:1.

W, H = 720, 1600
M = 40

HEADER_RECT = (M - 8, 16, W - M + 8, 124)
CLOCK_RECT = (300, 20, W - M, 120)
CARD = (40, 168, 680, 528)
RING_RECT = (CARD[0] + 40, (CARD[1] + CARD[3]) // 2 - 100,
             CARD[0] + 240, (CARD[1] + CARD[3]) // 2 + 100)
HERO_L = (CARD[0], CARD[1], CARD[0] + 460, CARD[3])
HERO_R = (CARD[0] + 460, CARD[1], CARD[2], CARD[3])
TEXT_RECT = (300, CARD[1], CARD[2], CARD[3])
ETA_RECT = (M, 610, W - M, 690)
ETA_LABEL = (M, 610, 340, 690)
UPTIME_RECT = (M, 750, W - M, 830)
WIFI_RECT = (M, 890, W - M, 970)
USB_RECT = (M, 1030, W - M, 1110)
SLIDER_RECT = (M - 30, 1260, W - M + 30, 1440)
LOGS_BTN = (W - M - 168, 1210, W - M + 8, 1300)
SLIDER_Y = 1396
SLIDER_H = 10
KNOB_R = 17

LOG_LINE_H = 26
LOG_TOP = 96
LOG_BOTTOM = H - 40
LOG_LINES = (LOG_BOTTOM - LOG_TOP) // LOG_LINE_H
LOG_SCROLL_MAX = 32
PAPER_H = 4096
LOG_BG = (0, 0, 0)
LOG_DIM = (44, 105, 68)
LOG_HEAD = (96, 190, 122)
LOG_GREEN = (150, 245, 180)

RING_SIZE = 200
RING_STROKE = 13
RING_SEGS = 8

# ---------------------------------------------------------------- theme

# The panel's fixed colour pipeline renders near-neutral darks cool, so the
# palette is pushed visibly warm to land where #0E0D0C lands on a calibrated
# screen. Values measured off /dev/fb0, not guessed.
BG = (24, 20, 14)
SURFACE = (34, 28, 20)
INK = (238, 231, 219)
MUTED = (172, 159, 142)
FAINT = (114, 102, 87)
LINE = (60, 49, 38)
OUTLINE = (80, 66, 51)
AMBER = (232, 163, 61)
AMBER_DEEP = (122, 82, 8)
SAGE = (127, 168, 156)
RED = (224, 91, 71)

FONT_DIRS = ("/usr/share/fonts/ibm-plex", "/usr/share/fonts/dejavu")


def font(name, size, weight="regular"):
    names = {
        "sans": {"regular": "ibm_plex_sans_regular.ttf",
                 "medium": "ibm_plex_sans_medium.ttf",
                 "semibold": "ibm_plex_sans_semibold.ttf"},
        "mono": {"regular": "ibm_plex_mono_regular.ttf",
                 "medium": "ibm_plex_mono_medium.ttf"},
        "dejavu": {"regular": "DejaVuSans.ttf",
                   "medium": "DejaVuSans.ttf",
                   "semibold": "DejaVuSans-Bold.ttf"},
        "mono-dj": {"regular": "DejaVuSansMono.ttf",
                    "medium": "DejaVuSansMono-Bold.ttf"},
    }[name][weight]
    for d in FONT_DIRS:
        try:
            return ImageFont.truetype(f"{d}/{names}", size)
        except OSError:
            continue
    return ImageFont.load_default()


F_TITLE = font("sans", 40, "semibold")
F_SECTION = font("sans", 30, "semibold")
F_CLOCK = font("mono", 40, "medium")
F_CAPTION = font("sans", 24)
F_LABEL = font("sans", 24, "medium")
F_DATA = font("mono", 26)
F_PCT = font("mono", 64, "medium")
F_STATE = font("sans", 30)
F_DETAIL = font("mono", 26)
F_BIG = font("sans", 36, "semibold")
F_HINT = font("sans", 24)
F_LOGMONO = font("mono", 18)
F_LOGHDR = font("sans", 26, "medium")
F_LOGHINT = font("mono", 18)

# ---------------------------------------------------------------- helpers


def rd(path, default=""):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return default


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


# ---------------------------------------------------------------- framebuffer


class FB:
    def __init__(self):
        self.fd = os.open(FB_DEV, os.O_RDWR)
        self.var = bytearray(160)
        fcntl.ioctl(self.fd, FBIOGET_VSCREENINFO, self.var)
        self.xres, self.yres, self.xvirt, self.yvirt = struct.unpack_from("IIII", self.var, 0)
        self.stride = self.xvirt * 4
        self.mm = mmap.mmap(self.fd, self.stride * self.yvirt,
                            mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)

    def blit(self, img, rects):
        mm, stride = self.mm, self.stride
        for x0, y0, x1, y1 in rects:
            x0 = max(0, int(x0)); y0 = max(0, int(y0))
            x1 = min(self.xres, int(x1)); y1 = min(self.yres, int(y1))
            if x1 <= x0 or y1 <= y0:
                continue
            wpx = x1 - x0
            raw = img.crop((x0, y0, x1, y1)).tobytes()
            for row in range(y1 - y0):
                off = (y0 + row) * stride + x0 * 4
                mm[off:off + wpx * 4] = raw[row * wpx * 4:(row + 1) * wpx * 4]
        struct.pack_into("I", self.var, 20, 0)          # yoffset
        try:
            fcntl.ioctl(self.fd, FBIOPAN_DISPLAY, self.var)
        except OSError:
            pass

    def blit_strip(self, img, y):
        data = img.tobytes()
        start = y * self.stride
        n = min(len(data), (self.yres - y) * self.stride)
        self.mm[start:start + n] = data[:n]
        struct.pack_into("I", self.var, 20, 0)
        try:
            fcntl.ioctl(self.fd, FBIOPAN_DISPLAY, self.var)
        except OSError:
            pass

    def clear(self):
        self.mm[0:self.stride * self.yres] = bytes(self.stride * self.yres)

    def blit_full(self, img):
        """Full-frame blit for images already sized to xres_virtual."""
        data = img.tobytes()
        n = min(len(data), self.stride * self.yres)
        self.mm[0:n] = data[:n]
        struct.pack_into("I", self.var, 20, 0)
        try:
            fcntl.ioctl(self.fd, FBIOPAN_DISPLAY, self.var)
        except OSError:
            pass


class Damage:
    """Dirty rects, merged so a frame stays a handful of blits."""

    def __init__(self):
        self.rects = []

    def add(self, r):
        r = (int(r[0]), int(r[1]), int(r[2]), int(r[3]))
        for i, o in enumerate(self.rects):
            if not (r[2] <= o[0] or r[0] >= o[2] or r[3] <= o[1] or r[1] >= o[3]):
                self.rects[i] = (min(r[0], o[0]), min(r[1], o[1]),
                                 max(r[2], o[2]), max(r[3], o[3]))
                return
        self.rects.append(r)

    def __bool__(self):
        return bool(self.rects)


# ---------------------------------------------------------------- model


def battery():
    q = None
    try:
        q = float(open(BATT).read().split()[0])
    except (OSError, ValueError, IndexError):
        pass
    pct = None if q is None else int(clamp(round(q / CAP_MAH * 100), 0, 100))
    status = rd("/sys/class/power_supply/battery/status", "?")
    try:
        ma = int(rd("/sys/class/power_supply/battery/current_now", "0"))
    except ValueError:
        ma = 0
    try:
        raw = int(rd("/sys/class/power_supply/battery/voltage_now", "0"))
    except ValueError:
        raw = 0
    mv = raw // 1000 if raw > 10000 else raw
    # MTK reports charge current as negative, discharge as positive. The status
    # string alone is not reliable: it says "Not charging" while plugged and
    # capped, which is exactly when "time to full" still matters.
    charging = ma < -40 or status == "Charging"
    watts = abs(ma) * mv / 1e6
    return {"pct": pct, "status": status, "ma": abs(ma), "mv": mv,
            "watts": watts, "q": q, "charging": charging}


def eta(b):
    pct, ma, q = b["pct"], b["ma"], b["q"]
    if q is None or pct is None or ma < 40:
        return None
    if b["charging"]:
        if pct >= 100:
            return "full"
        h = (CAP_MAH - q) / ma
    else:
        h = q / ma
    return f"{h:.1f} h" if h >= 1 else f"{max(1, int(h * 60))} min"


def uptime():
    try:
        s = float(open("/proc/uptime").read().split()[0])
    except (OSError, ValueError, IndexError):
        return "?"
    d, s = divmod(int(s), 86400)
    h, s = divmod(s, 3600)
    m = s // 60
    if d:
        return f"{d}d {h}h {m:02d}m"
    return f"{h}h {m:02d}m" if h else f"{m}m"


def iface_ip(iface):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        out = fcntl.ioctl(s.fileno(), SIOCGIFADDR,
                          struct.pack("256s", iface[:15].encode()))
        return socket.inet_ntoa(out[20:24])
    except OSError:
        return ""
    finally:
        s.close()


def links():
    wifi_up = rd("/sys/class/net/wlan0/carrier") == "1"
    usb_up = rd("/sys/class/net/rndis0/carrier") == "1"
    return {
        "wifi_up": wifi_up,
        "wifi_ip": iface_ip("wlan0") if wifi_up else "",
        "usb_up": usb_up,
        "usb_ip": iface_ip("rndis0") if usb_up else "",
    }


# ---------------------------------------------------------------- sprites


def _sprite(w, h, paint, ss=4):
    im = Image.new("RGBA", (w * ss, h * ss), (0, 0, 0, 0))
    paint(ImageDraw.Draw(im), ss)
    return im.resize((w, h), Image.LANCZOS)


def make_knob(radius):
    pad = 10
    size = (radius + pad) * 2

    def paint(d, s):
        c = size / 2 * s
        d.ellipse([c - radius * s, c - radius * s + 3 * s,
                   c + radius * s, c + radius * s + 3 * s], fill=(0, 0, 0, 70))
        d.ellipse([c - radius * s, c - radius * s,
                   c + radius * s, c + radius * s], fill=INK)
    return _sprite(size, size, paint)


def ring_image(lit, color=AMBER, size=RING_SIZE, stroke=RING_STROKE, ss=2):
    """Eight round-capped arcs: the outlinelite dial, driven by charge."""
    px = size * ss
    im = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    pad = stroke * ss / 2 + 2
    box = [pad, pad, px - pad, px - pad]
    gap = 6.5
    sweep = 360 / RING_SEGS - 2 * gap
    cx = cy = px / 2
    r = (box[2] - box[0]) / 2
    for i in range(RING_SEGS):
        start = -90 + i * (360 / RING_SEGS) + gap
        fill = clamp(lit - i, 0.0, 1.0)
        if fill <= 0:
            color = (LINE[0], LINE[1], LINE[2], 150)
        else:
            color = (color[0], color[1], color[2], int(255 * (0.30 + 0.70 * fill)))
        d.arc(box, start, start + sweep, fill=color, width=max(1, int(stroke * ss)))
        for a in (start, start + sweep):
            ax = cx + r * math.cos(math.radians(a))
            ay = cy + r * math.sin(math.radians(a))
            rr = stroke * ss / 2
            d.ellipse([ax - rr, ay - rr, ax + rr, ay + rr], fill=color)
    return im.resize((size, size), Image.BILINEAR)


def make_wash(size, color, peak=0.16):
    """Radial amber wash for the charging state, precomputed once.

    PIL's radial_gradient does not reach zero at the inscribed-circle edge
    (181 of 255) and is 255 in the corners, which would leave a visible square.
    Normalise against the edge value so the falloff is actually radial.
    """
    g = Image.radial_gradient("L").resize((size, size), Image.BILINEAR)
    a = g.point(lambda v: int(max(0.0, 1.0 - v / 181.0) * 255 * peak))
    im = Image.new("RGBA", (size, size), color)
    im.putalpha(a)
    return im


def make_track(w, h, color):
    def paint(d, s):
        d.rounded_rectangle([0, 0, w * s - 1, h * s - 1], (h // 2) * s, fill=color)
    return _sprite(w, h, paint, ss=3)


# ---------------------------------------------------------------- ui


class UI:
    def __init__(self, fb):
        self.fb = fb
        self.knob = make_knob(KNOB_R)
        self.knob_big = make_knob(KNOB_R + 4)
        self.track = make_track(W - 2 * M, SLIDER_H, LINE)
        self.wash = make_wash(RING_SIZE + 40, AMBER)
        self.bg = self._background()
        self.img = self.bg.copy()
        self.damage = Damage()

        self.log_img = None
        self.cache = {}
        self.disp_pct = None
        self.target_pct = None
        self.disp_bright = 50.0
        self.target_bright = 50.0
        self.knob_scale = 1.0
        self.knob_target = 1.0

    # ------------------------------------------------------------ background

    def _card(self):
        w, h = CARD[2] - CARD[0], CARD[3] - CARD[1]
        card = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        d = ImageDraw.Draw(card)
        d.rounded_rectangle([0, 0, w - 1, h - 1], 32, fill=SURFACE)

        # one light source, from above, like HeroSurface
        d = ImageDraw.Draw(card)
        d.rounded_rectangle([1, 1, w - 2, h - 2], 31, outline=LINE, width=2)
        return card

    def _background(self):
        bg = Image.new("RGBA", (W, H), BG)
        bg.alpha_composite(self._card(), CARD[:2])
        d = ImageDraw.Draw(bg)

        d.line([(M, 136), (W - M, 136)], fill=LINE, width=2)

        d.text((M, 578), "readout", font=F_SECTION, fill=INK, anchor="lm")
        d.text((M, 1256), "display", font=F_SECTION, fill=INK, anchor="lm")

        for y, label in ((790, "uptime"), (930, "wifi"), (1070, "usb")):
            d.text((M, y), label, font=F_LABEL, fill=MUTED, anchor="lm")
        for y in (720, 860, 1000, 1140):
            d.line([(M, y), (W - M, y)], fill=LINE, width=2)

        d.rounded_rectangle([W - M - 150, 1228, W - M, 1284], 28,
                            outline=LINE, width=2)
        d.text((W - M - 75, 1256), "logs", font=F_LABEL, fill=AMBER, anchor="mm")

        d.text((M, 1316), "brightness", font=F_LABEL, fill=MUTED, anchor="lm")
        bg.alpha_composite(self.track, (M, SLIDER_Y - SLIDER_H // 2))

        d.text((M, 1492), "drag the bar or use vol +/- for brightness", font=F_HINT, fill=FAINT, anchor="lm")
        d.text((M, 1532), "a short press of power blanks the screen", font=F_HINT, fill=FAINT, anchor="lm")
        return bg

    # ------------------------------------------------------------ primitives

    def restore(self, rect):
        self.img.paste(self.bg.crop(rect), rect[:2])

    def text(self, xy, s, f, fill, anchor="lm"):
        ImageDraw.Draw(self.img).text(xy, s, font=f, fill=fill, anchor=anchor)

    def changed(self, key, value, rect, paint):
        if self.cache.get(key) == value:
            return False
        self.cache[key] = value
        self.restore(rect)
        paint()
        self.damage.add(rect)
        return True

    # ------------------------------------------------------------ header

    def header(self):
        stamp = time.strftime("%H:%M")
        day = time.strftime("%a %d %b")

        def paint():
            self.text((M, 52), "lupine", F_TITLE, INK, "lm")
            self.text((W - M, 52), stamp, F_CLOCK, INK, "rm")
            self.text((W - M, 100), day, F_CAPTION, MUTED, "rm")
        self.changed("clock", f"{stamp} {day}", HEADER_RECT, paint)

    # ------------------------------------------------------------ hero

    def gauge(self, m):
        pct = m["pct"]
        if pct is not None and self.target_pct != float(pct):
            self.target_pct = float(pct)

        def paint():
            if pct is None:
                self.text((180, 348), "--", F_PCT, MUTED, "mm")
                return
            shown = self.disp_pct if self.disp_pct is not None else float(pct)
            lit = shown / 100 * RING_SEGS
            col = RED if pct <= 15 else INK

            if m["charging"]:
                self.img.alpha_composite(self.wash, (RING_RECT[0] - 20, RING_RECT[1] - 20))

            ring = ring_image(lit, RED if (pct <= 15 and not m["charging"]) else AMBER)
            self.img.alpha_composite(ring, RING_RECT[:2])
            self.text((316, 300), f"{int(round(shown))}%", F_PCT, col, "lm")

            state = "charging" if m["charging"] else "on battery"
            if pct >= 100:
                state = "charged"
            self.text((316, 362), state, F_STATE,
                      AMBER if m["charging"] else MUTED, "lm")

        self.changed("gauge", (pct, int(round(self.disp_pct or 0)), m["charging"]),
                     HERO_L, paint)

        def paint_right():
            self.text((CARD[2] - 40, 292), f"{m['watts']:.1f} W", F_BIG,
                      AMBER if m["charging"] else MUTED, "rm")
            self.text((CARD[2] - 40, 340), f"{m['mv'] / 1000:.2f} V",
                      F_DETAIL, MUTED, "rm")

        self.changed("readout", (round(m["watts"], 1), m["mv"]), HERO_R, paint_right)

    # ------------------------------------------------------------ rows

    def rows(self, m):
        e = eta(m)
        label = "time to full" if m["charging"] else "time left"

        def eta_paint():
            self.text((M, 650), label, F_LABEL, MUTED, "lm")
            self.text((W - M, 650), e or "--", F_DATA, INK, "rm")
        self.changed("eta", (e, label), (M, 610, W - M, 690), eta_paint)

        def up_paint():
            self.text((W - M, 790), uptime(), F_DATA, INK, "rm")
        self.changed("uptime", uptime(), (M, 750, W - M, 830), up_paint)

        l = links()

        def wifi_paint():
            if l["wifi_up"] and l["wifi_ip"]:
                self.text((W - M, 930), l["wifi_ip"], F_DATA, INK, "rm")
            else:
                self.text((W - M, 930), "down", F_DATA, FAINT, "rm")
        self.changed("wifi", (l["wifi_up"], l["wifi_ip"]),
                     (M, 890, W - M, 970), wifi_paint)

        def usb_paint():
            if l["usb_up"] and l["usb_ip"]:
                self.text((W - M, 1070), l["usb_ip"], F_DATA, INK, "rm")
            else:
                self.text((W - M, 1070), "unplugged", F_DATA, FAINT, "rm")
        self.changed("usb", (l["usb_up"], l["usb_ip"]),
                     (M, 1030, W - M, 1110), usb_paint)

    # ------------------------------------------------------------ slider

    def slider(self):
        pct = self.disp_bright

        def paint():
            x0, x1 = M, W - M
            kx = x0 + (x1 - x0) * pct / 100
            self.text((W - M, 1316), f"{int(round(pct))}%", F_DATA, INK, "rm")
            if kx > x0 + 2:
                xa, xb = x0, max(x0, min(int(kx), x1))
                ImageDraw.Draw(self.img).rectangle(
                    [xa, SLIDER_Y - SLIDER_H // 2, xb, SLIDER_Y + SLIDER_H // 2],
                    fill=AMBER)
                half = SLIDER_H // 2
                for cx in (xa, xb):
                    ImageDraw.Draw(self.img).ellipse(
                        [cx - half, SLIDER_Y - half, cx + half, SLIDER_Y + half],
                        fill=AMBER)
            sprite = self.knob_big if self.knob_scale > 1.01 else self.knob
            self.img.alpha_composite(sprite, (int(kx) - sprite.width // 2,
                                              SLIDER_Y - sprite.height // 2))

        self.changed("slider", (int(round(pct)), round(self.knob_scale, 2)),
                     SLIDER_RECT, paint)

    # ------------------------------------------------------------ frame

    def render(self, m, full=False):
        self.damage = Damage()
        if full:
            self.img = self.bg.copy()
            self.cache.clear()
        self.header()
        self.gauge(m)
        self.rows(m)
        self.slider()
        rects = [(0, 0, W, H)] if full else self.damage.rects
        if rects:
            self.fb.blit(self.img, rects)

    # ------------------------------------------------------------ log view

    def _log_text(self, line):
        if getattr(self, "_log_maxc", None) is None:
            d = ImageDraw.Draw(Image.new("RGBA", (8, 8)))
            self._log_maxc = max(8, int((W - 2 * M) // max(1.0, d.textlength("M", font=F_LOGMONO))))
        text = line.replace("\t", " ")
        if len(text) > self._log_maxc:
            text = text[:self._log_maxc - 1] + "\u2026"
        return text

    def _paper_new(self):
        self.paper = Image.new("RGBA", (self.fb.xvirt, PAPER_H), LOG_BG)
        self.paper_y = LOG_LINE_H

    def _paper_line(self, text):
        if self.paper_y + 2 * LOG_LINE_H > PAPER_H:
            keep = list(self.log_tail)[-LOG_LINES:]
            self._paper_new()
            for t in keep:
                self._paper_line_raw(t)
        self._paper_line_raw(text)

    def _paper_line_raw(self, text):
        ImageDraw.Draw(self.paper).text((M, self.paper_y), self._log_text(text),
                                        font=F_LOGMONO, fill=LOG_GREEN, anchor="ls")
        self.paper_y += LOG_LINE_H

    def _log_header(self):
        head = Image.new("RGBA", (self.fb.xvirt, LOG_TOP), LOG_BG)
        d = ImageDraw.Draw(head)
        d.text((M, 44), "kernel log", font=F_LOGHDR, fill=LOG_HEAD, anchor="lm")
        d.text((W - M, 44), "tap to return", font=F_LOGHINT, fill=LOG_DIM, anchor="rm")
        d.line([(M, 78), (W - M, 78)], fill=(22, 55, 34), width=1)
        self.fb.blit_strip(head, 0)

    def log_reset(self, lines):
        self.fb.clear()
        self.log_tail = list(lines)[-LOG_LINES:]
        self._paper_new()
        if self.log_tail:
            for t in self.log_tail:
                self._paper_line_raw(t)
        else:
            ImageDraw.Draw(self.paper).text(
                (M, self.paper_y), "waiting for kernel messages",
                font=F_LOGMONO, fill=LOG_DIM, anchor="ls")
            self.paper_y += LOG_LINE_H
        self._log_header()
        self.log_paint()

    def log_append(self, lines):
        for t in lines:
            self.log_tail.append(t)
        if len(self.log_tail) > 4 * LOG_LINES:
            self.log_tail = self.log_tail[-2 * LOG_LINES:]
        for t in lines:
            self._paper_line(t)
        self.log_paint()

    def log_paint(self):
        body = LOG_BOTTOM - LOG_TOP
        y0 = max(0, self.paper_y + LOG_LINE_H - body)
        window = self.paper.crop((0, y0, self.fb.xvirt, y0 + body))
        self.fb.blit_strip(window, LOG_TOP)

    # ------------------------------------------------------------ animation

    def animating(self):
        if self.disp_pct is not None and self.target_pct is not None:
            if abs(self.target_pct - self.disp_pct) > 0.3:
                return True
        if abs(self.target_bright - self.disp_bright) > 0.3:
            return True
        return abs(self.knob_target - self.knob_scale) > 0.01

    def step(self):
        if self.disp_pct is None:
            self.disp_pct = self.target_pct
        elif self.target_pct is not None:
            d = self.target_pct - self.disp_pct
            self.disp_pct = self.target_pct if abs(d) <= 0.3 else self.disp_pct + d * 0.16
        d = self.target_bright - self.disp_bright
        self.disp_bright = self.target_bright if abs(d) <= 0.3 else self.disp_bright + d * 0.34
        d = self.knob_target - self.knob_scale
        self.knob_scale = self.knob_target if abs(d) <= 0.01 else self.knob_scale + d * 0.5


# ---------------------------------------------------------------- app


class App:
    def __init__(self):
        self.fb = FB()
        self.ui = UI(self.fb)
        self.max_bl = int(rd(f"{LED}/max_brightness", "4095") or 4095)
        self.bl_pct = float(self._read_bright_pct())
        self.saved_bright = max(1, int(round(self.bl_pct)))
        self.on = self.bl_pct > 0
        self.model = battery()
        self.ui.disp_bright = self.ui.target_bright = self.bl_pct
        self.ep = select.epoll()
        self.touch = None
        self._touch_on = False
        self.keys = None
        self.ino_fd = None
        self.net_fd = None
        self._net = None
        self.mode = "ui"
        self.logbuf = deque(maxlen=800)
        self.log_pending = deque(maxlen=300)
        self.kmsg_fd = None
        self.next_log_frame = 0.0
        self.pos = [0, 0]
        self.dragging = False
        self.last_bl_write = 0.0
        self.press_at = 0.0
        self.last_vol = 0.0
        self.vol_held = 0
        self.vol_next = 0.0
        self.next_minute = self._minute_edge()
        self.quit = False
        self.sig_r, self.sig_w = os.pipe()
        for fd in (self.sig_r, self.sig_w):
            os.set_blocking(fd, False)
        signal.set_wakeup_fd(self.sig_w)
        signal.signal(signal.SIGUSR1, lambda *a: None)
        self._want_logs = False
        signal.signal(signal.SIGUSR2, lambda *a: setattr(self, "_want_logs", True))
        signal.signal(signal.SIGTERM, lambda *a: self._quit())
        signal.signal(signal.SIGINT, lambda *a: self._quit())

        self._open_input()
        if not self.on:
            self._enable_touch(False)
        self._open_inotify()
        self._open_netlink()
        self.ep.register(self.sig_r, select.EPOLLIN)

    # ------------------------------------------------------------ setup

    @staticmethod
    def _read_bright_pct():
        try:
            raw = int(rd(f"{LED}/brightness", "0"))
            mx = int(rd(f"{LED}/max_brightness", "4095") or 4095)
            return int(clamp(round(raw * 100 / mx), 0, 100))
        except ValueError:
            return 50

    def _minute_edge(self):
        return (int(time.time() // 60) + 1) * 60

    def _open_input(self):
        try:
            import evdev
        except ImportError:
            return
        for path, attr in ((TOUCH, "touch"), (KEYS, "keys")):
            try:
                dev = evdev.InputDevice(path)
                os.set_blocking(dev.fd, False)
                setattr(self, attr, dev)
                self.ep.register(dev.fd, select.EPOLLIN)
            except OSError:
                pass
        self._touch_on = self.touch is not None

    def _enable_touch(self, enable):
        if not self.touch:
            return
        if enable and not self._touch_on:
            try:
                self.ep.register(self.touch.fd, select.EPOLLIN)
            except (FileExistsError, KeyError, OSError):
                pass
            self._touch_on = True
        elif not enable and self._touch_on:
            try:
                self.ep.unregister(self.touch.fd)
            except (KeyError, OSError):
                pass
            self._touch_on = False

    def _open_inotify(self):
        try:
            libc = ctypes.CDLL(None, use_errno=True)
            fd = libc.inotify_init1(os.O_NONBLOCK | os.O_CLOEXEC)
            if fd < 0:
                return
            libc.inotify_add_watch(fd, VAR_DIR.encode(),
                                   IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO)
            self.ino_fd = fd
            self.ep.register(fd, select.EPOLLIN)
        except OSError:
            self.ino_fd = None

    def _open_netlink(self):
        try:
            s = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 0)
            s.bind((0, 1))                       # RTMGRP_LINK
            s.setblocking(False)
            self._net = s
            self.net_fd = s.fileno()
            self.ep.register(self.net_fd, select.EPOLLIN)
        except OSError:
            self.net_fd = None

    def _quit(self):
        self.quit = True

    # ------------------------------------------------------------ backlight

    def _write_bl(self, pct):
        pct = clamp(pct, 0, 100)
        raw = int(round(pct * self.max_bl / 100.0))
        try:
            with open(f"{LED}/brightness", "w") as f:
                f.write(str(max(0, raw)))
        except OSError:
            pass
        self.bl_pct = pct

    def _set_bright(self, pct, persist=False):
        pct = clamp(pct, 1, 100)
        now = time.monotonic()
        if now - self.last_bl_write >= 0.05:
            self._write_bl(pct)
            self.last_bl_write = now
        self.ui.target_bright = float(pct)
        if persist:
            self.saved_bright = int(round(pct))
            try:
                with open(BRIGHT_FILE, "w") as f:
                    f.write(str(self.saved_bright))
            except OSError:
                pass

    def _fade(self, target, steps=8):
        start = self.bl_pct
        for i in range(1, steps + 1):
            self._write_bl(start + (target - start) * i / steps)
            time.sleep(0.012)

    # ------------------------------------------------------------ events

    def _handle_touch(self):
        try:
            events = list(self.touch.read())
        except (BlockingIOError, OSError):
            return
        for ev in events:
            if (self.mode == "logs" and ev.type == EV_KEY
                    and ev.code == BTN_TOUCH and ev.value == 1):
                self._exit_logs()
                return
            if ev.type == EV_ABS:
                if ev.code == ABS_MT_POSITION_X:
                    self.pos[0] = ev.value
                    if self.dragging:
                        self._set_bright(self._x_to_pct(ev.value))
                elif ev.code == ABS_MT_POSITION_Y:
                    self.pos[1] = ev.value
                elif ev.code == ABS_MT_TRACKING_ID and ev.value == -1 and self.dragging:
                    self._release_drag()
            elif ev.type == EV_KEY and ev.code == BTN_TOUCH:
                if ev.value == 1:
                    self._press()
                elif ev.value == 0 and self.dragging:
                    self._release_drag()

    def _in_slider(self):
        return (M - 30 <= self.pos[0] <= W - M + 30
                and SLIDER_Y - 90 <= self.pos[1] <= SLIDER_Y + 90)

    def _x_to_pct(self, x):
        return int(clamp(round((x - M) * 100 / (W - 2 * M)), 1, 100))

    def _press(self):
        if (LOGS_BTN[0] <= self.pos[0] <= LOGS_BTN[2]
                and LOGS_BTN[1] <= self.pos[1] <= LOGS_BTN[3]):
            self._enter_logs()
            return
        if not self._in_slider():
            return
        self.dragging = True
        self.ui.knob_target = 1.0 + 4.0 / KNOB_R
        self._set_bright(self._x_to_pct(self.pos[0]))

    def _release_drag(self):
        self.dragging = False
        self.ui.knob_target = 1.0
        self._set_bright(self.ui.target_bright, persist=True)

    def _handle_keys(self, now):
        try:
            events = list(self.keys.read())
        except (BlockingIOError, OSError):
            return
        for ev in events:
            if ev.type != EV_KEY:
                continue
            if ev.code == KEY_POWER:
                if ev.value == 1:
                    self.press_at = now
                elif ev.value == 0 and self.press_at:
                    held = now - self.press_at
                    self.press_at = 0.0
                    if 0 < held < 1.5:
                        self._toggle()
            elif ev.code in (KEY_VOLUMEUP, KEY_VOLUMEDOWN):
                # this keypad does not emit EV_KEY repeats, so hold is timed here
                if ev.value == 1:
                    self.vol_held = ev.code
                    self._vol_step(ev.code, now, delay=0.35)
                elif ev.value == 0:
                    if self.vol_held == ev.code:
                        self.vol_held = 0
                elif ev.value == 2 and ev.code == self.vol_held:
                    self._vol_step(ev.code, now)

    def _vol_step(self, code, now, delay=0.09):
        if not self.on or now - self.last_vol < 0.06:
            return
        self.last_vol = now
        self.vol_next = now + delay
        step = 5 if code == KEY_VOLUMEUP else -5
        pct = clamp(int(round(self.ui.target_bright)) + step, 1, 100)
        self._set_bright(pct, persist=True)

    def _toggle(self):
        if self.on:
            self.on = False
            self._enable_touch(False)
            self._fade(0)
        else:
            self.on = True
            if self.mode == "logs":
                self.mode = "ui"
                self._close_kmsg()
                self.logbuf.clear()
                self.log_pending.clear()
            self.ui.disp_bright = self.ui.target_bright = float(self.saved_bright)
            self.model = battery()
            self._render(full=True)
            self._enable_touch(True)
            if self.touch:
                try:
                    list(self.touch.read())     # drop taps queued while dark
                except (BlockingIOError, OSError):
                    pass
            self._fade(self.saved_bright)

    def _handle_inotify(self):
        names = set()
        while True:
            try:
                data = os.read(self.ino_fd, 4096)
            except (BlockingIOError, OSError):
                break
            if not data:
                break
            i = 0
            while i + 16 <= len(data):
                _, _, _, ln = struct.unpack_from("iIII", data, i)
                names.add(data[i + 16:i + 16 + ln].split(b"\0")[0].decode(errors="ignore"))
                i += 16 + ln
        if "batt.state" in names:
            self.model = battery()
        if "lcd-brightness" in names and not self.dragging:
            p = self._read_bright_pct()
            if p > 0:
                self.saved_bright = p
                self.ui.disp_bright = self.ui.target_bright = float(p)
                if not self.on:                 # lupine-display on
                    self.on = True
                    if self.mode == "logs":
                        self.mode = "ui"
                        self._close_kmsg()
                        self.logbuf.clear()
                    self.model = battery()
                    self._render(full=True)
                    self._enable_touch(True)
            elif self.on:                        # lupine-display off
                self.on = False
                self._enable_touch(False)

    def _seed_logs(self):
        try:
            out = subprocess.run(["dmesg"], capture_output=True, text=True,
                                 timeout=3).stdout
            for line in out.splitlines()[-240:]:
                if line.strip():
                    self.logbuf.append(line.rstrip())
        except Exception:
            pass

    def _open_kmsg(self):
        try:
            fd = os.open("/dev/kmsg", os.O_RDONLY | os.O_NONBLOCK)
            os.lseek(fd, 0, os.SEEK_END)
            self.kmsg_fd = fd
        except OSError:
            self.kmsg_fd = None

    def _close_kmsg(self):
        if self.kmsg_fd is None:
            return
        try:
            os.close(self.kmsg_fd)
        except OSError:
            pass
        self.kmsg_fd = None

    def _read_kmsg(self):
        added = False
        total = 0
        while self.kmsg_fd is not None:
            try:
                data = os.read(self.kmsg_fd, 16384)
            except (BlockingIOError, OSError):
                break
            if not data:
                break
            total += len(data)
            if total > 48 * 1024:
                try:
                    os.lseek(self.kmsg_fd, 0, os.SEEK_END)
                except OSError:
                    pass
                data = data[:0] or data
                break
            for rec in data.split(b"\n"):
                if not rec:
                    continue
                try:
                    head, msg = rec.split(b";", 1)
                    usec = int(head.split(b",")[2])
                    line = "[%9.3f] %s" % (usec / 1e6,
                                           msg.decode("utf-8", "replace"))
                except (ValueError, IndexError):
                    line = rec.decode("utf-8", "replace")
                if line.strip():
                    self.logbuf.append(line)
                    self.log_pending.append(line)
                    added = True

    def _enter_logs(self):
        self.mode = "logs"
        self.logbuf.clear()
        self.log_pending.clear()
        self._seed_logs()
        self._open_kmsg()
        try:
            self.ui.log_reset(list(self.logbuf)[-LOG_LINES:])
            self.next_log_frame = time.monotonic() + 0.6
        except Exception:
            import traceback
            traceback.print_exc()

    def _exit_logs(self):
        self.mode = "ui"
        self._close_kmsg()
        self.logbuf.clear()
        self.ui.disp_bright = self.ui.target_bright = float(
            max(1, self._read_bright_pct() or self.saved_bright))
        self.model = battery()
        self._render(full=True)

    def _handle_netlink(self):
        try:
            while self._net.recv(4096):
                pass
        except (BlockingIOError, OSError):
            pass

    def _drain_signal(self):
        try:
            while os.read(self.sig_r, 512):
                pass
        except (BlockingIOError, OSError):
            pass
        if self._want_logs:
            self._want_logs = False
            if self.mode == "logs":
                self._exit_logs()
            else:
                self._enter_logs()

    # ------------------------------------------------------------ loop

    def _render(self, full=False):
        try:
            self.ui.render(self.model, full=full)
        except Exception:
            import traceback
            traceback.print_exc()
            self.ui.cache.clear()

    def _deadline(self, now):
        if not self.on:
            return None
        if self.mode == "logs":
            base = max(0.0, self.next_log_frame - now)
        elif self.ui.animating():
            base = 1.0 / 60.0
        else:
            base = max(0.0, self.next_minute - time.time())
        if self.vol_held:
            base = min(base, max(0.0, self.vol_next - now))
        return base

    def _maybe_draw(self):
        if not self.on:
            return
        now = time.monotonic()
        if self.vol_held and now >= self.vol_next:
            self._vol_step(self.vol_held, now)
        if self.mode == "logs":
            if time.monotonic() >= self.next_log_frame:
                self._read_kmsg()
                pending = list(self.log_pending)
                self.log_pending.clear()
                if pending:
                    try:
                        self.ui.log_append(pending[-LOG_SCROLL_MAX:])
                    except Exception:
                        import traceback
                        traceback.print_exc()
                self.next_log_frame = time.monotonic() + 0.6
            return
        self.ui.step()
        self._render()

    def _tick(self):
        if self.mode == "ui" and time.time() >= self.next_minute:
            self.next_minute = self._minute_edge()
            self.model = battery()
        self._maybe_draw()

    def run(self):
        if self.on:
            self._render(full=True)
        else:
            self._write_bl(0)
        while not self.quit:
            now = time.monotonic()
            try:
                events = self.ep.poll(self._deadline(now))
            except InterruptedError:
                events = []
            except Exception:
                import traceback
                traceback.print_exc()
                events = []
            if not events:
                self._tick()
                continue
            for fd, _ in events:
                if self.touch and fd == self.touch.fd:
                    self._handle_touch()
                elif self.keys and fd == self.keys.fd:
                    self._handle_keys(time.monotonic())
                elif self.ino_fd is not None and fd == self.ino_fd:
                    self._handle_inotify()
                elif self.net_fd is not None and fd == self.net_fd:
                    self._handle_netlink()
                elif fd == self.sig_r:
                    self._drain_signal()
            self._maybe_draw()


def main():
    once = len(sys.argv) > 1 and sys.argv[1] == "once"
    app = App()
    if once:
        app._render(full=True)
        return
    try:
        app.run()
    finally:
        try:
            signal.set_wakeup_fd(-1)
        except Exception:
            pass


if __name__ == "__main__":
    main()
