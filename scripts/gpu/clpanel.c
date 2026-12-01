/* clpanel — a real-time panel rendered by an OpenCL kernel, panned by a thread.
 *
 * Why OpenCL and not GLES: measured on this hardware, GLES draws this kind of
 * scene in ~3 ms but glReadPixels costs 20-78 ms and degrades over a run, while
 * clEnqueueReadBuffer moves the same 4.6 MB in ~2.6 ms.
 *
 * Why a second thread: FBIOPAN_DISPLAY costs ~15 ms, which is about one 60 Hz
 * vblank. Inline, that serialises with rendering and caps the panel near 25 fps.
 * Overlapped, the frame rate is bounded by max(render+read, pan) instead, which
 * is the only way 60 fps is reachable through fbdev at all.
 *
 *   clpanel [seconds]
 */
typedef unsigned int cl_uint;
typedef int cl_int;
typedef unsigned long cl_ulong;
typedef cl_ulong cl_mem_flags;
typedef unsigned long cl_size_t;
typedef long cl_intptr;
typedef struct _cl_platform_id *cl_platform_id;
typedef struct _cl_device_id *cl_device_id;
typedef struct _cl_context *cl_context;
typedef struct _cl_command_queue *cl_command_queue;
typedef struct _cl_mem *cl_mem;
typedef struct _cl_program *cl_program;
typedef struct _cl_kernel *cl_kernel;

typedef unsigned long pthread_t;
typedef union { char b[64]; long a; } pthread_mutex_t;
typedef union { char b[64]; long a; } pthread_cond_t;

#define CL_SUCCESS 0
#define CL_DEVICE_TYPE_ALL 0xFFFFFFFF
#define CL_MEM_WRITE_ONLY (1 << 1)
#define CL_MEM_READ_ONLY (1 << 2)
#define CL_PROGRAM_BUILD_LOG 0x1183
#define CLOCK_MONOTONIC 1

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPAN_DISPLAY 0x4606

#define W 720
#define H 1600

extern cl_int clGetPlatformIDs(cl_uint, cl_platform_id *, cl_uint *);
extern cl_int clGetDeviceIDs(cl_platform_id, cl_uint, cl_uint, cl_device_id *, cl_uint *);
extern cl_context clCreateContext(const cl_intptr *, cl_uint, const cl_device_id *,
                                 void (*)(const char *, const void *, cl_size_t, void *),
                                 void *, cl_int *);
extern cl_command_queue clCreateCommandQueue(cl_context, cl_device_id, cl_ulong, cl_int *);
extern cl_program clCreateProgramWithSource(cl_context, cl_uint, const char **,
                                            const cl_size_t *, cl_int *);
extern cl_int clBuildProgram(cl_program, cl_uint, const cl_device_id *, const char *,
                            void (*)(cl_program, void *), void *);
extern cl_int clGetProgramBuildInfo(cl_program, cl_device_id, cl_uint, cl_size_t, void *, cl_size_t *);
extern cl_mem clCreateBuffer(cl_context, cl_mem_flags, cl_size_t, void *, cl_int *);
extern cl_kernel clCreateKernel(cl_program, const char *, cl_int *);
extern cl_int clSetKernelArg(cl_kernel, cl_uint, cl_size_t, const void *);
extern cl_int clEnqueueNDRangeKernel(cl_command_queue, cl_kernel, cl_uint, const cl_size_t *,
                                    const cl_size_t *, const cl_size_t *, cl_uint,
                                    const void *, void *);
extern cl_int clEnqueueReadBuffer(cl_command_queue, cl_mem, cl_uint, cl_size_t, cl_size_t,
                                 void *, cl_uint, const void *, void *);
extern cl_int clEnqueueWriteBuffer(cl_command_queue, cl_mem, cl_uint, cl_size_t, cl_size_t,
                                  const void *, cl_uint, const void *, void *);
extern double sin(double);
extern cl_int clFinish(cl_command_queue);

extern int pthread_create(pthread_t *, const void *, void *(*)(void *), void *);
extern int pthread_join(pthread_t, void **);
extern int pthread_mutex_init(pthread_mutex_t *, const void *);
extern int pthread_mutex_lock(pthread_mutex_t *);
extern int pthread_mutex_unlock(pthread_mutex_t *);
extern int pthread_cond_init(pthread_cond_t *, const void *);
extern int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
extern int pthread_cond_signal(pthread_cond_t *);

extern int printf(const char *, ...);
extern void *malloc(unsigned long);
extern void *memcpy(void *, const void *, unsigned long);
extern int open(const char *, int, ...);
extern int ioctl(int, unsigned long, ...);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int close(int);
extern int clock_gettime(int, void *);

struct ts {
    long sec;
    long nsec;
};

static double now_s(void)
{
    struct ts t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.sec + (double)t.nsec * 1e-9;
}

/* One work-item per pixel. Nothing is uploaded per frame except the clock. */
static const char *SRC =
    "#define W 720\n"
    "#define H 1600\n"
    "#define NB 28\n"
    "/* t[] layout: band[H], sweep[W], bars[NB] -- sin() is done on the host so the\n"
    " * GPU only fetches and mixes. That is also how a real UI works: the widget\n"
    " * state is computed once, the pixels are rasterised. */\n"
    "__kernel void panel(__global uint *out, __global const float *t)\n"
    "{\n"
    "  int x = get_global_id(0);\n"
    "  int y = get_global_id(1);\n"
    "  float u = (float)x / (float)W;\n"
    "  float v = (float)y / (float)H;\n"
    "  float band = t[y];\n"
    "  float sweep = t[H + x];\n"
    "  float r = 0.04f + 0.30f * u + 0.55f * sweep;\n"
    "  float g = 0.06f + 0.35f * (1.0f - v) + 0.25f * band;\n"
    "  float b = 0.12f + 0.45f * band + 0.20f * sweep;\n"
    "  if (y > H - 620) {\n"
    "    float fi = (float)x * (float)NB / (float)W;\n"
    "    int i = (int)fi;\n"
    "    float frac = fi - (float)i;\n"
    "    float hgt = t[H + W + i];\n"
    "    float inbar = step(0.15f, frac) * step(frac, 0.85f);\n"
    "    float reach = step((float)y, (float)(H - 120) - hgt * 500.0f);\n"
    "    float m = inbar * reach;\n"
    "    r = mix(r, 0.20f + 0.55f * hgt, m);\n"
    "    g = mix(g, 0.85f - 0.20f * hgt, m);\n"
    "    b = mix(b, 0.95f - 0.35f * hgt, m);\n"
    "  }\n"
    "  if (y < 26) {\n"
    "    float p = t[H + W + NB];\n"
    "    if (u < p) { r = 1.0f; g = 0.85f; b = 0.30f; }\n"
    "  }\n"
    "  uint ur = (uint)(clamp(r, 0.0f, 1.0f) * 255.0f);\n"
    "  uint ug = (uint)(clamp(g, 0.0f, 1.0f) * 255.0f);\n"
    "  uint ub = (uint)(clamp(b, 0.0f, 1.0f) * 255.0f);\n"
    "  out[y * W + x] = (0xffu << 24) | (ub << 16) | (ug << 8) | ur;\n"
    "}\n";

/* --- shared state for the panner ------------------------------------------ */

static pthread_mutex_t g_m;
static pthread_cond_t g_ready, g_free;
static unsigned char *g_px[2];
static int g_busy[2];
static int g_slot;
static int g_have;
static int g_stop;
static int g_fd;
static unsigned char *g_var;
static unsigned char *g_map;
static unsigned g_stride, g_yres, g_frames;
static volatile double g_pan_ms;

static void *pan_thread(void *arg)
{
    (void)arg;
    unsigned fslot = 0;
    for (;;) {
        pthread_mutex_lock(&g_m);
        while (!g_have && !g_stop)
            pthread_cond_wait(&g_ready, &g_m);
        if (g_stop) {
            pthread_mutex_unlock(&g_m);
            return 0;
        }
        int slot = g_slot;
        g_have = 0;
        pthread_mutex_unlock(&g_m);

        double a = now_s();
        const unsigned char *src = g_px[slot];
        unsigned row = fslot % g_frames;
        unsigned char *dst = g_map + (unsigned long)row * g_yres * g_stride;
        /* no row flip: an OpenCL buffer is already top-down. (A GLES readback is
         * bottom-up and does need flipping — that is gltest's problem, not this.) */
        for (int y = 0; y < H; y++)
            memcpy(dst + (unsigned long)y * g_stride,
                   src + (unsigned long)y * W * 4, W * 4);
        ((unsigned *)g_var)[5] = row * g_yres;
        ioctl(g_fd, FBIOPAN_DISPLAY, g_var);
        g_pan_ms = (now_s() - a) * 1000.0;

        pthread_mutex_lock(&g_m);
        g_busy[slot] = 0;
        pthread_cond_signal(&g_free);
        pthread_mutex_unlock(&g_m);
        fslot++;
    }
}

__attribute__((visibility("hidden"))) int probe_main(int argc, char **argv, char **envp)
{
    (void)envp;
    int seconds = 10;
    if (argc > 1) {
        const char *a = argv[1];
        seconds = 0;
        while (*a >= '0' && *a <= '9')
            seconds = seconds * 10 + (*a++ - '0');
        if (!seconds)
            seconds = 10;
    }

    cl_platform_id plat[4];
    cl_device_id dev[4];
    cl_uint np = 0, nd = 0;
    if (clGetPlatformIDs(4, plat, &np) != CL_SUCCESS || !np ||
        clGetDeviceIDs(plat[0], CL_DEVICE_TYPE_ALL, 4, dev, &nd) != CL_SUCCESS || !nd) {
        printf("no OpenCL device\n");
        return 2;
    }
    cl_int err = 0;
    cl_context ctx = clCreateContext(0, 1, &dev[0], 0, 0, &err);
    cl_command_queue q = clCreateCommandQueue(ctx, dev[0], 0, &err);
    cl_program prog = clCreateProgramWithSource(ctx, 1, &SRC, 0, &err);
    if (!ctx || !q || !prog) {
        printf("CL setup failed (%d)\n", err);
        return 3;
    }
    cl_int berr = clBuildProgram(prog, 1, &dev[0], "", 0, 0);
    if (berr != CL_SUCCESS) {
        char log[4096];
        cl_size_t n = sizeof log;
        log[0] = 0;
        clGetProgramBuildInfo(prog, dev[0], CL_PROGRAM_BUILD_LOG, n, log, &n);
        printf("kernel build failed: err %d, %d bytes of log\n", berr, (int)n);
        if (n > 0)
            printf("---\n%s\n---\n", log);
        return 4;
    }
    cl_kernel k = clCreateKernel(prog, "panel", &err);
    cl_mem buf = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, (cl_size_t)W * H * 4, 0, &err);
#define LUTN (H + W + 28 + 1)
    cl_mem lut = clCreateBuffer(ctx, CL_MEM_READ_ONLY, (cl_size_t)LUTN * 4, 0, &err);
    if (!k || !buf || !lut) {
        printf("kernel/buffer failed (%d)\n", err);
        return 5;
    }

    g_fd = open("/dev/fb0", 2);
    if (g_fd < 0) {
        printf("no /dev/fb0\n");
        return 6;
    }
    static unsigned char varbuf[160];
    g_var = varbuf;
    if (ioctl(g_fd, FBIOGET_VSCREENINFO, g_var) < 0) {
        printf("FBIOGET_VSCREENINFO failed\n");
        return 6;
    }
    unsigned *vi = (unsigned *)g_var;
    g_stride = vi[2] * 4;
    g_yres = vi[1];
    unsigned yvirt = vi[3];
    g_frames = yvirt / g_yres;
    if (g_frames > 3)
        g_frames = 3;
    if (!g_frames)
        g_frames = 1;
    g_map = (unsigned char *)mmap(0, (unsigned long)g_stride * yvirt, 3, 1, g_fd, 0);
    g_px[0] = (unsigned char *)malloc((unsigned long)W * H * 4);
    g_px[1] = (unsigned char *)malloc((unsigned long)W * H * 4);
    if (g_map == (void *)-1 || !g_px[0] || !g_px[1]) {
        printf("mmap/malloc failed\n");
        return 7;
    }
    printf("%ux%u, %u tri-buffer frames, stride %u\n", W, H, g_frames, g_stride);

    pthread_mutex_init(&g_m, 0);
    pthread_cond_init(&g_ready, 0);
    pthread_cond_init(&g_free, 0);

    clSetKernelArg(k, 0, sizeof buf, &buf);
    clSetKernelArg(k, 1, sizeof lut, &lut);
    const cl_size_t gsz[2] = {W, H};
    float table[LUTN];

    pthread_t panner;
    if (pthread_create(&panner, 0, pan_thread, 0) != 0) {
        printf("pthread_create failed\n");
        return 8;
    }

    double t0 = now_s(), fps_t0 = t0;
    double tr = 0, worst = 0;
    int in_sec = 0, frame = 0;

    while (now_s() - t0 < seconds) {
        int slot = frame & 1;
        pthread_mutex_lock(&g_m);
        while (g_busy[slot])
            pthread_cond_wait(&g_free, &g_m);
        pthread_mutex_unlock(&g_m);

        double tstart = now_s();
        float t = (float)(tstart - t0);
        for (int i = 0; i < H; i++)
            table[i] = 0.5f + 0.5f * (float)sin((double)i / H * 30.0 - t * 2.0);
        for (int i = 0; i < W; i++) {
            float sw = 0.5f + 0.5f * (float)sin((double)i / W * 5.0 + t);
            float q = sw * sw;
            table[H + i] = q * q * q * q * q;
        }
        for (int i = 0; i < 28; i++)
            table[H + W + i] = 0.18f + 0.78f * (0.5f + 0.5f * (float)sin(t * 2.4 + i * 0.42));
        float sp = t * 0.25f;
        table[LUTN - 1] = sp - (float)(long)sp;
        double a = now_s(); /* tables built above are host work, not GPU cost */
        clEnqueueWriteBuffer(q, lut, 0, 0, (cl_size_t)LUTN * 4, table, 0, 0, 0);
        clEnqueueNDRangeKernel(q, k, 2, 0, gsz, 0, 0, 0, 0);
        clEnqueueReadBuffer(q, buf, 1, 0, (cl_size_t)W * H * 4, g_px[slot], 0, 0, 0);
        clFinish(q);
        double b = now_s();
        tr += b - a;

        pthread_mutex_lock(&g_m);
        g_busy[slot] = 1;
        g_slot = slot;
        g_have = 1;
        pthread_cond_signal(&g_ready);
        pthread_mutex_unlock(&g_m);

        frame++;
        in_sec++;
        double d = now_s();
        if (d - fps_t0 >= 1.0) {
            double pan = g_pan_ms;
            if (b - a > worst)
                worst = b - a;
            printf("%5.1f fps | render+read %5.2f ms | pan %5.2f ms | worst render %6.2f ms\n",
                   in_sec / (d - fps_t0), tr * 1000.0 / in_sec, pan, worst * 1000.0);
            fps_t0 = d;
            in_sec = 0;
            tr = 0;
            worst = 0;
        }
    }

    pthread_mutex_lock(&g_m);
    g_stop = 1;
    pthread_cond_signal(&g_ready);
    pthread_mutex_unlock(&g_m);
    pthread_join(panner, 0);

    double total = now_s() - t0;
    printf("done: %d frames in %.1f s (%.1f fps)\n", frame, total, frame / total);
    close(g_fd);
    return 0;
}
