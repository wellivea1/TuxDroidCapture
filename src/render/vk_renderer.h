#ifndef TDC_VK_RENDERER_H
#define TDC_VK_RENDERER_H

#include "tdc/composition.h"
#include "tdc/diagnostics.h"
#include "cpu_renderer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Dedicated-owner Vulkan GPU 4-scaler renderer & hardware capability probe
 * (Phase 7; owned by Agent A; reconciled ARCHITECTURE.md §5.4 & §5.5).
 *
 * Enforces:
 *   - Single Vulkan logical device + single graphics queue ownership.
 *   - Prefers real hardware GPUs (discrete -> integrated, e.g. RADV Phoenix2)
 *     over software rasterizers (llvmpipe).
 *   - Full GPU offscreen 3-pass pipeline using compiled SPIR-V shaders:
 *       Pass 1: color.frag.spv (NV12/I420 BT.709 -> oriented/mirrored RGBA)
 *       Pass 2: scale.frag.spv (EWA Lanczos Sharp 2048-LUT / Separable Lanczos-3 /
 *                               Bilinear / Nearest + Fit/Fill/Zoom/Pan -> BGRA)
 *       Pass 3: nv12_pack.frag.spv (BT.709 limited-range GPU Y + UV packing -> NV12)
 */

#define TDC_EWA_LUT_ENTRIES 2048u

typedef struct TdcVkCapabilities {
    bool     available;
    bool     is_hardware_gpu;
    char     device_name[256];
    uint32_t api_version;
    uint32_t vendor_id;
    uint32_t device_id;
    bool     ext_external_memory_fd;
    bool     ext_dmabuf;
    bool     ext_drm_format_modifier;
    bool     ext_external_fence_fd;
    bool     ext_timeline_semaphore;
} TdcVkCapabilities;

typedef struct TdcVkRenderer TdcVkRenderer;

/* Fills out_lut[2048] with the mpv/WinDroidCapture ewa_lanczossharp Jinc kernel. */
void tdc_ewa_lanczos_sharp_lut(float out_lut[TDC_EWA_LUT_ENTRIES]);

/* Initializes Vulkan device, graphics pipelines, EWA 1D LUT texture, and SPIR-V
 * shader modules from shader_dir (quad.vert.spv, color.frag.spv, scale.frag.spv,
 * nv12_pack.frag.spv). */
TdcVkRenderer *tdc_vk_renderer_create(const char *shader_dir,
                                      TdcVkCapabilities *out_caps);

void tdc_vk_renderer_destroy(TdcVkRenderer *vk);

const TdcVkCapabilities *tdc_vk_renderer_caps(const TdcVkRenderer *vk);
bool                     tdc_vk_renderer_shaders_ready(const TdcVkRenderer *vk);

/* Executes the full GPU composition pipeline on the owning thread:
 *   - Always renders out_width x out_height BGRA into out_bgra (if non-NULL)
 *   - Also runs GPU nv12_pack.frag.spv into out_nv12 (if non-NULL)
 *   - Supports all 4 TdcScaler modes (EWA Lanczos Sharp, Lanczos 3, Bilinear, Nearest)
 * Returns true on GPU execution success, false to trigger CPU fallback. */
bool tdc_vk_renderer_compose(TdcVkRenderer *vk,
                             const TdcCpuSourceFrame *src,
                             const TdcComposition *comp,
                             TdcCompositionTarget target,
                             uint32_t out_width,
                             uint32_t out_height,
                             uint8_t *out_bgra,
                             size_t out_bgra_cap,
                             uint8_t *out_nv12,
                             size_t out_nv12_cap);

/* Executes output + optional separate-scaler/size preview composition in a
 * SINGLE Vulkan submission (1 YUV upload, 1 color/rotate pass, persistent
 * output and preview targets, cached readback, 1 fence wait). */
bool tdc_vk_renderer_compose_dual(TdcVkRenderer *vk,
                                  const TdcCpuSourceFrame *src,
                                  const TdcComposition *comp,
                                  uint32_t out_width,
                                  uint32_t out_height,
                                  uint8_t *out_bgra,
                                  size_t out_bgra_cap,
                                  uint8_t *out_nv12,
                                  size_t out_nv12_cap,
                                  uint32_t prev_width,
                                  uint32_t prev_height,
                                  uint8_t *prev_bgra,
                                  size_t prev_bgra_cap);

/* Zero-copy DMA-BUF input (VA-API -> DRM_PRIME -> Vulkan) & preview export
 * (Vulkan -> linear BGRA DMA-BUF + explicit SYNC_FD -> GTK4). */
typedef void (*TdcVkHwReleaseFn)(void *user_data);

typedef struct TdcVkDmaBufInput {
    uint32_t width;
    uint32_t height;
    uint32_t plane_count; /* 2 for NV12 (Y + UV) */
    int      fds[2];
    uint32_t offsets[2];
    uint32_t pitches[2];
    uint64_t modifiers[2];
    uint64_t obj_sizes[2];
    uint32_t obj_indices[2];
} TdcVkDmaBufInput;

typedef struct TdcVkDmaBufPreview {
    uint32_t width;
    uint32_t height;
    uint32_t drm_fourcc;
    uint64_t drm_modifier;
    int      dmabuf_fd;       /* Owned by release_ctx; valid until tdc_vk_dmabuf_preview_release */
    uint32_t offset;
    uint32_t stride;
    int      acquire_sync_fd; /* >= 0 for async GPU fence, or -1 if GPU work already complete */
    void    *release_ctx;     /* Pass to tdc_vk_dmabuf_preview_release() when done */
} TdcVkDmaBufPreview;

typedef struct TdcVkComposeRequest {
    const TdcCpuSourceFrame *cpu_src;
    const TdcVkDmaBufInput  *dmabuf_src;
    /* Optional ownership handoff for dmabuf_src backing frame across async GPU submission:
     * invoked automatically when GPU finishes (only if tdc_vk_renderer_compose_ex returns true). */
    TdcVkHwReleaseFn         hw_release_fn;
    void                    *hw_release_ud;

    const TdcComposition    *comp;
    TdcCompositionTarget     primary_target;

    uint32_t                 out_width;
    uint32_t                 out_height;
    uint8_t                 *out_bgra;
    size_t                   out_bgra_cap;
    uint8_t                 *out_nv12;
    size_t                   out_nv12_cap;

    uint32_t                 prev_width;
    uint32_t                 prev_height;
    uint8_t                 *prev_bgra;
    size_t                   prev_bgra_cap;
    TdcVkDmaBufPreview      *prev_dmabuf_out;
    bool                     prev_same_as_output;
    /* Independent image sizes when V4L2 differs from negotiated PipeWire. */
    bool                     secondary_output;
} TdcVkComposeRequest;

bool tdc_vk_renderer_can_import_dmabuf(const TdcVkRenderer *vk);
bool tdc_vk_renderer_can_export_dmabuf(const TdcVkRenderer *vk);
void tdc_vk_dmabuf_preview_release(void *release_ctx);
bool tdc_vk_renderer_compose_ex(TdcVkRenderer *vk, const TdcVkComposeRequest *req);

#endif /* TDC_VK_RENDERER_H */
