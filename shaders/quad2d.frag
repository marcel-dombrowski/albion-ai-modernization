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

vec3 to_linear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 to_srgb(vec3 c)   { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

vec2 sharp_uv(vec2 uv, vec2 ts) {
    vec2 texel = uv * ts;
    vec2 f = fract(texel);
    vec2 fw = max(fwidth(texel), vec2(0.001));
    vec2 s = clamp((f - 0.5) / fw + 0.5, 0.0, 1.0);
    return (floor(texel) + s) / ts;
}

/* Edge-directed HD pixel-art upscaler (ScaleFX / xBR-inspired smooth diagonal interpolation) */
vec3 sample_hd_pixelart(vec2 uv, vec2 ts) {
    vec2 inv = 1.0 / ts;
    vec2 p = uv * ts - 0.5;
    vec2 f = fract(p);
    vec2 c = (floor(p) + 0.5) * inv;

    vec3 E = texture(u_tex, c).rgb;
    vec3 N = texture(u_tex, c + vec2( 0.0, -inv.y)).rgb;
    vec3 S = texture(u_tex, c + vec2( 0.0,  inv.y)).rgb;
    vec3 W = texture(u_tex, c + vec2(-inv.x,  0.0)).rgb;
    vec3 Ea= texture(u_tex, c + vec2( inv.x,  0.0)).rgb;

    float dN = length(E - N);
    float dS = length(E - S);
    float dW = length(E - W);
    float dE = length(E - Ea);

    /* Blend smooth diagonal corners where two adjacent neighbors match closely */
    vec3 col = E;
    float thresh = 0.22;
    if (f.x < 0.5 && f.y < 0.5 && length(N - W) < thresh && dN > 0.08 && dW > 0.08) {
        float w = clamp((0.5 - f.x - f.y) * 2.5, 0.0, 1.0);
        col = mix(col, 0.5 * (N + W), w);
    } else if (f.x >= 0.5 && f.y < 0.5 && length(N - Ea) < thresh && dN > 0.08 && dE > 0.08) {
        float w = clamp((f.x - 0.5 - f.y) * 2.5, 0.0, 1.0);
        col = mix(col, 0.5 * (N + Ea), w);
    } else if (f.x < 0.5 && f.y >= 0.5 && length(S - W) < thresh && dS > 0.08 && dW > 0.08) {
        float w = clamp((0.5 - f.x + f.y - 1.0) * 2.5, 0.0, 1.0);
        col = mix(col, 0.5 * (S + W), w);
    } else if (f.x >= 0.5 && f.y >= 0.5 && length(S - Ea) < thresh && dS > 0.08 && dE > 0.08) {
        float w = clamp((f.x - 0.5 + f.y - 1.0) * 2.5, 0.0, 1.0);
        col = mix(col, 0.5 * (S + Ea), w);
    }
    /* Subtle crisp unsharp contrast */
    vec3 blur = 0.25 * (N + S + W + Ea);
    col = clamp(col + (col - blur) * 0.14, 0.0, 1.0);
    return col;
}

vec3 sample_2d_bloom(vec2 uv, vec2 ts) {
    vec2 r = 2.2 / ts;
    vec3 acc = vec3(0.0);
    vec2 offs[8] = vec2[](
        vec2( 1.0,  0.0), vec2(-1.0,  0.0), vec2( 0.0,  1.0), vec2( 0.0, -1.0),
        vec2( 0.7,  0.7), vec2(-0.7,  0.7), vec2( 0.7, -0.7), vec2(-0.7, -0.7)
    );
    for (int i = 0; i < 8; i++) {
        vec3 s = to_linear(texture(u_tex, clamp(uv + offs[i] * r, 0.0, 1.0)).rgb);
        float lum = dot(s, vec3(0.299, 0.587, 0.114));
        acc += s * smoothstep(0.55, 0.95, lum);
    }
    return acc * (0.125 * 0.28);
}

vec2 crt_warp(vec2 uv, float k) {
    vec2 c = uv * 2.0 - 1.0;
    vec2 off = abs(c.yx) * k;
    c = c + c * off * off;
    return c * 0.5 + 0.5;
}

void main() {
    vec2 ts = max(pc.params0.xy, vec2(1.0));
    int mode = int(pc.params1.x + 0.5);
    bool bloom_on = (pc.params1.y > 0.5);
    float zoom = max(pc.params1.z, 1.0);

    vec2 uv = v_uv;
    if (zoom > 1.001 && pc.params1.w < 0.5) {
        /* 2D map zoom centered on screen (leaves bottom status bar intact when not zoomed) */
        uv = (uv - 0.5) / zoom + 0.5;
    }

    vec3 col;
    if (mode == 0) {
        /* Nearest */
        vec2 nuv = (floor(uv * ts) + 0.5) / ts;
        col = texture(u_tex, nuv).rgb;
    } else if (mode == 1) {
        /* Linear */
        col = texture(u_tex, uv).rgb;
    } else if (mode == 2) {
        /* Sharp-Bilinear */
        col = texture(u_tex, sharp_uv(uv, ts)).rgb;
    } else if (mode == 6) {
        /* HD Pixel-Art (xBR-inspired) */
        col = sample_hd_pixelart(uv, ts);
    } else {
        /* CRT modes: 3 = Trinitron, 4 = Flat PVM, 5 = Shadow Mask */
        float curv = (mode == 4) ? 0.0 : ((mode == 3) ? 0.16 : 0.22);
        vec2 cuv = (curv > 0.0) ? crt_warp(uv, curv) : uv;
        if (cuv.x < 0.0 || cuv.x > 1.0 || cuv.y < 0.0 || cuv.y > 1.0) {
            out_color = vec4(0.0, 0.0, 0.0, 1.0);
            return;
        }
        vec2 suv = sharp_uv(cuv, ts);
        vec3 base_lin = to_linear(texture(u_tex, suv).rgb);
        /* Beam-width adaptive Gaussian scanlines */
        float y_px = cuv.y * ts.y;
        float dist = abs(fract(y_px) - 0.5);
        float lum = clamp(dot(base_lin, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);
        float sigma = mix(0.24, 0.42, sqrt(lum));
        float scan = exp(-(dist * dist) / (2.0 * sigma * sigma));
        float scan_mix = (mode == 4) ? 0.42 : 0.52;
        vec3 lin = base_lin * mix(1.0, scan * 1.38, scan_mix);

        /* Subtle phosphor mask */
        vec2 px = gl_FragCoord.xy;
        vec3 mask = vec3(1.0);
        if (mode == 3) {
            int sub = int(mod(px.x, 3.0));
            mask = (sub == 0) ? vec3(1.06, 0.94, 0.94) : ((sub == 1) ? vec3(0.94, 1.06, 0.94) : vec3(0.94, 0.94, 1.06));
        } else if (mode == 5) {
            float stagger = mod(floor(px.y), 2.0) * 1.5;
            int sub = int(mod(px.x + stagger, 3.0));
            mask = (sub == 0) ? vec3(1.08, 0.92, 0.92) : ((sub == 1) ? vec3(0.92, 1.08, 0.92) : vec3(0.92, 0.92, 1.08));
        }
        lin *= mask;
        /* Subtle halation + vignette */
        lin += sample_2d_bloom(cuv, ts) * 0.65;
        vec2 vc = cuv * 2.0 - 1.0;
        float vig = clamp(1.0 - dot(vc, vc) * ((mode == 4) ? 0.08 : 0.16), 0.72, 1.0);
        lin *= vig * 1.12;
        col = to_srgb(clamp(lin, 0.0, 1.0));
    }

    /* 2D Atmospheric Bloom / Glow */
    if (bloom_on && mode != 3 && mode != 4 && mode != 5) {
        vec3 lin = to_linear(col) + sample_2d_bloom(uv, ts);
        col = to_srgb(clamp(lin, 0.0, 1.0));
    }

    /* 3D Comfort Vignette + Fixation Dot + Compass (when presenting 3D) */
    if (pc.params1.w > 0.5) {
        float cvig = pc.params2.x;
        if (cvig > 0.005) {
            vec2 d = (v_uv - 0.5) * vec2(1.35, 1.0);
            float r = length(d);
            float mask = smoothstep(0.48, 0.96, r) * cvig;
            col = mix(col, col * 0.18, clamp(mask, 0.0, 0.85));
        }
        if (pc.params2.y > 0.5) {
            vec2 dpx = (v_uv - 0.5) * pc.params0.zw;
            float dist = length(dpx);
            if (dist < 2.2) col = mix(col, vec3(0.95, 0.95, 0.98), 0.72);
            else if (dist < 3.4) col = mix(col, vec3(0.05, 0.05, 0.08), 0.55);
        }
        if (pc.params2.z > 0.5 && v_uv.y > 0.012 && v_uv.y < 0.044 && v_uv.x > 0.36 && v_uv.x < 0.64) {
            col = mix(col, vec3(0.06, 0.07, 0.10), 0.58);
            float rel_x = (v_uv.x - 0.5) / 0.28;
            float yaw = pc.params2.w;
            for (int i = 0; i < 4; i++) {
                float dir = float(i) * 0.25;
                float diff = mod(dir - yaw + 1.5, 1.0) - 0.5;
                float tick_x = diff * 1.4;
                if (abs(rel_x - tick_x) < 0.014 && v_uv.y > 0.017 && v_uv.y < 0.039) {
                    col = (i == 0) ? vec3(0.95, 0.78, 0.30) : vec3(0.82, 0.86, 0.92);
                }
            }
            if (abs(v_uv.x - 0.5) < 0.0018) col = vec3(1.0, 0.95, 0.75);
        }
    }

    out_color = vec4(col, 1.0);
}
