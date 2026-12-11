/* egltest: surfaceless EGL + OpenGL ES 2 through Mesa softpipe.
 * Loads libEGL.so.1 with dlopen (the kernel's DSO loader), creates a
 * surfaceless context, clears a 64x64 framebuffer object to a colour and
 * reads it back. Prints "egltest: N failed".
 *
 * Build: i686-cykos-gcc -O2 egltest.c -o EGLTEST.BIN  (static; see build.sh) */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

static int g_failed;
static void check(int ok, const char* what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok) g_failed++;
}

#define LOAD(type, name) type name = (type)get(#name); check(name != 0, "resolve " #name)

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    printf("egltest: loading libEGL.so.1\n");
    void* egl = dlopen("libEGL.so.1", RTLD_NOW);
    check(egl != 0, "dlopen libEGL.so.1");
    if (!egl) { printf("egltest: %s\n", dlerror()); printf("egltest: %d failed\n", g_failed); return 1; }
    PFNEGLGETPROCADDRESSPROC get = (PFNEGLGETPROCADDRESSPROC)dlsym(egl, "eglGetProcAddress");
    check(get != 0, "dlsym eglGetProcAddress");
    if (!get) { printf("egltest: %d failed\n", g_failed); return 1; }

    LOAD(PFNEGLGETPLATFORMDISPLAYPROC, eglGetPlatformDisplay);
    LOAD(PFNEGLINITIALIZEPROC, eglInitialize);
    LOAD(PFNEGLBINDAPIPROC, eglBindAPI);
    LOAD(PFNEGLCHOOSECONFIGPROC, eglChooseConfig);
    LOAD(PFNEGLCREATECONTEXTPROC, eglCreateContext);
    LOAD(PFNEGLMAKECURRENTPROC, eglMakeCurrent);
    LOAD(PFNEGLQUERYSTRINGPROC, eglQueryString);
    LOAD(PFNEGLGETERRORPROC, eglGetError);
    LOAD(PFNEGLTERMINATEPROC, eglTerminate);
    if (g_failed) { printf("egltest: %d failed\n", g_failed); return 1; }

    EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, 0);
    check(dpy != EGL_NO_DISPLAY, "surfaceless display");
    EGLint major = 0, minor = 0;
    int ok = dpy != EGL_NO_DISPLAY && eglInitialize(dpy, &major, &minor);
    check(ok, "eglInitialize");
    if (!ok) { printf("egl error 0x%x\negltest: %d failed\n", eglGetError(), g_failed); return 1; }
    printf("EGL %d.%d %s\n", major, minor, eglQueryString(dpy, EGL_VENDOR));

    static const EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                       EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    EGLConfig cfg = 0;
    EGLint n = 0;
    eglBindAPI(EGL_OPENGL_ES_API);
    ok = eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) && n > 0;
    if (!ok) {   /* surfaceless contexts do not need a config */
        cfg = EGL_NO_CONFIG_KHR;
        ok = 1;
    }
    static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    check(ctx != EGL_NO_CONTEXT, "GLES2 context");
    ok = ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
    check(ok, "eglMakeCurrent surfaceless");
    if (!ok) { printf("egl error 0x%x\negltest: %d failed\n", eglGetError(), g_failed); return 1; }

    PFNGLGETSTRINGPROC glGetString_ = (PFNGLGETSTRINGPROC)get("glGetString");
    PFNGLGENFRAMEBUFFERSPROC glGenFramebuffers_ = (PFNGLGENFRAMEBUFFERSPROC)get("glGenFramebuffers");
    PFNGLBINDFRAMEBUFFERPROC glBindFramebuffer_ = (PFNGLBINDFRAMEBUFFERPROC)get("glBindFramebuffer");
    PFNGLGENRENDERBUFFERSPROC glGenRenderbuffers_ = (PFNGLGENRENDERBUFFERSPROC)get("glGenRenderbuffers");
    PFNGLBINDRENDERBUFFERPROC glBindRenderbuffer_ = (PFNGLBINDRENDERBUFFERPROC)get("glBindRenderbuffer");
    PFNGLRENDERBUFFERSTORAGEPROC glRenderbufferStorage_ = (PFNGLRENDERBUFFERSTORAGEPROC)get("glRenderbufferStorage");
    PFNGLFRAMEBUFFERRENDERBUFFERPROC glFramebufferRenderbuffer_ = (PFNGLFRAMEBUFFERRENDERBUFFERPROC)get("glFramebufferRenderbuffer");
    PFNGLCHECKFRAMEBUFFERSTATUSPROC glCheckFramebufferStatus_ = (PFNGLCHECKFRAMEBUFFERSTATUSPROC)get("glCheckFramebufferStatus");
    PFNGLVIEWPORTPROC glViewport_ = (PFNGLVIEWPORTPROC)get("glViewport");
    PFNGLCLEARCOLORPROC glClearColor_ = (PFNGLCLEARCOLORPROC)get("glClearColor");
    PFNGLCLEARPROC glClear_ = (PFNGLCLEARPROC)get("glClear");
    PFNGLREADPIXELSPROC glReadPixels_ = (PFNGLREADPIXELSPROC)get("glReadPixels");
    PFNGLFINISHPROC glFinish_ = (PFNGLFINISHPROC)get("glFinish");
    check(glGetString_ && glGenFramebuffers_ && glReadPixels_ && glClear_, "resolve GLES2 entry points");
    if (g_failed) { printf("egltest: %d failed\n", g_failed); return 1; }
    printf("GL_RENDERER %s\nGL_VERSION %s\n", (const char*)glGetString_(GL_RENDERER),
           (const char*)glGetString_(GL_VERSION));

    GLuint fbo = 0, rb = 0;
    glGenFramebuffers_(1, &fbo);
    glBindFramebuffer_(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers_(1, &rb);
    glBindRenderbuffer_(GL_RENDERBUFFER, rb);
    glRenderbufferStorage_(GL_RENDERBUFFER, GL_RGBA4, 64, 64);
    glFramebufferRenderbuffer_(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    check(glCheckFramebufferStatus_(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer complete");
    glViewport_(0, 0, 64, 64);
    glClearColor_(1.0f, 0.0f, 1.0f, 1.0f);
    glClear_(GL_COLOR_BUFFER_BIT);
    glFinish_();
    unsigned char px[4] = { 0, 0, 0, 0 };
    glReadPixels_(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("pixel %u %u %u %u\n", px[0], px[1], px[2], px[3]);
    check(px[0] == 255 && px[1] == 0 && px[2] == 255 && px[3] == 255, "clear colour reads back");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(dpy);
    printf("egltest: %d failed\n", g_failed);
    return g_failed ? 1 : 0;
}
