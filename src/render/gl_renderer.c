#define _GNU_SOURCE

#include "gl_renderer.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct TdcGlRenderer {
    TdcGlCapabilities caps;
    EGLDisplay        display;
    EGLContext        context;
    EGLSurface        surface;
    GLuint            program;
    bool              program_ready;
};

static const char *g_es_vert_src =
    "#version 300 es\n"
    "uniform vec4 u_region;\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 base = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
    "  v_uv = u_region.xy + base * u_region.zw;\n"
    "  gl_Position = vec4(base.x * 2.0 - 1.0, base.y * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char *g_es_frag_src =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D u_tex_y;\n"
    "uniform sampler2D u_tex_uv;\n"
    "in vec2 v_uv;\n"
    "out vec4 o_color;\n"
    "void main() {\n"
    "  float y = texture(u_tex_y, v_uv).r;\n"
    "  vec2 uv = texture(u_tex_uv, v_uv).rg - vec2(0.5, 0.5);\n"
    "  float c = 1.164383 * max(y - 0.062745, 0.0);\n"
    "  float r = c + 1.792741 * uv.y;\n"
    "  float g = c - 0.213249 * uv.x - 0.532909 * uv.y;\n"
    "  float b = c + 2.112402 * uv.x;\n"
    "  o_color = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);\n"
    "}\n";

static GLuint compile_shader(GLenum type, const char *src)
{
    GLuint sh = glCreateShader(type);
    if (sh == 0u) {
        return 0u;
    }
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(sh);
        return 0u;
    }
    return sh;
}

static bool str_contains_token(const char *haystack, const char *needle)
{
    return (haystack != NULL && needle != NULL && strstr(haystack, needle) != NULL);
}

TdcGlRenderer *tdc_gl_renderer_create(TdcGlCapabilities *out_caps)
{
    if (out_caps != NULL) {
        memset(out_caps, 0, sizeof(*out_caps));
    }

    TdcGlRenderer *gl = (TdcGlRenderer *)calloc(1u, sizeof(*gl));
    if (gl == NULL) {
        return NULL;
    }
    gl->display = EGL_NO_DISPLAY;
    gl->context = EGL_NO_CONTEXT;
    gl->surface = EGL_NO_SURFACE;

    PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)(uintptr_t)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (get_platform_display != NULL) {
        gl->display = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    }
    if (gl->display == EGL_NO_DISPLAY) {
        gl->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    }
    if (gl->display == EGL_NO_DISPLAY) {
        free(gl);
        return NULL;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(gl->display, &major, &minor)) {
        free(gl);
        return NULL;
    }

    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        tdc_gl_renderer_destroy(gl);
        return NULL;
    }

    const EGLint cfg_attribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig ecfg = NULL;
    EGLint num_cfg = 0;
    if (!eglChooseConfig(gl->display, cfg_attribs, &ecfg, 1, &num_cfg) || num_cfg == 0) {
        /* Retry with surfaceless config (no PBUFFER requirement). */
        const EGLint sl_attribs[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_NONE
        };
        if (!eglChooseConfig(gl->display, sl_attribs, &ecfg, 1, &num_cfg) || num_cfg == 0) {
            tdc_gl_renderer_destroy(gl);
            return NULL;
        }
    }

    const EGLint ctx_attribs[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 0,
        EGL_NONE
    };
    gl->context = eglCreateContext(gl->display, ecfg, EGL_NO_CONTEXT, ctx_attribs);
    if (gl->context == EGL_NO_CONTEXT) {
        tdc_gl_renderer_destroy(gl);
        return NULL;
    }

    const char *egl_exts = eglQueryString(gl->display, EGL_EXTENSIONS);
    bool surfaceless = str_contains_token(egl_exts, "EGL_KHR_surfaceless_context");
    if (!surfaceless) {
        const EGLint pb_attribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
        gl->surface = eglCreatePbufferSurface(gl->display, ecfg, pb_attribs);
    }

    if (!eglMakeCurrent(gl->display, gl->surface, gl->surface, gl->context)) {
        tdc_gl_renderer_destroy(gl);
        return NULL;
    }

    const char *ren = (const char *)glGetString(GL_RENDERER);
    const char *ver = (const char *)glGetString(GL_VERSION);
    gl->caps.available = true;
    (void)snprintf(gl->caps.renderer, sizeof(gl->caps.renderer), "%s", ren != NULL ? ren : "unknown");
    (void)snprintf(gl->caps.version, sizeof(gl->caps.version), "%s", ver != NULL ? ver : "unknown");
    gl->caps.is_hardware_gpu = (ren != NULL && strstr(ren, "llvmpipe") == NULL && strstr(ren, "softpipe") == NULL);
    gl->caps.ext_dmabuf_import = str_contains_token(egl_exts, "EGL_EXT_image_dma_buf_import");
    gl->caps.ext_native_fence_sync = str_contains_token(egl_exts, "EGL_ANDROID_native_fence_sync");

    GLuint vs = compile_shader(GL_VERTEX_SHADER, g_es_vert_src);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, g_es_frag_src);
    if (vs != 0u && fs != 0u) {
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        GLint linked = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
        if (linked) {
            gl->program = prog;
            gl->program_ready = true;
        } else {
            glDeleteProgram(prog);
        }
    }
    if (vs != 0u) glDeleteShader(vs);
    if (fs != 0u) glDeleteShader(fs);

    if (out_caps != NULL) {
        *out_caps = gl->caps;
    }
    return gl;
}

void tdc_gl_renderer_destroy(TdcGlRenderer *gl)
{
    if (gl == NULL) {
        return;
    }
    if (gl->display != EGL_NO_DISPLAY) {
        if (gl->context != EGL_NO_CONTEXT) {
            (void)eglMakeCurrent(gl->display, gl->surface, gl->surface, gl->context);
            if (gl->program != 0u) {
                glDeleteProgram(gl->program);
                gl->program = 0u;
            }
            (void)eglMakeCurrent(gl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(gl->display, gl->context);
        }
        if (gl->surface != EGL_NO_SURFACE) {
            eglDestroySurface(gl->display, gl->surface);
        }
        eglTerminate(gl->display);
    }
    free(gl);
}

const TdcGlCapabilities *tdc_gl_renderer_caps(const TdcGlRenderer *gl)
{
    return (gl != NULL) ? &gl->caps : NULL;
}

bool tdc_gl_renderer_program_ready(const TdcGlRenderer *gl)
{
    return gl != NULL && gl->program_ready;
}
