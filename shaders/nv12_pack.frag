#version 450

/* BT.709 limited-range RGBA -> NV12 plane packing (Y pass or UV pass).
 * mode == 0: Y plane (R8_UNORM, W x H)
 * mode == 1: UV plane (R8G8_UNORM, W/2 x H/2) */

layout(push_constant) uniform Params {
    vec4 axis;   /* x: 0 for Y pass, 1 for UV pass */
    vec4 region;
} pc;

layout(binding = 0) uniform sampler2D rgba_src;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

void main() {
    if (pc.axis.x < 0.5) {
        ivec2 at = ivec2(gl_FragCoord.xy);
        vec4 px = texelFetch(rgba_src, at, 0);
        int r = int(round(px.r * 255.0));
        int g = int(round(px.g * 255.0));
        int b = int(round(px.b * 255.0));
        int y = ((47 * r + 157 * g + 16 * b + 128) >> 8) + 16;
        frag_color = vec4(clamp(float(y) / 255.0, 0.0, 1.0), 0.0, 0.0, 1.0);
    } else {
        ivec2 base = ivec2(gl_FragCoord.xy) * 2;
        vec4 p00 = texelFetch(rgba_src, base, 0);
        vec4 p01 = texelFetch(rgba_src, base + ivec2(1, 0), 0);
        vec4 p10 = texelFetch(rgba_src, base + ivec2(0, 1), 0);
        vec4 p11 = texelFetch(rgba_src, base + ivec2(1, 1), 0);
        int r = (int(round(p00.r * 255.0)) + int(round(p01.r * 255.0))
               + int(round(p10.r * 255.0)) + int(round(p11.r * 255.0))) >> 2;
        int g = (int(round(p00.g * 255.0)) + int(round(p01.g * 255.0))
               + int(round(p10.g * 255.0)) + int(round(p11.g * 255.0))) >> 2;
        int b = (int(round(p00.b * 255.0)) + int(round(p01.b * 255.0))
               + int(round(p10.b * 255.0)) + int(round(p11.b * 255.0))) >> 2;
        int u = ((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128;
        int v = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
        frag_color = vec4(clamp(float(u) / 255.0, 0.0, 1.0),
                          clamp(float(v) / 255.0, 0.0, 1.0),
                          0.0, 1.0);
    }
}
