#ifndef TDC_CPU_RENDERER_H
#define TDC_CPU_RENDERER_H

#include "tdc/composition.h"
#include "tdc/diagnostics.h"
#include "slate.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Reference CPU video composer (Phase 6; owned by Agent A).
 *
 * Transforms decoded NV12 or I420 frames into target output dimensions using
 * Agent B's exact TdcCompositionRects math (rotation 0/90/180/270, Fit/Fill,
 * mirror, digital zoom, pan) and converts BT.709 YUV -> BGRA (for GTK4
 * GdkMemoryTexture preview) and optionally NV12/I420 (for PipeWire MemFd).
 */

typedef struct TdcCpuSourceFrame {
    uint32_t           width;
    uint32_t           height;
    TdcDiagVideoFormat format; /* TDC_DIAG_VIDEO_NV12 or TDC_DIAG_VIDEO_I420 */
    const uint8_t     *data;
    size_t             size;
} TdcCpuSourceFrame;

/* Composes src into tight BGRA dst (width * height * 4 bytes) using comp.
 * Letterbox/pillarbox regions outside destination rect are filled black (0,0,0,255). */
bool tdc_cpu_compose_bgra(const TdcCpuSourceFrame *src,
                          const TdcComposition *comp,
                          TdcCompositionTarget target,
                          uint32_t out_width,
                          uint32_t out_height,
                          uint8_t *out_bgra,
                          size_t out_cap);

/* Lossless pass-through for unchanged limited-range 4:2:0 CPU pictures.
 * Returns false when scaling, rotation or another conversion is needed. */
bool tdc_cpu_copy_native_nv12(const TdcCpuSourceFrame *src, const TdcComposition *comp,
                              uint32_t width, uint32_t height, uint8_t *dst, size_t capacity);

/* Composes src into tight BGRA, NV12, or I420 (BT.709) using a caller scratch BGRA buffer
 * (if out_fmt != TDC_SLATE_FMT_BGRA, scratch_bgra must hold out_width * out_height * 4 bytes). */
bool tdc_cpu_compose_output(const TdcCpuSourceFrame *src,
                            const TdcComposition *comp,
                            uint32_t out_width,
                            uint32_t out_height,
                            TdcSlateFormat out_fmt,
                            uint8_t *scratch_bgra,
                            size_t scratch_cap,
                            uint8_t *out_buf,
                            size_t out_cap);

#endif /* TDC_CPU_RENDERER_H */
