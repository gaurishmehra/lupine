#!/usr/bin/env python3
# bt-hci.py - raw HCI smoke test against /dev/stpbt, no BlueZ involved.
#
# Opening /dev/stpbt powers the BT half of connsys on (WMT func_on) and the
# node then speaks plain H4: 0x01 = command, 0x04 = event. This sends a few
# read-only commands and prints what the controller answers. Run it as root on
# the phone, once connsys is up (WiFi on).
#
# Run it detached: BT power-on can make the USB gadget blip, which would cut
# an ssh session running it in the foreground. Results go to a file so nothing
# is lost either way:
#
#     setsid python3 bt-hci.py -o /tmp/bt-hci.txt >/dev/null 2>&1 &
#     sleep 3; cat /tmp/bt-hci.txt
#
# Exit code 0 means the controller answered HCI_Reset with status 0x00.
import argparse
import os
import struct
import sys
import time

DEV = "/dev/stpbt"


def h4_cmd(opcode, params=b""):
    return bytes([0x01]) + struct.pack("<H", opcode) + bytes([len(params)]) + params


def hci_evt(buf, code):
    """All events of one code in buf, as (params, raw). H4 events only."""
    out = []
    i = 0
    while i + 3 <= len(buf):
        if buf[i] != 0x04:
            break
        plen = buf[i + 2]
        if i + 3 + plen > len(buf):
            break
        if buf[i + 1] == code:
            out.append((buf[i + 3:i + 3 + plen], buf[i:i + 3 + plen]))
        i += 3 + plen
    return out


def wait_cmd_complete(fd, opcode, timeout=3.0):
    """Read until the Command Complete for opcode shows up.

    Command Complete parameters are [ncmd(1)][opcode(2)][status(1)][returns].
    Returns (status, returns, everything read so far); status is None on
    timeout.
    """
    deadline = time.time() + timeout
    seen = b""
    while time.time() < deadline:
        try:
            data = os.read(fd, 2048)
        except BlockingIOError:
            time.sleep(0.02)
            continue
        if data:
            seen += data
            for params, raw in hci_evt(seen, 0x0E):
                if len(params) >= 4 and struct.unpack_from("<H", params, 1)[0] == opcode:
                    return params[3], params[4:], seen
    return None, None, seen


def hexs(b):
    return " ".join("%02x" % c for c in b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-d", "--dev", default=DEV)
    ap.add_argument("-o", "--out", default="", help="also append the report to this file")
    ap.add_argument("--inquiry", type=float, default=0.0,
                    help="run an inquiry for this many seconds (default 0 = skip)")
    args = ap.parse_args()

    lines = []

    def say(s):
        print(s, flush=True)
        lines.append(s)

    try:
        fd = os.open(args.dev, os.O_RDWR | os.O_NONBLOCK)
    except OSError as e:
        print("open %s: %s" % (args.dev, e), file=sys.stderr)
        if e.errno == 13:
            print("run as root", file=sys.stderr)
        elif e.errno == 2:
            print("no %s: is the BT driver built in (CONFIG_MTK_COMBO_BT)?" % args.dev,
                  file=sys.stderr)
        elif e.errno == 5:
            print("EIO: the driver could not turn BT on. Is connsys up (WiFi)?",
                  file=sys.stderr)
        return 1
    say("opened %s (BT powered on)" % args.dev)
    time.sleep(0.5)

    rc = 1
    try:
        os.write(fd, h4_cmd(0x0C03))  # HCI_Reset
        status, _, raw = wait_cmd_complete(fd, 0x0C03)
        say("HCI_Reset         -> %s" % ("status 0x%02x" % status if status is not None
                                          else "NO REPLY (got %s)" % hexs(raw[:32])))
        if status is None:
            return 1
        rc = 0 if status == 0 else 1

        # Read_Local_Version_Information: HCI version, HCI revision, LMP version,
        # manufacturer, LMP subversion.
        os.write(fd, h4_cmd(0x1001))
        status, p, _ = wait_cmd_complete(fd, 0x1001)
        if p is not None and len(p) >= 8:
            hci_ver, hci_rev, lmp_ver, manu, lmp_sub = struct.unpack("<BHBHH", p[:8])
            say("Local version     -> HCI %d rev 0x%04x, LMP %d, manufacturer %d (0x%04x), LMP sub 0x%04x"
                % (hci_ver, hci_rev, lmp_ver, manu, manu, lmp_sub))

        # Read_Local_Name: status + 248 bytes of name.
        os.write(fd, h4_cmd(0x1014))
        status, p, _ = wait_cmd_complete(fd, 0x1014)
        if p is not None and len(p) >= 248:
            say("Local name        -> %r" % p[:248].split(b"\x00")[0].decode("ascii", "replace"))

        # Read_BD_ADDR: 6 bytes, least significant octet first.
        os.write(fd, h4_cmd(0x1009))
        status, p, _ = wait_cmd_complete(fd, 0x1009)
        if p is not None and len(p) >= 6:
            say("BD address        -> %s" % ":".join("%02X" % c for c in p[:6][::-1]))

        # Read_Local_Supported_Features: page 0.
        os.write(fd, h4_cmd(0x1003))
        status, p, _ = wait_cmd_complete(fd, 0x1003)
        if p is not None and len(p) >= 8:
            say("Features page 0   -> %s" % hexs(p[:8]))

        # Read_Buffer_Size (classic): ACL packet length, SCO packet count, ACL
        # packet count.
        os.write(fd, h4_cmd(0x1005))
        status, p, _ = wait_cmd_complete(fd, 0x1005)
        if p is not None and len(p) >= 5:
            acl_len, sco_pkts, acl_pkts = struct.unpack("<HBH", p[:5])
            say("Buffer size       -> ACL %d bytes, %d ACL packets, %d SCO packets"
                % (acl_len, acl_pkts, sco_pkts))

        if args.inquiry > 0:
            # General Inquiry: LAP 0x9E8B33 (GIAC), length in units of 1.28 s,
            # up to 8 responses per Inquiry Result event. Param order is
            # LAP, length, num_responses.
            t = min(args.inquiry, 48)
            units = max(1, int(round(t / 1.28)))
            os.write(fd, h4_cmd(0x0401, b"\x33\x8b\x9e" + bytes([units, 8])))
            say("Inquiry           -> %g s, listening for Inquiry Result events..." % t)
            end = time.time() + t + 1
            found = {}
            while time.time() < end:
                try:
                    data = os.read(fd, 2048)
                except BlockingIOError:
                    time.sleep(0.02)
                    continue
                # Inquiry Result: num_resp then 6-byte addresses, spaced 14 bytes.
                for params, _ in hci_evt(data, 0x22):
                    n = params[0]
                    for k in range(n):
                        off = 1 + k * 14
                        if off + 6 <= len(params):
                            addr = ":".join("%02X" % c for c in params[off:off + 6][::-1])
                            found[addr] = params[off + 9]  # class of device, low byte
            say("Inquiry result    -> %d device(s): %s" % (len(found), ", ".join(sorted(found))))
            os.write(fd, h4_cmd(0x0402))  # Inquiry_Cancel
            time.sleep(0.3)
    finally:
        os.close(fd)  # BT_close(): powers the controller off
        say("closed %s (BT powered off)" % args.dev)
        if args.out:
            with open(args.out, "a") as f:
                for l in lines:
                    f.write(l + "\n")
                f.flush()
                os.fsync(f.fileno())
    return rc


if __name__ == "__main__":
    sys.exit(main())
