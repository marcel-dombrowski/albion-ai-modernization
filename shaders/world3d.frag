#version 450

layout(set = 0, binding = 0) uniform sampler2D u_atlas;

layout(push_constant) uniform Push3D {
    mat4 mvp;
    vec4 fog_color_dist; /* rgb = fog color, a = fog max dist */
    vec4 cam_pos_flags;  /* xyz = cam pos, w = flags (bit0=sky) */
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in float v_shade;
layout(location = 2) in float v_dist;

layout(location = 0) out vec4 out_color;

void main() {
    vec4 tex = texture(u_atlas, v_uv);
    if (tex.a < 0.5) discard;

    vec3 col = tex.rgb * v_shade;

    /* Smooth distant atmospheric haze (starts far enough to keep nearby scene crisp) */
    if (pc.cam_pos_flags.w < 0.5 && pc.fog_color_dist.a > 1.0) {
        float fog_start = pc.fog_color_dist.a * 0.45;
        float fog_end   = pc.fog_color_dist.a;
        float f = clamp((v_dist - fog_start) / max(fog_end - fog_start, 1.0), 0.0, 1.0);
        f = f * f * 0.62;
        col = mix(col, pc.fog_color_dist.rgb, f);
    }

    out_color = vec4(col, 1.0);
}
