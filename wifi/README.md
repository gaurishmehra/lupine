# Native WiFi: how far it got

Status: the stack loads, the chip answers on the bus, and power-on starts. It
does not finish. There is no `wlan0`. This file records exactly where it stops
so the next session does not repeat the work.

## What works

1. **Driver graft.** `LineageOS/android_kernel_xiaomi_mt6768`, branch
   `lineage-20`, is kernel 4.14.320 for the same MT6768/MT6769 family and carries
   the full `drivers/misc/mediatek/connectivity` tree. Copied `common/`,
   `wlan/`, `conninfra/` over the stub. Stripped `-Werror` from the grafted
   Makefiles (host GCC 15 is stricter than their toolchain).
2. **Build wiring.** `CONFIG_WLAN_DRV_BUILD_IN=y`, GPS and FM disabled. The
   donor Makefile builds `wmt_drv`, `wlan/adaptor` and `wlan/core/gen4m`
   straight into `Image.gz` (`MTK_WCN_REMOVE_KERNEL_MODULE`). Do **not** add
   `conninfra/` to the build: its Makefile wants `platform/mt6768/*.o` and that
   directory does not exist in any public tree found so far. The consys driver
   comes from `common/` in this generation.
3. **Firmware.** Extracted from `super` without lpunpack (`lpparse.py` reads the
   liblp metadata and carves the 8 vendor extents). Files needed, all from
   `/vendor/firmware`:
   - `WMT_SOC.cfg`
   - `WIFI_RAM_CODE_soc1_0_1a_1.bin`
   - `soc1_0_patch_mcu_1a_1_hdr.bin`
   - `soc1_0_ram_mcu_1a_1_hdr.bin`
   - `soc1_0_ram_wifi_1a_1_hdr.bin`
   - `soc1_0_ram_bt_1a_1_hdr.bin`
4. **Firmware visibility.** The kernel resolves `request_firmware()` paths
   against the initramfs root, not the chroot, because minboot never
   `switch_root`s. minboot now bind-mounts `/sysroot/lib/firmware` onto
   `/lib/firmware` and `/sysroot/vendor/firmware` onto `/vendor/firmware`.
5. **Userspace trigger.** `wifi/wmt-init.c` is what Android's `wmt_loader` does:
   - `ioctl(/dev/wmtdetect, COMBO_IOCTL_SET_CHIP_ID, 0x6768)`
     (`_IOW('w', 1, int)` = `0x40047701`)
   - `ioctl(/dev/wmtdetect, COMBO_IOCTL_DO_MODULE_INIT, 0x6768)`
     (`_IOR('w', 4, int)` = `0x80047704`)

   The second call runs `do_common_drv_init()` -> consys platform driver ->
   `do_wlan_drv_init()`.
6. **SDIO duplicate fix.** `sdio_detect_init()` at boot and `hif_sdio_init()`
   during loader init both register the driver name `mtk_sdio_client`. On a SOC
   chip neither matters; `do_common_drv_init()` now skips the HIF-SDIO init when
   `wmt_detect_get_chip_type() == WMT_CHIP_TYPE_SOC`. Without this the `-EBUSY`
   propagates and aborts the whole init.
7. **Proof of life.** After all of the above the log shows:

```
do_common_drv_init:common driver init finish:0
do_wlan_drv_init:WMT-WIFI char dev init, ret:0
pmosprobe: 18000000.wifi
wlan 18000000.wifi: assigned reserved memory node wifi-reserve-memory
mtk_wcn_wmt_wlan_reg:wmt wlan cb register
do_wlan_drv_init:WLAN-GEN4 driver init, ret:0
```

   `/dev/wmtWifi` exists (major 493) and accepts `1` to power the chip on.

## Where it stops

`echo 1 > /dev/wmtWifi` starts power-on. The chip is detected:

```
polling_consys_chipid: consys version id(0x10020501)
polling_consys_chipid: consys HW version id(0x8a00)
polling_consys_chipid: consys FW version id(0x8a00)
```

Then the ROM patch upload never gets a slot:

```
wmt_ctrl_ul_cmd: cmd buf is occupied by (srh_rom_patch)
mtk_wcn_soc_rom_patch_dwn: failed to get patch (type: 0, ret: -1)
mtk_wcn_consys_hw_pwr_on: CONSYS-HW-PWR-ON, finish(-1)
WIFI_write: WMT turn on WIFI fail!
```

The command buffer is marked busy by a command whose completion never arrives,
and that completion should come from the connsys command IRQ.

## The likely cause

First theory, now partly disproven: IRQ 292 is not missing. It is requested by
`wmt_plat_eirq_ctrl(PIN_BGF_EINT, PIN_STA_INIT)` as `BTIF_WAKEUP_IRQ` during
`wmt-init`, which is why it is absent from `/proc/interrupts` after a plain
boot. The `enable_irq_wake ... iret(-6)` line is harmless (ENXIO, no wakeup
support on that line); `request_irq` itself succeeded.

So the stall is in the STP command handshake, not the IRQ plumbing. The very
first ROM-patch upload marks the command buffer busy and never completes, and
the retry loop keeps reporting the same owner:

```
wmt_ctrl_ul_cmd: cmd buf is occupied by (srh_rom_patch)
```

That points at the chip-side accept of the patch command, or at the patch
metadata itself (IP/FW version gating), not at the host interrupt.

## Next steps, in order

1. Work out how `mtk_wcn_consys_read_irq_info_from_dts()` maps DT interrupts to
   the two ids it uses (292 and 294). It delegates to
   `wmt_consys_ic_ops->consys_ic_read_irq_info_from_dts`, so find which ops table
   is in use in this build and what indices it asks for. A one-entry DTB or
   table fix may be all that is missing.
2. If the IRQ turns out to be fine, the stall moves to the STP handshake. In that
   case compare against a stock boot with `wmt_launcher` running, or look at
   `mnnoee/mt6789-connectivity` (same stack, mainline, documented) for the
   ordering.
3. `conninfra/` remains unbuilt. It is not needed for consys on this generation,
   and the platform glue for mt6768 does not seem to be public.

## Rebuild and test loop

```
# kernel
cd /path/to/kernel && make O=out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- Image.gz
# image, using the pmOS chroot initramfs
sh mkimg.sh dto-probe.dtb /tmp/boot-wifi.img
# flash (phone in BROM)
cd ~/Downloads/mtkclient && python3 mtk.py w boot /tmp/boot-wifi.img
```

Then, after boot:

```
dmesg -C
/usr/local/bin/wmt-init 0x6768
echo 1 > /dev/wmtWifi
dmesg | grep -iE "wmt|wlan|consys"
```

Note `do_connectivity_driver_init()` has a `static int init_before` guard, so a
failed attempt poisons the rest of that boot. Reboot between attempts, not just
re-run.

## Update: HIF mode found, transport still silent

`wmt_launcher` also calls a second ioctl before power-on, and it was the missing
piece for STP:

```
/dev/stpwmt   WMT_IOCTL_SET_STP_MODE = _IOW(0xa0, 5, int) = 0x4004a005
arg = STP_BTIF_FULL (0x03) | (WMT_FM_COMM (2) << 4) = 0x23
```

With that call added to `wmt-init`, the driver logs `WMT HIF info added` and
`wmt_core_stp_init` gets past the `no hif info!` abort. `wmt-init` should be run
with the full sequence now: SET_CHIP_ID, DO_MODULE_INIT, SET_STP_MODE, then write
`1` to `/dev/wmtWifi`.

`DO_MODULE_INIT` returns `-2` on this kernel because Bluetooth and GPS are
disabled in the config. That is harmless; ignore it.

What happens next:

- consys powers on, chip id reads back (`0x10020501`, HW/FW `0x8a00`);
- the ROM patch request goes out;
- no reply arrives, `wmt_ctrl_ul_cmd` times out after 6 s, and because it never
  clears `WMT_STAT_CMD`, every later attempt reports `cmd buf is occupied`.

Evidence that nothing comes back at all:

```
291: ... mtk btif rx dma irq        -> 0 0 0 0 0 0 0 0
292: ... BTIF_WAKEUP_IRQ            -> 0 0 0 0 0 0 0 0
```

Zero RX interrupts. The host writes, the chip is silent.

## Remaining hypotheses

1. `STP_BTIF_FULL` is the wrong transport for this device. Options are
   `STP_UART_FULL` (0x01) and `STP_SDIO` (0x04); retry with
   `wmt-init 0x6768 1` for FM I2C, and edit the mode constant for UART.
   The stock `wmt_launcher` binary would settle this, and no config file with
   the answer was found in `/vendor/etc` (only `wifi/wpa_supplicant.conf`).
2. BTIF needs explicit pinmux/clock. `consys_set_if_pinmux()` exists in
   `mt6768.c` but has **no callers** anywhere in the tree, so it never runs.
3. Firmware variant mismatch (`soc1_0` vs `soc3_0`) cannot explain a silent ROM
   command channel, which works before any patch is loaded.

## Cheap quality-of-life fix for testing

`wmt_ctrl_ul_cmd()` sets `WMT_STAT_CMD` and never clears it on timeout, so one
failed attempt bricks the driver until reboot. Clearing the bit before every
early return in that function would allow multiple attempts per boot, which
matters when trying the three transport modes.

## Update: pinmux applied, still silent

Changes landed in the kernel:

- `wmt_ctrl_ul_cmd()` now clears `WMT_STAT_CMD` on timeout, so one failed
  attempt no longer disables the driver until reboot.
- `consys_set_if_pinmux()` is now called from `consys_hw_power_ctrl()` on
  power-on and power-off. It had no callers anywhere in the tree.
- `wmt-init` takes the transport mode as an argument:
  `wmt-init <chip> <fm> <mode>`, with `0x01` UART, `0x03` BTIF, `0x04` SDIO.

Result with BTIF (`0x03`): unchanged. The command goes out, no reply arrives in
6 s, ROM patch download fails, power-on aborts. BTIF RX DMA IRQ stays at zero
and after the failed cycle the IRQ entries are gone entirely.

One mode per boot: `wmt_dev` latches a static `hif_info` flag on the first
`SET_STP_MODE`, so switching modes requires a reboot.

Next cheap experiment if anyone picks this up: try `0x01` and `0x04`. The odds
are low for a SOC part (BTIF is the expected transport), but it costs one reboot
each and rules the transport out.

## The real missing piece: a userspace launcher

`srh_rom_patch` and `srh_patch` are not chip commands. The kernel hands them to
userspace through `read(/dev/stpwmt)`, and userspace answers by supplying the
patch list (`WMT_IOCTL_SET_ROM_PATCH_INFO`, `WMT_IOCTL_SET_PATCH_INFO`) and
writing `"ok"` back. Android's `wmt_launcher` does this. We had no daemon, which
is why every power-on timed out after 6 s.

A ready-made implementation for the same chip family exists in
`zavolo/redmi9-kitkat`, `device/xiaomi/lancelot/wmt/wmt_launcher.c`. The ported
version is `wifi/wmt_launcher.c` (Android logging replaced, `strlcpy` replaced,
built with the device's gcc).

With it running:

- firmware is parsed from the `*_hdr.bin` files, `ALPS` magic at offset 16,
  address at 24 with the low byte masked off, patch type in the last byte;
- `consys` powers on for real: `CONSYS-HW-PWR-ON, finish(0)`;
- `wlan0`, `wlan1`, `p2p0` appear;
- `iw scan` returns real APs with signal levels, 2.4 and 5 GHz;
- WPA2-PSK and WPA3-SAE both associate.

## Where it stops now

The 4-way handshake. On two different APs (a WPA2-PSK router and a WPA3-SAE
hotspot) the AP retransmits EAPOL message 1 and never sends message 3, so the
key is never installed and no DHCP lease is obtained.

```
RX message 1 of 4-Way Handshake
Sending EAPOL-Key 2/4
RX message 1 of 4-Way Handshake     <- AP repeats
...
reason 10015 (4-way handshake timeout)
```

The PSK was verified against the laptop's NetworkManager profile, and the AP
advertises plain WPA2-PSK/CCMP with RSN capabilities `0x0000` (no PMF). So the
password and the AP policy are ruled out. The client's message 2 is either not
reaching the AP or being rejected.

Related warning at every wlan init, still present after placing the stock NVRAM
at `/data/nvram/APCFG/APRDEB/WIFI` (the path `platform.c` actually opens):

```
nicCfgChipCapPhyCap: illegle ucWifiPath 0
```

Next things to try: find where `ucWifiPath` is supposed to come from (it is
reported by the chip's phy-cap event, so a firmware/NVRAM variant issue is
plausible), and compare EAPOL TX against a known-good driver.

## NVRAM: how Android uploads it, and why we stopped there

The gen4m driver in this tree does **not** read `/data/nvram/...` itself;
`nvram_read()` in `os/linux/platform.c` is `#if 0`'d out. Calibration arrives
from userspace as a single write to `/dev/wmtWifi`:

```
"WR-BUF:NVRAM" || <contents of /data/nvram/APCFG/APRDEB/WIFI>
```

one write() call, 12-byte header plus file. `wmt_cdev_wifi.c` parses it and
calls `wlanNvramBufHandler()`, which fills `g_aucNvram` and marks
`g_NvramFsm = NVRAM_STATE_READY`. Before that the driver logs
`Nvram not available` and runs with no MAC or calibration.

Doing it after a power cycle *did* apply the calibration: wlan0's MAC changed
from `00:08:22:...` to the stock `20:cd:6e:3e:a9:e1` from the file. But the
handler also calls `wlanNvramUpdateOnTestMode()`, and after that the adapter
refuses to come up: `wlan0` stays DOWN and `iw dev wlan0 scan` returns zero
BSS, even after `echo 0/1 > /dev/wmtWifi`.

So the upload has to happen at the right point relative to adapter init, which
is what the Android HAL sequences. Uploading it after `do_wlan_drv_init` leaves
the driver in test mode and breaks scanning. Next attempt should upload it
before the WLAN adapter initialises, or avoid the test-mode path.

State before that experiment: association worked on WPA2 and WPA3, handshake
stalled at msg 3. That is still the real blocker.

## SOLVED: fragment size was the whole thing

Reference that cracked it: [`Sabslgs/galaxy-a31-postmarketos`](https://github.com/Sabslgs/galaxy-a31-postmarketos)
(Samsung A31, same MT6768, pmOS/musl, kernel 4.14.186, WiFi working) and
[`hataketsu/redmi9-lancelot-mainline`](https://github.com/hataketsu/redmi9-lancelot-mainline)
(same SoC on mainline 6.18). Between them they list four fixes. We already had
the low-byte mask; the other three were what we were missing.

**The actual root cause** was one constant, `DEFAULT_PATCH_FRAG_SIZE` in
`common/common_main/core/wmt_ic_soc.c`. It defaults to 1000. The firmware down-
load then saturates the BTIF vFIFO partway through `patch_mcu`, the STP window
never recovers, the connsys MCU gets a partial image and never starts running.
The chip answers its chip-id register (so it looks alive) but never sends a
single byte back over BTIF. That is why every earlier stage looked fine and the
4-way handshake always timed out: the data path never existed.

At 256 bytes the MCU drains the FIFO fast enough, the full patch lands, the chip
runs calibration, `wmt_core_hw_check` reports `hwcode 0x6768`, and everything
downstream works on the first try.

Final set of changes that made WiFi work, in the order they matter:

| # | change | where |
|---|---|---|
| 1 | `DEFAULT_PATCH_FRAG_SIZE` 1000 → 256 | `patches/0005-wifi-patch-frag-size-256.patch` |
| 2 | `addRess[0] = 0` (low byte of `u4PatchAddr` is a flag) | already in `wifi/wmt_launcher.c` |
| 3 | `WMT_IOCTL_WMT_CFG_NAME` → `"WMT_SOC.cfg"` before power-on | `wifi/wmt_launcher.c` |
| 4 | `WMT_IOCTL_WMT_TELL_CHIPID` after the chip-id query | `wifi/wmt_launcher.c` |
| 5 | `WMT_STAT_CMD` cleared on timeout, SDIO HIF skipped on SOC, consys pinmux called | `patches/0006..0008` |

Also: copy `WMT_SOC.cfg` to `WMT.cfg` in the firmware directory, since the
kernel's default config filename is `WMT.cfg`.

### Result

```
wpa_state=COMPLETED
Associated with b4:a7:c6:d3:b7:c3 (Gaurish5G, 5745 MHz, -44 dBm)
WPA: Key negotiation completed [PTK=CCMP GTK=CCMP]
udhcpc: lease of 192.168.29.149 obtained
wlan0: tx bitrate 433.3 MBit/s
ping 1.1.1.1: 0% packet loss, 3.6 ms
```

`ssh root@<phone-wifi-ip>` works with the USB cable unplugged.

### Boot integration

`wifi/patch_wifi_boot.sh` adds the bring-up to the initramfs (`init_2nd.sh`
minboot): start `wmt-launcher`, wait for `/dev/wmtWifi`, `echo 1 > /dev/wmtWifi`,
start `wpa_supplicant`, run `udhcpc`. Everything it needs lives on the rootfs
and survives reboots: `/lib/firmware` blobs + `WMT.cfg`,
`/usr/local/bin/wmt-launcher`, `/etc/wpa_supplicant/wpa_supplicant.conf`.

Note the WiFi IP is DHCP and changes between boots. Pin it or read it from the
USB side (`ssh lupine 'ip -4 addr show wlan0'`) before using the WiFi alias.

## Do NOT write the boot partition from the running system

Tested, and it backfired. `dd if=boot.img of=/dev/mmcblk0p39` on this device
caused a spontaneous reboot mid-write, and after that reboot every SSH session
authenticated and then hung on I/O (already-running processes like `fbstatus`
kept going, which makes it look like a boot loop when it is not). A cold
power-cycle recovered it, but the write is not trustworthy and a partial one
could easily leave an unbootable kernel with no shell left to fix it.

A BROM session with mtkclient stays the only safe way to write `boot`.
Flashing is now rare anyway: rootfs changes (services, scripts, configs) need
no flash at all.
