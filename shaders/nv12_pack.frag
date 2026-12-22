#version 450

/* BT.709 limited-range RGBA -> NV12 plane packing (Y pass or UV pass).
 * mode == 0: Y plane (R8_UNORM, W x H), exact FP32 FMA dot product
 * mode == 1: UV plane (R8G8_UNORM, W/2 x H/2), single hardware bilinear 2x2 box tap */

layout(push_constant) uniform Params {
    vec4 axis;   /* x: 0 for Y pass, 1 for UV pass */
    vec4 region;
} pc;

layout(binding = 0) uniform sampler2D rgba_src;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

void main() {
    if (pc.axis.x < 0.5) {
        vec3 rgb = texelFetch(rgba_src, ivec2(gl_FragCoord.xy), 0).rgb;
        float y = dot(rgb, vec3(47.0 / 256.0, 157.0 / 256.0, 16.0 / 256.0)) + (16.0 / 255.0);
        frag_color = vec4(clamp(y, 0.0, 1.0), 0.0, 0.0, 1.0);
    } else {
        vec2 uv = (gl_FragCoord.xy * 2.0) / vec2(textureSize(rgba_src, 0));
        vec3 rgb = textureLod(rgba_src, uv, 0.0).rgb;
        float u = dot(rgb, vec3(-26.0 / 256.0, -87.0 / 256.0, 112.0 / 256.0)) + (128.0 / 255.0);
        float v = dot(rgb, vec3(112.0 / 256.0, -102.0 / 256.0, -10.0 / 256.0)) + (128.0 / 255.0);
        frag_color = vec4(clamp(u, 0.0, 1.0), clamp(v, 0.0, 1.0), 0.0, 1.0);
    }
}
