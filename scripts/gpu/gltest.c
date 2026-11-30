/* gltest — render with GLES2 into a pbuffer and blit the result to /dev/fb0.
 *
 * No gralloc, no binder, no windowing system: an EGL pbuffer allocates its own
 * memory through the vendor blob, so this works where a windowed surface cannot.
 * Then the pixels are copied into the framebuffer and latched with
 * FBIOPAN_DISPLAY (mtkfb does not scan out until you pan — docs/display.md).
 *
 *   gltest            render a gradient, blit to the panel
 *   gltest info       EGL/GL strings only
 *   gltest plain      blit a solid colour instead (bring-up check)
 *
 * Freestanding bionic build: no NDK, no crt, see start.S.
 */
typedef unsigned int uint32_t;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;

typedef float GLfloat;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef char GLchar;
typedef long GLsizeiptr;

#define EGL_DEFAULT_DISPLAY ((void *)0)
#define EGL_NONE 0x3038
#define EGL_TRUE 1
#define EGL_FALSE 0

#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_DEPTH_SIZE 0x3025
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_CONTEXT_CLIENT_VERSION 0x3098

#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_SL_VERSION 0x8B8C
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FLOAT 0x1406
#define GL_TRIANGLES 0x0004
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_NO_ERROR 0

extern EGLDisplay eglGetDisplay(void *);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint *, EGLint *);
extern EGLBoolean eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
extern EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint *);
extern EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
extern EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
extern EGLint eglGetError(void);
extern const char *eglQueryString(EGLDisplay, EGLint);

extern const unsigned char *glGetString(GLenum);
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void glClear(GLbitfield);
extern GLuint glCreateShader(GLenum);
extern void glShaderSource(GLuint, GLsizei, const GLchar *const *, const GLint *);
extern void glCompileShader(GLuint);
extern void glGetShaderiv(GLuint, GLenum, GLint *);
extern void glGetShaderInfoLog(GLuint, GLsizei, GLsizei *, GLchar *);
extern GLuint glCreateProgram(void);
extern void glAttachShader(GLuint, GLuint);
extern void glBindAttribLocation(GLuint, GLuint, const GLchar *);
extern void glLinkProgram(GLuint);
extern void glGetProgramiv(GLuint, GLenum, GLint *);
extern void glGetProgramInfoLog(GLuint, GLsizei, GLsizei *, GLchar *);
extern void glUseProgram(GLuint);
extern void glVertexAttribPointer(GLuint, GLint, GLenum, unsigned char, GLsizei, const void *);
extern void glEnableVertexAttribArray(GLuint);
extern void glDrawArrays(GLenum, GLint, GLsizei);
extern void glFinish(void);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
extern GLenum glGetError(void);

extern int printf(const char *, ...);
extern void *malloc(unsigned long);
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);
extern long write(int, const void *, unsigned long);
extern int ioctl(int, unsigned long, ...);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int close(int);

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPAN_DISPLAY 0x4606

#define WIDTH 720
#define HEIGHT 1600

static const char *VS =
    "attribute vec2 p;\n"
    "void main() { gl_Position = vec4(p, 0.0, 1.0); }\n";

static const char *FS =
    "precision mediump float;\n"
    "void main() {\n"
    "  vec2 uv = gl_FragCoord.xy / vec2(720.0, 1600.0);\n"
    "  float band = 0.5 + 0.5 * sin(uv.y * 40.0);\n"
    "  gl_FragColor = vec4(uv.x, uv.y, band, 1.0);\n"
    "}\n";

/* full-screen triangle in clip space */
static const float TRI[] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, 0);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLchar log[1024];
        glGetShaderInfoLog(s, sizeof log, 0, log);
        printf("shader compile failed:\n%s\n", log);
        return 0;
    }
    return s;
}

/* ---- mtkfb ---- */

struct fb {
    int fd;
    unsigned char *map;
    unsigned int stride;
    unsigned int yres;
    unsigned int xvirt;
    unsigned int yvirt;
    unsigned char var[160];
};

static int fb_open(struct fb *f)
{
    f->fd = open("/dev/fb0", 2);
    if (f->fd < 0) {
        printf("open /dev/fb0 failed\n");
        return 0;
    }
    if (ioctl(f->fd, FBIOGET_VSCREENINFO, f->var) < 0) {
        printf("FBIOGET_VSCREENINFO failed\n");
        return 0;
    }
    /* xres, yres, xres_virtual, yres_virtual are the first four u32 */
    unsigned int *u = (unsigned int *)f->var;
    f->xvirt = u[2];
    f->yvirt = u[3];
    f->yres = u[1];
    f->stride = f->xvirt * 4; /* RGBA8888 */
    f->map = mmap(0, (unsigned long)f->stride * f->yvirt, 3, 1, f->fd, 0);
    if (f->map == (void *)-1) {
        printf("mmap /dev/fb0 failed\n");
        return 0;
    }
    printf("fb: %ux%u virtual %ux%u stride %u\n", u[0], u[1], f->xvirt, f->yvirt, f->stride);
    return 1;
}

static void fb_blit(struct fb *f, const unsigned char *rgba, int w, int h)
{
    /* GL reads bottom-up, the panel scans top-down; also the stride is padded */
    for (int y = 0; y < h; y++) {
        const unsigned char *src = rgba + (unsigned long)(h - 1 - y) * w * 4;
        unsigned char *dst = f->map + (unsigned long)y * f->stride;
        for (int x = 0; x < w; x++) {
            dst[x * 4 + 0] = src[x * 4 + 0];
            dst[x * 4 + 1] = src[x * 4 + 1];
            dst[x * 4 + 2] = src[x * 4 + 2];
            dst[x * 4 + 3] = 0xff;
        }
    }
    unsigned int *u = (unsigned int *)f->var;
    u[5] = 0; /* yoffset, at byte 20 */
    if (ioctl(f->fd, FBIOPAN_DISPLAY, f->var) < 0)
        printf("FBIOPAN_DISPLAY failed\n");
}

__attribute__((visibility("hidden"))) int probe_main(int argc, char **argv, char **envp)
{
    (void)envp;
    const char *mode = (argc > 1) ? argv[1] : "gradient";
    int solid = (mode[0] == 'p');

    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!dpy) {
        printf("eglGetDisplay failed\n");
        return 2;
    }
    EGLint major = 0, minor = 0;
    if (!eglInitialize(dpy, &major, &minor)) {
        printf("eglInitialize failed (0x%x)\n", eglGetError());
        return 3;
    }
    printf("EGL %d.%d  %s\n", major, minor, eglQueryString(dpy, 0x3055));

    const EGLint cfgattr[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg = 0;
    EGLint n = 0;
    if (!eglChooseConfig(dpy, cfgattr, &cfg, 1, &n) || n < 1) {
        printf("eglChooseConfig: %d configs (0x%x)\n", n, eglGetError());
        return 4;
    }
    const EGLint pbattr[] = {EGL_WIDTH, WIDTH, EGL_HEIGHT, HEIGHT, EGL_NONE};
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pbattr);
    if (!surf) {
        printf("eglCreatePbufferSurface failed (0x%x)\n", eglGetError());
        return 5;
    }
    const EGLint ctxattr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, cfg, 0, ctxattr);
    if (!ctx) {
        printf("eglCreateContext failed (0x%x)\n", eglGetError());
        return 6;
    }
    if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
        printf("eglMakeCurrent failed (0x%x)\n", eglGetError());
        return 7;
    }

    printf("GL_VENDOR   %s\n", (const char *)glGetString(GL_VENDOR));
    printf("GL_RENDERER %s\n", (const char *)glGetString(GL_RENDERER));
    printf("GL_VERSION  %s\n", (const char *)glGetString(GL_VERSION));
    if (mode[0] == 'i')
        return 0;

    glViewport(0, 0, WIDTH, HEIGHT);
    if (solid) {
        glClearColor(0.05f, 0.45f, 0.75f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    } else {
        GLuint vs = compile(GL_VERTEX_SHADER, VS);
        GLuint fs = compile(GL_FRAGMENT_SHADER, FS);
        if (!vs || !fs)
            return 8;
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glBindAttribLocation(prog, 0, "p");
        glLinkProgram(prog);
        GLint ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            GLchar log[1024];
            glGetProgramInfoLog(prog, sizeof log, 0, log);
            printf("link failed:\n%s\n", log);
            return 9;
        }
        glUseProgram(prog);
        glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, TRI);
        glEnableVertexAttribArray(0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        printf("shaders compiled, triangle drawn\n");
    }
    glFinish();

    GLenum err = glGetError();
    if (err != GL_NO_ERROR)
        printf("glGetError 0x%x\n", err);

    unsigned char *px = (unsigned char *)malloc((unsigned long)WIDTH * HEIGHT * 4);
    if (!px) {
        printf("out of memory for the readback\n");
        return 10;
    }
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, px);

    /* a rendered frame is not all zeros; a broken one is */
    unsigned long nonzero = 0;
    for (int i = 0; i < WIDTH * HEIGHT * 4; i += 4096)
        if (px[i])
            nonzero++;
    printf("readback: %lu/%d sampled bytes non-zero, corner rgba %d %d %d %d\n",
           nonzero, (WIDTH * HEIGHT * 4) / 4096, px[0], px[1], px[2], px[3]);

    struct fb f;
    if (!fb_open(&f))
        return 11;
    fb_blit(&f, px, WIDTH, HEIGHT);
    write(1, "blitted to /dev/fb0\n", 20);
    close(f.fd);
    return 0;
}
