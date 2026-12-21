#ifndef TDC_SLATE_H
#define TDC_SLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum TdcSlateKind {
    TDC_SLATE_STOPPED = 0,
    TDC_SLATE_RECONFIGURING = 1
} TdcSlateKind;

typedef enum TdcSlateFormat {
    TDC_SLATE_FMT_BGRA = 0,
    TDC_SLATE_FMT_NV12 = 1,
    TDC_SLATE_FMT_I420 = 2
} TdcSlateFormat;

/* Required byte size for an even width x height slate buffer. Returns 0 if invalid. */
size_t tdc_slate_buffer_size(uint32_t width, uint32_t height, TdcSlateFormat fmt);

/* Renders a centered neutral slate into dst (must be >= tdc_slate_buffer_size).
 * Must run on a non-RT thread (uses Cairo/Pango); PipeWire RT threads consume
 * only the pre-rendered immutable buffer. */
bool tdc_slate_render(TdcSlateKind kind,
                      uint32_t width,
                      uint32_t height,
                      TdcSlateFormat fmt,
                      uint8_t *dst,
                      size_t dst_cap);

/* Converts tight BGRA (little-endian B,G,R,A) into BT.709 limited-range NV12 or I420. */
void tdc_bgra_to_nv12_bt709(const uint8_t *bgra, uint32_t w, uint32_t h, uint8_t *nv12);
void tdc_bgra_to_i420_bt709(const uint8_t *bgra, uint32_t w, uint32_t h, uint8_t *i420);

/* Draws the pure-vector Tux Droid emblem centered at (cx, cy) with side length size. */
struct _cairo;
void tdc_slate_draw_brand_emblem(struct _cairo *cr, double cx, double cy, double size);

#endif /* TDC_SLATE_H */
