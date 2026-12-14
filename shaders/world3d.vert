#version 450

layout(push_constant) uniform Push3D {
    mat4 mvp;
    vec4 fog_color_dist; /* rgb = fog color, a = fog max dist */
    vec4 cam_pos_flags;  /* xyz = cam pos, w = flags (bit0=sky) */
} pc;

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in float in_shade;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out float v_shade;
layout(location = 2) out float v_dist;

void main() {
    gl_Position = pc.mvp * vec4(in_pos, 1.0);
    v_uv = in_uv;
    v_shade = in_shade;
    v_dist = length(in_pos - pc.cam_pos_flags.xyz);
}
