#version 450
#extension GL_EXT_control_flow_attributes : require

/* Four live GPU scalers matching WinDroidCapture & mpv/libplacebo math:
 *   axis.w == 0: Separable Lanczos-3 pass (degree-9 Chebyshev poly in x^2/9, zero sin/LUT TMU)
 *   axis.w == 1: EWA Lanczos sharp (degree-9 Chebyshev poly in d^2/r^2, max_err 7.6e-6,
 *                zero sqrt(), zero LUT TMU fetches + 2x2 pre-fetched 70% anti-ringing clamp)
 *   axis.w == 2: Bilinear hardware sampler
 *   axis.w == 3: Nearest (pixel crisp) hardware sampler */

// 0 = arbitrary scale, 1 = native, 2 = 3:2, 3 = 2:1
layout(constant_id = 0) const uint ewa_grid = 0u;

layout(push_constant) uniform Params {
    vec4 axis;   /* EWA: (sx, sy, 0, 1); Lanczos: (dx, dy, scale, 0); Bilinear: w=2; Nearest: w=3 */
    vec4 region;
} pc;

layout(binding = 0) uniform sampler2D image_nearest;
layout(binding = 1) uniform sampler2D image_linear;
layout(binding = 2) uniform sampler2D kernel_lut;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

/* Degree-9 minimax/Chebyshev polynomial for ewa_lanczossharp(sqrt(u) * radius)
 * on u = d^2 / radius^2 in [0, 1]; max error < 8e-6 vs exact Jinc3*Jinc3. */
float ewa_weight_u(float u) {
    float w = -8.224383679;
    w = fma(w, u,  53.52030698);
    w = fma(w, u, -161.3059421);
    w = fma(w, u,  298.8849997);
    w = fma(w, u, -376.0878321);
    w = fma(w, u,  329.3136636);
    w = fma(w, u, -195.1412193);
    w = fma(w, u,   72.21002207);
    w = fma(w, u,  -14.16961300);
    w = fma(w, u,    0.999992418);
    return w;
}

/* Degree-9 minimax/Chebyshev polynomial for lanczos3(sqrt(u) * 3.0)
 * on u = x^2 / 9.0 in [0, 1]; max error < 1.1e-5 vs exact sinc*sinc. */
float lanczos3_weight_u(float u) {
    float w = -11.42103080;
    w = fma(w, u,  74.65327362);
    w = fma(w, u, -225.8296462);
    w = fma(w, u,  418.6666596);
    w = fma(w, u, -523.5384079);
    w = fma(w, u,  450.6063114);
    w = fma(w, u, -258.5370088);
    w = fma(w, u,   90.84715052);
    w = fma(w, u,  -16.44729867);
    w = fma(w, u,    0.999989808);
    return w;
}

/* Fixed sampling grids share a kernel across the whole draw. The compiler
 * folds the polynomial and radius test for every tap. Keep edge extension
 * and the anti-ringing neighborhood identical to the general EWA path. */
const float radius = 3.1775989451360266;
const float radius2 = radius * radius;
const float inv_radius2 = 1.0 / radius2;

vec3 fixed_ewa(ivec2 origin, ivec2 direction, ivec2 limit,
               float phase, float ratio, int first, int last) {
    vec3 sum = vec3(0.0);
    float total = 0.0;
    [[unroll]] for (int y = first; y <= last; ++y) {
        [[unroll]] for (int x = first; x <= last; ++x) {
            ivec2 tap = ivec2(x, y);
            vec2 d = (vec2(phase) - vec2(tap)) * (1.0 / ratio);
            float u = dot(d, d) * inv_radius2;
            if (u <= 1.0) {
                float w = ewa_weight_u(u);
                ivec2 at = clamp(origin + direction * tap, ivec2(0), limit);
                sum = fma(vec3(w), texelFetch(image_nearest, at, 0).rgb, sum);
                total += w;
            }
        }
    }
    return sum / total;
}

void main() {
    if (pc.axis.w > 2.5) {
        frag_color = vec4(textureLod(image_nearest, v_uv, 0.0).rgb, 1.0);
        return;
    }
    if (pc.axis.w > 1.5) {
        frag_color = vec4(textureLod(image_linear, v_uv, 0.0).rgb, 1.0);
        return;
    }

    ivec2 isize = textureSize(image_nearest, 0);
    vec2 size = vec2(isize);
    vec2 pos = v_uv * size - 0.5;

    if (pc.axis.w > 0.5) {
        /* EWA Lanczos sharp: radius = 3.2383154841662362 * 0.9812505837223707 */
        vec2 base = floor(pos);
        ivec2 ibase = ivec2(base);
        ivec2 max_coord = isize - ivec2(1);
        vec2 scale = max(vec2(1.0), pc.axis.xy);
        vec2 inv_scale = 1.0 / scale;
        ivec2 bound = min(ivec2(16, 16), ivec2(ceil(radius * scale)));
        vec2 rel = pos - base;

        /* Pre-fetch 2x2 neighborhood for 70% anti-ringing clamp. */
        int cx0 = clamp(ibase.x,     0, max_coord.x);
        int cx1 = clamp(ibase.x + 1, 0, max_coord.x);
        int cy0 = clamp(ibase.y,     0, max_coord.y);
        int cy1 = clamp(ibase.y + 1, 0, max_coord.y);
        vec3 c00 = texelFetch(image_nearest, ivec2(cx0, cy0), 0).rgb;
        vec3 c10 = texelFetch(image_nearest, ivec2(cx1, cy0), 0).rgb;
        vec3 c01 = texelFetch(image_nearest, ivec2(cx0, cy1), 0).rgb;
        vec3 c11 = texelFetch(image_nearest, ivec2(cx1, cy1), 0).rgb;
        vec3 lo = min(min(c00, c10), min(c01, c11));
        vec3 hi = max(max(c00, c10), max(c01, c11));

        vec3 sum = vec3(0.0);
        float total = 0.0;

        if (ewa_grid != 0u) {
            vec3 res;
            if (ewa_grid == 1u) {
                res = fixed_ewa(ivec2(round(pos)), ivec2(1), max_coord, 0.0, 1.0, -3, 3);
            } else if (ewa_grid == 2u) {
                // Four reflected quarter-pixel phases.
                ivec2 flip = ivec2(greaterThan(rel, vec2(0.5)));
                res = fixed_ewa(ibase + flip, 1 - 2 * flip, max_coord, 0.25, 1.5, -4, 5);
            } else {
                res = fixed_ewa(ibase, ivec2(1), max_coord, 0.5, 2.0, -5, 6);
            }
            frag_color = vec4(mix(res, clamp(res, lo, hi), 0.7), 1.0);
            return;
        }

        float max_dy_px = radius * scale.y;
        int y_lo = max(-bound.y + 1, int(ceil(rel.y - max_dy_px)));
        int y_hi = min( bound.y,     int(floor(rel.y + max_dy_px)));

        for (int yy = y_lo; yy <= y_hi; yy++) {
            float dy = (rel.y - float(yy)) * inv_scale.y;
            float dy2 = dy * dy;
            float rem = radius2 - dy2;
            if (rem <= 0.0) {
                continue;
            }
            float max_dx_px = sqrt(rem) * scale.x;
            int x_lo = max(-bound.x + 1, int(ceil(rel.x - max_dx_px)));
            int x_hi = min( bound.x,     int(floor(rel.x + max_dx_px)));
            int cy = clamp(ibase.y + yy, 0, max_coord.y);

            for (int xx = x_lo; xx <= x_hi; xx++) {
                float dx = (rel.x - float(xx)) * inv_scale.x;
                float u = fma(dx, dx, dy2) * inv_radius2;
                float w = ewa_weight_u(u);
                int cx = clamp(ibase.x + xx, 0, max_coord.x);
                vec3 px = texelFetch(image_nearest, ivec2(cx, cy), 0).rgb;
                sum = fma(vec3(w), px, sum);
                total += w;
            }
        }
        vec3 res = sum / max(total, 0.00001);
        frag_color = vec4(mix(res, clamp(res, lo, hi), 0.7), 1.0);
        return;
    }

    /* Separable Lanczos-3 pass (zero sin(), zero LUT TMU fetches). */
    float at = dot(pos, pc.axis.xy);
    float base = floor(at);
    float scale = max(1.0, pc.axis.z);
    float inv_scale = 1.0 / scale;
    int radius = min(32, int(ceil(3.0 * scale)));
    vec2 inv_size = 1.0 / size;
    vec2 step_uv = pc.axis.xy * inv_size;
    vec2 base_uv = (pos + pc.axis.xy * (base - at) + 0.5) * inv_size;
    float rel = at - base;

    vec3 sum = vec3(0.0);
    float weight = 0.0;
    for (int i = -radius + 1; i <= radius; i++) {
        float x = (rel - float(i)) * inv_scale;
        float u = (x * x) * (1.0 / 9.0);
        if (u >= 1.0) {
            continue;
        }
        float tap = lanczos3_weight_u(u);
        vec2 uv = fma(step_uv, vec2(float(i)), base_uv);
        sum = fma(vec3(tap), textureLod(image_nearest, uv, 0.0).rgb, sum);
        weight += tap;
    }
    frag_color = vec4(sum / max(weight, 0.00001), 1.0);
}
