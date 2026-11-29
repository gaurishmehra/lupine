#!/usr/bin/env python3
"""Accept multiple kmsg streams on 9998, append each to /tmp/kmsg-<time>.log."""
import socket, threading, time, os

LOCK = threading.Lock()

def handle(conn, addr):
    path = "/tmp/kmsg-%s.log" % time.strftime("%H%M%S")
    print("kmsg stream from %s -> %s" % (addr, path), flush=True)
    with open(path, "ab") as f:
        while True:
            try:
                d = conn.recv(65536)
            except OSError:
                break
            if not d:
                break
            with LOCK:
                f.write(d)
                f.flush()
    conn.close()
    print("stream ended:", path, os.path.getsize(path), flush=True)

s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("0.0.0.0", 9998))
s.listen(8)
print("listening 9998", flush=True)
while True:
    c, a = s.accept()
    threading.Thread(target=handle, args=(c, a), daemon=True).start()
