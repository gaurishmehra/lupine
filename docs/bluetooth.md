# Bluetooth

Bluetooth works through BlueZ on the RMX2193 (MT6768): discovery, pairing
with Secure Connections, and service records over L2CAP/SDP were all verified
against a laptop. It starts on its own at boot.

Until this was done, the BT driver had never been compiled for this phone. The
stock kernel config has `CONFIG_BT` off and the vendor driver's char device was
not built, so there was no Bluetooth at all, raw or otherwise.

## Using it

```
lupine-bluetooth status
lupine-bluetooth stop | start | restart
bluetoothctl
[bluetoothctl] scan on          # then wait; it prints [NEW] Device lines
[bluetoothctl] pair XX:XX:XX:XX:XX:XX
```

A one-shot `bluetoothctl scan on` finds nothing: the command returns at once
and BlueZ stops a discovery when the client that asked for it goes away. Keep
`bluetoothctl` running while it scans.

It comes up by itself at boot: `battd` (started by the boot hook after WiFi)
runs `lupine-bluetooth start`, the same way it starts the hotspot.

## How it is put together

Three pieces:

1. **Kernel** (one Kconfig change, no new code): `CONFIG_MTK_COMBO_BT=y` builds
   the vendor's `/dev/stpbt` driver (`bt/mt66xx/legacy/`), and `CONFIG_BT=y`
   with `CONFIG_BT_HCIUART` + H4 gives BlueZ something to attach to.
   `CONFIG_BT_HCIVHCI` is deliberately left off: it is what crashed other MT6768
   ports.
2. **`stpbt-bridge`** (`stpbt-bridge.c`, about 600 lines): opens `/dev/stpbt`,
   which powers the BT half of the connsys chip on, then attaches the kernel's
   HCI UART line discipline to a pty and pumps H4 packets between the two. The
   kernel registers `hci0` as a UART controller and BlueZ drives it like any
   serial dongle.
3. **`lupine-bluetooth`** (`scripts/`): starts D-Bus, the bridge, `bluetoothd`.

The kernel side is only config, so everything device-specific lives in the
bridge and can be changed over ssh without a flash.

## What the firmware gets wrong

The MediaTek firmware misreports itself in three ways. Each one stopped the
stack at a different point, and each was found by logging every HCI command the
kernel sent next to the chip's answer.

| What the firmware does | Effect | Fix in the bridge |
|---|---|---|
| Advertises the "Synchronization Train" feature but answers `HCI_Read_Sync_Train_Params` with *Unknown HCI Command* | Kernel init aborts on command 38, `hciconfig hci0 up` fails with error 56 | Clears that bit in the page-2 features reply |
| Leaves LE Set Scan Enable, LE Create Connection, LE Connection Update and LE Read Remote Features out of its supported-commands list, although all four work | The kernel enables an LE event only if the matching command is listed, so LE advertising and connection events stayed masked: scans returned nothing | Sets those four bits in the commands reply |
| Reports a placeholder BD address, `00:00:46:76:63:01`, shared by every MediaTek device | Remote devices see the wrong identity | Sends the vendor command `0xFC1A` with the phone's own address before the kernel attaches |

The BD address comes from `/etc/bluetooth/bdaddr`, copied out of the phone's
`nvdata` partition (`/APCFG/APRDEB/BT_Addr`). The vendor setting survives an
HCI Reset but not a BT power cycle, so the bridge applies it on every start.

`hci0` existing as long as the bridge runs is by design: closing `/dev/stpbt`
powers the controller off.

## Testing

```
bt-hci.py                   # raw HCI straight to /dev/stpbt, no BlueZ
bt-hci.py --inquiry 10      # plus a classic inquiry
```

`h4test.c` unit-tests the bridge's H4 framing and reply fix-ups; the functions
under test are extracted verbatim from `stpbt-bridge.c` at build time (see the
comment at the top of the file for the build line).

## Not done

- **Audio.** PipeWire and WirePlumber are installed, but PipeWire's Bluetooth
  codec (`pipewire-spa-bluez`) is not, and the phone has no working audio path
  yet. A2DP and HFP both need that first.
- **LE connections** beyond scanning were not exercised; only Classic pairing
  was tested end to end.
- **LE privacy** is rejected by this firmware (bluetoothd logs "Failed to set
  privacy"); it carries on without it.
