#version 460 core

layout(binding = 0) uniform sampler2D u_leaf_albedo;

uniform int u_season = 2;

in vec2 v_uv;
flat in float v_meta_w;

void main() {
    if (v_uv.y < 1.5) {
        float winter_shed = 1.0;
        if (u_season == 0) {
            int sp = int(floor(v_meta_w));
            float seed = fract(v_meta_w);
            bool holm_evergreen = (sp == 0 && fract(seed * 7.31) >= 0.62);
            bool deciduous = (!holm_evergreen && (sp == 0 || sp == 2 || sp == 4 || sp == 5 || sp == 10 || sp == 11 || sp == 13));
            if (deciduous) {
                float cid = fract(sin(dot(floor(v_uv * vec2(26.0, 14.0)), vec2(12.9898, 78.233)) + seed * 37.0) * 43758.5453);
                winter_shed = (cid < 0.82) ? 0.0 : 0.92;
            }
        }
        if (texture(u_leaf_albedo, v_uv).a * winter_shed < 0.42) discard;
    }
}
