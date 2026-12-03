# SSH over Bluetooth

A real ssh session to the phone over Bluetooth, with no IP in the path. It
works with neither a cable nor WiFi, which is the point: this is a box you
carry, and Bluetooth is the one radio that is always there.

```
laptop $ btssh                 # a shell as user
laptop $ btssh -u root         # as root
laptop $ btssh --scp file lupine:/tmp/   # scp, same channel
laptop $ btssh --tmux          # a tmux session that survives the link dropping
laptop $ btssh --test          # dial the channel and report
phone  # lupine-btssh status   # address, channels, allow list, sessions
```

Opening a second shell while one is already running costs nothing: the client
sets `ControlMaster=auto`, so extra sessions multiplex over the channel that is
already open instead of dialling the radio again (0.55 s versus a cold 2-3 s).

Verified on the device 2026-12-03: interactive shell with a pty, `scp` both
directions, `sftp`, and 512 kB pushed and pulled with matching md5s.

## How it works

```
ssh client
  | loopback TCP (127.0.0.1, ephemeral port)
btssh (laptop)          listens, bridges each connection onto a channel
  | RFCOMM channels 22-25
btssh-daemon (phone)    accepts, bridges each connection to loopback
  | TCP 127.0.0.1:22
sshd                    the box's own sshd, untouched
```

A range of channels, not one: the kernel allows a single RFCOMM connection per
channel per peer, and a second attempt fails with `EBUSY`. With one channel, a
second shell - or a connection left behind by a killed client - locks everyone
out until the link drops. The daemon listens on 22-25 and the client walks them
in order, skipping a busy one.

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

A third: one RFCOMM channel carries one connection per peer. A stale
connection from a killed client therefore blocks new ones with `EBUSY` until
the link drops, which is why the daemon listens on a range and the client
walks it.

A fourth, smaller one: `pidof btssh-daemon` can never match, because the daemon
is a Python script and the process is `python3`. It writes `/run/btssh.pid` and
the control script uses that.

## Latency: what it is, and what it is not

A byte round trip through the whole stack measures a median of about 50 ms,
with a floor of 8 ms and a p90 near 100 ms. That is noticeable when typing,
and it is entirely the Bluetooth link: the same measurement on a raw RFCOMM
echo server, with no ssh and no daemon splice in the path, gives the same 50 ms.
Everything above the radio was ruled out by measurement, not by argument:

| Suspect | How it was tested | Result |
|---|---|---|
| ssh, sshd, the two splices | raw RFCOMM echo vs a full ssh session | 50 ms vs 52 ms, identical |
| Nagle on the phone's loopback hop | `sshd -i` fed the RFCOMM socket directly, no TCP anywhere | 54 ms, identical |
| WiFi/BT coexistence on connsys | hotspot stopped, ap0 down | 53-58 ms, identical |
| CPU deep idle (`mcdi`) and governor | interleaved A/B, three rounds of default vs `performance` + `mcdi` disabled | 53/53, 58/57, 56/50 ms |
| Link sniff | `hciconfig hci0 lp RSWITCH` on the phone | no change |
| The link sleeping between packets | RTT measured while a bulk upload saturated it | 61 ms, no change |
| Laptop adapter USB autosuspend | `/sys/bus/usb/devices/*/power/control` | already `on` |
| The splice's write size | 4 kB slices vs one large write | throughput yes, latency no |

So there is nothing left to win in userspace: the delay is in the MediaTek
controller/firmware path for this combo chip. What the client does instead is
make sessions *reusable*, which is what actually shows up in use - the second
and third shell cost 0.55 s, because they ride the connection that is already
open rather than paying for a dial and a handshake again.

### Typing while something is streaming

The worry with a link like this is that output queues up and a keystroke ends
up behind it, so fast typing starts a second behind the screen. Measured, that
does not happen here:

| Situation | Keystroke round trip |
|---|---|
| idle | 47-63 ms |
| during a 1.2 MB text dump, shared multiplexed channel | 47-64 ms |
| during the same dump, probe forced onto its own channel | 55-74 ms |

The per-keystroke cost is flat. What a dump costs is *time*, not depth: the
link stays busy for as long as its bytes take, and compression is what shortens
that - real terminal output compresses 7.5x (`ls -lR /usr/share` is 27.8 MB
raw, 3.7 MB compressed), number dumps 2.6x (`seq 1 50000`). Compression is on
by default and there is no level knob in OpenSSH.

One measurement did read 1.5 s of keystroke latency during a dump. It never
reproduced - not on the same channel, not on separate channels, not with
compression off - so it is recorded as an outlier, not as behaviour. It is
worth knowing that this link will occasionally stall like that on its own,
which is what the keepalives are for.

Guidance that follows from the numbers:

- **Bound the output.** `dmesg | tail -50` and `foo | less` keep the link busy
  for a screen instead of a megabyte. This is the difference between a wait you
  notice and one you do not.
- **Use `--tmux` for full-screen programs.** tmux sends screen diffs rather
  than whole redraws, and the session outlives the radio dropping.
- **Leave compression on** for shells; add `-o Compression=no` only for bulk
  transfers of already-compressed data, where it is measurably slower (zlib on
  incompressible bytes: 32 s vs 11 s for 128 kB).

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

## Android

An Android phone cannot open raw `AF_BLUETOOTH` sockets from a script, so the
client there is a small app: it takes the same RFCOMM channel and exposes it on
`127.0.0.1:2222` of the phone, and the ssh client you already have (Termux,
ConnectBot) connects to that. Real ssh, real sshd, same channel as the laptop.

```
laptop $ cd android && ./build.sh            # -> android/btssh.apk
laptop $ adb install -r android/btssh.apk
phone  # Settings > Bluetooth > pair with "lupine"   (box: lupine-btssh pair on)
laptop $ lupine-btssh allow <phone-bdaddr>
laptop $ echo '<phone pubkey>' | lupine-btssh addkey
phone  # in the app: pick the box, port 2222, Start
phone  # ssh -p 2222 root@127.0.0.1
```

Build details, the hidden-API caveat and what has *not* been tested on hardware:
[`android/README.md`](../android/README.md).

## Adding another client

```
phone  # lupine-btssh pair on              # 120 s window
client $ btssh --pair                      # Linux client: scan, pair, trust
phone  # lupine-btssh allow <client-bdaddr>
phone  # echo '<client pubkey>' | lupine-btssh addkey
```

`lupine-btssh allow` appends to `/etc/bluetooth/btssh.allow` and restarts the
daemon; `disallow <bdaddr>` takes one back out. `addkey` appends a public key to
root's `authorized_keys`, which saves the chicken-and-egg of a new client that
cannot ssh in yet.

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
| Channel dial | 1.2 s cold (paging the phone) |
| Second shell alongside an open one | 0.55 s (ControlMaster, no dial) |
| Interactive shell, pty | works, `/dev/pts/2` |
| Byte round trip (RTT) | median 50 ms, min 8 ms, p90 ~100 ms |
| Raw RFCOMM throughput, no ssh | 1 MB in 28.8 s (36 kB/s) |
| 512 kB upload over ssh | 17-21 s, md5 exact (~25-30 kB/s) |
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
- **Throughput and latency.** The chain is `RFCOMM -> userspace splice -> pty ->
  kernel HCI line discipline -> stpbt-bridge -> /dev/stpbt`. The 50 ms RTT is
  not the splices (proven above), so the remaining candidates are the
  stpbt-bridge's HCI-over-pty pump and the MTK controller firmware. Telling
  them apart needs timestamps on ACL packets inside `stpbt-bridge.c`, which
  does not have them today; that is the next measurement, not a guess.
