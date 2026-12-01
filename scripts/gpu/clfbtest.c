/* clfbtest — can the GPU write straight into the framebuffer?
 *
 * The measured cost of a GPU-rendered frame is dominated by glReadPixels pulling
 * 4.6 MB back to the CPU, not by drawing it. If cl_arm_import_memory_host accepts
 * the /dev/fb0 mapping, the GPU can write into the scanout buffer directly and
 * the whole readback + memcpy disappears, leaving only the pan.
 *
 * Times N iterations of kernel + pan and reports ms per frame, which is the
 * number that decides whether 60 fps is reachable at all.
 *
 *   clfbtest [frames]
 */
typedef unsigned int cl_uint;
typedef int cl_int;
typedef unsigned long cl_ulong;
typedef cl_ulong cl_bitfield;
typedef cl_bitfield cl_mem_flags;
typedef cl_uint cl_bool;
typedef unsigned long cl_size_t;
typedef long cl_intptr;

typedef struct _cl_platform_id *cl_platform_id;
typedef struct _cl_device_id *cl_device_id;
typedef struct _cl_context *cl_context;
typedef struct _cl_command_queue *cl_command_queue;
typedef struct _cl_mem *cl_mem;
typedef struct _cl_program *cl_program;
typedef struct _cl_kernel *cl_kernel;

#define CL_SUCCESS 0
#define CL_DEVICE_TYPE_ALL 0xFFFFFFFF
#define CL_MEM_READ_WRITE (1 << 0)
#define CL_MEM_WRITE_ONLY (1 << 1)
#define CL_PROGRAM_BUILD_LOG 0x1183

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
extern cl_kernel clCreateKernel(cl_program, const char *, cl_int *);
extern cl_int clSetKernelArg(cl_kernel, cl_uint, cl_size_t, const void *);
extern cl_int clEnqueueNDRangeKernel(cl_command_queue, cl_kernel, cl_uint, const cl_size_t *,
                                    const cl_size_t *, const cl_size_t *, cl_uint,
                                    const void *, void *);
extern cl_int clFinish(cl_command_queue);
extern void *clGetExtensionFunctionAddressForPlatform(cl_platform_id, const char *);
extern cl_int clReleaseMemObject(cl_mem);

extern int printf(const char *, ...);
extern int open(const char *, int, ...);
extern int ioctl(int, unsigned long, ...);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int close(int);
extern int clock_gettime(int, void *);

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPAN_DISPLAY 0x4606
#define CLOCK_MONOTONIC 1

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

/* one pixel per work-item: colour is a function of position and time */
static const char *SRC =
    "__kernel void panel(__global uint *fb, const uint stride, const uint w,\n"
    "                    const uint h, const float t)\n"
    "{\n"
    "  int x = get_global_id(0);\n"
    "  int y = get_global_id(1);\n"
    "  if (x >= w || y >= h) return;\n"
    "  float u = (float)x / (float)w;\n"
    "  float v = (float)y / (float)h;\n"
    "  float band = 0.5f + 0.5f * sin(v * 26.0f - t * 3.0f);\n"
    "  float sweep = pow(0.5f + 0.5f * sin(u * 6.0f + t), 8.0f);\n"
    "  uint r = (uint)(255.0f * (0.06f + 0.55f * u + 0.3f * sweep));\n"
    "  uint g = (uint)(255.0f * (0.08f + 0.45f * v + 0.25f * band));\n"
    "  uint b = (uint)(255.0f * (0.20f + 0.55f * band));\n"
    "  fb[y * stride + x] = (0xffu << 24) | (b << 16) | (g << 8) | r;\n"
    "}\n";

__attribute__((visibility("hidden"))) int probe_main(int argc, char **argv, char **envp)
{
    (void)envp;
    int frames = 60;
    if (argc > 1) {
        const char *a = argv[1];
        frames = 0;
        while (*a >= '0' && *a <= '9')
            frames = frames * 10 + (*a++ - '0');
        if (!frames)
            frames = 60;
    }

    cl_platform_id plat[4];
    cl_device_id dev[4];
    cl_uint np = 0, nd = 0;
    clGetPlatformIDs(4, plat, &np);
    clGetDeviceIDs(plat[0], CL_DEVICE_TYPE_ALL, 4, dev, &nd);
    if (!np || !nd) {
        printf("no OpenCL device\n");
        return 2;
    }
    cl_int err = 0;
    cl_context ctx = clCreateContext(0, 1, &dev[0], 0, 0, &err);
    cl_command_queue q = clCreateCommandQueue(ctx, dev[0], 0, &err);
    if (!ctx || !q) {
        printf("context/queue failed\n");
        return 3;
    }

    cl_program prog = clCreateProgramWithSource(ctx, 1, &SRC, 0, &err);
    if (clBuildProgram(prog, 1, &dev[0], "", 0, 0) != CL_SUCCESS) {
        char log[2048];
        cl_size_t n = sizeof log;
        clGetProgramBuildInfo(prog, dev[0], CL_PROGRAM_BUILD_LOG, n, log, &n);
        printf("build failed:\n%s\n", log);
        return 4;
    }
    cl_kernel k = clCreateKernel(prog, "panel", &err);
    if (!k) {
        printf("clCreateKernel %d\n", err);
        return 5;
    }

    int fd = open("/dev/fb0", 2);
    unsigned char var[160];
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, var) < 0) {
        printf("no /dev/fb0\n");
        return 6;
    }
    unsigned int *u = (unsigned int *)var;
    unsigned xres = u[0], yres = u[1], stride_px = u[2], yvirt = u[3];
    unsigned stride = stride_px * 4;
    unsigned char *map = mmap(0, (unsigned long)stride * yvirt, 3, 1, fd, 0);
    if (map == (void *)-1) {
        printf("mmap failed\n");
        return 7;
    }
    printf("fb %ux%u, %u rows virtual, stride %u bytes, one frame %u B\n",
           xres, yres, yvirt, stride, stride * yres);

    typedef cl_mem (*import_fn)(cl_context, cl_mem_flags, const void *, cl_size_t, void *, cl_int *);
    import_fn import = (import_fn)clGetExtensionFunctionAddressForPlatform(plat[0], "clImportMemoryARM");
    if (!import) {
        printf("clImportMemoryARM: not exported by this driver\n");
        return 8;
    }
    printf("clImportMemoryARM: present\n");

    cl_mem buf = import(ctx, CL_MEM_READ_WRITE, 0, stride * yres, map, &err);
    if (!buf || err != CL_SUCCESS) {
        printf("import of the framebuffer mapping FAILED (err %d)\n", err);
        return 9;
    }
    printf("import of the framebuffer mapping OK\n");

    clSetKernelArg(k, 0, sizeof buf, &buf);
    clSetKernelArg(k, 1, sizeof stride, &stride);
    clSetKernelArg(k, 2, sizeof xres, &xres);
    clSetKernelArg(k, 3, sizeof yres, &yres);

    cl_size_t gsz[2] = {xres, yres};
    float t = 0.f;
    double t_kernel = 0, t_pan = 0, t_all = 0;
    int ok = 1;

    for (int i = 0; i < frames; i++) {
        double a = now_s();
        t += 0.02f;
        clSetKernelArg(k, 4, sizeof t, &t);
        if (clEnqueueNDRangeKernel(q, k, 2, 0, gsz, 0, 0, 0, 0) != CL_SUCCESS) {
            printf("enqueue failed at frame %d\n", i);
            ok = 0;
            break;
        }
        clFinish(q);
        double b = now_s();
        t_kernel += b - a;

        u[5] = 0;
        ioctl(fd, FBIOPAN_DISPLAY, var);
        double c = now_s();
        t_pan += c - b;
        t_all += c - a;
    }
    if (ok) {
        printf("%d frames: kernel %.2f ms, pan %.2f ms, total %.2f ms -> %.1f fps\n",
               frames, t_kernel / frames * 1000, t_pan / frames * 1000,
               t_all / frames * 1000, frames / t_all);
    }
    clReleaseMemObject(buf);
    close(fd);
    return ok ? 0 : 10;
}
