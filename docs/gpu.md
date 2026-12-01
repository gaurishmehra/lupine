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

Status: **compute and offscreen rendering both work.** OpenCL kernels compile and
run, and GLES 3.2 renders into an EGL pbuffer whose pixels land on the panel via
`/dev/fb0`. No Vulkan: this phone's images contain no Vulkan driver at all (see
below). No windowed EGL surface either — no gralloc, no binder.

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
/system/bin/cltest        OpenCL probe, built with the cross compiler
/system/bin/gltest        GLES renderer: pbuffer -> glReadPixels -> /dev/fb0
/system/bin/gpanel        timed GLES frame loop (draw/read/copy/pan breakdown)
/system/bin/clpanel       OpenCL renderer + threaded pan, 60 fps
/system/bin/clfbtest      the clImportMemoryARM zero-copy experiment
/system/bin/rdtest        compares the four ways of getting pixels back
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

## Pixels: pbuffer, readback, blit

`gltest` renders a full-screen triangle with a gradient shader (GLES 3.2), reads
it back with `glReadPixels`, and copies it into `/dev/fb0` before panning.
A pbuffer allocates its own memory inside the blob, so it needs neither gralloc
nor a window system — the same trick that made OpenCL work applies to graphics.

```
root on lupine ~ ❯ /opt/android/run.sh /system/bin/gltest
EGL 1.4  EGL_KHR_surfaceless_context EGL_EXT_image_dma_buf_import …
GL_VENDOR   ARM
GL_RENDERER Mali-G52 MC2
GL_VERSION  OpenGL ES 3.2 v1.r26p0-01eac0.035aefc9426b37ec2259de8e3dc4e984
shaders compiled, triangle drawn
readback: 1100/1125 sampled bytes non-zero, corner rgba 0 0 129 255
fb: 720x1600 virtual 736x4800 stride 2944
blitted to /dev/fb0
```

Two things carry over from `docs/display.md`: the stride is 2944 for a 720 pixel
line (not 2880), and nothing appears until `FBIOPAN_DISPLAY`. `yoffset` sits at
byte 20 of `fb_var_screeninfo`; `xres_virtual` and `yres_virtual` are the first
four `u32`s. GL reads bottom-up, so the blit flips rows.

Verifying it is worth the two minutes: `dd if=/dev/fb0 bs=2944 count=1600` gives
the visible frame (yoffset is 0), and cropping each row to 2880 bytes turns it
into a 720x1600 RGBA image. That is how the gradient below was confirmed as
GPU output and not a stale framebuffer.

`gltest plain` blits one solid colour instead, for bring-up. After either, the
dashboard comes back with `kill -USR1 $(pgrep -f fbstatus)`.

## Frame rate: what the panel actually does

The panel is 720x1600 through fbdev, so every design has to hand pixels to
`/dev/fb0` and then pan. Measured on this box, stage by stage:

| | Pillow (today) | GLES straight loop | OpenCL + threaded pan |
|---|---|---|---|
| draw | 40.2 ms | 3.4 ms | in kernel |
| readback to CPU | — | 14.1-78 ms | 2.6-7.4 ms |
| copy into the fb | 1.3 ms | 6.5-9.2 ms | included above |
| pan | 16.9 ms | 7.6-25 ms | 16.76 ms |
| **frame rate** | ~17 fps ceiling | 13-16 fps | **59.6 fps** |

Four things were measured rather than assumed:

- **`glReadPixels` is the wrong tool.** 14.1 ms for 4.6 MB on a cleared pbuffer,
  and it degrades to 20-78 ms when the GPU actually drew something.
  `clEnqueueReadBuffer` moves the same payload in **2.6 ms**. A pixel-pack buffer
  is worse still (33.9 ms), because mapping it stalls.
- **Zero-copy is not available.** `clImportMemoryARM` exists and is exported, but
  rejects the `/dev/fb0` mapping with `-6` (`CL_OUT_OF_HOST_MEMORY`) — the driver
  will not pin framebuffer memory, so the frame must cross to the CPU.
- **`/proc/mali/always_on=1` changes nothing.** Waking the GPU between frames is
  not what costs time.
- **The 16.76 ms pan is a metronome, not an overhead.** It is one 60 Hz vblank.
  Once the render stage fits underneath it, the pan paces the loop for free.

Two corollaries worth keeping:

- Only one process may own the panel. With a stray `fbstatus` also drawing, the
  same pipeline measures 43 fps instead of 60 — I lost an hour to that.
- The render stage has to be *overlapped* with the pan, not faster than it. In
  one thread the loop serialises and caps near 25 fps; with a panner thread it
  sits at `max(render, pan)`.

So `clpanel` is 60 fps: an OpenCL kernel writes the frame (tables for the
sinusoids are computed on the host, so the kernel only fetches and mixes), the
main thread reads it back, a second thread copies into the next tri-buffer frame
and pans. Timings from a 5 s run:

```
59.6 fps | render+read  7.49 ms | pan 16.73 ms | worst render 7.46 ms
```

Two honest limits. It is a procedural demo, not the dashboard: text needs a glyph
atlas and widget layout, which is the real work if the status panel is ever to be
GPU-rendered. And without a DRM/KMS driver the GPU can never scan out itself, so
the readback plus the pan stay in the path forever — this is the ceiling, not a
step towards one.

## Vulkan: not there, and not worth chasing

The vendor image has exactly one thing named vulkan:

```
/vendor/lib64/hw/vulkan.mt6768.so -> /vendor/lib64/egl/libGLES_mali.so
```

That symlink is what Android's `hw_get_module("vulkan")` would load, but
`libGLES_mali.so` exports no Vulkan ICD entry points — no
`vk_icdGetInstanceProcAddr`, no `vkGetInstanceProcAddr`, no `vkCreateInstance`.
Scanning all 488 vendor libraries for those symbols finds nothing. The four `vk*`
symbols the blob does export are swapchain helpers
(`vkGetSwapchainGrallocUsageANDROID`, `vkAcquireImageANDROID`, …), the kind an app
links against to talk to a driver that is not here.

So this is not the OpenCL situation, where the driver was present and only the
loader was broken. There is no driver. Getting one means finding a Mali Bifrost
DDK build matching kbase r26p0 (UK 11.27) that includes Vulkan — a narrower
artifact than the GLES one, and absent from both `super` partitions. Even then it
would be Vulkan 1.1, which is below what `ggml-vulkan` assumes, and the consumer
would have to be a bionic binary.

Verdict: Vulkan buys nothing here. GLES 3.2 already draws, and OpenCL 2.1 already
does compute with int8 dot product. The path to Vulkan is a search for a blob
that does not appear to exist publicly, not a day of plumbing.

## What works, and what does not

Works: OpenCL 2.1 compute, GLES 3.2 rendering into pbuffers, fp16, subgroups,
int8 dot product, 3.7 GB of shared memory,
`cl_khr_import_memory_dma_buf`/`dma_buf` for later buffer sharing.

Does not work: anything needing binder services — no gralloc allocator, no
`libui`, so no windowed EGL surface and nothing can import an Android hardware
buffer. No Vulkan driver exists in these images. The GPU shares DRAM with the
CPU, so it adds compute, not bandwidth.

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

- numbers: bandwidth and GFLOPs, so the tok/s question stops being an estimate.
- a compositor-shaped thing: at 720x1600 the blit is 4.6 MB per frame, which is
  fine at 30 fps and leaves the CPU free for everything else.
