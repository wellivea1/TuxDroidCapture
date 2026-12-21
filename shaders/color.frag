#version 450

/* Plane-to-RGBA conversion with clockwise rotation (0/90/180/270) and
 * post-rotation horizontal mirroring. Matches WinDroidCapture's established
 * 8-bit integer SDR BT.709 / BT.601 full & limited range matrix math. */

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

    int flags = int(round(pc.config.w));
    int rot = flags & 3;
    bool mir = (flags & 4) != 0;
    int ow = (rot == 1 || rot == 3) ? sh : sw;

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
    ivec2 chroma = at / 2;

    int yy = int(round(texelFetch(tex_y, at, 0).r * 255.0));
    vec2 pair = texelFetch(tex_u, chroma, 0).rg;
    int u = int(round(pair.r * 255.0)) - 128;
    float v_norm = (pc.config.z > 0.5) ? pair.g : texelFetch(tex_v, chroma, 0).r;
    int v = int(round(v_norm * 255.0)) - 128;

    bool full = pc.config.x > 0.5;
    bool bt709 = pc.config.y > 0.5;
    int c = full ? (yy * 256) : (298 * (yy - 16));
    int r = c + (bt709 ? (full ? 403 : 459) : (full ? 359 : 409)) * v;
    int g = c - (bt709 ? (full ? 48 : 55) : (full ? 88 : 100)) * u
              - (bt709 ? (full ? 120 : 136) : (full ? 183 : 208)) * v;
    int b = c + (bt709 ? (full ? 475 : 541) : (full ? 454 : 516)) * u;

    vec3 rgb = clamp(floor((vec3(float(r), float(g), float(b)) + 128.0) / 256.0) / 255.0, 0.0, 1.0);
    frag_color = vec4(rgb, 1.0);
}
