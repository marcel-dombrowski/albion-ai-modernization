#version 450

layout(set = 0, binding = 0) uniform sampler2D u_atlas;   /* Palette indices of all pictures in use */
layout(set = 0, binding = 1) uniform sampler2D u_palette; /* One row of colours (premultiplied alpha) per brightness */

layout(push_constant) uniform Push3D {
    vec4 proj;
    vec4 rot;
    vec4 sky;
    vec4 sky_rect;
    vec4 sky_fill;
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec2 v_ndc;
layout(location = 2) flat in uvec4 v_rect;
layout(location = 3) flat in uint v_flags; /* Bits 0-7 palette row, 8 = colour 0 is see-through, 9 = one colour (16-23), 10 = sky */

layout(location = 0) out vec4 out_color;

const int ROW_RAW = 64;

vec4 colour(int index, int row) {
    return texelFetch(u_palette, ivec2(index, row), 0);
}

/* Wall, floor and object pictures are stored on their side: a column of the picture is a row of the atlas */
vec4 texel(ivec2 p) {
    p = clamp(p, ivec2(0), ivec2(v_rect.zw) - 1);
    int index = int(texelFetch(u_atlas, ivec2(v_rect.xy) + p.yx, 0).r * 255.0 + 0.5);
    if (index == 0 && (v_flags & 0x100u) != 0u) return vec4(0.0);
    return colour(index, int(v_flags & 0xFFu));
}

vec4 smooth_texel(vec2 uv) {
    vec2 t = uv - 0.5;
    ivec2 p = ivec2(floor(t));
    vec2 f = t - vec2(p);
    return mix(mix(texel(p), texel(p + ivec2(1, 0)), f.x),
               mix(texel(p + ivec2(0, 1)), texel(p + ivec2(1, 1)), f.x), f.y);
}

/* Average the texels under one screen pixel, so distant pictures do not flicker */
vec4 picture(vec2 uv, vec2 dx, vec2 dy) {
    bool pure = pc.rot.w > 0.5;
    if (pure) return texel(ivec2(floor(uv)));
    bool linear = pc.rot.z > 0.5;
    vec2 major = dx, minor = dy;
    if (dot(dy, dy) > dot(dx, dx)) { major = dy; minor = dx; }
    int n = clamp(int(ceil(length(major))), 1, 8);
    int m = clamp(int(ceil(length(minor))), 1, 4);
    vec4 sum = vec4(0.0);
    for (int j = 0; j < m; j++) {
        for (int i = 0; i < n; i++) {
            vec2 p = uv + major * ((float(i) + 0.5) / float(n) - 0.5) + minor * ((float(j) + 0.5) / float(m) - 0.5);
            sum += linear ? smooth_texel(p) : texel(ivec2(floor(p)));
        }
    }
    sum /= float(n * m);
    /* Smoothed outlines stay sharp when a see-through picture is seen from close by */
    if (linear && n == 1 && m == 1 && (v_flags & 0x100u) != 0u && sum.a > 0.0) {
        float a = clamp((sum.a - 0.5) / max(max(length(major), length(minor)), 1e-3) + 0.5, 0.0, 1.0);
        sum *= a / sum.a;
    }
    return sum;
}

vec4 sky_texel(int x, int y) {
    int w = int(pc.sky_rect.z);
    x = x % w;
    if (x < 0) x += w;
    y = clamp(y, 0, int(pc.sky_rect.w) - 1);
    int index = int(texelFetch(u_atlas, ivec2(pc.sky_rect.xy) + ivec2(x, y), 0).r * 255.0 + 0.5);
    return colour(index, ROW_RAW);
}

vec4 sky() {
    /* Direction seen through this pixel, with the tilt undone */
    float slope = (pc.proj.z - v_ndc.y) / pc.proj.y;
    float side = v_ndc.x / pc.proj.x;
    vec3 d = vec3(side, slope * pc.rot.x + pc.rot.y, pc.rot.x - slope * pc.rot.y);
    float tilt = 1.0 - pc.rot.x;
    float ahead = mix(d.z, length(d.xz), clamp(tilt * 16.0, 0.0, 1.0));
    float rows_up = pc.sky.w * d.y / max(ahead, 1e-4);

    vec4 around = colour(int(pc.sky_fill.x), ROW_RAW);
    vec4 below = colour(int(pc.sky_fill.y), ROW_RAW);
    if (pc.sky_rect.z < 0.5) return rows_up > 0.0 ? around : below;

    float v = pc.sky.z - rows_up;
    if (v < 0.0) return rows_up > 0.0 ? colour(int(pc.sky_fill.z), ROW_RAW) : below;
    if (v >= pc.sky_rect.w) return around;
    float u = pc.sky.x + atan(d.x, d.z) * pc.sky.y;
    if (pc.rot.z > 0.5 && pc.rot.w < 0.5) {
        vec2 t = vec2(u, v) - 0.5;
        ivec2 p = ivec2(floor(t));
        vec2 f = t - vec2(p);
        return mix(mix(sky_texel(p.x, p.y), sky_texel(p.x + 1, p.y), f.x),
                   mix(sky_texel(p.x, p.y + 1), sky_texel(p.x + 1, p.y + 1), f.x), f.y);
    }
    return sky_texel(int(floor(u)), int(floor(v)));
}

void main() {
    vec2 dx = dFdx(v_uv), dy = dFdy(v_uv);
    if ((v_flags & 0x400u) != 0u) {
        out_color = sky();
    } else if ((v_flags & 0x200u) != 0u) {
        out_color = colour(int((v_flags >> 16) & 0xFFu), ROW_RAW);
    } else {
        out_color = picture(v_uv, dx, dy);
        if (out_color.a <= 0.0 && dot(out_color.rgb, out_color.rgb) <= 0.0) discard;
    }
}
