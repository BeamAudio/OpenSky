#version 460 core

// 3 crossed curved blades/fronds per clump: 3 segments per blade -> 3 * 3 * 3 = 27 vertices per instance
struct GrassClumpGpu {
    vec4 pos_h;      // xyz = world (east, ground_y, north), w = height_m
    vec4 col_meta;   // rgb = ground ortho linear, w = float(biome * 16) + seed
};

layout(std430, binding = 0) readonly buffer GrassInBuf {
    GrassClumpGpu clumps[];
};

uniform mat4 u_vp;
uniform vec3 u_camera;
uniform float u_cam_agl;
uniform float u_time;
uniform vec2 u_wind_en;
uniform vec3 u_ac_rel = vec3(0.0, 9999.0, 0.0); // aircraft pos camera-relative for propwash bend
uniform float u_propwash = 0.0;
uniform float u_radius_m = 150.0;
uniform float u_max_agl = 420.0;

out vec3 v_world_pos;
out vec3 v_normal;
out vec3 v_ortho_col;
out vec2 v_blade_uv; // x = across [-1..1], y = height [0..1]
flat out float v_fade;
flat out int v_biome;
flat out float v_seed;
flat out float v_ground_msl;
flat out vec2 v_world_en;

void main() {
    GrassClumpGpu c = clumps[gl_InstanceID];
    int vid = gl_VertexID;
    int blade = vid / 9;       // 0..2
    int bv = vid % 9;          // 0..8 -> tri 0: (0,1,2) t=0..0.38, tri 1: (3,4,5) t=0..0.72, tri 2: (6,7,8) tip
    // Wait: pack 3 blades x 9 verts = 3 stacked triangles (0..2 = lower quad tri0, 3..5 = lower quad tri1, 6..8 = upper pointed tip) -> 3 tris/blade = 9 tris/clump!
    int code = int(floor(c.col_meta.w));
    int biome = code / 16;
    float seed = fract(c.col_meta.w);
    float H = c.pos_h.w;

    vec3 base_cam = vec3(c.pos_h.x - u_camera.x, c.pos_h.y - u_camera.y, u_camera.z - c.pos_h.z);
    float dist = length(base_cam);
    float dist_fade = 1.0 - smoothstep(u_radius_m * 0.62, u_radius_m * 0.98, dist);
    float agl_fade = 1.0 - smoothstep(u_max_agl * 0.55, u_max_agl, u_cam_agl);
    float fade = dist_fade * agl_fade;
    if (fade <= 0.015) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        v_fade = 0.0;
        return;
    }

    // Decode vertex height h01 and width sign s across the 3-triangle curved blade
    float h01 = 0.0;
    float s = 0.0;
    if (bv == 0)      { h01 = 0.00; s = -1.0; }
    else if (bv == 1) { h01 = 0.00; s =  1.0; }
    else if (bv == 2) { h01 = 0.54; s = -0.68; }
    else if (bv == 3) { h01 = 0.00; s =  1.0; }
    else if (bv == 4) { h01 = 0.54; s =  0.68; }
    else if (bv == 5) { h01 = 0.54; s = -0.68; }
    else if (bv == 6) { h01 = 0.54; s = -0.68; }
    else if (bv == 7) { h01 = 0.54; s =  0.68; }
    else              { h01 = 1.00; s =  0.0; }

    float yaw = seed * 6.2831853 + float(blade) * 2.0943951 + (fract(seed * 7.13) - 0.5) * 0.4;
    float cy = cos(yaw), sy = sin(yaw);
    vec3 b_right = vec3(cy, 0.0, -sy);
    vec3 b_fwd   = vec3(sy, 0.0,  cy);

    // Biome geometry shaping (wide arching ferns vs upright meadow tufts vs low alpine cushions)
    float half_w = (biome == 1 ? 0.34 : (biome == 3 ? 0.24 : 0.16)) * max(0.28, H * 1.15);
    float arch = (biome == 1 ? 0.52 : (biome == 3 ? 0.28 : 0.24)) * H * (h01 * h01);
    float blade_h = H * (0.78 + fract(seed * 13.7 + float(blade) * 0.31) * 0.42);
    float y_bend = blade_h * h01 - arch * 0.28;

    // Travelling wind wave + aircraft rotor/propeller downwash parting!
    float wind_spd = clamp(length(u_wind_en), 0.8, 14.0);
    vec2 w_dir = (wind_spd > 0.1) ? (u_wind_en / wind_spd) : vec2(0.8, 0.6);
    float gust = sin(u_time * (1.8 + wind_spd * 0.22) + dot(c.pos_h.xz, w_dir) * 0.24 + seed * 6.28) * 0.5 + 0.5;
    float flutter = sin(u_time * 4.5 + c.pos_h.x * 1.7 + float(blade) * 2.1) * 0.05 * H;
    vec2 sway = (w_dir * (0.08 + 0.22 * gust * min(wind_spd / 8.0, 1.3)) * H + vec2(flutter)) * (h01 * h01);

    // Propwash radial bend away from low hovering/taxing Cessna
    vec3 to_blade = base_cam - u_ac_rel;
    float ac_d = length(to_blade);
    if (u_propwash > 0.02 && ac_d < 16.0 && ac_d > 0.25) {
        float pw = (1.0 - smoothstep(2.0, 16.0, ac_d)) * u_propwash * 0.65 * (h01 * h01);
        vec2 push_xz = normalize(to_blade.xz + vec2(1e-4)) * pw * H;
        sway.x += push_xz.x;
        sway.y -= push_xz.y;
    }

    vec3 off = b_right * (s * half_w) + b_fwd * (arch + 0.04 * H) + vec3(sway.x, y_bend, -sway.y);
    vec3 wpos = base_cam + off;
    float d2_xz = dot(wpos.xz, wpos.xz);
    wpos.y -= d2_xz / 12756274.0;

    vec3 blade_n = normalize(mix(vec3(0.0, 1.0, 0.0), b_fwd * 0.65 + vec3(0.0, 0.76, 0.0), h01));
    v_world_pos = wpos;
    v_normal = blade_n;
    v_ortho_col = c.col_meta.rgb;
    v_blade_uv = vec2(s, h01);
    v_fade = fade;
    v_biome = biome;
    v_seed = seed;
    v_ground_msl = c.pos_h.y;
    v_world_en = c.pos_h.xz;
    gl_Position = u_vp * vec4(wpos, 1.0);
}
