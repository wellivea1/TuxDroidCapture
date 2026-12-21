#include "slate.h"

#include "tdc/protocol.h"

#include <cairo.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>

static uint8_t clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

size_t tdc_slate_buffer_size(uint32_t width, uint32_t height, TdcSlateFormat fmt) {
    if (!tdc_wire_frame_shape_valid(width, height)) {
        return 0u;
    }
    size_t pixels = (size_t)width * (size_t)height;
    switch (fmt) {
    case TDC_SLATE_FMT_BGRA:
        return pixels * 4u;
    case TDC_SLATE_FMT_NV12:
    case TDC_SLATE_FMT_I420:
        return pixels + (pixels / 2u);
    default:
        return 0u;
    }
}

void tdc_bgra_to_nv12_bt709(const uint8_t *p, uint32_t w, uint32_t h, uint8_t *dst) {
    uint8_t *uv = dst + (size_t)w * (size_t)h;
    size_t row_bytes = (size_t)w * 4u;
    for (uint32_t y = 0u; y < h; y += 2u) {
        const uint8_t *r0 = p + (size_t)y * row_bytes;
        const uint8_t *r1 = r0 + row_bytes;
        uint8_t *y0 = dst + (size_t)y * (size_t)w;
        uint8_t *y1 = y0 + w;
        uint8_t *uv_row = uv + (size_t)(y >> 1) * (size_t)w;
        for (uint32_t x = 0u; x < w; x += 2u) {
            const uint8_t *q00 = r0 + (size_t)x * 4u;
            const uint8_t *q01 = q00 + 4u;
            const uint8_t *q10 = r1 + (size_t)x * 4u;
            const uint8_t *q11 = q10 + 4u;
            y0[x]      = clamp_u8(((47 * q00[2] + 157 * q00[1] + 16 * q00[0] + 128) >> 8) + 16);
            y0[x + 1u] = clamp_u8(((47 * q01[2] + 157 * q01[1] + 16 * q01[0] + 128) >> 8) + 16);
            y1[x]      = clamp_u8(((47 * q10[2] + 157 * q10[1] + 16 * q10[0] + 128) >> 8) + 16);
            y1[x + 1u] = clamp_u8(((47 * q11[2] + 157 * q11[1] + 16 * q11[0] + 128) >> 8) + 16);
            int b = (q00[0] + q01[0] + q10[0] + q11[0]) >> 2;
            int g = (q00[1] + q01[1] + q10[1] + q11[1]) >> 2;
            int r = (q00[2] + q01[2] + q10[2] + q11[2]) >> 2;
            uv_row[x]      = clamp_u8(((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128);
            uv_row[x + 1u] = clamp_u8(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128);
        }
    }
}

void tdc_bgra_to_i420_bt709(const uint8_t *p, uint32_t w, uint32_t h, uint8_t *dst) {
    size_t y_bytes = (size_t)w * (size_t)h;
    size_t uv_plane = y_bytes / 4u;
    uint8_t *u_dst = dst + y_bytes;
    uint8_t *v_dst = u_dst + uv_plane;
    size_t row_bytes = (size_t)w * 4u;
    uint32_t half_w = w >> 1;
    for (uint32_t y = 0u; y < h; y += 2u) {
        const uint8_t *r0 = p + (size_t)y * row_bytes;
        const uint8_t *r1 = r0 + row_bytes;
        uint8_t *y0 = dst + (size_t)y * (size_t)w;
        uint8_t *y1 = y0 + w;
        uint8_t *u_row = u_dst + (size_t)(y >> 1) * (size_t)half_w;
        uint8_t *v_row = v_dst + (size_t)(y >> 1) * (size_t)half_w;
        for (uint32_t x = 0u; x < w; x += 2u) {
            const uint8_t *q00 = r0 + (size_t)x * 4u;
            const uint8_t *q01 = q00 + 4u;
            const uint8_t *q10 = r1 + (size_t)x * 4u;
            const uint8_t *q11 = q10 + 4u;
            y0[x]      = clamp_u8(((47 * q00[2] + 157 * q00[1] + 16 * q00[0] + 128) >> 8) + 16);
            y0[x + 1u] = clamp_u8(((47 * q01[2] + 157 * q01[1] + 16 * q01[0] + 128) >> 8) + 16);
            y1[x]      = clamp_u8(((47 * q10[2] + 157 * q10[1] + 16 * q10[0] + 128) >> 8) + 16);
            y1[x + 1u] = clamp_u8(((47 * q11[2] + 157 * q11[1] + 16 * q11[0] + 128) >> 8) + 16);
            int b = (q00[0] + q01[0] + q10[0] + q11[0]) >> 2;
            int g = (q00[1] + q01[1] + q10[1] + q11[1]) >> 2;
            int r = (q00[2] + q01[2] + q10[2] + q11[2]) >> 2;
            u_row[x >> 1] = clamp_u8(((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128);
            v_row[x >> 1] = clamp_u8(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128);
        }
    }
}

bool tdc_slate_render(TdcSlateKind kind,
                      uint32_t width,
                      uint32_t height,
                      TdcSlateFormat fmt,
                      uint8_t *dst,
                      size_t dst_cap) {
    size_t needed = tdc_slate_buffer_size(width, height, fmt);
    if (needed == 0u || dst == NULL || dst_cap < needed) {
        return false;
    }

    size_t bgra_bytes = (size_t)width * (size_t)height * 4u;
    uint8_t *bgra = (fmt == TDC_SLATE_FMT_BGRA) ? dst : malloc(bgra_bytes);
    if (bgra == NULL) {
        return false;
    }

    int stride = (int)(width * 4u);
    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        bgra, CAIRO_FORMAT_ARGB32, (int)width, (int)height, stride);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        if (bgra != dst) {
            free(bgra);
        }
        return false;
    }

    cairo_t *cr = cairo_create(surface);
    /* Neutral dark charcoal background matching TuxDroid dark workspace (#191B1E). */
    cairo_set_source_rgb(cr, 25.0 / 255.0, 27.0 / 255.0, 30.0 / 255.0);
    cairo_paint(cr);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    const char *title = (kind == TDC_SLATE_RECONFIGURING)
        ? "Applying source changes\xe2\x80\xa6"
        : "TuxDroid Camera stopped";
    const char *subtitle = (kind == TDC_SLATE_RECONFIGURING)
        ? "Waiting for a valid frame at the new configuration"
        : "Open TuxDroid Capture and press Start capture";

    PangoFontDescription *title_font = pango_font_description_new();
    pango_font_description_set_family(title_font, "Sans");
    pango_font_description_set_weight(title_font, PANGO_WEIGHT_SEMIBOLD);
    double title_px = (double)height / 24.0;
    if (title_px < 14.0) title_px = 14.0;
    pango_font_description_set_absolute_size(title_font, title_px * PANGO_SCALE);

    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    pango_layout_set_width(layout, (int)((double)width * 0.85 * PANGO_SCALE));
    pango_layout_set_font_description(layout, title_font);
    pango_layout_set_text(layout, title, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);

    PangoLayout *sub_layout = pango_cairo_create_layout(cr);
    PangoFontDescription *sub_font = pango_font_description_new();
    pango_font_description_set_family(sub_font, "Sans");
    pango_font_description_set_weight(sub_font, PANGO_WEIGHT_NORMAL);
    double sub_px = title_px * 0.65;
    if (sub_px < 11.0) sub_px = 11.0;
    pango_font_description_set_absolute_size(sub_font, sub_px * PANGO_SCALE);

    pango_layout_set_alignment(sub_layout, PANGO_ALIGN_CENTER);
    pango_layout_set_width(sub_layout, (int)((double)width * 0.85 * PANGO_SCALE));
    pango_layout_set_font_description(sub_layout, sub_font);
    pango_layout_set_text(sub_layout, subtitle, -1);

    int sw = 0, sh = 0;
    pango_layout_get_pixel_size(sub_layout, &sw, &sh);

    double gap = title_px * 0.45;
    double total_h = (double)th + gap + (double)sh;
    double top_y = ((double)height - total_h) * 0.5;
    double left_x = ((double)width * 0.075);

    cairo_set_source_rgb(cr, 232.0 / 255.0, 234.0 / 255.0, 237.0 / 255.0);
    cairo_move_to(cr, left_x, top_y);
    pango_cairo_show_layout(cr, layout);

    cairo_set_source_rgb(cr, 158.0 / 255.0, 166.0 / 255.0, 176.0 / 255.0);
    cairo_move_to(cr, left_x, top_y + (double)th + gap);
    pango_cairo_show_layout(cr, sub_layout);

    cairo_surface_flush(surface);

    pango_font_description_free(sub_font);
    pango_font_description_free(title_font);
    g_object_unref(sub_layout);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);

    if (fmt == TDC_SLATE_FMT_NV12) {
        tdc_bgra_to_nv12_bt709(bgra, width, height, dst);
        free(bgra);
    } else if (fmt == TDC_SLATE_FMT_I420) {
        tdc_bgra_to_i420_bt709(bgra, width, height, dst);
        free(bgra);
    }
    return true;
}
