/* rdtest — what does getting 4.6 MB out of the GPU actually cost?
 *
 * gpanel showed a frame dominated by a 38-62 ms "draw", which is really the
 * readback: 28 quads cannot take 40 ms to rasterise. Zero-copy is off the table
 * (clImportMemoryARM rejects the /dev/fb0 mapping with -6), so the frame has to
 * cross to the CPU one way or another. Here are the three candidate paths,
 * timed over 20 iterations each, so the choice stops being a guess.
 *
 *   rdtest
 */
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef float GLfloat;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLenum;
typedef char GLchar;

typedef unsigned int cl_uint;
typedef int cl_int;
typedef unsigned long cl_ulong;
typedef cl_ulong cl_bitfield;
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

#define EGL_DEFAULT_DISPLAY ((void *)0)
#define EGL_NONE 0x3038
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_CONTEXT_CLIENT_VERSION 0x3098

#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_PIXEL_PACK_BUFFER 0x88EB
#define GL_STREAM_READ 0x88E1
#define GL_MAP_READ_BIT 1
#define GL_ARRAY_BUFFER 0x8892

#define CL_SUCCESS 0
#define CL_DEVICE_TYPE_ALL 0xFFFFFFFF
#define CL_MEM_READ_WRITE (1 << 0)

extern EGLDisplay eglGetDisplay(void *);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint *, EGLint *);
extern EGLBoolean eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
extern EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint *);
extern EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
extern EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void glClear(unsigned int);
extern void glFinish(void);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
extern void glGenBuffers(GLsizei, GLuint *);
extern void glBindBuffer(GLenum, GLuint);
extern void glBufferData(GLenum, long, const void *, GLenum);
extern void *glMapBufferRange(GLenum, long, long, unsigned int);
extern unsigned char glUnmapBuffer(GLenum);

extern cl_int clGetPlatformIDs(cl_uint, cl_platform_id *, cl_uint *);
extern cl_int clGetDeviceIDs(cl_platform_id, cl_uint, cl_uint, cl_device_id *, cl_uint *);
extern cl_context clCreateContext(const cl_intptr *, cl_uint, const cl_device_id *,
                                 void (*)(const char *, const void *, cl_size_t, void *),
                                 void *, cl_int *);
extern cl_command_queue clCreateCommandQueue(cl_context, cl_device_id, cl_ulong, cl_int *);
extern cl_mem clCreateBuffer(cl_context, cl_mem_flags, cl_size_t, void *, cl_int *);
extern cl_int clEnqueueWriteBuffer(cl_command_queue, cl_mem, cl_uint, cl_size_t, cl_size_t,
                                  const void *, cl_uint, const void *, void *);
extern cl_int clEnqueueReadBuffer(cl_command_queue, cl_mem, cl_uint, cl_size_t, cl_size_t,
                                 void *, cl_uint, const void *, void *);
extern cl_int clFinish(cl_command_queue);

extern int printf(const char *, ...);
extern void *malloc(unsigned long);
extern int clock_gettime(int, void *);

#define CLOCK_MONOTONIC 1
#define W 720
#define H 1600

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

__attribute__((visibility("hidden"))) int probe_main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
    const unsigned long bytes = (unsigned long)W * H * 4;
    unsigned char *host = (unsigned char *)malloc(bytes);
    if (!host) {
        printf("no memory\n");
        return 2;
    }
    printf("payload %lu bytes per frame\n", bytes);

    /* ---- EGL/GLES ---- */
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint ma = 0, mi = 0;
    eglInitialize(dpy, &ma, &mi);
    const EGLint ca[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                         EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                         EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                         EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg = 0;
    EGLint n = 0;
    eglChooseConfig(dpy, ca, &cfg, 1, &n);
    const EGLint pa[] = {EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE};
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pa);
    const EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, cfg, 0, xa);
    eglMakeCurrent(dpy, surf, surf, ctx);

    glViewport(0, 0, W, H);
    glClearColor(0.2f, 0.4f, 0.6f, 1.f);

    const int N = 20;
    double t = now_s();
    for (int i = 0; i < N; i++) {
        glClear(GL_COLOR_BUFFER_BIT);
        glFinish();
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, host);
    }
    printf("  GL  glReadPixels direct     : %6.2f ms/frame\n", (now_s() - t) / N * 1000);

    /* readback through a pixel-pack buffer: GPU writes, CPU maps */
    GLuint pbo = 0;
    glGenBuffers(1, &pbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
    glBufferData(GL_PIXEL_PACK_BUFFER, (long)bytes, 0, GL_STREAM_READ);
    t = now_s();
    for (int i = 0; i < N; i++) {
        glClear(GL_COLOR_BUFFER_BIT);
        glFinish();
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        void *p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (long)bytes, GL_MAP_READ_BIT);
        if (p) {
            unsigned char *q = (unsigned char *)p;
            host[0] = q[0];
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        }
    }
    printf("  GL  via pixel-pack buffer   : %6.2f ms/frame\n", (now_s() - t) / N * 1000);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

    /* ---- OpenCL ---- */
    cl_platform_id plat[4];
    cl_device_id dev[4];
    cl_uint np = 0, nd = 0;
    clGetPlatformIDs(4, plat, &np);
    clGetDeviceIDs(plat[0], CL_DEVICE_TYPE_ALL, 4, dev, &nd);
    cl_int err = 0;
    cl_context cctx = clCreateContext(0, 1, &dev[0], 0, 0, &err);
    cl_command_queue q = clCreateCommandQueue(cctx, dev[0], 0, &err);
    cl_mem buf = clCreateBuffer(cctx, CL_MEM_READ_WRITE, bytes, 0, &err);
    if (!cctx || !q || !buf) {
        printf("  CL setup failed\n");
        return 0;
    }
    clEnqueueWriteBuffer(q, buf, 1, 0, bytes, host, 0, 0, 0);
    clFinish(q);
    t = now_s();
    for (int i = 0; i < N; i++)
        clEnqueueReadBuffer(q, buf, 1, 0, bytes, host, 0, 0, 0);
    clFinish(q);
    printf("  CL  clEnqueueReadBuffer     : %6.2f ms/frame (pipelined, no per-frame finish)\n",
           (now_s() - t) / N * 1000);

    t = now_s();
    for (int i = 0; i < N; i++) {
        clEnqueueReadBuffer(q, buf, 1, 0, bytes, host, 0, 0, 0);
        clFinish(q);
    }
    printf("  CL  clEnqueueReadBuffer     : %6.2f ms/frame (blocking each frame)\n",
           (now_s() - t) / N * 1000);

    /* CPU-side memcpy for scale: what the blit into /dev/fb0 costs */
    unsigned char *copy = (unsigned char *)malloc(bytes);
    t = now_s();
    for (int i = 0; i < N; i++) {
        for (unsigned long j = 0; j < bytes; j += 8)
            copy[j] = host[j];
    }
    printf("  memcpy-equivalent 4.6 MB    : %6.2f ms/frame\n", (now_s() - t) / N * 1000);
    return 0;
}
