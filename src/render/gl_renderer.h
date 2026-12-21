#ifndef TDC_GL_RENDERER_H
#define TDC_GL_RENDERER_H

#include "tdc/composition.h"
#include "tdc/diagnostics.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Surfaceless headless EGL + OpenGL ES 3.0 fallback renderer (Phase 7;
 * owned by Agent A; reconciled ARCHITECTURE.md §5.5).
 *
 * Used when Vulkan is unavailable or lacks required extensions, while still
 * accelerating BT.709 YUV->RGBA conversion, rotation, mirror, and scaling
 * before falling back to cpu_renderer.c.
 */

typedef struct TdcGlCapabilities {
    bool available;
    bool is_hardware_gpu;
    char renderer[128];
    char version[128];
    bool ext_dmabuf_import;
    bool ext_native_fence_sync;
} TdcGlCapabilities;

typedef struct TdcGlRenderer TdcGlRenderer;

TdcGlRenderer *tdc_gl_renderer_create(TdcGlCapabilities *out_caps);
void           tdc_gl_renderer_destroy(TdcGlRenderer *gl);

const TdcGlCapabilities *tdc_gl_renderer_caps(const TdcGlRenderer *gl);
bool                     tdc_gl_renderer_program_ready(const TdcGlRenderer *gl);

#endif /* TDC_GL_RENDERER_H */
