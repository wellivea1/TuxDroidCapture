#include "cpu_renderer.h"

#include <math.h>
#include <string.h>

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

/* Rotation by a quarter turn exchanges the sampling axes. Each source
 * coordinate still depends on only one output coordinate, so compute
 * the two sample indices and weight once per column or row. */
typedef struct {
    uint32_t lo, hi;
    double weight;
} AxisSample;

static inline AxisSample axis_sample(double uv, uint32_t size, bool nearest)
{
    double pos = uv * size - (nearest ? 0.0 : 0.5);
    if (pos < 0) pos = 0;
    if (pos > size - 1) pos = size - 1;
    uint32_t lo = (uint32_t)pos;
    return (AxisSample){lo, lo + 1 < size ? lo + 1 : lo, pos - lo};
}

/* Maps oriented+mirrored normalized source point (ou, ov) back to unrotated raw sensor (su, sv). */
static inline void unorient_uv(double ou,
                               double ov,
                               TdcRotation rot,
                               bool mirror,
                               double *out_su,
                               double *out_sv)
{
    double u = mirror ? (1.0 - ou) : ou;
    double v = ov;
    switch (rot) {
    case TDC_ROTATION_90:
        *out_su = v;
        *out_sv = 1.0 - u;
        break;
    case TDC_ROTATION_180:
        *out_su = 1.0 - u;
        *out_sv = 1.0 - v;
        break;
    case TDC_ROTATION_270:
        *out_su = 1.0 - v;
        *out_sv = u;
        break;
    case TDC_ROTATION_0:
    default:
        *out_su = u;
        *out_sv = v;
        break;
    }
}

/* BT.709 limited-range YUV -> BGRA8888 (B, G, R, A). */
static inline void yuv709_to_bgra(uint8_t yv, uint8_t uv, uint8_t vv, uint8_t dst[4])
{
    int c = (int)yv - 16;
    int d = (int)uv - 128;
    int e = (int)vv - 128;
    if (c < 0) c = 0;

    /* Fixed-point BT.709 limited-range matrix (scaled by 256):
     * R = 1.164*C + 1.793*E
     * G = 1.164*C - 0.213*D - 0.533*E
     * B = 1.164*C + 2.112*D */
    int c298 = 298 * c;
    int r = (c298 + 459 * e + 128) >> 8;
    int g = (c298 - 55 * d - 136 * e + 128) >> 8;
    int b = (c298 + 541 * d + 128) >> 8;

    dst[0] = clamp_u8(b);
    dst[1] = clamp_u8(g);
    dst[2] = clamp_u8(r);
    dst[3] = 255u;
}

bool tdc_cpu_compose_bgra(const TdcCpuSourceFrame *src,
                          const TdcComposition *comp,
                          TdcCompositionTarget target,
                          uint32_t out_width,
                          uint32_t out_height,
                          uint8_t *out_bgra,
                          size_t out_cap)
{
    if (src == NULL || src->data == NULL || comp == NULL || out_bgra == NULL
        || src->width < 2u || src->height < 2u || out_width < 2u || out_height < 2u) {
        return false;
    }
    if (src->format != TDC_DIAG_VIDEO_NV12 && src->format != TDC_DIAG_VIDEO_I420) {
        return false;
    }

    size_t min_src = (size_t)src->width * (size_t)src->height
                   + 2u * (size_t)((src->width + 1u) / 2u) * (size_t)((src->height + 1u) / 2u);
    if (src->size < min_src) {
        return false;
    }

    size_t needed = (size_t)out_width * (size_t)out_height * 4u;
    if (out_cap < needed) {
        return false;
    }

    TdcSize src_sz = { .width = src->width, .height = src->height };
    TdcSize dst_sz = { .width = out_width, .height = out_height };
    TdcCompositionRects rects;
    if (tdc_composition_rects(comp, src_sz, dst_sz, &rects) != TDC_OK) {
        return false;
    }

    double downscale = 1.0;
    if (rects.destination.width > 0.0 && rects.oriented_source_size.width > 0u) {
        double dst_px_w = rects.destination.width * (double)out_width;
        if (dst_px_w > 0.0) {
            downscale = ((double)rects.oriented_source_size.width * rects.source.width) / dst_px_w;
        }
    }
    TdcScalerSelection ssel;
    bool use_nearest = false;
    if (tdc_composition_select_scaler(comp, target, downscale, true, &ssel) == TDC_OK) {
        use_nearest = (ssel.effective == TDC_SCALER_NEAREST);
    }

    uint32_t dx0 = (uint32_t)floor(rects.destination.x * (double)out_width);
    uint32_t dy0 = (uint32_t)floor(rects.destination.y * (double)out_height);
    uint32_t dx1 = (uint32_t)ceil((rects.destination.x + rects.destination.width) * (double)out_width);
    uint32_t dy1 = (uint32_t)ceil((rects.destination.y + rects.destination.height) * (double)out_height);
    if (dx1 > out_width) dx1 = out_width;
    if (dy1 > out_height) dy1 = out_height;
    if (dx0 || dy0 || dx1 < out_width || dy1 < out_height) {
        /* Only letterboxing needs a black background. */
        for (size_t i = 0; i < needed; i += 4) {
            out_bgra[i] = out_bgra[i + 1] = out_bgra[i + 2] = 0;
            out_bgra[i + 3] = 255;
        }
    }
    if (dx1 <= dx0 || dy1 <= dy0) {
        return true;
    }

    double inv_dw = 1.0 / (double)(dx1 - dx0);
    double inv_dh = 1.0 / (double)(dy1 - dy0);

    bool swap = rects.rotation == TDC_ROTATION_90 || rects.rotation == TDC_ROTATION_270;
    uint32_t w = src->width, h = src->height;
    bool native = rects.rotation == TDC_ROTATION_0 && !rects.mirror
                  && w == out_width && h == out_height
                  && rects.source.width == 1.0 && rects.source.height == 1.0;
    uint32_t cw = (w + 1u) / 2u;
    const uint8_t *u = src->data + (size_t)w * h;
    bool nv12 = src->format == TDC_DIAG_VIDEO_NV12;
    const uint8_t *v = u + (nv12 ? 1 : (size_t)cw * ((h + 1u) / 2u));
    unsigned chroma_step = nv12 ? 2 : 1;

    /* Bound scratch storage even for large canvases. */
    enum { TILE = 512 };
    AxisSample columns[TILE];
    for (uint32_t left = dx0; left < dx1; left += TILE) {
        uint32_t count = dx1 - left < TILE ? dx1 - left : TILE;
        for (uint32_t i = 0; i < count; ++i) {
            double norm = ((double)(left + i - dx0) + 0.5) * inv_dw;
            double ou = rects.source.x + norm * rects.source.width;
            double su, sv;
            unorient_uv(ou, 0, rects.rotation, rects.mirror, &su, &sv);
            columns[i] = axis_sample(swap ? sv : su, swap ? h : w, use_nearest);
        }
        for (uint32_t dy = dy0; dy < dy1; ++dy) {
            double norm = ((double)(dy - dy0) + 0.5) * inv_dh;
            double ov = rects.source.y + norm * rects.source.height;
            double su, sv;
            unorient_uv(0, ov, rects.rotation, rects.mirror, &su, &sv);
            AxisSample row = axis_sample(swap ? su : sv, swap ? w : h, use_nearest);
            uint8_t *dst = out_bgra + ((size_t)dy * out_width + left) * 4;
            if (native) {
                /* Unit-scale luma is exact. Retain the reference chroma
                 * coordinates even at floating-point rounding boundaries. */
                const uint8_t *luma = src->data + (size_t)dy * w + left;
                size_t base = (size_t)(row.lo / 2) * cw * chroma_step;
                for (uint32_t i = 0; i < count; ++i) {
                    size_t c = base + (columns[i].lo / 2) * chroma_step;
                    yuv709_to_bgra(luma[i], u[c], v[c], dst + i * 4);
                }
                continue;
            }
            for (uint32_t i = 0; i < count; ++i) {
                AxisSample x = swap ? row : columns[i];
                AxisSample y = swap ? columns[i] : row;
                const uint8_t *top = src->data + (size_t)y.lo * w;
                uint8_t luma = top[x.lo];
                if (!use_nearest) {
                    const uint8_t *bottom = src->data + (size_t)y.hi * w;
                    double a = top[x.lo] * (1 - x.weight) + top[x.hi] * x.weight;
                    double b = bottom[x.lo] * (1 - x.weight) + bottom[x.hi] * x.weight;
                    luma = (uint8_t)(a * (1 - y.weight) + b * y.weight + 0.5);
                }
                size_t c = ((size_t)(y.lo / 2) * cw + x.lo / 2) * chroma_step;
                yuv709_to_bgra(luma, u[c], v[c], dst + i * 4);
            }
        }
    }

    return true;
}

bool tdc_cpu_copy_native_nv12(const TdcCpuSourceFrame *src, const TdcComposition *comp,
                              uint32_t width, uint32_t height, uint8_t *dst, size_t capacity)
{
    size_t size = tdc_slate_buffer_size(width, height, TDC_SLATE_FMT_NV12);
    if (!src || !src->data || !dst || !size || capacity < size || src->size < size
        || width != src->width || height != src->height || !comp
        || comp->transform.rotation != TDC_ROTATION_0 || comp->transform.mirror
        || comp->digital_zoom != 1.0 || tdc_composition_validate(comp) != TDC_OK)
        return false;
    if (src->format == TDC_DIAG_VIDEO_NV12) {
        memcpy(dst, src->data, size);
        return true;
    }
    if (src->format != TDC_DIAG_VIDEO_I420)
        return false;
    size_t y = (size_t)width * height;
    memcpy(dst, src->data, y);
    const uint8_t *u = src->data + y;
    const uint8_t *v = u + y / 4;
    for (size_t i = 0; i < y / 4; ++i) {
        dst[y + 2 * i] = u[i];
        dst[y + 2 * i + 1] = v[i];
    }
    return true;
}

bool tdc_cpu_compose_output(const TdcCpuSourceFrame *src,
                            const TdcComposition *comp,
                            uint32_t out_width,
                            uint32_t out_height,
                            TdcSlateFormat out_fmt,
                            uint8_t *scratch_bgra,
                            size_t scratch_cap,
                            uint8_t *out_buf,
                            size_t out_cap)
{
    size_t req = tdc_slate_buffer_size(out_width, out_height, out_fmt);
    if (req == 0u || out_buf == NULL || out_cap < req) {
        return false;
    }

    if (out_fmt == TDC_SLATE_FMT_BGRA) {
        return tdc_cpu_compose_bgra(src, comp, TDC_COMPOSITION_OUTPUT,
                                    out_width, out_height, out_buf, out_cap);
    }

    size_t bgra_bytes = (size_t)out_width * (size_t)out_height * 4u;
    if (scratch_bgra == NULL || scratch_cap < bgra_bytes) {
        return false;
    }
    if (!tdc_cpu_compose_bgra(src, comp, TDC_COMPOSITION_OUTPUT,
                              out_width, out_height, scratch_bgra, scratch_cap)) {
        return false;
    }

    if (out_fmt == TDC_SLATE_FMT_NV12) {
        tdc_bgra_to_nv12_bt709(scratch_bgra, out_width, out_height, out_buf);
        return true;
    }
    if (out_fmt == TDC_SLATE_FMT_I420) {
        tdc_bgra_to_i420_bt709(scratch_bgra, out_width, out_height, out_buf);
        return true;
    }
    return false;
}
