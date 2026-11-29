# Technical notes

Working notes for the RMX2193 port. Numbers and paths come from the actual
device, not from a datasheet.

## Partition map (as found)

| partition | start LBA | size | contents |
|---|---|---|---|
| recovery | 64 | 98 MB | ext2, `LABEL=pmOS_boot` |
| boot | 2674688 | 32 MB | our `boot.img`, header v2 |
| userdata | 18759680 | 50 GB | ext4, `LABEL=pmOS_root`, becomes `/dev/mmcblk0p45` |
| misc | 200768 | 512 KB | erased, BCB cleared |
| super | 2785280 | 7.4 GB | untouched, Android still boots if `boot`/`vbmeta` are restored |

The userdata partition is `mmcblk0p45` on this device. Do not hardcode that
number blindly on other units, dump the GPT and check the start LBA.

## Kernel config deltas from the vendor config

The vendor config comes out of the stock kernel with
`scripts/extract-ikconfig` after gunzipping it.

On:
- `CONFIG_DEVTMPFS=y` (Realme left it off, Android's ueventd builds `/dev`)
- `CONFIG_LOCALVERSION="-moonlight"`
- `CONFIG_KALLSYMS=y` is already set, needed for `initcall_blacklist`

Off:
- `TRUSTONIC_TEE_SUPPORT`, `MTK_PROT_MEM_SUPPORT`, `MTK_SECURE_MEM_SUPPORT`,
  `MTK_TRUSTED_MEMORY_SUBSYSTEM`, `MTK_GZ_KREE`, `MTK_SSMR`,
  `MTK_ENABLE_GENIEZONE`, `MTK_CAM_GENIEZONE_SUPPORT`, `MTK_TEE_GP_SUPPORT`
- `VIDEO_MEDIATEK_VCU`, `VIDEO_MEDIATEK_VCODEC`

Build with `O=out` and the host cross compiler. The first build compiles
everything; after that only changed files rebuild, which matters when you are
iterating in two minute increments.

## Boot image

```
mkbootimg --header_version 2 --os_version 11.0.0 --os_patch_level 2022-09 \
  --kernel out/arch/arm64/boot/Image.gz --ramdisk $CHROOT/boot/initramfs \
  --dtb dto.dtb --pagesize 2048 --base 0 --kernel_offset 0x40080000 \
  --ramdisk_offset 0x47c80000 --second_offset 0 --tags_offset 0x4bc80000 \
  --dtb_offset 0x4bc80000 \
  --cmdline "bootopt=64S3,32N2,64N2 buildvariant=user" --output boot.img
```

Output is about 24.35 MB. The `--cmdline` value is mostly cosmetic, see below.

### DTB rules

LK wants the dtb section in MediaTek's DTO container:

| offset | meaning |
|---|---|
| 0x00 | magic `0xd7b7ab1e` |
| 0x04 | total size, `0x40 + len(fdt)` |
| 0x20 | FDT size |
| 0x24 | 0x40, start of the FDT |

A raw FDT in that slot makes the phone bootloop.

`/chosen/bootargs` in the FDT overrides the boot image cmdline. Compose it from
the vendor string plus the pmOS UUIDs:

```
console=tty0 vmalloc=400M firmware_class.path=/vendor/firmware loop.max_part=7 \
bootopt=64S3,32N2,64N2 buildvariant=user \
pmos_boot_uuid=... pmos_root_uuid=... pmos_rootfsopts=defaults
```

Drop `slub_debug`, `page_owner` and friends from the vendor cmdline. They fill
the printk ring before the interesting part of boot.

After power on, LK appends its own vendor cmdline (`root=/dev/ram`,
`ramoops.mem_address=...`, `androidboot.*`) to the DTB bootargs. The kernel
sees both.

## initramfs

Four modifications in `usr/share/initramfs/`:

`init.sh`
- background loop POSTing `/pmOS_init.log` to `http://172.16.42.2:8000/log`
  every five seconds
- after `setup_log`, before `jump_init_2nd`. Anything placed after
  `jump_init_2nd` never runs because `init_2nd.sh` takes over.

`init_functions.sh`
- `check_filesystem()` returns immediately. `e2fsck -p` on the 50 GB ext4 takes
  longer than the 32 second hardware watchdog, so every boot died inside fsck
  and the filesystem never came back clean.

`init_2nd.sh`
- pre-mounts proc/sys/dev into `/sysroot`
- streams `/dev/kmsg` to the host (port 9998)
- writes `/tmp/pmos_minboot.sh` and execs it instead of `switch_root`

`pmos_minboot.sh` (see `scripts/minboot.sh`) mounts `/dev/mmcblk0p45` at
`/sysroot`, mounts the pseudo filesystems, generates host keys if missing,
writes sudoers and `resolv.conf`, sets the default route, starts
`chroot /sysroot /usr/sbin/sshd.pam -D`, then keeps PID 1 alive with a loop
that also re-asserts the USB address and checks swap.

## Logging over the cable

The two channels that work:

1. `/dev/kmsg` piped into a TCP connection to the host at boot. Read it with
   `scripts/kmsgrecv.py`, which accepts several streams.
2. initramfs log POST. Run an HTTP server on `172.16.42.2:8000` that writes the
   POST body to a file.

`expdb` is a trap. LK writes it at power on from the previous boot's ring, so a
dump taken after flashing is one boot behind, and BROM runs before LK. The
partition also holds several old logs and the ring wraps.

## Failure table

| symptom | cause | fix |
|---|---|---|
| boot loops every 32 s, `[RGU-ATF] HW_WDT` | DRCC driver spams rejected SMC `0xC200030B`, 512 KB printk ring fills | `mtk_drcc_log2RamConsole()` returns immediately |
| hang right after "Auto-repair and check 'ext' filesystem", reset at 32 s | e2fsck on 50 GB takes longer than the watchdog | skip `check_filesystem()` |
| milestone never prints | tree prints `Freeing unused memory:`, not `Freeing unused kernel memory` | grep the right string |
| `systemd[1]: Freezing execution` at 4.8 s | systemd 258+ needs kernel 5.4, cgroup v1 removed | do not run systemd |
| `ssh: Connection refused` | you are talking to the initramfs, not the rootfs | check for `pmosmark` in the live kmsg stream |
| `apk ... UNTRUSTED signature` | `/etc/apk/keys` empty in the image | copy keys from `/usr/share/apk/keys` |
| ncurses "cannot initialize terminal type" | missing terminfo entry for the client's terminal | `tic -x` the entry from the host |

## Device quirks

- `load average` sits near 30 while the CPU is 98% idle. Vendor threads sit in
  D state on PMIC and sensor I2C. Ignore it.
- `voltage_now` is mV, `current_now` is mA, `temp` is 0.1 C, `charge_*` is mAh.
  Not the usual units.
- The RNDIS netdev is `rndis0`, not `usb0`.
- `/usr/sbin/sshd.pam` is the server binary. `/usr/sbin/sshd` does not exist.
- No WiFi: `drivers/misc/mediatek/connectivity/{wmt_drv,wmt_chrdev_wifi,wlan_drv_gen4m}`
  are empty in the vendor drop, and the kernel has no USB host controller, so a
  dongle cannot work either.
