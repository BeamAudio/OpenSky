#version 460 core

struct TreeVolGpu {
    vec4 pos_h;     // x=east, y=ground_y, z=north, w=height_m
    vec4 meta_col;  // rgb=pnoa_linear, w=species_int + seed_frac
};

layout(binding = 5) uniform sampler2D u_dem; // F3-only: corridor DEM (R32F, metres MSL)

layout(std430, binding = 0) readonly buffer TreeVolBuf {
    TreeVolGpu trees[];
};
layout(std430, binding = 1) readonly buffer VolIdxBuf {
    uint vol_indices[];
};

uniform mat4 u_vp;
uniform vec3 u_camera;   // (cam_east, cam_alt_m, cam_north)
uniform float u_cam_agl;
uniform float u_sway_phase;
uniform vec2 u_wind_en;
uniform float u_batch_fade;
uniform float u_near_cut_m = 0.0;
uniform vec4 u_veg_fade = vec4(1550.0, 2100.0, 650.0, 950.0);
uniform vec3 u_tier_hi = vec3(450.0, 1950.0, 5900.0);
uniform int u_veg_quality = 1;
uniform vec3 u_sun = vec3(0.4, 0.8, 0.4);
uniform vec4 u_dem_bounds = vec4(0.0, 0.0, 1.0, 1.0);
uniform int u_dem_enabled = 0;

out vec3 v_ray_dir;
flat out vec3 v_base_cam;
flat out vec4 v_meta;
flat out vec3 v_params; // x=height, y=fade, z=min_hit_world_t
flat out float v_ground_msl;
flat out vec2 v_world_en;
flat out float v_dist;
flat out float v_dem_sun;
flat out vec2 v_sway;
flat out float v_far_w;

float dem_sun_occ_vert(vec2 en, float h_msl, vec3 dir) {
    if (dir.y <= 0.01 || h_msl >= 4096.0) return 1.0;
    float occ = 0.0;
    float t = 65.0;
    for (int i = 0; i < 5; ++i) {
        float ray_h = h_msl + dir.y * t;
        if (ray_h > 4096.0) break;
        vec2 uv = (en + vec2(dir.x, -dir.z) * t - u_dem_bounds.xy) * u_dem_bounds.zw;
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) break;
        float rise = textureLod(u_dem, uv, 0.0).r - ray_h;
        if (rise > 0.0) {
            occ = max(occ, clamp(rise * 0.022, 0.0, 1.0));
            if (occ > 0.99) break;
        }
        t *= 1.85;
    }
    return 1.0 - occ;
}

void main() {
    TreeVolGpu t = trees[vol_indices[gl_InstanceID]];
    vec3 base_cam = vec3(t.pos_h.x - u_camera.x, t.pos_h.y - u_camera.y, u_camera.z - t.pos_h.z);
    float d2_xz = dot(base_cam.xz, base_cam.xz);
    base_cam.y -= d2_xz / 12756274.0; // Spherical Earth curvature drop matching terrain

    int code = int(floor(t.meta_col.w));
    int batch = code / 48; // 0=retained, 1=arriving, 2=departing
    int tier = (code / 16) % 3;
    int sp = code % 16;
    float seed = fract(t.meta_col.w);
    t.meta_col.w = float(sp) + seed;
    bool low_shrub = sp == 3 || sp == 11;
    float dist = length(base_cam);
    vec2 bend = clamp(u_wind_en, vec2(-16.0), vec2(16.0)) * 0.002;
    float wave = 0.55 + 0.45 * sin(u_sway_phase + seed * 6.2831853);
    float sway_fade = 1.0 - smoothstep(300.0, 480.0, dist);
    v_sway = vec2(bend.x, -bend.y) * wave * sway_fade;
    // Per-tree stochastic survival distance + macro spatial noise -> progressive density thinning per tier
    float macro_u = 0.5 + 0.5 * sin(t.pos_h.x * 0.0017 + sin(t.pos_h.z * 0.0013) * 1.4)
                              * cos(t.pos_h.z * 0.0019 - cos(t.pos_h.x * 0.0011) * 1.2);
    float h_bias = smoothstep(5.0, 14.0, t.pos_h.w) * 0.28;
    float keep_u = clamp(fract(seed * 7.131 + 0.13) * 0.68 + macro_u * 0.22 + h_bias, 0.0, 1.0);
    float t_max = (tier == 0) ? u_tier_hi.x : (tier == 1 ? u_tier_hi.y : u_tier_hi.z);
    float t_min = (tier == 0) ? u_tier_hi.x * 0.60 : (tier == 1 ? u_tier_hi.x * 0.85 : u_tier_hi.y * 0.82);
    float fade_span = clamp((t_max - t_min) * 0.45, 180.0, 1600.0);
    float tree_hi = (t_min + fade_span) + (t_max - (t_min + fade_span)) * keep_u;
    float tree_lo = max(t_min * 0.70, tree_hi - fade_span);
    float dist_fade = 1.0 - smoothstep(tree_lo, tree_hi, dist);
    float agl_hi_t = mix(u_veg_fade.z * 0.85 + (u_veg_fade.w - u_veg_fade.z) * 0.45, u_veg_fade.w, keep_u);
    float agl_fade = 1.0 - smoothstep(max(120.0, agl_hi_t - (u_veg_fade.w - u_veg_fade.z) * 0.55), agl_hi_t, u_cam_agl);
    float near_fade = (!low_shrub && u_near_cut_m > 1.0) ? smoothstep(u_near_cut_m - 120.0, u_near_cut_m + 5.0, dist) : 1.0;
    float batch_eased = smoothstep(0.0, 1.0, u_batch_fade);
    float residency_fade = batch == 0 ? 1.0 : (batch == 1 ? batch_eased : 1.0 - batch_eased);
    float fade = dist_fade * agl_fade * near_fade * residency_fade;
    if (fade <= 0.01) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    // Settle dissolving outer/elevated trees gently down INTO rising deformed fake canopy terrain.
    float out_merge = clamp(1.0 - dist_fade * agl_fade, 0.0, 1.0);
    base_cam.y -= out_merge * t.pos_h.w * 0.28;
    float H = t.pos_h.w * mix(1.0, 0.64, out_merge);
    float far_w = mix(1.0, (tier >= 2 ? 2.55 : (tier == 1 ? 1.88 : ((u_veg_quality <= 0) ? 1.66 : 1.54))),
                    smoothstep(140.0, max(450.0, u_tier_hi.y * 0.65), dist));
    v_far_w = far_w;
    // Tight species bounding radius in unit tree space (covers irregular boughs & width variation).
    bool new_broad = (sp >= 8 && sp <= 10) || sp == 13;
    float rad_u = (low_shrub ? 0.94 : (new_broad ? 0.90 : ((sp == 0 || sp == 4) ? 0.86 :
                  ((sp == 1 || sp >= 5) ? 0.70 : 0.50)))) * far_w;
    float cy_u  = low_shrub ? 0.44 : 0.54;
    float bound_r = length(vec2(rad_u, 0.56)) * H;

    vec3 vol_c = base_cam + vec3(0.0, cy_u * H, 0.0);
    float d_c = length(vol_c);
    vec3 fwd = vol_c / max(d_c, 0.001);
    vec3 ref_up = (abs(fwd.y) < 0.98) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 right = normalize(cross(ref_up, fwd));
    vec3 up = cross(fwd, right);

    // Place proxy quad on the front tangent plane of the bounding sphere so all internal
    // ray hits have strictly smaller Reverse-Z depth (enables hardware Early-Z / Hi-Z!).
    float plane_d = max(0.18, d_c - bound_r);
    float quad_half;
    if (d_c > bound_r * 1.06) {
        float sin_a = clamp(bound_r / d_c, 0.0, 0.97);
        float tan_a = sin_a / sqrt(max(0.04, 1.0 - sin_a * sin_a));
        quad_half = plane_d * tan_a * 1.06;
    } else {
        quad_half = bound_r * 1.45;
    }

    vec2 corner = vec2((gl_VertexID & 1) != 0 ? 1.0 : -1.0, (gl_VertexID & 2) != 0 ? 1.0 : -1.0);
    vec3 quad_pos = fwd * plane_d + (right * corner.x + up * corner.y) * quad_half;

    v_ray_dir = quad_pos;
    v_base_cam = base_cam;
    v_meta = t.meta_col;
    v_params = vec3(H, fade, plane_d);
    v_ground_msl = t.pos_h.y;
    v_world_en = t.pos_h.xz;
    v_dist = dist;
    v_dem_sun = (u_dem_enabled == 1 && dist < 1500.0)
        ? dem_sun_occ_vert(t.pos_h.xz, t.pos_h.y + H * 0.55, normalize(u_sun))
        : 1.0;
    gl_Position = u_vp * vec4(quad_pos, 1.0);
}
