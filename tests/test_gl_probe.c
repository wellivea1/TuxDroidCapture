#include "gl_renderer.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    TdcGlCapabilities caps;
    TdcGlRenderer *gl = tdc_gl_renderer_create(&caps);
    if (gl == NULL) {
        puts("SKIP: No headless EGL/GLES3 device available");
        return 77;
    }

    printf("EGL/GLES3 GPU: %s | %s (hw=%d, dmabuf=%d, fence=%d, prog=%d)\n",
           caps.renderer, caps.version,
           caps.is_hardware_gpu ? 1 : 0,
           caps.ext_dmabuf_import ? 1 : 0,
           caps.ext_native_fence_sync ? 1 : 0,
           tdc_gl_renderer_program_ready(gl) ? 1 : 0);

    assert(caps.available);
    assert(tdc_gl_renderer_program_ready(gl));

    tdc_gl_renderer_destroy(gl);
    puts("test_gl_probe: PASS");
    return 0;
}
