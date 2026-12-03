# lupine

A Realme Narzo 20 (RMX2193, MediaTek MT6768) running Linux as a headless box.
It answers `ssh root@172.16.42.1` over the USB cable, and on WiFi at whatever
address your DHCP server hands out. No display, no touchscreen. The cable also
charges it.

I had the phone in a drawer. It now boots its own kernel, mounts a
postmarketOS rootfs, and runs sshd over the cable. Last verified 2026-11-29.

```
root on lupine ~ ❯ uname -a
Linux lupine 4.14.186-moonlight+ #2 SMP PREEMPT aarch64 Linux

root on lupine ~ ❯ free -m
              total        used        free
Mem:           3713         100        3533
Swap:          8192           0        8192
```

## The machine

| | |
|---|---|
| SoC | MediaTek Helio G85 (MT6768): 8 cores, 2 at 2.0 GHz, 6 at 1.8 GHz |
| RAM | 3.7 GB |
| Storage | 48.5 GB ext4 on eMMC, 45 GB free |
| Kernel | 4.14.186, vendor tree, patched |
| Userland | postmarketOS edge, musl, Alpine base |
| Access | ssh over RNDIS and WiFi, root, key auth |
| WiFi | MT6768 connsys, 2.4 and 5 GHz, WPA2-PSK and WPA3-SAE |
| Display | 720x1600 panel via vendor `mtkfb`, Pillow status panel, no DRM |
| GPU | Mali-G52 MC2 running the phone's own Android userspace in a chroot: OpenCL 2.1 compute and GLES 3.2 pixels into `/dev/fb0`, no Vulkan |

It runs gcc 15, python 3.14, git, fish. Packages come from the Alpine and pmOS
mirrors, either through the laptop over USB or over its own WiFi link.

## What does not work

systemd. The rootfs ships it and this kernel is too old to run it. Details
further down, because the reason decides what you can build on top.

Modem, audio, camera, sensors, and touch input. `poweroff` does
nothing since busybox is PID 1.

The GPU does compute and offscreen rendering, but not Vulkan: these images ship
no Vulkan driver (`hw/vulkan.mt6768.so` is a symlink to a library with no ICD in
it), and there is no windowed EGL surface because there is no gralloc.

Treat it as a lab appliance: a small always-on machine at the end of a cable.

## Display

The panel works with no porting at all: the vendor `mtkfb` driver is already
compiled in and comes up at 720x1600. The only quirk is that mtkfb does not scan
out new pixels until you issue `FBIOPAN_DISPLAY`, so every frame is "write
buffer, pan". A Pillow script draws the status panel (battery, WiFi, load, IST
clock) straight to `/dev/fb0`.

No DRM and no fbcon (`CONFIG_VT` is off), so there is no Wayland and no text
console. Details and a minimal pan test in [`docs/display.md`](docs/display.md).

## GPU

The GPU works without a ported driver. `mali_kbase` was already in the vendor
tree and alive (r26p0, UK 11.27); what was missing was userspace, and the only
userspace guaranteed to match that kernel ABI is the phone's own Android one.
So `scripts/gpu/build.sh` unpacks bionic and the Mali blob out of a `super` dump
into a 48 MB chroot, and OpenCL runs against `/dev/mali0` from inside it:

```
root on lupine ~ ❯ /opt/android/run.sh /system/bin/cltest test
kernel compiled
result[0..3] = 1.0 3.0 5.0 7.0  (expect 1 3 5 7)
OK: kernel executed on the GPU

root on lupine ~ ❯ /opt/android/run.sh /system/bin/gltest
GL_RENDERER Mali-G52 MC2
GL_VERSION  OpenGL ES 3.2 v1.r26p0-01eac0.035aefc9426b37ec2259de8e3dc4e984
shaders compiled, triangle drawn
blitted to /dev/fb0
```

Panfrost would have meant backporting modern DRM core to 4.14; the glibc DDK is
account-gated and no public r26p0 build exists. The chroot needs no kernel change
and is removed with `rm -rf /opt/android`.

A pbuffer needs no gralloc, so GLES renders and the pixels go to the panel via
`glReadPixels` and `/dev/fb0`. A GPU-rendered panel holds **59.6 fps** with the
pan on its own thread (`clpanel`): the OpenCL kernel renders, a second thread
blits into the next tri-buffer frame and pans. `glReadPixels` costs 14-78 ms for
what `clEnqueueReadBuffer` moves in 2.6, so the kernel does the drawing. Four traps with the exact error each one produces —
the APEX-resident `libc.so`, `__libc_init`'s structors pointer, MediaTek's loader
returning `-1001`, and the system-namespace `DT_NEEDED` rule — are in
[`docs/gpu.md`](docs/gpu.md), along with why Vulkan is a dead end here.

## WiFi

The connsys block needed one kernel constant changed. `DEFAULT_PATCH_FRAG_SIZE`
defaults to 1000 bytes; the firmware download then saturates the BTIF FIFO, the
chip's MCU never finishes booting, and it goes silent on the command transport.
At 256 bytes everything works: 5 GHz, WPA2 and WPA3, DHCP, 433 Mbit/s, 0% loss.

The rest was userspace. MediaTek's loader is not open source, so the kernel
hands patch requests to a daemon on `/dev/stpwmt` and waits. Full write-up,
patches and the daemon port: [`wifi/README.md`](wifi/README.md).

## Bluetooth

The same connsys chip does Bluetooth. The vendor driver only offers a char
device that speaks raw HCI, so a small daemon, `stpbt-bridge`, sits between it
and the kernel's serial HCI layer and BlueZ sees a normal `hci0`. Discovery and
Secure Connections pairing work.

The firmware misreports itself in three ways, and each one had to be corrected
in that daemon before the kernel would bring the controller up. Details and
the testing notes: [`docs/bluetooth.md`](docs/bluetooth.md).

## SSH over Bluetooth

The box can be reached with a real ssh session over Bluetooth, with no IP in
the path: a daemon on the phone takes one RFCOMM channel and splices it into
the box's own `sshd`, and `btssh` on the laptop hands that channel to `ssh`.
Because sshd is the real sshd, pty, resizes, `scp`, `sftp` and port forwards all
work; there is no BNEP, no DHCP, no firewall rule and no BlueZ profile.

```
btssh                 # shell;  btssh --scp file lupine:/tmp/  # copy
```

It starts at boot with Bluetooth (`battd` runs `lupine-btssh start`). The link
only completes for a paired device, an optional address allow list narrows it
further, and sshd is key-only - password authentication is off machine-wide,
see [`bluetooth/sshd-lupine.conf`](bluetooth/sshd-lupine.conf).

On Android the client is a small app in [`android/`](android/README.md): it
exposes the same channel on `127.0.0.1:2222` of the phone, so Termux or
ConnectBot does `ssh -p 2222 root@127.0.0.1`. Android apps cannot open raw
Bluetooth sockets, which is why that side needs an app and the laptop side does
not.

It is honest about being a radio: the byte round trip is about 50 ms and the
throughput 25-30 kB/s, which is comfortable for a shell and wrong for moving
files. That 50 ms is the link, not the software - a raw RFCOMM echo measures
the same, and the write-up lists everything else that was measured and ruled
out. A second shell costs 0.55 s because sessions multiplex over the open
channel instead of dialling again. Details, numbers and the traps that cost
the most time: [`docs/bluetooth-ssh.md`](docs/bluetooth-ssh.md).

## The bug that ate the night

The kernel printed all 1948 initcalls and then stopped. Every dump ended the
same way:

```
pmosprobe: 16000000.vcu
[VCU] vdec_log_info ...
[cmdq][err] cha...
```

The obvious read: the video codec driver hangs in its probe. I disabled
`CONFIG_VIDEO_MEDIATEK_VCU` and `CONFIG_VIDEO_MEDIATEK_VCODEC`, rebuilt, flashed,
and booted. Same stop, same last line. Each cycle pointed at a different driver.

That reading was wrong.

Buried thousands of lines earlier in the same dump:

```
ERROR: [ATF](6)K:[32.113214]mediatek_plat_sip_handler_kernel: unknown kernel SMC(0xc200030b)
```

That line appeared 1307 times in one boot. `0xC200030B` is
`MTK_SIP_KERNEL_DRCC_READ`, defined in
`drivers/misc/mediatek/base/power/drcc_v1/mt6768/inc/mtk_drcc.h`. The DRCC
driver read a clock register through an SMC call. ATF on this phone does not
implement that call, so it rejected it and printed a line. Something called it
about 40 times a second, and the kernel had `CONFIG_LOG_BUF_SHIFT=19`, a 512 KB
printk ring.

The ring filled with ATF rejections within seconds. Everything after the flood
started got dropped, which included the part where the boot actually died. The
"last probe" I kept reading was the last line that happened to survive, not the
last thing the kernel did.

The phone also reset itself. At 32 seconds the hardware watchdog fired:

```
[RGU-ATF] Status: HW_WDT
[ATF] cpu(0) pc:<...> lr:<...>
```

So each attempt was a fresh boot that looked identical to the last one.

The fix is one early return:

```c
void mtk_drcc_log2RamConsole(void)
{
	unsigned int i, value[4];

	/* ATF rejects MTK_SIP_KERNEL_DRCC_READ on this unit and logs a line
	 * per call, flooding the 512 KB printk ring. */
	return;
	...
}
```

The same kernel booted to userspace with that change. Everything I had
"diagnosed" before it was noise.

## Two more traps

### The milestone string that does not exist

Every guide says to wait for `Freeing unused kernel memory`. Search the binary
for it and you get nothing. This vendor tree routes `free_initmem()` through
`free_reserved_area(..., "unused")`, which prints:

```
Freeing unused memory: 1234K
```

I spent hours grepping for a string the kernel is incapable of printing. The
kernel had reached userspace in some of those boots and I would not have
noticed.

### expdb is written later than you think

On this platform LK copies the previous boot's ring into the `expdb` partition
at power on. Dump right after flashing and you get the boot before the one you
care about. Enter BROM and dump and you skip the preloader, so you get whatever
was there already.

Later dumps contained zero `pmosmark` lines, the marker I had added to
`init/main.c`. Those dumps were not from my kernel at all. The ring also wraps,
so the newest content can sit at the start of the region rather than the end.
I burned an hour comparing byte offsets of something that never changed.

The channels that did work: a live `/dev/kmsg` stream piped to the host over the
USB link, and the initramfs POSTing its log to a small HTTP server. Both beat
`expdb` by a wide margin.

## Why there is no systemd

The rootfs is the systemd flavour of postmarketOS (systemd 262). Upstream
systemd 258 dropped cgroup v1 support and raised its kernel floor to 5.4. This
kernel is 4.14.186.

Every `switch_root` ended at 4.8 seconds with:

```
systemd[1]: Failed to determine whether /proc is a mount point: No error information
systemd[1]: Failed to determine whether /sys is a mount point: No error information
systemd[1]: Failed to determine whether /dev is a mount point: No error information
systemd[1]: Freezing execution.
```

Pre-mounting proc, sys and dev into the new root changed nothing. The error
names a mount point; the failure comes from the kernel version.

So there is no init system. The initramfs mounts the rootfs at `/sysroot`,
starts the rootfs' own `sshd.pam`, and keeps busybox alive as PID 1:

```
chroot /sysroot /usr/sbin/sshd.pam -D -e >>/sysroot/var/log/sshd.log 2>&1 &

while :; do
    ip -4 addr show rndis0 | grep -q 172.16.42.1 || ifconfig rndis0 172.16.42.1
    sleep 10
done
```

That is a chroot with sshd, not an init system. It boots reliably and the
services I need (sshd, swap, the network address) are handled by the loop. A
proper fix is an OpenRC rootfs, which means reflashing userdata and regenerating
the partition UUIDs in the DTB. I did not want to pay that tonight.

## How it boots

LK loads a header v2 boot image: kernel `Image.gz`, initramfs, and the vendor
device tree wrapped in MediaTek's DTO container (magic `d7b7ab1e`, one entry at
`0x40`). LK rejects a raw FDT and bootloops.

On arm64 the kernel reads `/chosen/bootargs` from the DTB and ignores the boot
image cmdline. The vendor DTB carries an Android cmdline, so every
`--cmdline` value I passed with `mkbootimg` was silently dropped. The pmOS
partition UUIDs have to live in the DTB:

```
console=tty0 vmalloc=400M firmware_class.path=/vendor/firmware loop.max_part=7 \
bootopt=64S3,32N2,64N2 buildvariant=user \
pmos_boot_uuid=5dba9ade-... pmos_root_uuid=350497a1-... pmos_rootfsopts=defaults
```

The initramfs then mounts `/dev/mmcblk0p45` (the userdata partition, labelled
`pmOS_root`), mounts proc/sys/dev/run into it, and starts sshd.

Two smaller obstacles in the initramfs: `e2fsck` ran on the 50 GB ext4 before
mount and outlived the 32 second watchdog, and the busybox `switch_root` did not
carry proc/sys/dev into the new root.

## Reproduce

There is no installer. The steps are:

1. Extract the vendor config from the stock boot image with the kernel's own
   `scripts/extract-ikconfig`, set `CONFIG_DEVTMPFS=y` and a `LOCALVERSION`,
   disable the VCU/VCODEC/TEE/secure-memory options, apply `patches/`, build:

   ```
   make O=out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j$(nproc) Image.gz
   ```

2. Build a pmOS rootfs for `realme-rmx2193` with pmbootstrap and write it to
   the userdata partition. Keep the UUIDs, they go into the DTB.

3. Take the vendor DTB out of the stock boot image, fix `/chosen/bootargs`
   (`scripts/addparam.py` wraps it back into the DTO container), and assemble:

   ```
   mkbootimg --header_version 2 --os_version 11.0.0 --os_patch_level 2022-09 \
     --kernel out/arch/arm64/boot/Image.gz --ramdisk $CHROOT/boot/initramfs \
     --dtb dto.dtb --pagesize 2048 --base 0 --kernel_offset 0x40080000 \
     --ramdisk_offset 0x47c80000 --tags_offset 0x4bc80000 --dtb_offset 0x4bc80000 \
     --cmdline "bootopt=64S3,32N2,64N2 buildvariant=user" --output boot.img
   ```

4. Flash `boot` with mtkclient in BROM mode and power on.

The four patches:

| file | what it does |
|---|---|
| `0001-drcc-stop-log-flood.patch` | one early return, removes the ATF log storm |
| `0002-probe-timing-prints.patch` | prints probe duration, but only past 200 ms or on failure |
| `0003-init-milestone-prints.patch` | markers around `async_synchronize_full` and `free_initmem` |
| `0004-openssl4-engine-stubs.patch` | lets the 4.14 host tools link against OpenSSL 4 |

`scripts/` also has the pieces that live on the host and the device:
`hostup.sh` (address and NAT after a laptop reboot), `swapup` (zram plus
swapfile), `battop` (sysfs battery view, since there is no Alpine package),
`kmsgrecv.py` (live kernel log over the cable), and `gpu/` (builds, installs and
runs the Android userspace chroot that gives the phone its GPU back).

## Things I would tell someone starting this

Watch the kernel log live. `expdb` cost me more time than the actual bug.

Do not trust the last line of a truncated log.

Check whether your userspace supports your kernel before you blame the kernel.

Disable a subsystem in config only after you have the log that says it is
involved.

## Rollback

Android is still there. `super` was never written.

```
mtk.py w boot stock-boot.img
mtk.py w vbmeta stock-vbmeta.img
```

## License

Kernel patches: GPL-2.0, same as the tree they came from. Scripts: GPL-2.0.
