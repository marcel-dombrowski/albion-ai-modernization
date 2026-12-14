#version 450

layout(push_constant) uniform Push2D {
    vec4  rect;        /* ndc x0, y0, x1, y1 */
    vec4  params0;     /* tex_w, tex_h, out_w, out_h */
    vec4  params1;     /* filter_mode, bloom_2d, zoom_2d, in_3d */
    vec4  params2;     /* comfort_vig, show_dot, show_compass, yaw_norm */
} pc;

layout(location = 0) out vec2 v_uv;

void main() {
    /* Fullscreen/rect triangle strip: 4 vertices (0..3) */
    vec2 pos[4] = vec2[](
        vec2(pc.rect.x, pc.rect.y),
        vec2(pc.rect.z, pc.rect.y),
        vec2(pc.rect.x, pc.rect.w),
        vec2(pc.rect.z, pc.rect.w)
    );
    vec2 uvs[4] = vec2[](
        vec2(0.0, 0.0),
        vec2(1.0, 0.0),
        vec2(0.0, 1.0),
        vec2(1.0, 1.0)
    );
    gl_Position = vec4(pos[gl_VertexIndex], 0.0, 1.0);
    v_uv = uvs[gl_VertexIndex];
}
