# SSH over Bluetooth

A real ssh session to the phone over Bluetooth, with no IP in the path. It
works with neither a cable nor WiFi, which is the point: this is a box you
carry, and Bluetooth is the one radio that is always there.

```
laptop $ btssh                 # a shell as user
laptop $ btssh -u root         # as root
laptop $ btssh --scp file lupine:/tmp/   # scp, same channel
laptop $ btssh --test          # dial the channel and report
phone  # lupine-btssh status   # address, channel, allow list, sessions
```

Verified on the device 2026-12-03: interactive shell with a pty, `scp` both
directions, `sftp`, and 512 kB pushed and pulled with matching md5s.

## How it works

```
ssh client
  | loopback TCP (127.0.0.1, ephemeral port)
btssh (laptop)          listens, bridges each connection onto the channel
  | RFCOMM channel 22
btssh-daemon (phone)    btssh-daemon, accept, bridge to loopback
  | TCP 127.0.0.1:22
sshd                    the box's own sshd, untouched
```

The phone's own sshd answers, so everything ssh is supposed to do works: pty,
window resizes, scp, sftp, port forwards, ControlMaster. Nothing in the ssh
protocol is reimplemented, and there is no IP address, no routing, no DHCP, no
firewall rule, and no BlueZ profile or SDP record involved. The channel number
is fixed and both ends know it.

`sshd` sees a connection from 127.0.0.1, which is exactly what it is.

## Why not PAN/BNEP

The standard answer is a Bluetooth PAN: the phone becomes a NAP, the laptop
joins with NetworkManager, and you get an IP interface to ssh into. The kernel
here is ready for it - `CONFIG_BT_BNEP=y` is built in and the module is loaded -
and `bluetoothd` exposes `org.bluez.NetworkServer1` on `hci0`. What stops it is
BlueZ's own design: `NetworkServer1.Register()` ties the NAP SDP record to the
caller's D-Bus connection (`g_dbus_add_disconnect_watch` in
`profiles/network/server.c`), so the record is added and torn down the instant
`busctl` exits. It needs a *persistent* registrar - that is what `bt-network`
is - and `bluez-tools` is not installed here. On top of that you would still
need an address on `bnep0` on both ends and a firewall to keep the laptop out
of everything but port 22.

RFCOMM needs none of that: one socket, one splice, and sshd does the rest. If
the PAN path is ever wanted, it starts with `apk add bluez-tools` and
`bt-network -s nap`.

## Two traps worth knowing

**1. A single large write into an RFCOMM socket stalls the channel for good.**
`sendall()` of a 64 kB buffer fills the frame queue, waits on the peer's credit
window, and never comes back. The symptom was `scp` stopping dead at exactly
64 kB with ssh's keepalive firing 45 s later, while a 1 MB write in 4 kB pieces
went through without complaint. Both ends now slice writes to 4 kB (`copy()` in
`btssh-daemon.py` and `btssh`). One raw `sendall()` per chunk moves at the same
speed and never wedges.

**2. Never hand this to a `ProxyCommand` on this laptop.** ssh runs a
ProxyCommand through `$SHELL`, and fish here writes terminal palette escape
sequences (`ESC ]4;0;#24190A...`) to stdout before it execs the proxy. Those
bytes land inside the SSH transport, and ssh rejects the banner with
`banner line contains invalid characters` - which took a while to see, because
the bytes arriving at ssh look perfect in a hexdump of the proxy's own output.
That is why `btssh` opens a loopback listener and gives ssh `-o HostName=127.0.0.1`
instead: no shell, no bytes nobody asked for. `--proxy` still exists for
well-behaved shells, and `SHELL=/bin/sh ssh -o ProxyCommand=...` is the way to
use it from fish.

A third, smaller one: `pidof btssh-daemon` can never match, because the daemon
is a Python script and the process is `python3`. It writes `/run/btssh.pid` and
the control script uses that.

## Security

Four locks, and none of them is the Bluetooth pairing alone:

1. **The link must be paired.** The listening socket sets `BT_SECURITY_MEDIUM`
   *before* it binds, so the kernel only completes a connection over an
   authenticated, encrypted link. An unpaired device cannot open the channel at
   all, whatever it knows.
2. **An allow list, if you want one.** `/etc/bluetooth/btssh.allow`, one address
   per line. Verified: pointing it at a bogus address makes the daemon log
   `refused 74:13:ea:33:c0:1a: not in the allow list` and drop the session.
3. **sshd takes keys only.** `bluetooth/sshd-lupine.conf` installs as
   `/etc/ssh/sshd_config.d/10-lupine-hardening.conf`:
   `PasswordAuthentication no`, `PermitRootLogin prohibit-password`,
   `MaxAuthTries 3`. Verified with `sshd.pam -T` and by attempting a
   password-only login, which fails with `Permission denied (publickey)`.
4. **The adapter is not open.** It is neither discoverable nor pairable by
   default; `lupine-btssh pair on` opens a 120 s window that closes itself.

There is no IP layer at all, so there is no network to firewall and nothing
beyond the one channel is exposed. The daemon's only outbound destination is
`127.0.0.1:22`, hardcoded, so it cannot be used as a relay.

## Adding another client

```
phone  # lupine-btssh pair on         # 120 s window
laptop $ btssh --pair                 # scan, pair, trust
phone  # echo <laptop-bdaddr> >> /etc/bluetooth/btssh.allow && lupine-btssh restart
```

The client needs `btssh` and python3 with `AF_BLUETOOTH` (stock CPython on
Linux). It is a single file with no dependencies.

Client configuration, if you do not want to pass `-a` every time:
`~/.config/btssh/config` with `addr=`, `channel=`, `name=`, `user=`.

## Numbers

Measured on the phone, over the air, with the laptop's USB cable connected but
unused - the traffic on `rndis0` stays flat while `hci0`'s ACL byte counters
climb, so none of this rides the cable.

| What | Result |
|---|---|
| Channel dial | 1.18 s cold (paging the phone) |
| Interactive shell, pty | works, `/dev/pts/2` |
| Raw RFCOMM throughput, no ssh | 1 MB in 28.8 s (36 kB/s) |
| 512 kB upload over ssh | 21.5 s, md5 exact (~24 kB/s) |
| 512 kB download over ssh | 24.6 s to 2m09s, md5 exact (~4-21 kB/s) |
| Same 512 kB upload over USB, for scale | 0.19 s |

The download varies a lot, and the cause is the shared connsys chip: the box is
running its own WiFi hotspot (`ap0`, hostapd), and BT/WiFi coexistence on this
SoC trades throughput against WiFi. A shell is comfortable at these rates -
typing, tmux, vim, `top` - and moving large files is not. `Compression=yes` is
on by default because terminal output is text and compresses well; for bulk
binary transfers `-o Compression=no` is measurably faster (32 s vs 11 s for
128 kB of incompressible data).

## Not done

- **PAN/BNEP**, for the reason above. It would bring scp/rsync over IP, mDNS,
  and clients that only speak PAN.
- **An SDP record.** Nothing advertises the channel, so a client must know it;
  `btssh` does, and `btssh --test` confirms it. `sdptool add --channel=22 SP`
  would publish one if that mattered.
- **A client for anything that is not a Linux box with python3.** Android would
  need the same RFCOMM client; nothing here depends on features Linux-only,
  but it has not been written.
- **Throughput.** The chain is `RFCOMM -> userspace splice -> pty -> kernel HCI
  line discipline -> stpbt-bridge -> /dev/stpbt`, and the HCI-over-pty bridge
  caps it before the radio does. Fixing that means moving BNEP into the kernel
  path, i.e. the PAN work above.
