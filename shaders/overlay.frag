#version 450

layout(set = 0, binding = 0) uniform sampler2D u_tex;

layout(push_constant) uniform Push2D {
    vec4  rect;        /* ndc x0, y0, x1, y1 */
    vec4  params0;     /* tex_w, tex_h, out_w, out_h */
    vec4  params1;     /* filter_mode, bloom_2d, zoom_2d, in_3d */
    vec4  params2;     /* comfort_vig, show_dot, show_compass, yaw_norm */
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

/* Game pixels at any size: 0 = hard edges, 1 = smooth, 2 = sharp with soft edges */
vec4 sample_window(vec2 uv, vec2 ts) {
    vec2 p = uv * ts - 0.5;
    vec2 f = fract(p);
    if (pc.params1.x < 0.5) f = step(0.5, f);
    else if (pc.params1.x > 1.5) f = clamp((f - 0.5) / max(fwidth(p), vec2(0.001)) + 0.5, 0.0, 1.0);
    ivec2 i = ivec2(floor(p)), last = ivec2(ts) - 1;
    vec4 sum = vec4(0.0);
    for (int k = 0; k < 4; k++) {
        ivec2 o = ivec2(k & 1, k >> 1);
        vec4 t = texelFetch(u_tex, clamp(i + o, ivec2(0), last), 0);
        vec2 w = mix(1.0 - f, f, vec2(o));
        sum += vec4(t.rgb * t.a, t.a) * w.x * w.y;
    }
    return vec4(sum.rgb / max(sum.a, 0.001), sum.a);
}

void main() {
    /* Transparent native-res HUD / portrait / compass / vignette overlay over 3D world */
    vec2 ts = max(pc.params0.xy, vec2(1.0));
    if (pc.params1.w < 0.5) { /* The game's windows */
        out_color = sample_window(v_uv, ts);
        if (out_color.a < 0.01) discard;
        return;
    }
    vec2 nuv = (floor(v_uv * ts) + 0.5) / ts;
    vec4 hud = texture(u_tex, nuv);

    vec4 res = hud;
    {
        /* Comfort vignette around edges */
        float cvig = pc.params2.x;
        if (cvig > 0.005) {
            vec2 d = (v_uv - 0.5) * vec2(1.35, 1.0);
            float r = length(d);
            float mask = clamp(smoothstep(0.48, 0.96, r) * cvig * 0.82, 0.0, 0.82);
            if (res.a < 0.01) {
                res = vec4(0.0, 0.0, 0.0, mask);
            }
        }
        /* Subtle fixation dot in center */
        if (pc.params2.y > 0.5 && res.a < 0.5) {
            vec2 dpx = (v_uv - 0.5) * pc.params0.zw;
            float dist = length(dpx);
            if (dist < 2.2) res = vec4(0.95, 0.95, 0.98, 0.72);
            else if (dist < 3.4) res = vec4(0.05, 0.05, 0.08, 0.55);
        }
        /* Translucent top compass strip */
        if (pc.params2.z > 0.5 && v_uv.y > 0.012 && v_uv.y < 0.044 && v_uv.x > 0.36 && v_uv.x < 0.64 && res.a < 0.5) {
            vec4 comp = vec4(0.06, 0.07, 0.10, 0.58);
            float rel_x = (v_uv.x - 0.5) / 0.28;
            float yaw = pc.params2.w;
            for (int i = 0; i < 4; i++) {
                float dir = float(i) * 0.25;
                float diff = mod(dir - yaw + 1.5, 1.0) - 0.5;
                float tick_x = diff * 1.4;
                if (abs(rel_x - tick_x) < 0.014 && v_uv.y > 0.017 && v_uv.y < 0.039) {
                    comp = (i == 0) ? vec4(0.95, 0.78, 0.30, 0.95) : vec4(0.82, 0.86, 0.92, 0.90);
                }
            }
            if (abs(v_uv.x - 0.5) < 0.0018) comp = vec4(1.0, 0.95, 0.75, 0.95);
            res = comp;
        }
    }

    if (res.a < 0.01) discard;
    out_color = res;
}
