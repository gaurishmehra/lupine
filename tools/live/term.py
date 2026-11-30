#!/usr/bin/env python3
"""term.py: serve any TUI as a web terminal, for lupine-live.

Spawns the command in a pty and bridges it to xterm.js in the browser. The
live client then streams that page to the panel, so:

    python3 tools/live/term.py btop
    python3 tools/live/lupine-live.py http://127.0.0.1:7682

Runs on localhost only. xterm.js comes from jsDelivr; the pty and the bridge
are local.
"""
import asyncio
import fcntl
import json
import os
import signal
import socket
import struct
import sys
import termios

from aiohttp import WSMsgType, web

PORT = 7682

ROTATE = "--no-rotate" not in sys.argv
PORT = 7682

HTML = """<!doctype html>
<html><head><meta charset="utf-8">
<title>term</title>
<link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/@xterm/xterm@5.5.0/css/xterm.css">
<style>
  html,body{margin:0;width:720px;height:1600px;background:#0b0b0d;overflow:hidden}
  /* the panel is portrait; the terminal is laid out 1600x720 and turned */
  #wrap{position:absolute;left:0;top:0;width:1600px;height:720px;
        transform-origin:0 0;transform:translateX(720px) rotate(90deg)}
  #t{width:100%;height:100%}
  .xterm-viewport{overflow:hidden!important}
</style></head>
<body><div id="wrap"><div id="t"></div></div>
<script src="https://cdn.jsdelivr.net/npm/@xterm/xterm@5.5.0/lib/xterm.js"></script>
<script src="https://cdn.jsdelivr.net/npm/@xterm/addon-fit@0.10.0/lib/addon-fit.js"></script>
<script>
const ROTATED = __ROTATED__;
const wrap = document.getElementById('wrap');
if (!ROTATED) {
  wrap.style.width = '720px';
  wrap.style.height = '1600px';
  wrap.style.transform = 'none';
}
const term = new Terminal({
  fontSize: 13,
  fontFamily: '"IBM Plex Mono", "DejaVu Sans Mono", monospace',
  lineHeight: 1.0,
  cursorBlink: true,
  allowProposedApi: true,
  theme: { background: '#0b0b0d', foreground: '#ece7dd' }
});
const fit = new FitAddon.FitAddon();
term.loadAddon(fit);
term.open(document.getElementById('t'));
fit.fit();
setTimeout(() => { fit.fit(); }, 300);

const proto = location.protocol === 'https:' ? 'wss' : 'ws';
const ws = new WebSocket(`${proto}://${location.host}/ws?cols=${term.cols}&rows=${term.rows}`);
ws.binaryType = 'arraybuffer';
ws.onmessage = (e) => term.write(new Uint8Array(e.data));
ws.onclose = () => term.write('\\r\\n[disconnected]\\r\\n');
term.onData((d) => ws.readyState === 1 && ws.send(d));
term.onResize(({cols, rows}) => ws.readyState === 1 && ws.send(JSON.stringify({cols, rows})));
window.addEventListener('resize', () => { fit.fit(); });
</script></body></html>
"""


class Term:
    def __init__(self, cmd, cols, rows):
        self.pid, self.fd = os.forkpty()
        if self.pid == 0:
            os.environ["TERM"] = "xterm-256color"
            os.environ["COLORTERM"] = "truecolor"
            os.environ.setdefault("LANG", "C.UTF-8")
            try:
                os.execvp(cmd[0], cmd)
            finally:
                os._exit(127)
        os.set_blocking(self.fd, False)
        self.resize(cols, rows)

    def resize(self, cols, rows):
        try:
            fcntl.ioctl(self.fd, termios.TIOCSWINSZ,
                        struct.pack("HHHH", rows, cols, 0, 0))
        except OSError:
            pass

    def write(self, data):
        try:
            os.write(self.fd, data)
        except OSError:
            pass

    def close(self):
        try:
            os.kill(self.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            os.close(self.fd)
        except OSError:
            pass
        try:
            os.waitpid(self.pid, os.WNOHANG)
        except ChildProcessError:
            pass


async def index(request):
    want = request.query.get("rotate")
    rotated = ROTATE if want is None else want != "0"
    page = HTML.replace("__ROTATED__", "true" if rotated else "false")
    if not rotated:
        page = page.replace(
            "transform-origin:0 0;transform:translateX(720px) rotate(90deg)", "")
    return web.Response(text=page, content_type="text/html")


async def ws_handler(request):
    cmd = request.app["cmd"]
    cols = int(request.query.get("cols", 80))
    rows = int(request.query.get("rows", 60))
    ws = web.WebSocketResponse()
    await ws.prepare(request)

    term = Term(cmd, cols, rows)
    loop = asyncio.get_running_loop()
    queue = asyncio.Queue(maxsize=64)

    def readable():
        try:
            data = os.read(term.fd, 65536)
        except (BlockingIOError, InterruptedError):
            return
        except OSError:
            data = b""
        if not data:
            loop.remove_reader(term.fd)
            queue.put_nowait(None)
            return
        try:
            queue.put_nowait(data)
        except asyncio.QueueFull:
            pass

    loop.add_reader(term.fd, readable)

    async def pump():
        while True:
            data = await queue.get()
            if data is None:
                await ws.close()
                return
            try:
                await ws.send_bytes(data)
            except ConnectionError:
                return

    sender = asyncio.create_task(pump())

    try:
        async for msg in ws:
            if msg.type == WSMsgType.TEXT:
                try:
                    obj = json.loads(msg.data)
                except ValueError:
                    continue
                if "cols" in obj and "rows" in obj:
                    term.resize(int(obj["cols"]), int(obj["rows"]))
            elif msg.type == WSMsgType.BINARY:
                term.write(msg.data)
    finally:
        loop.remove_reader(term.fd)
        sender.cancel()
        term.close()

    return ws


def pick_port(start=PORT):
    for p in range(start, start + 10):
        s = socket.socket()
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", p))
            return p
        except OSError:
            continue
        finally:
            s.close()
    raise SystemExit("term: no free port in %d..%d" % (start, start + 9))


def main():
    args = [a for a in sys.argv[1:] if a not in ("--no-rotate", "--rotate")]
    cmd = args or ["btop", "-u", "300"]
    port = pick_port()
    if port != PORT:
        print("term: port %d busy, using %d" % (PORT, port), flush=True)
    app = web.Application()
    app["cmd"] = cmd
    app.router.add_get("/", index)
    app.router.add_get("/ws", ws_handler)
    print("term: serving %s at http://127.0.0.1:%d" % (" ".join(cmd), port),
          flush=True)
    web.run_app(app, host="127.0.0.1", port=port, print=None)


if __name__ == "__main__":
    main()
