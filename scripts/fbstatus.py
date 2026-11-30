#!/usr/bin/env python3
"""fbstatus: status panel for lupine, with a touch brightness slider.

Top: name, clock, battery, time left/full, uptime, wifi/usb.
Bottom: a slider. Drag it with a finger to set backlight brightness.

Draw with PIL, blit into /dev/fb0 (real stride), latch with FBIOPAN_DISPLAY.
Touch comes from /dev/input/event2, whose ABS_MT coords are 0-719 / 0-1599,
1:1 with the panel.

usage: fbstatus        loop
       fbstatus once   single frame, no touch handling
"""
import fcntl, mmap, os, select, struct, subprocess, sys, time
from PIL import Image, ImageDraw, ImageFont

os.environ["TZ"] = "IST-5:30"
try:
    time.tzset()
except Exception:
    pass

FB = "/dev/fb0"
TOUCH = "/dev/input/event2"
KEYS  = "/dev/input/event1"   # mtk-kpd: power/volume
LED = "/sys/class/leds/lcd-backlight"
FBIOGET_VSCREENINFO = 0x4600
FBIOPAN_DISPLAY = 0x4606

W, H = 720, 1600
M = 52
BG = (10, 12, 18)
FG = (235, 239, 247)
DIM = (125, 135, 155)
ACC = (120, 200, 255)
GRN = (120, 230, 150)
ORG = (255, 190, 100)
RED = (255, 115, 115)
LINE = (38, 44, 58)
TRACK = (40, 46, 60)

SLIDER_Y = 1400
SLIDER_X0, SLIDER_X1 = M + 18, W - M - 18
SLIDER_H = 26
KNOB_R = 34

FD = "/usr/share/fonts/dejavu"
def font(n, s):
    try:
        return ImageFont.truetype(f"{FD}/{n}", s)
    except OSError:
        return ImageFont.load_default()

F_NAME = font("DejaVuSans-Bold.ttf", 64)
F_CLK = font("DejaVuSansMono.ttf", 52)
F_PCT = font("DejaVuSans-Bold.ttf", 200)
F_LBL = font("DejaVuSans.ttf", 34)
F_VAL = font("DejaVuSansMono.ttf", 38)
F_BIG = font("DejaVuSans-Bold.ttf", 44)
F_SM = font("DejaVuSans.ttf", 30)


def sh(cmd, default=""):
    try:
        return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                              timeout=4).stdout.strip() or default
    except Exception:
        return default


def rd(path, default=""):
    try:
        return open(path).read().strip() or default
    except Exception:
        return default


def backlight():
    raw, mx = rd(f"{LED}/brightness", "0"), rd(f"{LED}/max_brightness", "4095")
    try:
        return max(0, min(100, round(int(raw) * 100 / int(mx))))
    except Exception:
        return 0


def set_backlight(pct):
    pct = max(1, min(100, pct))
    try:
        mx = int(rd(f"{LED}/max_brightness", "4095"))
        raw = max(1, pct * mx // 100)
        open(f"{LED}/brightness", "w").write(str(raw))
        open("/var/lib/lcd-brightness", "w").write(str(pct))
    except Exception as e:
        print("backlight:", e, file=sys.stderr)


def screen_is_on():
    return backlight() > 0


def screen_off():
    try:
        open(f"{LED}/brightness", "w").write("0")
    except Exception as e:
        print("screen off:", e, file=sys.stderr)


def screen_on():
    try:
        p = int(rd("/var/lib/lcd-brightness", "50") or 50)
    except Exception:
        p = 50
    set_backlight(max(1, p))


def battery():
    pct, q = None, None
    try:
        q = float(open("/var/lib/batt.state").read().split()[0])
        pct = max(0, min(100, round(q / 6000 * 100)))
    except Exception:
        pass
    st = rd("/sys/class/power_supply/battery/status", "?")
    try:
        ma = abs(int(rd("/sys/class/power_supply/battery/current_now", "0")))
    except Exception:
        ma = 0
    return pct, st, ma, q


def eta(pct, st, ma, q):
    if q is None or ma < 30:
        return "--"
    cap = 6000.0
    if st == "Charging":
        if pct >= 100:
            return "full"
        h, label = (cap - q) / ma, "full in "
    else:
        h, label = q / ma, ""
    return f"{label}{h:.1f} h" if h >= 1 else f"{label}{int(h * 60)} min"


def uptime():
    try:
        s = float(open("/proc/uptime").read().split()[0])
    except Exception:
        return "?"
    d, s = divmod(int(s), 86400)
    h, s = divmod(s, 3600)
    m, sec = divmod(s, 60)
    return f"{d}d {h}h {m}m {sec}s" if d else f"{h}h {m}m {sec}s"


def carrier(iface):
    return rd(f"/sys/class/net/{iface}/carrier") == "1"


def links():
    out = []
    wup = carrier("wlan0")
    ip = sh("ip -4 -o addr show wlan0 2>/dev/null | awk '{print $4}'") if wup else ""
    if wup and ip:
        ssid = sh("iw dev wlan0 link | sed -n 's/^[[:space:]]*SSID: //p'")
        sig = sh("iw dev wlan0 link | sed -n 's/^[[:space:]]*signal: //p'")
        out.append(("WiFi", f"{ssid or 'up'}  {sig}".strip(), ip, True))
    else:
        out.append(("WiFi", "not associated" if wup else "down", "", False))
    uup = carrier("rndis0")
    uip = sh("ip -4 -o addr show rndis0 2>/dev/null | awk '{print $4}'") if uup else ""
    out.append(("USB", "tether" if uup else "unplugged", uip, uup))
    return out


def frame():
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)

    d.text((M, M), "lupine", font=F_NAME, fill=FG)
    d.text((W - M, M + 8), time.strftime("%H:%M"), font=F_CLK, fill=ACC, anchor="ra")
    d.text((W - M, M + 76), time.strftime("%a %d %b"), font=F_SM, fill=DIM, anchor="ra")

    pct, st, ma, q = battery()
    y = M + 170
    col = GRN if pct is not None and pct > 40 else ORG if pct is not None and pct > 15 else RED
    if pct is None:
        d.text((M, y), "--", font=F_PCT, fill=DIM)
    else:
        d.text((M, y), f"{pct}", font=F_PCT, fill=col)
        pw = d.textlength(f"{pct}", font=F_PCT)
        d.text((M + pw + 14, y + 128), "%", font=F_BIG, fill=col)

    bx, by, bw, bh = M, y + 258, W - 2 * M, 40
    d.rounded_rectangle([bx, by, bx + bw, by + bh], 20, outline=(66, 74, 94), width=3)
    fw = int((bw - 10) * (pct or 0) / 100)
    if fw > 6:
        d.rounded_rectangle([bx + 5, by + 5, bx + 5 + fw, by + bh - 5], 15, fill=col)

    d.text((M, by + 66), f"{st.lower()} · {ma} mA", font=F_LBL, fill=DIM)

    e = eta(pct, st, ma, q)
    label = "time to full" if st == "Charging" else "time left"
    y = by + 150
    d.text((M, y), label, font=F_LBL, fill=DIM)
    d.text((W - M, y - 10), e, font=F_BIG, fill=FG, anchor="ra")

    y += 110
    d.line([(M, y), (W - M, y)], fill=LINE, width=2)
    y += 34
    d.text((M, y), "uptime", font=F_LBL, fill=DIM)
    d.text((W - M, y - 6), uptime(), font=F_VAL, fill=FG, anchor="ra")

    y += 120
    d.line([(M, y - 30), (W - M, y - 30)], fill=LINE, width=2)
    for name, detail, ip, up in links():
        dot = GRN if up else (70, 78, 96)
        d.ellipse([M, y + 12, M + 22, y + 34], fill=dot)
        d.text((M + 42, y), name, font=F_BIG, fill=FG if up else DIM)
        d.text((W - M, y + 4), ip or detail, font=F_SM, fill=FG if up else DIM, anchor="ra")
        if up and ip:
            d.text((M + 42, y + 52), detail, font=F_SM, fill=DIM)
        y += 110 if (up and ip) else 78

    # ---- brightness slider
    bl = backlight()
    d.text((M, SLIDER_Y - 116), "brightness", font=F_LBL, fill=DIM)
    d.text((W - M, SLIDER_Y - 126), f"{bl}%", font=F_BIG, fill=FG, anchor="ra")

    track = [SLIDER_X0, SLIDER_Y - SLIDER_H // 2, SLIDER_X1, SLIDER_Y + SLIDER_H // 2]
    d.rounded_rectangle(track, SLIDER_H // 2, fill=TRACK)
    kx = SLIDER_X0 + int((SLIDER_X1 - SLIDER_X0) * bl / 100)
    if kx > SLIDER_X0:
        d.rounded_rectangle([SLIDER_X0, SLIDER_Y - SLIDER_H // 2, kx, SLIDER_Y + SLIDER_H // 2],
                            SLIDER_H // 2, fill=ACC)
    d.ellipse([kx - KNOB_R, SLIDER_Y - KNOB_R, kx + KNOB_R, SLIDER_Y + KNOB_R],
              fill=FG, outline=ACC, width=5)

    d.text((W // 2, H - 42), "drag to set brightness", font=F_SM, fill=DIM, anchor="mm")
    return img


def blit(img):
    fd = os.open(FB, os.O_RDWR)
    var = bytearray(160)
    fcntl.ioctl(fd, FBIOGET_VSCREENINFO, var)
    xvirt, yvirt = struct.unpack_from("II", var, 8)
    stride = xvirt * 4
    m = mmap.mmap(fd, stride * yvirt, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
    raw = img.convert("RGBA").tobytes()
    for y in range(min(H, yvirt)):
        off = y * stride
        m[off:off + W * 4] = raw[y * W * 4:(y + 1) * W * 4]
    struct.pack_into("I", var, 20, 0)
    fcntl.ioctl(fd, FBIOPAN_DISPLAY, var)
    m.close()
    os.close(fd)


def in_slider(x, y):
    return SLIDER_X0 - KNOB_R <= x <= SLIDER_X1 + KNOB_R and abs(y - SLIDER_Y) <= 90


def x_to_pct(x):
    x = max(SLIDER_X0, min(SLIDER_X1, x))
    return max(1, round((x - SLIDER_X0) * 100 / (SLIDER_X1 - SLIDER_X0)))


def main():
    try:
        import evdev
        touch = evdev.InputDevice(TOUCH)
    except Exception as e:
        print("no touch device:", e, file=sys.stderr)
        touch = None
    try:
        import evdev as _ev
        keys = _ev.InputDevice(KEYS)
    except Exception as e:
        print("no key device:", e, file=sys.stderr)
        keys = None

    dragging = False
    pos = [0, 0]
    last_drag = 0.0
    power_pressed = 0.0
    last_draw = 0.0
    blit(frame())
    last_draw = time.time()

    while True:
        on = screen_is_on()
        fds = []
        if touch and on:          # dark screen: no touch work, no CPU
            fds.append(touch.fd)
        if keys:
            fds.append(keys.fd)
        r, _, _ = select.select(fds, [], [], 2.0)

        redraw = False
        now = time.time()
        if now - last_draw > 2.0:
            redraw = True

        if r and keys and keys.fd in r:
            for ev in keys.read():
                if ev.type == _ev.ecodes.EV_KEY and ev.code == _ev.ecodes.KEY_POWER:
                    if ev.value == 1:
                        power_pressed = now
                    elif ev.value == 0:
                        held = now - power_pressed
                        # short press: toggle the panel. long press is left to
                        # the PMIC (hardware power off).
                        if 0 < held < 1.5:
                            if on:
                                screen_off()
                            else:
                                screen_on()
                                try:
                                    touch.read()   # drop events queued while dark
                                except Exception:
                                    pass
                            redraw = True

        if r and touch and touch.fd in r:
            for ev in touch.read():
                if ev.type == _ev.ecodes.EV_ABS:
                    if ev.code == _ev.ecodes.ABS_MT_POSITION_X:
                        pos[0] = ev.value
                    elif ev.code == _ev.ecodes.ABS_MT_POSITION_Y:
                        pos[1] = ev.value
                elif ev.type == _ev.ecodes.EV_KEY and ev.code == 330:
                    if ev.value == 1 and in_slider(pos[0], pos[1]):
                        dragging = True
                        set_backlight(x_to_pct(pos[0]))
                        redraw = True
                    elif ev.value == 0:
                        dragging = False
                if dragging and ev.type == _ev.ecodes.EV_ABS and ev.code == _ev.ecodes.ABS_MT_POSITION_X:
                    if now - last_drag > 0.08:
                        set_backlight(x_to_pct(ev.value))
                        last_drag = now
                        redraw = True

        if redraw and on:
            blit(frame())
            last_draw = time.time()


if __name__ == "__main__":
    once = len(sys.argv) > 1 and sys.argv[1] == "once"
    if once:
        blit(frame())
    else:
        try:
            main()
        except KeyboardInterrupt:
            pass
