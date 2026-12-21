#version 450

/* Fullscreen triangle-strip quad mapped to normalized composition region.
 * layout(location = 0) out vec2 v_uv; */

layout(push_constant) uniform Params {
    vec4 axis;   /* scaler params or color/transform config */
    vec4 region; /* (u, v, uw, vh) normalized crop/zoom sub-rect */
} pc;

layout(location = 0) out vec2 v_uv;

void main() {
    vec2 base = vec2(float(gl_VertexIndex & 1), float(gl_VertexIndex >> 1));
    v_uv = pc.region.xy + base * pc.region.zw;
    gl_Position = vec4(base.x * 2.0 - 1.0, base.y * 2.0 - 1.0, 0.0, 1.0);
}
