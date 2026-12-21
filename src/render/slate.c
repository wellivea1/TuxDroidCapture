#include "slate.h"

#include "tdc/protocol.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

/* Draw the Option B (Tux Droid) pure-vector emblem in Cairo on a 128x128 local grid. */
void tdc_slate_draw_brand_emblem(cairo_t *cr, double cx, double cy, double size) {
    const double s = size / 128.0;
    const double base_angle = 15.0 * (M_PI / 180.0);
    const double r_outer = 19.5;
    const double r_inner = 6.2;
    const double half_g = 1.1;

    cairo_save(cr);
    cairo_translate(cr, cx - size * 0.5, cy - size * 0.5);
    cairo_scale(cr, s, s);

    /* Subtle dark badge tile so the emblem lifts gently off #191B1E slate */
    draw_rounded_rect(cr, 0.0, 0.0, 128.0, 128.0, 26.0);
    cairo_set_source_rgb(cr, 34.0 / 255.0, 38.0 / 255.0, 44.0 / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 56.0 / 255.0, 62.0 / 255.0, 72.0 / 255.0);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    /* Android emerald antennae */
    cairo_set_source_rgb(cr, 61.0 / 255.0, 220.0 / 255.0, 132.0 / 255.0);
    cairo_set_line_width(cr, 5.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, 46.5, 30.0);
    cairo_line_to(cr, 37.5, 14.5);
    cairo_move_to(cr, 81.5, 30.0);
    cairo_line_to(cr, 90.5, 14.5);
    cairo_stroke(cr);

    /* Android emerald dome cap */
    cairo_new_path(cr);
    cairo_arc(cr, 64.0, 53.0, 36.0, M_PI, 2.0 * M_PI);
    cairo_close_path(cr);
    cairo_fill(cr);

    /* Symmetric penguin body & wings */
    cairo_new_path(cr);
    cairo_move_to(cr, 28.0, 58.0);
    cairo_curve_to(cr, 19.0, 69.0, 14.0, 84.0, 15.0, 95.0);
    cairo_curve_to(cr, 16.0, 101.0, 22.0, 103.0, 27.0, 97.0);
    cairo_line_to(cr, 33.0, 90.0);
    cairo_curve_to(cr, 35.0, 101.0, 38.0, 109.0, 42.0, 114.0);
    cairo_line_to(cr, 86.0, 114.0);
    cairo_curve_to(cr, 90.0, 109.0, 93.0, 101.0, 95.0, 90.0);
    cairo_line_to(cr, 101.0, 97.0);
    cairo_curve_to(cr, 106.0, 103.0, 112.0, 101.0, 113.0, 95.0);
    cairo_curve_to(cr, 114.0, 84.0, 109.0, 69.0, 100.0, 58.0);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 38.0 / 255.0, 43.0 / 255.0, 50.0 / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 232.0 / 255.0, 234.0 / 255.0, 237.0 / 255.0);
    cairo_set_line_width(cr, 3.2);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    /* Uninterrupted white tuxedo chest */
    cairo_new_path(cr);
    cairo_move_to(cr, 41.0, 115.6);
    cairo_curve_to(cr, 39.0, 94.0, 46.0, 76.0, 64.0, 76.0);
    cairo_curve_to(cr, 82.0, 76.0, 89.0, 94.0, 87.0, 115.6);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_fill(cr);

    /* Geometric amber beak */
    cairo_new_path(cr);
    cairo_move_to(cr, 55.0, 83.0);
    cairo_line_to(cr, 73.0, 83.0);
    cairo_line_to(cr, 64.0, 94.0);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 244.0 / 255.0, 189.0 / 255.0, 89.0 / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 25.0 / 255.0, 27.0 / 255.0, 30.0 / 255.0);
    cairo_set_line_width(cr, 2.4);
    cairo_stroke(cr);

    /* Central dark aperture housing */
    cairo_new_path(cr);
    cairo_arc(cr, 64.0, 59.0, 23.5, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 25.0 / 255.0, 27.0 / 255.0, 30.0 / 255.0);
    cairo_fill(cr);

    /* Six rotationally symmetric sky-blue aperture blades */
    cairo_set_source_rgb(cr, 115.0 / 255.0, 183.0 / 255.0, 255.0 / 255.0);
    for (int k = 0; k < 6; ++k) {
        double a1 = base_angle + (double)k * (M_PI / 3.0);
        double a2 = base_angle + (double)(k + 1) * (M_PI / 3.0);
        double n1x = cos(a1), n1y = sin(a1);
        double n2x = cos(a2), n2y = sin(a2);
        double d1 = r_inner + half_g;
        double d2 = r_inner - half_g;
        double det = n1x * n2y - n1y * n2x;
        double vx = (d1 * n2y - d2 * n1y) / det;
        double vy = (n1x * d2 - n2x * d1) / det;
        double t1 = -sqrt(fmax(r_outer * r_outer - d1 * d1, 0.0));
        double t2 = -sqrt(fmax(r_outer * r_outer - d2 * d2, 0.0));
        double p1x = d1 * n1x + t1 * (-n1y);
        double p1y = d1 * n1y + t1 * (n1x);
        double p2x = d2 * n2x + t2 * (-n2y);
        double p2y = d2 * n2y + t2 * (n2x);
        double ang1 = atan2(p1y, p1x);
        double ang2 = atan2(p2y, p2x);
        double delta = fmod(ang2 - ang1 + 2.0 * M_PI, 2.0 * M_PI);

        cairo_new_path(cr);
        cairo_move_to(cr, 64.0 + vx, 59.0 + vy);
        cairo_line_to(cr, 64.0 + p1x, 59.0 + p1y);
        if (delta < M_PI) {
            cairo_arc(cr, 64.0, 59.0, r_outer, ang1, ang2);
        } else {
            cairo_arc_negative(cr, 64.0, 59.0, r_outer, ang1, ang2);
        }
        cairo_close_path(cr);
        cairo_fill(cr);
    }

    cairo_restore(cr);
}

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

    double icon_size = (double)height * 0.22;
    if (icon_size < 40.0) icon_size = 40.0;
    if (icon_size > 160.0) icon_size = 160.0;
    double icon_gap = title_px * 0.75;
    double gap = title_px * 0.45;
    double total_h = icon_size + icon_gap + (double)th + gap + (double)sh;
    double top_y = ((double)height - total_h) * 0.5;
    double left_x = ((double)width * 0.075);

    tdc_slate_draw_brand_emblem(cr, (double)width * 0.5, top_y + icon_size * 0.5, icon_size);

    double text_y = top_y + icon_size + icon_gap;
    cairo_set_source_rgb(cr, 232.0 / 255.0, 234.0 / 255.0, 237.0 / 255.0);
    cairo_move_to(cr, left_x, text_y);
    pango_cairo_show_layout(cr, layout);

    cairo_set_source_rgb(cr, 158.0 / 255.0, 166.0 / 255.0, 176.0 / 255.0);
    cairo_move_to(cr, left_x, text_y + (double)th + gap);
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
