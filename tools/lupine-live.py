#!/usr/bin/env python3
"""lupine-live client: stream a headless Chromium page to the phone panel.

Renders the page at 720x1600, uses Chromium's screencast API so animations
come through as encoded frames (not screenshot polling), and forwards touch
events from the panel back into the page.

usage: lupine-live.py [url] [--host H] [--port P] [--duration S] [--exit]

  url        default: live.html next to this script
  --host     default 192.168.29.222 (the LAN address; use 192.168.43.1 on
             the hotspot)
  --duration stop after N seconds (testing)
  --exit     tell the phone to leave live mode when done
"""
import argparse
import asyncio
import base64
import json
import os
import queue
import socket
import struct
import sys
import threading
import time

from playwright.async_api import async_playwright

MAGIC = b"LUP1"
HERE = os.path.dirname(os.path.abspath(__file__))


class Sender(threading.Thread):
    """Owns the socket write side so a slow panel never stalls the browser."""

    def __init__(self, sock, fps=25):
        super().__init__(daemon=True)
        self.sock = sock
        self.q = queue.Queue(maxsize=2)
        self.stop = threading.Event()
        self.frames = 0
        self.bytes = 0
        self.interval = 1.0 / fps
        self.last = 0.0

    def put(self, jpeg):
        now = time.monotonic()
        if now - self.last < self.interval:
            return
        self.last = now
        try:
            self.q.put_nowait(jpeg)
        except queue.Full:
            try:
                self.q.get_nowait()
            except queue.Empty:
                pass
            try:
                self.q.put_nowait(jpeg)
            except queue.Full:
                pass

    def run(self):
        while not self.stop.is_set():
            try:
                jpeg = self.q.get(timeout=0.3)
            except queue.Empty:
                continue
            header = struct.pack("<4sHHII", MAGIC, 720, 1600, 1, len(jpeg))
            try:
                self.sock.sendall(header + jpeg)
                self.frames += 1
                self.bytes += len(jpeg)
            except OSError:
                self.stop.set()
                break


class Reader(threading.Thread):
    """Reads touch/exit lines from the phone."""

    def __init__(self, sock, loop, on_touch, on_exit):
        super().__init__(daemon=True)
        self.sock = sock
        self.loop = loop
        self.on_touch = on_touch
        self.on_exit = on_exit
        self.stop = threading.Event()

    def run(self):
        try:
            f = self.sock.makefile("r")
        except OSError:
            return
        try:
            for line in f:
                if self.stop.is_set():
                    break
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if msg.get("t") == "exit":
                    self.loop.call_soon_threadsafe(self.on_exit)
                    break
                self.loop.call_soon_threadsafe(self.on_touch, msg)
        except (OSError, TimeoutError):
            pass


async def run(args):
    url = args.url
    if not (url.startswith("http://") or url.startswith("https://")
            or url.startswith("file://")):
        url = "file://" + os.path.abspath(url)

    sock = socket.create_connection((args.host, args.port), timeout=10)
    sock.settimeout(None)
    loop = asyncio.get_running_loop()
    stop = asyncio.Event()

    sender = Sender(sock)
    sender.start()

    async with async_playwright() as p:
        browser = await p.chromium.launch(args=[
            "--hide-scrollbars",
            "--force-color-profile=srgb",
        ])
        page = await browser.new_page(
            viewport={"width": 720, "height": 1600},
            device_scale_factor=1,
        )
        await page.goto(url)
        await page.wait_for_timeout(400)

        cdp = await page.context.new_cdp_session(page)

        async def on_frame(params):
            try:
                jpeg = base64.b64decode(params["data"])
            except Exception:
                jpeg = b""
            if jpeg:
                sender.put(jpeg)
            try:
                await cdp.send("Page.screencastFrameAck",
                               {"sessionId": params["sessionId"]})
            except Exception:
                pass

        def on_touch(msg):
            t = msg.get("t")
            x, y = msg.get("x", 0), msg.get("y", 0)
            if t == "down":
                asyncio.ensure_future(page.mouse.move(x, y))
                asyncio.ensure_future(page.mouse.down())
            elif t == "move":
                asyncio.ensure_future(page.mouse.move(x, y))
            elif t == "up":
                asyncio.ensure_future(page.mouse.up())

        def on_exit():
            stop.set()

        cdp.on("Page.screencastFrame", on_frame)
        await cdp.send("Page.startScreencast", {
            "format": "jpeg",
            "quality": 80,
            "maxWidth": 720,
            "maxHeight": 1600,
            "everyNthFrame": 1,
        })

        reader = Reader(sock, loop, on_touch, on_exit)
        reader.start()

        t0 = time.monotonic()
        try:
            while not stop.is_set():
                if args.duration and time.monotonic() - t0 > args.duration:
                    break
                await asyncio.sleep(0.25)
        finally:
            await cdp.send("Page.stopScreencast")
            reader.stop.set()
            if args.exit:
                try:
                    sock.sendall(struct.pack("<4sHHII", MAGIC, 720, 1600, 9, 0))
                except OSError:
                    pass
            sender.stop.set()
            await browser.close()
            sock.close()

    dt = time.monotonic() - t0
    print("sent %d frames in %.1fs (%.1f fps), %.0f KB/frame"
          % (sender.frames, dt, sender.frames / dt if dt else 0,
             sender.bytes / sender.frames / 1024 if sender.frames else 0))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("url", nargs="?", default=os.path.join(HERE, "live.html"))
    ap.add_argument("--host", default="192.168.29.222")
    ap.add_argument("--port", type=int, default=5001)
    ap.add_argument("--duration", type=float, default=0)
    ap.add_argument("--exit", action="store_true")
    args = ap.parse_args()
    try:
        asyncio.run(run(args))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
