#!/usr/bin/env python3
"""fbstatus: draw a status panel on the RMX2193 panel (mtkfb, 720x1600).

No X, no DRM, no fbcon. Render with PIL, blit into /dev/fb0 (stride 2944,
RGBA), then FBIOPAN_DISPLAY to latch the frame. That pan is required: mtkfb
does not scan out new pixels until you issue it.

usage: fbstatus          loop, 5 s refresh
       fbstatus once     single frame
"""
import fcntl, mmap, os, struct, subprocess, sys, time

# IST regardless of tzdata/localtime
os.environ["TZ"] = "IST-5:30"
try:
    time.tzset()
except Exception:
    pass
from PIL import Image, ImageDraw, ImageFont

FB = "/dev/fb0"
FBIOGET_VSCREENINFO = 0x4600
FBIOPAN_DISPLAY = 0x4606

W, H = 720, 1600
MARGIN = 44

BG = (12, 14, 20)
FG = (232, 236, 244)
DIM = (128, 138, 158)
ACC = (120, 200, 255)
GRN = (120, 230, 150)
ORG = (255, 190, 100)
RED = (255, 120, 120)

FONT_DIR = "/usr/share/fonts/dejavu"
try:
    F_BIG = ImageFont.truetype(f"{FONT_DIR}/DejaVuSans-Bold.ttf", 170)
    F_TITLE = ImageFont.truetype(f"{FONT_DIR}/DejaVuSans-Bold.ttf", 54)
    F_H = ImageFont.truetype(f"{FONT_DIR}/DejaVuSans-Bold.ttf", 34)
    F_V = ImageFont.truetype(f"{FONT_DIR}/DejaVuSansMono.ttf", 34)
    F_S = ImageFont.truetype(f"{FONT_DIR}/DejaVuSans.ttf", 28)
except OSError:
    F_BIG = F_TITLE = F_H = F_V = F_S = ImageFont.load_default()


def sh(cmd, default=""):
    try:
        return subprocess.run(cmd, shell=True, capture_output=True, text=True,
                              timeout=4).stdout.strip() or default
    except Exception:
        return default


def bat_pct():
    st = "/var/lib/batt.state"
    try:
        q = float(open(st).read().split()[0])
        return max(0, min(100, round(q / 6000 * 100)))
    except Exception:
        return None


def bat_status():
    return open("/sys/class/power_supply/battery/status").read().strip()


def bat_ma():
    try:
        return abs(int(open("/sys/class/power_supply/battery/current_now").read()))
    except Exception:
        return 0


def wifi():
    link = sh("iw dev wlan0 link")
    ssid = next((l.split(":", 1)[1].strip() for l in link.splitlines()
                 if l.strip().startswith("SSID:")), None)
    sig = next((l.split(":", 1)[1].strip() for l in link.splitlines()
                if l.strip().startswith("signal:")), "")
    rate = next((l.split(":", 1)[1].strip() for l in link.splitlines()
                 if l.strip().startswith("tx bitrate:")), "")
    ip = sh("ip -4 -o addr show wlan0 | awk '{print $4}'")
    return ssid, sig, rate, ip


def uptime():
    try:
        secs = float(open("/proc/uptime").read().split()[0])
    except Exception:
        return "?"
    d, rem = divmod(int(secs), 86400)
    h, rem = divmod(rem, 3600)
    m = rem // 60
    return (f"{d}d {h}h {m}m" if d else f"{h}h {m}m")


def mem():
    info = {}
    for line in open("/proc/meminfo"):
        k, v = line.split(":", 1)
        info[k] = int(v.split()[0])
    tot = info.get("MemTotal", 1)
    av = info.get("MemAvailable", 0)
    return round((tot - av) / tot * 100)


def rows(d, y, pairs):
    for label, value, colour in pairs:
        d.text((MARGIN, y), label, font=F_H, fill=DIM)
        d.text((W - MARGIN, y), value, font=F_V, fill=colour, anchor="ra")
        y += 52
    return y


def frame():
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)

    d.text((MARGIN, MARGIN), "lupine", font=F_TITLE, fill=FG)
    d.text((MARGIN, MARGIN + 66), "Realme Narzo 20 · RMX2193", font=F_S, fill=DIM)
    d.text((W - MARGIN, MARGIN), time.strftime("%H:%M"), font=F_TITLE,
           fill=ACC, anchor="ra")
    d.line([(MARGIN, MARGIN + 116), (W - MARGIN, MARGIN + 116)], fill=(40, 46, 60), width=2)

    # ---- battery
    pct = bat_pct()
    st = bat_status()
    y = MARGIN + 150
    if pct is None:
        d.text((MARGIN, y), "--", font=F_BIG, fill=DIM)
    else:
        col = GRN if pct > 40 else ORG if pct > 15 else RED
        d.text((MARGIN, y - 20), f"{pct}", font=F_BIG, fill=col)
        wnum = d.textlength(str(pct), font=F_BIG)
        d.text((MARGIN + wnum + 8, y + 90), "%", font=F_H, fill=col)

        bx, by, bw, bh = MARGIN, y + 190, W - 2 * MARGIN, 34
        d.rounded_rectangle([bx, by, bx + bw, by + bh], 17, outline=(60, 68, 86), width=2)
        fillw = int((bw - 8) * pct / 100)
        if fillw > 4:
            d.rounded_rectangle([bx + 4, by + 4, bx + 4 + fillw, by + bh - 4], 13, fill=col)

        detail = f"{st.lower()} · {bat_ma()} mA"
        d.text((MARGIN, y + 244), detail, font=F_S, fill=DIM)

    y = MARGIN + 470
    d.line([(MARGIN, y - 24), (W - MARGIN, y - 24)], fill=(40, 46, 60), width=2)

    # ---- wifi
    ssid, sig, rate, ip = wifi()
    y = rows(d, y, [
        ("wifi", ssid or "down", GRN if ssid else RED),
        ("ip", ip or "-", FG),
        ("signal", sig or "-", FG),
        ("rate", rate or "-", FG),
    ])

    # ---- system
    y += 20
    d.line([(MARGIN, y - 10), (W - MARGIN, y - 10)], fill=(40, 46, 60), width=2)
    y += 24
    sessions = sh("ps | grep -c sshd-session", "0")
    y = rows(d, y, [
        ("uptime", uptime(), FG),
        ("load", open("/proc/loadavg").read().split()[0], FG),
        ("ram", f"{mem()}%", FG),
        ("ssh", f"{sessions} session(s)", FG),
        ("cpu temp", sh("cat /sys/class/thermal/thermal_zone0/temp | cut -c1-2").strip() + " °C"
         if sh("cat /sys/class/thermal/thermal_zone0/temp") else "-", FG),
    ])

    d.text((MARGIN, H - MARGIN - 28), "ssh lupine-wifi", font=F_S, fill=DIM)
    d.text((W - MARGIN, H - MARGIN - 28), "mtkfb · no DRM", font=F_S,
           fill=DIM, anchor="ra")
    return img


def blit(img):
    fd = os.open(FB, os.O_RDWR)
    var = bytearray(160)
    fcntl.ioctl(fd, FBIOGET_VSCREENINFO, var)
    xvirt = struct.unpack_from("I", var, 8)[0]
    yvirt = struct.unpack_from("I", var, 12)[0]
    stride = xvirt * 4
    size = stride * yvirt
    m = mmap.mmap(fd, size, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
    raw = img.convert("RGBA").tobytes()
    for y in range(min(H, yvirt)):
        off = y * stride
        m[off:off + W * 4] = raw[y * W * 4:(y + 1) * W * 4]
    struct.pack_into("I", var, 20, 0)
    fcntl.ioctl(fd, FBIOPAN_DISPLAY, var)
    m.close()
    os.close(fd)


def main():
    once = len(sys.argv) > 1 and sys.argv[1] == "once"
    while True:
        try:
            blit(frame())
        except Exception as e:
            print("fbstatus:", e, file=sys.stderr)
        if once:
            break
        time.sleep(5)


if __name__ == "__main__":
    main()
