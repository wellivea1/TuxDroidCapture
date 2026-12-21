#include "cpu_renderer.h"

#include <math.h>
#include <string.h>

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

static inline void sample_yuv_nearest(const TdcCpuSourceFrame *src,
                                      double u,
                                      double v,
                                      uint8_t *out_y,
                                      uint8_t *out_u,
                                      uint8_t *out_v)
{
    uint32_t w = src->width;
    uint32_t h = src->height;
    int sx = (int)floor(u * (double)w);
    int sy = (int)floor(v * (double)h);
    if (sx < 0) sx = 0;
    if (sx >= (int)w) sx = (int)w - 1;
    if (sy < 0) sy = 0;
    if (sy >= (int)h) sy = (int)h - 1;

    size_t y_size = (size_t)w * (size_t)h;
    *out_y = src->data[(size_t)sy * w + (size_t)sx];

    uint32_t cx = (uint32_t)sx / 2u;
    uint32_t cy = (uint32_t)sy / 2u;
    uint32_t cw = (w + 1u) / 2u;
    uint32_t ch = (h + 1u) / 2u;

    if (src->format == TDC_DIAG_VIDEO_NV12) {
        size_t off = y_size + (size_t)cy * w + (size_t)cx * 2u;
        *out_u = src->data[off];
        *out_v = src->data[off + 1u];
    } else {
        size_t u_off = y_size + (size_t)cy * cw + cx;
        size_t v_off = y_size + (size_t)cw * ch + (size_t)cy * cw + cx;
        *out_u = src->data[u_off];
        *out_v = src->data[v_off];
    }
}

static inline void sample_yuv_bilinear(const TdcCpuSourceFrame *src,
                                       double u,
                                       double v,
                                       uint8_t *out_y,
                                       uint8_t *out_u,
                                       uint8_t *out_v)
{
    uint32_t w = src->width;
    uint32_t h = src->height;
    double fx = u * (double)w - 0.5;
    double fy = v * (double)h - 0.5;
    if (fx < 0.0) fx = 0.0;
    if (fy < 0.0) fy = 0.0;
    if (fx > (double)(w - 1u)) fx = (double)(w - 1u);
    if (fy > (double)(h - 1u)) fy = (double)(h - 1u);

    uint32_t x0 = (uint32_t)fx;
    uint32_t y0 = (uint32_t)fy;
    uint32_t x1 = (x0 + 1u < w) ? (x0 + 1u) : x0;
    uint32_t y1 = (y0 + 1u < h) ? (y0 + 1u) : y0;
    double tx = fx - (double)x0;
    double ty = fy - (double)y0;

    double y00 = (double)src->data[(size_t)y0 * w + x0];
    double y10 = (double)src->data[(size_t)y0 * w + x1];
    double y01 = (double)src->data[(size_t)y1 * w + x0];
    double y11 = (double)src->data[(size_t)y1 * w + x1];
    double ym = (y00 * (1.0 - tx) + y10 * tx) * (1.0 - ty)
              + (y01 * (1.0 - tx) + y11 * tx) * ty;
    *out_y = clamp_u8((int)llround(ym));

    /* Chroma sampled at corresponding half-res coordinate. */
    uint32_t cw = (w + 1u) / 2u;
    uint32_t ch = (h + 1u) / 2u;
    uint32_t cx = (x0 / 2u < cw) ? (x0 / 2u) : (cw - 1u);
    uint32_t cy = (y0 / 2u < ch) ? (y0 / 2u) : (ch - 1u);
    size_t y_size = (size_t)w * (size_t)h;
    if (src->format == TDC_DIAG_VIDEO_NV12) {
        size_t off = y_size + (size_t)cy * w + (size_t)cx * 2u;
        *out_u = src->data[off];
        *out_v = src->data[off + 1u];
    } else {
        size_t u_off = y_size + (size_t)cy * cw + cx;
        size_t v_off = y_size + (size_t)cw * ch + (size_t)cy * cw + cx;
        *out_u = src->data[u_off];
        *out_v = src->data[v_off];
    }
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

    /* Pre-fill opaque black background for letterbox/pillarbox margins. */
    for (size_t i = 0u; i < needed; i += 4u) {
        out_bgra[i + 0u] = 0u;
        out_bgra[i + 1u] = 0u;
        out_bgra[i + 2u] = 0u;
        out_bgra[i + 3u] = 255u;
    }

    uint32_t dx0 = (uint32_t)floor(rects.destination.x * (double)out_width);
    uint32_t dy0 = (uint32_t)floor(rects.destination.y * (double)out_height);
    uint32_t dx1 = (uint32_t)ceil((rects.destination.x + rects.destination.width) * (double)out_width);
    uint32_t dy1 = (uint32_t)ceil((rects.destination.y + rects.destination.height) * (double)out_height);
    if (dx1 > out_width) dx1 = out_width;
    if (dy1 > out_height) dy1 = out_height;
    if (dx1 <= dx0 || dy1 <= dy0) {
        return true;
    }

    double inv_dw = 1.0 / (double)(dx1 - dx0);
    double inv_dh = 1.0 / (double)(dy1 - dy0);

    for (uint32_t dy = dy0; dy < dy1; ++dy) {
        double v_norm = ((double)(dy - dy0) + 0.5) * inv_dh;
        double ov = rects.source.y + v_norm * rects.source.height;
        uint8_t *row = out_bgra + (size_t)dy * out_width * 4u;

        for (uint32_t dx = dx0; dx < dx1; ++dx) {
            double u_norm = ((double)(dx - dx0) + 0.5) * inv_dw;
            double ou = rects.source.x + u_norm * rects.source.width;

            double su = 0.0, sv = 0.0;
            unorient_uv(ou, ov, rects.rotation, rects.mirror, &su, &sv);

            uint8_t yv = 16u, uv = 128u, vv = 128u;
            if (use_nearest) {
                sample_yuv_nearest(src, su, sv, &yv, &uv, &vv);
            } else {
                sample_yuv_bilinear(src, su, sv, &yv, &uv, &vv);
            }
            yuv709_to_bgra(yv, uv, vv, row + (size_t)dx * 4u);
        }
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
