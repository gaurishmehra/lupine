# lupine live

Render a real web page on the laptop and stream it to the phone's panel, with
touch coming back. HTML/CSS/JS runs in headless Chromium here; the phone only
decodes JPEG frames into `/dev/fb0`.

```
laptop                          phone
------                          -----
headless chromium  --JPEG-->    lupine-live  --> /dev/fb0
  (screencast)      <--JSON--   (touch, power)
```

Chromium's screencast API is used instead of screenshot polling, so animations
come through as encoded frames and idle pages cost nothing.

## Run

On the phone (over ssh):

```sh
lupine-live &          # stops fbstatus, serves 0.0.0.0:5001
```

On the laptop:

```sh
python3 tools/live/lupine-live.py --host 192.168.29.222
# or, on the hotspot:
python3 tools/live/lupine-live.py --host 192.168.43.1
```

Defaults to `live.html` in this directory. Pass any file or URL as the first
argument. `--duration 10 --exit` is for tests: stop after ten seconds and hand
the panel back. Without `--exit`, closing the client makes the phone wait 60 s
for a reconnect before restoring the dashboard.

Press the phone's power key to leave live mode; the page gets an `exit` event
and the dashboard comes back.

## Notes

- 720x1600 JPEG at q80, ~30-40 KB/frame, 15 fps on the WiFi link. The phone
  spends about 3/4 of one core decoding and blitting at that rate; the normal
  dashboard is ~0.2%.
- Touch coordinates map 1:1 to CSS pixels because the viewport is exactly
  720x1600 at scale 1.
- The panel is fbdev only, so this is pixel streaming, not a remote display
  protocol: no GPU, no cursor, no window management.
- `playwright` and its Chromium are needed on the laptop:
  `pip install playwright && playwright install chromium`.

## Protocol

```
frame:  "LUP1" | u16 w | u16 h | u32 fmt | u32 len | payload
        fmt 1 = JPEG, fmt 0 = raw RGBA, fmt 9 = leave live mode
touch:  {"t":"down"|"move"|"up","x":0..719,"y":0..1599}\n
```


## Terminal / btop

`term.py` serves any TUI as a web terminal (pty + xterm.js). The page is laid
out 1600x720 and rotated 90 degrees, because the panel is portrait and btop
needs the width:

```sh
# laptop
python3 ~/rmx2193-pmos/tools/live/term.py btop -u 250

# phone
lupine-live &

# laptop
python3 ~/rmx2193-pmos/tools/live/lupine-live.py http://127.0.0.1:7682
```

Turn the phone sideways. `btop -u 250` makes it redraw four times a second;
the default 2.1 s update is why a stream looks frozen. `--no-rotate` serves the
terminal upright instead. Any command works: `term.py htop`, `term.py nvtop`,
`term.py sh`.
