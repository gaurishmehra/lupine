#!/usr/bin/env python3
# btssh-daemon - a real sshd behind Bluetooth RFCOMM channels.
#
# The box has no usable network most of the time: WiFi is not always up and the
# USB gadget needs a cable. Bluetooth is always there, and Linux can carry a
# byte stream over RFCOMM with nothing but the kernel's CONFIG_BT_RFCOMM, so
# this daemon turns RFCOMM channels into pipes to the local sshd:
#
#   laptop:  btssh
#               |                       ^
#               v                       |
#            RFCOMM channel 22 ---> this daemon ---> 127.0.0.1:22 (sshd)
#
# What the laptop gets is a normal ssh connection, because it is one: sshd
# accepts a real TCP connection on loopback. A pty, window resizes, scp, sftp,
# port forwarding, ControlMaster and agent forwarding all behave exactly as
# they do over a cable. None of it needs an IP address, BNEP, DHCP, routing or
# a firewall rule, and no BlueZ profile or SDP record is involved - the channel
# numbers are fixed and both ends know them.
#
# Why a range of channels: the kernel allows one RFCOMM connection per channel
# per peer, and a second attempt gets EBUSY. A single channel therefore means a
# second shell (or a stale connection from a killed client) locks everyone out
# until the link drops. Listening on a small range, which the client walks in
# order, makes concurrent sessions just work.
#
# Why not BNEP/PAN: that needs a persistent D-Bus registrar on the phone to
# publish the NAP SDP record (BlueZ tears the record down when the registering
# connection goes away), plus IP configuration, plus a firewall. RFCOMM is one
# socket and a splice, and it still gives a full ssh session.
#
# Security, in layers:
#   - every listening socket asks for BT_SECURITY_MEDIUM before it binds, so the
#     kernel only completes a connection over an authenticated, encrypted link,
#     i.e. from a device that was paired with this phone;
#   - /etc/bluetooth/btssh.allow, if it holds any addresses, narrows that to an
#     explicit list;
#   - sshd still authenticates with keys. The Bluetooth link is the carrier,
#     not the credential.
#
# usage: btssh-daemon [-c 22-25] [-p sshd-port] [-a allow-file] [-f]

import argparse
import atexit
import os
import signal
import socket
import struct
import sys
import threading
import time

BDADDR_ANY = "00:00:00:00:00:00"
SOL_BLUETOOTH = getattr(socket, "SOL_BLUETOOTH", 274)
BT_SECURITY = getattr(socket, "BT_SECURITY", 4)
SEC_MEDIUM = 2			# authenticated + encrypted link
DEFAULT_CHANNELS = "22-25"
DEFAULT_SSHD = 22
DEFAULT_ALLOW = "/etc/bluetooth/btssh.allow"
DEFAULT_PIDFILE = "/run/btssh.pid"
CHUNK = 64 * 1024
SEND_MAX = int(os.environ.get("BTSSH_SEND_MAX", "8192"))	# see copy(): RFCOMM
					# cannot take a large single write; override to tune


def log(msg):
	sys.stderr.write("%s btssh: %s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), msg))
	sys.stderr.flush()


def parse_channels(spec):
	"""'22-25' or '22,23' -> [22, 23, 24, 25]."""
	out = []
	for part in str(spec).split(","):
		part = part.strip()
		if not part:
			continue
		if "-" in part:
			first, last = part.split("-", 1)
			out.extend(range(int(first), int(last) + 1))
		else:
			out.append(int(part))
	return sorted(set(out))


def read_allow(path):
	"""Addresses from the allow file, normalised. None means no restriction."""
	try:
		with open(path, "r", encoding="utf-8") as f:
			lines = f.read().splitlines()
	except FileNotFoundError:
		return None
	addrs = []
	for line in lines:
		addr = line.split("#")[0].strip().lower()
		if addr:
			addrs.append(addr)
	return addrs or None


def copy(src, dst, stats, key):
	"""One direction. Each socket is written by exactly one thread, so no
	locking is needed.

	Writes are sliced: one large sendall() into an RFCOMM socket stalls the
	channel for good, because the frame queue fills and the call waits on the
	peer's credit window. The symptom is a transfer that stops dead at 64 KB
	and an ssh keepalive timing out 45 s later. 4 KB per write runs at the
	same speed and never wedges."""
	try:
		while True:
			data = src.recv(CHUNK)
			if not data:
				break
			view = memoryview(data)
			while view:
				sent = dst.send(view[:SEND_MAX])
				if sent <= 0:
					break
				stats[key] += sent
				view = view[sent:]
	except OSError:
		pass
	finally:
		# Propagate the half-close, otherwise ssh hangs waiting for an EOF
		# that never comes and the RFCOMM channel stays allocated.
		try:
			dst.shutdown(socket.SHUT_WR)
		except OSError:
			pass


def handle(conn, peer, sshd_port, allow):
	addr = peer[0].lower()
	started = time.time()

	if allow and addr not in allow:
		log("refused %s: not in the allow list" % addr)
		conn.close()
		return

	log("connect from %s (channel %s)" % (addr, peer[1] if len(peer) > 1 else "?"))
	try:
		upstream = socket.create_connection(("127.0.0.1", sshd_port), timeout=10)
	except OSError as e:
		log("no sshd on 127.0.0.1:%d (%s)" % (sshd_port, e))
		conn.close()
		return
	upstream.settimeout(None)
	# Latency, not throughput: without this, small writes on the loopback hop
	# wait on Nagle for an ACK, which is visible as ~40 ms per keystroke on top
	# of the radio's own delay.
	try:
		upstream.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
	except OSError:
		pass

	stats = {"up": 0, "down": 0}
	up = threading.Thread(target=copy, args=(conn, upstream, stats, "up"), daemon=True)
	down = threading.Thread(target=copy, args=(upstream, conn, stats, "down"), daemon=True)
	up.start()
	down.start()
	up.join()
	down.join(timeout=5)

	for s in (conn, upstream):
		try:
			s.close()
		except OSError:
			pass

	elapsed = max(time.time() - started, 0.001)
	log("closed %s after %.1f s: %d bytes up, %d bytes down (%.1f kB/s each way)"
	    % (addr, elapsed, stats["up"], stats["down"],
	       (stats["up"] + stats["down"]) / 2 / elapsed / 1024))


def listen(channel):
	s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
	# Set before bind(): this is the policy the kernel applies to the L2CAP
	# channel underneath, so an unpaired device cannot even complete the link.
	s.setsockopt(SOL_BLUETOOTH, BT_SECURITY, struct.pack("i", SEC_MEDIUM))
	s.bind((BDADDR_ANY, channel))
	s.listen(8)
	return s


def serve_channel(srv, channel, sshd_port, allow):
	log("listening on RFCOMM channel %d -> 127.0.0.1:%d%s"
	    % (channel, sshd_port,
	       ", allow list %s" % ",".join(allow) if allow
	       else ", any paired device"))
	while True:
		try:
			conn, peer = srv.accept()
		except OSError as e:
			log("accept on channel %d: %s" % (channel, e))
			time.sleep(1)
			continue
		conn.settimeout(None)
		threading.Thread(target=handle,
				 args=(conn, peer, sshd_port, allow),
				 daemon=True).start()


def detach():
	if os.fork() > 0:
		os._exit(0)
	os.setsid()
	if os.fork() > 0:
		os._exit(0)
	devnull = os.open(os.devnull, os.O_RDWR)
	os.dup2(devnull, 0)
	# stdout and stderr stay: they are the log.


def write_pidfile(path):
	"""The process is `python3`, so pidof cannot find it by name; the control
	script needs a pid from somewhere."""
	if not path:
		return
	try:
		with open(path, "w", encoding="utf-8") as f:
			f.write("%d\n" % os.getpid())
	except OSError as e:
		log("cannot write %s: %s" % (path, e))
		return

	def remove():
		try:
			os.unlink(path)
		except OSError:
			pass

	atexit.register(remove)


def main():
	ap = argparse.ArgumentParser(add_help=True)
	ap.add_argument("-c", "--channels", default=DEFAULT_CHANNELS,
			help="RFCOMM channels to listen on: 22-25 or 22,23")
	ap.add_argument("-p", "--sshd-port", type=int, default=DEFAULT_SSHD)
	ap.add_argument("-a", "--allow-file", default=DEFAULT_ALLOW)
	ap.add_argument("-P", "--pidfile", default=DEFAULT_PIDFILE)
	ap.add_argument("-f", "--foreground", action="store_true")
	args = ap.parse_args()

	allow = read_allow(args.allow_file)
	channels = parse_channels(args.channels)

	# Bind before detaching: a busy channel is then a message in the terminal
	# rather than a daemon that looks healthy and serves nothing. The sockets
	# survive the fork, so the servers just take them over.
	listeners = []
	for channel in channels:
		try:
			listeners.append((channel, listen(channel)))
		except OSError as e:
			log("cannot listen on RFCOMM channel %d: %s" % (channel, e))
	if not listeners:
		log("no usable channel in %s" % args.channels)
		return 1

	if not args.foreground:
		detach()

	write_pidfile(args.pidfile)

	stop = threading.Event()

	def on_signal(signum, frame):
		stop.set()

	signal.signal(signal.SIGTERM, on_signal)
	signal.signal(signal.SIGINT, on_signal)

	for channel, srv in listeners:
		threading.Thread(target=serve_channel,
				 args=(srv, channel, args.sshd_port, allow),
				 daemon=True).start()

	stop.wait()
	log("stopped")


if __name__ == "__main__":
	sys.exit(main())
