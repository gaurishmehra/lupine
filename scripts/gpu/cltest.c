/* cltest — exercise the Mali-G52 through the vendor userspace on lupine.
 *
 * Runs inside the /opt/android chroot (built by scripts/gpu/build.sh) and links
 * directly against /vendor/lib64/egl/libGLES_mali.so. MediaTek's own
 * libOpenCL.so is a Khronos ICD loader that cannot enumerate its own vendor, so
 * nothing here goes through it unless you ask for mode "loader" to prove it.
 *
 *   cltest           device info (default)
 *   cltest test      compile and run a kernel, verify the result
 *   cltest loader    what libOpenCL.so does with the ICD (broken, -1001)
 *   cltest vendor    the raw clIcdGetPlatformIDsKHR handshake
 *
 * Freestanding bionic build: no NDK, no crt, see start.S.
 */
typedef unsigned int cl_uint;
typedef int cl_int;
typedef unsigned long cl_ulong;
typedef cl_ulong cl_bitfield;
typedef cl_bitfield cl_device_type;
typedef cl_bitfield cl_mem_flags;
typedef cl_bitfield cl_command_queue_properties;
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

#define CL_PLATFORM_NAME 0x0902
#define CL_PLATFORM_VERSION 0x0901
#define CL_PLATFORM_VENDOR 0x0903

#define CL_DEVICE_NAME 0x102B
#define CL_DEVICE_VENDOR 0x102C
#define CL_DEVICE_VERSION 0x102F
#define CL_DRIVER_VERSION 0x102D
#define CL_DEVICE_OPENCL_C_VERSION 0x103D
#define CL_DEVICE_MAX_COMPUTE_UNITS 0x1002
#define CL_DEVICE_MAX_CLOCK_FREQUENCY 0x100C
#define CL_DEVICE_MAX_WORK_GROUP_SIZE 0x1004
#define CL_DEVICE_GLOBAL_MEM_SIZE 0x101F
#define CL_DEVICE_EXTENSIONS 0x1030

#define CL_MEM_READ_WRITE (1 << 0)
#define CL_MEM_COPY_HOST_PTR (1 << 5)
#define CL_PROGRAM_BUILD_LOG 0x1183

#define RTLD_NOW 2

extern cl_int clGetPlatformIDs(cl_uint, cl_platform_id *, cl_uint *);
extern cl_int clGetPlatformInfo(cl_platform_id, cl_uint, cl_size_t, void *, cl_size_t *);
extern cl_int clGetDeviceIDs(cl_platform_id, cl_device_type, cl_uint, cl_device_id *, cl_uint *);
extern cl_int clGetDeviceInfo(cl_device_id, cl_uint, cl_size_t, void *, cl_size_t *);
extern cl_context clCreateContext(const cl_intptr *, cl_uint, const cl_device_id *,
                                 void (*)(const char *, const void *, cl_size_t, void *),
                                 void *, cl_int *);
extern cl_command_queue clCreateCommandQueue(cl_context, cl_device_id,
                                             cl_command_queue_properties, cl_int *);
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
extern cl_int clFinish(cl_command_queue);
extern cl_int clEnqueueReadBuffer(cl_command_queue, cl_mem, cl_bool, cl_size_t, cl_size_t,
                                 void *, cl_uint, const void *, void *);
extern cl_int clReleaseMemObject(cl_mem);
extern cl_int clReleaseKernel(cl_kernel);
extern cl_int clReleaseProgram(cl_program);
extern cl_int clReleaseCommandQueue(cl_command_queue);
extern cl_int clReleaseContext(cl_context);

extern int printf(const char *, ...);
extern int strcmp(const char *, const char *);
extern void *dlopen(const char *path, int mode);
extern char *dlerror(void);
extern void *dlsym(void *handle, const char *name);
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);

typedef cl_int (*fn_ids)(cl_uint, cl_platform_id *, cl_uint *);
typedef cl_int (*fn_info)(cl_platform_id, cl_uint, cl_size_t, void *, cl_size_t *);

/* ------------------------------------------------------------------ helpers */

static void slurp(const char *path)
{
    char buf[256];
    int fd = open(path, 0);
    if (fd < 0)
        return;
    long n = read(fd, buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = 0;
        printf("  %-22s %s", "driver state", buf);
    }
}

static void sval(cl_device_id d, cl_uint what, const char *label, char *buf, cl_size_t n)
{
    cl_size_t got = 0;
    if (clGetDeviceInfo(d, what, n, buf, &got) != CL_SUCCESS) {
        printf("  %-22s <error>\n", label);
        return;
    }
    buf[n - 1] = 0;
    printf("  %-22s %s\n", label, buf);
}

static int pick(cl_platform_id *plat, cl_device_id *dev)
{
    cl_uint np = 0, nd = 0;
    if (clGetPlatformIDs(8, plat, &np) != CL_SUCCESS || np == 0) {
        printf("no OpenCL platform. linked against libGLES_mali.so? /dev/mali0 bound"
               " into the chroot?\n");
        return 0;
    }
    if (clGetDeviceIDs(plat[0], CL_DEVICE_TYPE_ALL, 8, dev, &nd) != CL_SUCCESS || nd == 0) {
        printf("platform exposes no devices\n");
        return 0;
    }
    return 1;
}

/* -------------------------------------------------------------------- modes */

static int do_info(void)
{
    cl_platform_id plat[8];
    cl_device_id dev[8];
    if (!pick(plat, dev))
        return 2;

    char buf[1024];
    buf[0] = 0;
    clGetPlatformInfo(plat[0], CL_PLATFORM_NAME, sizeof buf, buf, 0);
    printf("platform   %s\n", buf);
    buf[0] = 0;
    clGetPlatformInfo(plat[0], CL_PLATFORM_VERSION, sizeof buf, buf, 0);
    printf("           %s\n", buf);

    cl_device_id d = dev[0];
    sval(d, CL_DEVICE_NAME, "device", buf, sizeof buf);
    sval(d, CL_DEVICE_VENDOR, "vendor", buf, sizeof buf);
    sval(d, CL_DRIVER_VERSION, "driver", buf, sizeof buf);
    sval(d, CL_DEVICE_OPENCL_C_VERSION, "opencl c", buf, sizeof buf);

    cl_uint u = 0;
    cl_ulong ul = 0;
    if (clGetDeviceInfo(d, CL_DEVICE_MAX_COMPUTE_UNITS, sizeof u, &u, 0) == CL_SUCCESS)
        printf("  %-22s %u\n", "compute units", u);
    if (clGetDeviceInfo(d, CL_DEVICE_MAX_CLOCK_FREQUENCY, sizeof u, &u, 0) == CL_SUCCESS)
        printf("  %-22s %u MHz (dvfs reports nonsense, use /proc/mali)\n", "max clock", u);
    if (clGetDeviceInfo(d, CL_DEVICE_MAX_WORK_GROUP_SIZE, sizeof ul, &ul, 0) == CL_SUCCESS)
        printf("  %-22s %lu\n", "max work-group", ul);
    if (clGetDeviceInfo(d, CL_DEVICE_GLOBAL_MEM_SIZE, sizeof ul, &ul, 0) == CL_SUCCESS)
        printf("  %-22s %lu MB (shared with the CPU)\n", "global memory", ul / (1024 * 1024));
    sval(d, CL_DEVICE_EXTENSIONS, "extensions", buf, sizeof buf);
    slurp("/proc/mali/utilization");
    return 0;
}

static int do_test(void)
{
    cl_platform_id plat[8];
    cl_device_id dev[8];
    if (!pick(plat, dev))
        return 2;

    cl_int err = 0;
    cl_context ctx = clCreateContext(0, 1, &dev[0], 0, 0, &err);
    if (!ctx) {
        printf("clCreateContext -> %d\n", err);
        return 4;
    }
    cl_command_queue q = clCreateCommandQueue(ctx, dev[0], 0, &err);
    if (!q) {
        printf("clCreateCommandQueue -> %d\n", err);
        return 5;
    }

    const char *src =
        "__kernel void bump(__global float *a)\n"
        "{\n"
        "  int i = get_global_id(0);\n"
        "  a[i] = a[i] * 2.0f + 1.0f;\n"
        "}\n";
    cl_program prog = clCreateProgramWithSource(ctx, 1, &src, 0, &err);
    if (!prog) {
        printf("clCreateProgramWithSource -> %d\n", err);
        return 6;
    }
    err = clBuildProgram(prog, 1, &dev[0], "", 0, 0);
    if (err != CL_SUCCESS) {
        char log[1024];
        cl_size_t n = sizeof log;
        log[0] = 0;
        printf("clBuildProgram -> %d\n", err);
        if (clGetProgramBuildInfo(prog, dev[0], CL_PROGRAM_BUILD_LOG, n, log, &n) == CL_SUCCESS)
            printf("build log:\n%s\n", log);
        return 7;
    }
    printf("kernel compiled\n");

    enum { N = 64 };
    float host[N];
    for (int i = 0; i < N; i++)
        host[i] = (float)i;
    cl_mem mb = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR,
                               sizeof host, host, &err);
    cl_kernel k = clCreateKernel(prog, "bump", &err);
    if (!mb || !k) {
        printf("buffer/kernel -> %d\n", err);
        return 8;
    }
    clSetKernelArg(k, 0, sizeof mb, &mb);
    cl_size_t gsz = N;
    if ((err = clEnqueueNDRangeKernel(q, k, 1, 0, &gsz, 0, 0, 0, 0)) != CL_SUCCESS) {
        printf("clEnqueueNDRangeKernel -> %d\n", err);
        return 10;
    }
    if ((err = clFinish(q)) != CL_SUCCESS) {
        printf("clFinish -> %d\n", err);
        return 11;
    }
    float back[N];
    if ((err = clEnqueueReadBuffer(q, mb, 1, 0, sizeof back, back, 0, 0, 0)) != CL_SUCCESS) {
        printf("clEnqueueReadBuffer -> %d\n", err);
        return 12;
    }

    int ok = 1;
    for (int i = 0; i < N; i++)
        if (back[i] != (float)i * 2.0f + 1.0f)
            ok = 0;
    printf("result[0..3] = %.1f %.1f %.1f %.1f  (expect 1 3 5 7)\n",
           back[0], back[1], back[2], back[3]);
    printf("%s\n", ok ? "OK: kernel executed on the GPU" : "FAIL: wrong results");

    clReleaseMemObject(mb);
    clReleaseKernel(k);
    clReleaseProgram(prog);
    clReleaseCommandQueue(q);
    clReleaseContext(ctx);
    return ok ? 0 : 13;
}

static int do_loader(void)
{
    printf("through MediaTek's libOpenCL.so:\n");
    void *h = dlopen("/vendor/lib64/libOpenCL.so", RTLD_NOW);
    if (!h) {
        printf("  dlopen libOpenCL.so FAIL %s\n", dlerror());
        return 1;
    }
    fn_ids ids = (fn_ids)dlsym(h, "clGetPlatformIDs");
    if (!ids) {
        printf("  clGetPlatformIDs MISSING %s\n", dlerror());
        return 1;
    }
    cl_platform_id p = 0;
    cl_uint n = 0;
    cl_int e = ids(1, &p, &n);
    printf("  clGetPlatformIDs -> %d, %u platforms%s\n", e, n,
           (e == -1001) ? "  (-1001 = it found no vendor, expected here)" : "");
    return 0;
}

static int do_vendor(void)
{
    void *h = dlopen("/vendor/lib64/egl/libGLES_mali.so", RTLD_NOW);
    if (!h) {
        printf("dlopen libGLES_mali.so FAIL %s\n", dlerror());
        return 1;
    }
    const char *syms[] = {"clIcdGetPlatformIDsKHR", "clGetPlatformIDs"};
    for (unsigned i = 0; i < 2; i++) {
        void *s = dlsym(h, syms[i]);
        if (!s) {
            printf("  %-24s MISSING\n", syms[i]);
            continue;
        }
        cl_platform_id p = 0;
        cl_uint n = 0;
        cl_int e = ((fn_ids)s)(1, &p, &n);
        printf("  %-24s -> %d, %u platform(s)\n", syms[i], e, n);
        if (e == 0 && n > 0 && p) {
            fn_info info = (fn_info)dlsym(h, "clGetPlatformInfo");
            char buf[512];
            if (info) {
                buf[0] = 0;
                info(p, CL_PLATFORM_NAME, sizeof buf, buf, 0);
                printf("     %s", buf);
                buf[0] = 0;
                info(p, CL_PLATFORM_VERSION, sizeof buf, buf, 0);
                printf(" / %s\n", buf);
            }
        }
    }
    return 0;
}

/* --------------------------------------------------------------------- main */

__attribute__((visibility("hidden"))) int probe_main(int argc, char **argv, char **envp)
{
    (void)envp;
    const char *mode = (argc > 1) ? argv[1] : "info";
    if (strcmp(mode, "info") == 0)
        return do_info();
    if (strcmp(mode, "test") == 0)
        return do_test();
    if (strcmp(mode, "loader") == 0)
        return do_loader();
    if (strcmp(mode, "vendor") == 0)
        return do_vendor();
    printf("usage: cltest [info|test|loader|vendor]\n");
    return 2;
}
