#version 450

/* Four live GPU scalers matching WinDroidCapture & mpv ewa_lanczossharp math:
 *   axis.w == 0: Separable Lanczos-3 pass (axis.xy direction, axis.z scale)
 *   axis.w == 1: EWA Lanczos sharp (2048-entry Jinc LUT + 70% ringing clamp)
 *   axis.w == 2: Bilinear hardware sampler
 *   axis.w == 3: Nearest (pixel crisp) hardware sampler */

layout(push_constant) uniform Params {
    vec4 axis;   /* EWA: (sx, sy, 0, 1); Lanczos: (dx, dy, scale, 0); Bilinear: w=2; Nearest: w=3 */
    vec4 region;
} pc;

layout(binding = 0) uniform sampler2D image_nearest;
layout(binding = 1) uniform sampler2D image_linear;
layout(binding = 2) uniform sampler1D kernel_lut; /* 2048-entry R32F linear clamped */

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

float lanczos3(float x) {
    x = abs(x);
    if (x < 0.00001) {
        return 1.0;
    }
    if (x >= 3.0) {
        return 0.0;
    }
    float p = 3.14159265359 * x;
    return sin(p) * sin(p / 3.0) / (p * p / 3.0);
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

    vec2 size = vec2(textureSize(image_nearest, 0));
    vec2 pos = v_uv * size - 0.5;

    if (pc.axis.w > 0.5) {
        /* EWA Lanczos sharp: radius = 3.2383154841662362 * 0.9812505837223707 */
        vec2 base = floor(pos);
        ivec2 ibase = ivec2(base);
        ivec2 max_coord = ivec2(size) - ivec2(1);
        vec2 scale = max(vec2(1.0), pc.axis.xy);
        vec2 inv_scale = 1.0 / scale;
        const float radius = 3.1775989451360266;
        const float radius2 = radius * radius;
        const float lut_scale = 2047.0 / (radius * 2048.0);
        const float lut_bias = 0.5 / 2048.0;
        ivec2 bound = min(ivec2(16, 16), ivec2(ceil(radius * scale)));
        vec2 rel = pos - base;

        vec3 sum = vec3(0.0);
        float total = 0.0;
        vec3 lo = vec3(1.0);
        vec3 hi = vec3(0.0);

        for (int yy = -bound.y + 1; yy <= bound.y; yy++) {
            float dy = (rel.y - float(yy)) * inv_scale.y;
            float dy2 = dy * dy;
            if (dy2 >= radius2) {
                continue;
            }
            int cy = clamp(ibase.y + yy, 0, max_coord.y);
            bool in_y01 = (yy >= 0 && yy <= 1);
            for (int xx = -bound.x + 1; xx <= bound.x; xx++) {
                float dx = (rel.x - float(xx)) * inv_scale.x;
                float d2 = dx * dx + dy2;
                if (d2 >= radius2) {
                    continue;
                }
                float w = textureLod(kernel_lut, sqrt(d2) * lut_scale + lut_bias, 0.0).r;
                int cx = clamp(ibase.x + xx, 0, max_coord.x);
                vec3 px = texelFetch(image_nearest, ivec2(cx, cy), 0).rgb;
                sum += w * px;
                total += w;
                if (in_y01 && xx >= 0 && xx <= 1) {
                    lo = min(lo, px);
                    hi = max(hi, px);
                }
            }
        }
        vec3 res = sum / max(total, 0.00001);
        frag_color = vec4(mix(res, clamp(res, lo, hi), 0.7), 1.0);
        return;
    }

    /* Separable Lanczos-3 pass (clamped at 32-tap radius). */
    float at = dot(pos, pc.axis.xy);
    float base = floor(at);
    float scale = max(1.0, pc.axis.z);
    int radius = min(32, int(ceil(3.0 * scale)));
    vec4 sum = vec4(0.0);
    float weight = 0.0;
    for (int i = -radius + 1; i <= radius; i++) {
        float sample_at = base + float(i);
        float tap = lanczos3((at - sample_at) / scale);
        vec2 uv = (pos + pc.axis.xy * (sample_at - at) + 0.5) / size;
        sum += textureLod(image_nearest, uv, 0.0) * tap;
        weight += tap;
    }
    frag_color = vec4((sum / max(weight, 0.00001)).rgb, 1.0);
}
