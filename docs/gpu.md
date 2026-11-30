# GPU on the RMX2193

The Mali-G52 MC2 works. Not through a ported driver — through the phone's own
Android userspace, running in a chroot, against the vendor kernel driver that
was already there.

```
root on lupine ~ ❯ /opt/android/run.sh
platform   ARM Platform
           OpenCL 2.1 v1.r26p0-01eac0.035aefc9426b37ec2259de8e3dc4e984
  device                 Mali-G52 MC2 r1p0
  compute units          2
  max work-group         384
  global memory          3704 MB (shared with the CPU)
  extensions             cl_khr_fp16 cl_khr_subgroups cl_arm_integer_dot_product_int8 …
  driver state           gpu/cljs0/cljs1=0/0/0, frequency index=0 power(0:off, 1:0n):0
```

Status: **compute works, rendering does not.** OpenCL kernels compile and run on
the GPU. There is no EGL surface and no Vulkan, and nothing is on screen yet.

## The kernel side was never the problem

Everything below is already in the 4.14 vendor tree and working:

```
/dev/mali0                          misc device, mode 666
mali_kbase                          r26p0-01eac0 (UK version 11.27)
ged, mtk_gpu_bw                     MediaTek GPU DVFS / bandwidth
/proc/mali/{frequency,utilization,memory_usage}
/proc/gpufreq/gpufreq_opp_freq      pin an OPP, or 0 to hand back to DVFS
mali@13040000, mfg_cfg@13000000     devicetree
```

`dmesg` prints `gpu_dram_info 850Mhz(gpu) … vcore opp 3 … 650000(uv)`, so clocks,
regulators and the mfg power domain all work. What was missing was userspace, and
`CONFIG_DRM is not set` — there is no DRM stack at all.

## Three ways to get userspace, and why this one

| route | what it costs | why not |
|---|---|---|
| panfrost (Mesa) | backport a DRM driver into a tree with no DRM | `drm_gem_shmem_helper` and the `reservation_object → dma_resv` rename both landed in 5.2. You would down-port modern DRM core to 4.14 *first*, then write the MTK glue, then still have no display path |
| Arm glibc DDK in a chroot | matching `r26p0` userspace, glibc build | account-gated download; the public Mali-G52 blobs are `r13p0` (Rockchip, OrangePi) and kbase rejects them. No public `r26p0` glibc build exists |
| the phone's own Android userspace in a chroot | 20 MB tarball, no kernel change | needs bionic, and one loader is broken — both solved below |

The clincher for the third: the userspace *must* match the kernel's UK version,
and the only guaranteed-matching pair is the one inside this phone. Version
mismatch is not a warning, it is `EINVAL` at `open("/dev/mali0")`.

## What the chroot contains

Built from the `super` dump, 48 MB unpacked, 63 libraries:

```
/system/bin/linker64      bionic linker, out of com.android.runtime.apex
/system/bin/cltest        our probe, built with the cross compiler
/system/lib64/            49 libs + the ICD symlink: bionic (from the APEX) + framework
/vendor/lib64/            14 libs: libGLES_mali.so + MTK's libged/libgpud/libgpu_aux
/run.sh                   binds dev/proc/sys, chroots, tears down on exit
```

## Four traps, and the error each one gives you

**1. `libc.so` is a symlink into an APEX.** Android 10 moved the bionic runtime
into `com.android.runtime.apex`; the files in `/system/lib64` are symlinks into
it, and recursive extraction does not preserve or follow them.

```
linker: CANNOT LINK EXECUTABLE "/system/bin/cltest": library "libc.so" not found
```

Fix: unpack the APEX payload (`unzip` the `.apex`, `debugfs` the
`apex_payload.img`) and put its libs in `/system/lib64` for real. Also delete
`/system/lib64/bootstrap` from the staging tree — it holds stale pre-APEX copies
and a careless prune will ship those instead, silently.

**2. `__libc_init` dereferences its fourth argument.** There is no NDK and no crt
on the device, so `start.S` calls bionic's exported `__libc_init` directly. Its
disassembly starts `ldr x1, [x3, #16]` — pass NULL and you get:

```
libc: Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x10
```

Fix: pass a zeroed structors block, not `xzr`. Zero means "no preinit/init/fini
arrays", which is true for a C program.

**3. MediaTek's `libOpenCL.so` cannot find its own driver.** It is a stock
Khronos ICD loader (`khrIcd*` symbols) and there is no
`/vendor/etc/OpenCL/vendors/*.icd` in this image; it ignores
`OPENCL_VENDOR_PATH`.

```
FAIL clGetPlatformIDs -> -1001, 0 platforms
```

`-1001` is `CL_PLATFORM_NOT_FOUND_KHR`. Fix: don't use it. `libGLES_mali.so`
exports the whole CL 2.1 API itself, so link straight at it. `cltest loader` and
`cltest vendor` demonstrate both halves of this.

**4. A `DT_NEEDED` on the main executable only searches the system namespace.**
`dlopen("libGLES_mali.so")` from inside a vendor library works, because that
library lives in the vendor namespace. Linking our own binary against it does
not:

```
linker: CANNOT LINK EXECUTABLE "/system/bin/cltest": library "libGLES_mali.so" not found
```

Fix: `ln -s /vendor/lib64/egl/libGLES_mali.so /system/lib64/libGLES_mali.so`.
There is no `ld.config.txt` here, so that symlink is load-bearing — `build.sh`
creates it.

## Build, install, run

```
# laptop: super.img is the raw dump mtkclient made before the port (7.2 GB)
cd scripts/gpu
SUPER=/home/gaurish/super.img ./build.sh          # ~9 s, writes android-chroot.tar.gz

scp android-chroot.tar.gz lupine:/tmp/
ssh lupine 'sh /tmp/install.sh /tmp/android-chroot.tar.gz'   # unpacks to /opt/android

/opt/android/run.sh                    # device info
/opt/android/run.sh /system/bin/cltest test      # compile + run a kernel, verify
```

`install.sh` replaces `/opt/android` wholesale. To remove everything:

```
umount /opt/android/dev /opt/android/proc /opt/android/sys; rm -rf /opt/android
```

## What works, and what does not

Works: OpenCL 2.1 compute, fp16, subgroups, int8 dot product, 3.7 GB of shared
memory, `cl_khr_import_memory_dma_buf`/`dma_buf` for later buffer sharing.

Does not work: anything needing binder services — no gralloc allocator, no
`libui`, so no windowed EGL surface. No Vulkan ICD in this vendor image at all.
The GPU shares DRAM with the CPU, so it does not add bandwidth, only compute.

## Operating notes

- `/dev/mali0` is mode 666 and kbase has no watchdog here. A wedged GPU can hang
  the box. `panic_on_oops=1` with `panic=1` means an oops reboots in one second;
  a true deadlock needs 10 s on the power button.
- `CL_DEVICE_MAX_CLOCK_FREQUENCY` reports **5 MHz**. It is nonsense. Trust
  `/proc/mali/utilization` and `/proc/gpufreq/gpufreq_opp_freq`.
- The DVFS index in `/proc/mali/utilization` moves when the GPU actually powers
  up for a job, which makes it a decent "did it really run on the GPU" check.
- The chroot binds `/dev`, `/proc` and `/sys`; `run.sh` unmounts them on exit
  including on Ctrl-C, so a stale mount should never survive a run.

## Next

- pixels: GLES into a pbuffer, `glReadPixels`, blit into `/dev/fb0` (the `mtkfb`
  path in `docs/display.md`). No gralloc needed for a pbuffer.
- numbers: bandwidth and GFLOPs, so the tok/s question stops being an estimate.
