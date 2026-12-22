#version 450

/* The 3D view. Positions are relative to the camera and already turned by its heading:
   x right, y up, z forward, in the game engine's units (see albion_3d_scene.c). */
layout(push_constant) uniform Push3D {
    vec4 proj;  /* x, y scale; vertical shift of the horizon; near limit */
    vec4 rot;   /* cos and sin of the extra tilt; 1 = smooth textures; 1 = like the original, no smoothing at all */
    vec4 sky;   /* picture columns at the heading, columns per radian, rows from horizon up to the top, rows per unit slope */
    vec4 sky_rect; /* place of the sky picture in the atlas: x, y, width, height; width 0 = no picture */
    vec4 sky_fill; /* palette index around the picture, between horizon and picture */
} pc;

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in uvec4 in_rect;
layout(location = 3) in uint in_flags;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec2 v_ndc;
layout(location = 2) flat out uvec4 v_rect;
layout(location = 3) flat out uint v_flags;

void main() {
    v_uv = in_uv;
    v_rect = in_rect;
    v_flags = in_flags;
    if ((in_flags & 0x400u) != 0u) { /* The sky fills the view */
        v_ndc = in_pos.xy;
        gl_Position = vec4(in_pos.xy, 0.0, 1.0);
        return;
    }
    v_ndc = vec2(0.0);
    float z = in_pos.z * pc.rot.x + in_pos.y * pc.rot.y;
    float y = in_pos.y * pc.rot.x - in_pos.z * pc.rot.y;
    gl_Position = vec4(pc.proj.x * in_pos.x, pc.proj.z * z - pc.proj.y * y, z - pc.proj.w, z);
    /* The original samples at the corner of its pixels, the GPU in the middle */
    if (pc.rot.w > 0.5) gl_Position.xy += vec2(1.0 / 360.0, 1.0 / 192.0) * z;
}
