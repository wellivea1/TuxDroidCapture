#version 450

/* Plane-to-RGBA conversion with clockwise rotation (0/90/180/270) and
 * post-rotation horizontal mirroring. Pure FP32 FMA SDR BT.709 / BT.601
 * full & limited range matrix matching WinDroidCapture within < 0.5 LSB. */

layout(push_constant) uniform Params {
    vec4 config; /* x: full_range, y: bt709, z: nv12, w: rot_idx | (mirror<<2) */
    vec4 region;
} pc;

layout(binding = 0) uniform sampler2D tex_y;
layout(binding = 1) uniform sampler2D tex_u; /* U (YUV420P) or UV (NV12) */
layout(binding = 2) uniform sampler2D tex_v; /* V (YUV420P) */

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

void main() {
    ivec2 src_size = textureSize(tex_y, 0);
    int sw = src_size.x;
    int sh = src_size.y;

    int flags = int(pc.config.w + 0.5);
    int rot = flags & 3;
    bool mir = (flags & 4) != 0;
    int ow = ((rot & 1) != 0) ? sh : sw;

    ivec2 dst = ivec2(gl_FragCoord.xy);
    int rx = mir ? (ow - 1 - dst.x) : dst.x;
    int ry = dst.y;

    ivec2 at = ivec2(rx, ry);
    if (rot == 1) {
        at = ivec2(ry, sh - 1 - rx);
    } else if (rot == 2) {
        at = ivec2(sw - 1 - rx, sh - 1 - ry);
    } else if (rot == 3) {
        at = ivec2(sw - 1 - ry, rx);
    }
    at = clamp(at, ivec2(0), src_size - ivec2(1));
    ivec2 chroma = at >> 1;

    float y_n = texelFetch(tex_y, at, 0).r;
    vec2 pair = texelFetch(tex_u, chroma, 0).rg;
    float u_c = pair.r - (128.0 / 255.0);
    float v_c = ((pc.config.z > 0.5) ? pair.g : texelFetch(tex_v, chroma, 0).r) - (128.0 / 255.0);

    bool full = pc.config.x > 0.5;
    bool bt709 = pc.config.y > 0.5;
    float c = full ? y_n : fma(y_n, 298.0 / 256.0, -(298.0 * 16.0) / (256.0 * 255.0));

    float rv = bt709 ? (full ? (403.0 / 256.0) : (459.0 / 256.0))
                     : (full ? (359.0 / 256.0) : (409.0 / 256.0));
    float gu = bt709 ? (full ? (-48.0 / 256.0) : (-55.0 / 256.0))
                     : (full ? (-88.0 / 256.0) : (-100.0 / 256.0));
    float gv = bt709 ? (full ? (-120.0 / 256.0) : (-136.0 / 256.0))
                     : (full ? (-183.0 / 256.0) : (-208.0 / 256.0));
    float bu = bt709 ? (full ? (475.0 / 256.0) : (541.0 / 256.0))
                     : (full ? (454.0 / 256.0) : (516.0 / 256.0));

    vec3 rgb = vec3(
        fma(rv, v_c, c),
        fma(gu, u_c, fma(gv, v_c, c)),
        fma(bu, u_c, c)
    );
    frag_color = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
