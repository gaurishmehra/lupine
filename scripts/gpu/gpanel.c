/* gpanel — a 60 fps GPU-rendered panel.
 *
 * GLES2 into an EGL pbuffer, read back, blitted into one of the three frames of
 * the mtkfb tri-buffer, then panned. Every stage is timed, because the point of
 * the exercise is to know what actually bounds the frame rate on this box.
 *
 *   gpanel [seconds]
 *
 * No gralloc, no KMS: the GPU cannot scan out here, so the frame has to come
 * back over the CPU. Using the tri-buffer (virtual 736x4800) means the frame
 * being written is never the frame being scanned out.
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
#define GL_LINE_STRIP 0x0003
#define GL_LINES 0x0001
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_BLEND 0x0BE2
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303

extern EGLDisplay eglGetDisplay(void *);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint *, EGLint *);
extern EGLBoolean eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
extern EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint *);
extern EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
extern EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);

extern const unsigned char *glGetString(GLenum);
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void glClear(unsigned int);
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
extern GLint glGetUniformLocation(GLuint, const GLchar *);
extern void glUniform1f(GLint, GLfloat);
extern void glUniform2f(GLint, GLfloat, GLfloat);
extern void glVertexAttribPointer(GLuint, GLint, GLenum, unsigned char, GLsizei, const void *);
extern void glEnableVertexAttribArray(GLuint);
extern void glDrawArrays(GLenum, GLint, GLsizei);
extern void glFinish(void);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
extern GLenum glGetError(void);
extern void glEnable(GLenum);
extern void glBlendFunc(GLenum, GLenum);

typedef unsigned long pthread_t;
typedef union { char b[64]; long a; } pthread_mutex_t;
typedef union { char b[64]; long a; } pthread_cond_t;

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
extern int open(const char *, int, ...);
extern int ioctl(int, unsigned long, ...);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int close(int);
extern int nanosleep(const void *, void *);
extern int clock_gettime(int, void *);
extern double sin(double);

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPAN_DISPLAY 0x4606
#define CLOCK_MONOTONIC 1

#define W 720
#define H 1600
#define NBARS 28
#define SPARK 200
#define FRAMES 3

static const char *BG_VS =
    "attribute vec2 p;\n"
    "varying vec2 uv;\n"
    "void main() { uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";

static const char *BG_FS =
    "precision mediump float;\n"
    "varying vec2 uv;\n"
    "uniform float t;\n"
    "void main() {\n"
    "  float d = fract(uv.y * 1.2 - t * 0.12);\n"
    "  vec3 a = vec3(0.03, 0.05, 0.09);\n"
    "  vec3 b = vec3(0.05, 0.22, 0.32);\n"
    "  vec3 c = mix(a, b, smoothstep(0.0, 1.0, uv.y));\n"
    "  c += vec3(0.10, 0.06, 0.0) * pow(smoothstep(0.75, 1.0, d), 3.0);\n"
    "  gl_FragColor = vec4(c, 1.0);\n"
    "}\n";

static const char *FG_VS =
    "attribute vec2 p;\n"
    "attribute vec4 c;\n"
    "varying vec4 col;\n"
    "uniform vec2 halfres;\n"
    "void main() {\n"
    "  col = c;\n"
    "  gl_Position = vec4(p.x / halfres.x - 1.0, 1.0 - p.y / halfres.y, 0.0, 1.0);\n"
    "}\n";

static const char *FG_FS =
    "precision mediump float;\n"
    "varying vec4 col;\n"
    "void main() { gl_FragColor = col; }\n";

struct vtx {
    float x, y;
    float r, g, b, a;
};

struct fbdev {
    int fd;
    unsigned char *map;
    unsigned stride, yvirt, yres;
    unsigned char var[160];
};

struct timespec {
    long tv_sec;
    long tv_nsec;
};

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, 0);
}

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

static GLuint link(GLenum a, GLenum b, const char *vs, const char *fs, const char **attrs, int n)
{
    GLuint v = compile(a, vs), f = compile(b, fs);
    if (!v || !f)
        return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    for (int i = 0; i < n; i++)
        glBindAttribLocation(p, (GLuint)i, attrs[i]);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLchar log[1024];
        glGetProgramInfoLog(p, sizeof log, 0, log);
        printf("link failed:\n%s\n", log);
        return 0;
    }
    return p;
}

static int fb_open(struct fbdev *f)
{
    f->fd = open("/dev/fb0", 2);
    if (f->fd < 0)
        return 0;
    if (ioctl(f->fd, FBIOGET_VSCREENINFO, f->var) < 0)
        return 0;
    unsigned int *u = (unsigned int *)f->var;
    f->yres = u[1];
    f->stride = u[2] * 4;
    f->yvirt = u[3];
    f->map = mmap(0, (unsigned long)f->stride * f->yvirt, 3, 1, f->fd, 0);
    if (f->map == (void *)-1)
        return 0;
    printf("fb %ux%u, virtual rows %u, stride %u, %u frames available\n",
           u[0], u[1], f->yvirt, f->stride, f->yvirt / u[1]);
    return 1;
}

__attribute__((visibility("hidden"))) int probe_main(int argc, char **argv, char **envp)
{
    (void)envp;
    int seconds = (argc > 1) ? 0 : 10;
    if (argc > 1) {
        const char *a = argv[1];
        int v = 0;
        while (*a >= '0' && *a <= '9')
            v = v * 10 + (*a++ - '0');
        seconds = v ? v : 10;
    }

    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint ma = 0, mi = 0;
    if (!dpy || !eglInitialize(dpy, &ma, &mi)) {
        printf("EGL init failed\n");
        return 2;
    }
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
    if (!surf || !ctx || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        printf("EGL surface/context failed\n");
        return 3;
    }
    printf("%s | %s | %s\n", (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_SL_VERSION));

    const char *bgattrs[] = {"p"};
    const char *fgattrs[] = {"p", "c"};
    GLuint bg = link(GL_VERTEX_SHADER, GL_FRAGMENT_SHADER, BG_VS, BG_FS, bgattrs, 1);
    GLuint fg = link(GL_VERTEX_SHADER, GL_FRAGMENT_SHADER, FG_VS, FG_FS, fgattrs, 2);
    if (!bg || !fg)
        return 4;
    GLint uT = glGetUniformLocation(bg, "t");
    GLint uHalf = glGetUniformLocation(fg, "halfres");
    GLint uHalfBg = glGetUniformLocation(bg, "halfres");

    struct fbdev fb;
    if (!fb_open(&fb))
        return 5;
    unsigned frames = fb.yvirt / fb.yres;
    if (frames < 2)
        frames = 1;

    unsigned char *px = (unsigned char *)malloc((unsigned long)W * H * 4);
    struct vtx *vb = (struct vtx *)malloc(sizeof(struct vtx) * (NBARS * 6 + SPARK * 2 + 8));
    if (!px || !vb)
        return 6;

    float spark[SPARK];
    for (int i = 0; i < SPARK; i++)
        spark[i] = 0.f;
    int spark_i = 0;

    double t0 = now_s();
    double fps_t0 = t0;
    int fps_frames = 0, frame = 0;
    double t_draw = 0, t_read = 0, t_copy = 0, t_pan = 0, t_worst = 0;

    while (now_s() - t0 < seconds) {
        double a = now_s() - t0;
        glViewport(0, 0, W, H);
        double s0 = now_s();

        /* background */
        glUseProgram(bg);
        if (uHalfBg >= 0)
            glUniform2f(uHalfBg, (float)W * 0.5f, (float)H * 0.5f);
        glUniform1f(uT, (float)a);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, (const float[]){-1.f, -1.f, 3.f, -1.f, -1.f, 3.f});
        glDrawArrays(GL_TRIANGLES, 0, 3);

        /* equaliser bars, plus a sparkline of recent frame times */
        int k = 0;
        float bw = (W - 80.f) / NBARS;
        for (int i = 0; i < NBARS; i++) {
            if (i == spark_i % NBARS)
                continue; /* one gap, so the animation is obviously live */
            float h = 120.f + 620.f * (0.5f + 0.5f * (float)sin(a * 2.0 + i * 0.42));
            float x0 = 40.f + i * bw + bw * 0.15f;
            float x1 = x0 + bw * 0.7f;
            float y0 = H - 200.f - h;
            float y1 = H - 200.f;
            float r = 0.15f + 0.55f * (float)i / NBARS;
            float g = 0.85f - 0.5f * (float)i / NBARS;
            float b = 0.75f;
            struct vtx q[6] = {
                {x0, y0, r, g, b, 1}, {x1, y0, r, g, b, 1}, {x1, y1, r, g, b, 1},
                {x0, y0, r, g, b, 1}, {x1, y1, r, g, b, 1}, {x0, y1, r, g, b, 1}};
            for (int j = 0; j < 6; j++)
                vb[k++] = q[j];
        }
        glUseProgram(fg);
        glUniform2f(uHalf, (float)W * 0.5f, (float)H * 0.5f);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glVertexAttribPointer(0, 2, GL_FLOAT, 0, sizeof(struct vtx), &vb[0].x);
        glVertexAttribPointer(1, 4, GL_FLOAT, 0, sizeof(struct vtx), &vb[0].r);
        glEnableVertexAttribArray(1);
        glDrawArrays(GL_TRIANGLES, 0, NBARS * 6);

        /* frame-time sparkline: 16.7 ms maps to a third of the height */
        int base = k;
        for (int i = 0; i < SPARK; i++) {
            float v = spark[(spark_i + i) % SPARK];
            float x = 40.f + (W - 80.f) * (float)i / (SPARK - 1);
            float y = 170.f - v * 6.f;
            if (y < 20.f)
                y = 20.f;
            vb[k].x = x;
            vb[k].y = y;
            vb[k].r = 1.f;
            vb[k].g = 0.85f;
            vb[k].b = 0.35f;
            vb[k].a = 0.95f;
            k++;
        }
        glVertexAttribPointer(0, 2, GL_FLOAT, 0, sizeof(struct vtx), &vb[base].x);
        glVertexAttribPointer(1, 4, GL_FLOAT, 0, sizeof(struct vtx), &vb[base].r);
        glDrawArrays(GL_LINE_STRIP, 0, SPARK);

        glFinish();
        double sd = now_s();
        t_draw += (sd - s0);

        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
        double s1 = now_s();
        t_read += (s1 - sd);
        GLenum err = glGetError();

        /* blit into the next tri-buffer frame, then latch it */
        unsigned slot = (unsigned)frame % frames;
        unsigned char *dst = fb.map + (unsigned long)slot * fb.yres * fb.stride;
        for (int y = 0; y < H; y++) {
            const unsigned char *src = px + (unsigned long)(H - 1 - y) * W * 4;
            unsigned char *row = dst + (unsigned long)y * fb.stride;
            for (int x = 0; x < W; x++) {
                row[x * 4 + 0] = src[x * 4 + 0];
                row[x * 4 + 1] = src[x * 4 + 1];
                row[x * 4 + 2] = src[x * 4 + 2];
                row[x * 4 + 3] = 0xff;
            }
        }
        double s2 = now_s();
        t_copy += (s2 - s1);

        unsigned int *u = (unsigned int *)fb.var;
        u[5] = slot * fb.yres; /* yoffset */
        ioctl(fb.fd, FBIOPAN_DISPLAY, fb.var);
        double s3 = now_s();
        t_pan += (s3 - s2);

        double ft = (s3 - s0) * 1000.0;
        if (ft > t_worst)
            t_worst = ft;
        spark[spark_i] = (float)ft;
        spark_i = (spark_i + 1) % SPARK;

        frame++;
        fps_frames++;
        if (err != 0)
            printf("gl error 0x%x\n", err);

        if (s3 - fps_t0 >= 1.0) {
            double fps = fps_frames / (s3 - fps_t0);
            printf("%5.1f fps | %6.2f ms = draw %5.2f + read %5.2f + copy %5.2f + pan %5.2f | worst %6.2f\n",
                   fps, (s3 - fps_t0) * 1000.0 / fps_frames,
                   t_draw * 1000.0 / fps_frames, t_read * 1000.0 / fps_frames,
                   t_copy * 1000.0 / fps_frames, t_pan * 1000.0 / fps_frames, t_worst);
            fps_t0 = s3;
            fps_frames = 0;
            t_draw = t_read = t_copy = t_pan = 0;
            t_worst = 0;
        }
    }

    printf("done: %d frames in %.1f s\n", frame, now_s() - t0);
    close(fb.fd);
    return 0;
}
