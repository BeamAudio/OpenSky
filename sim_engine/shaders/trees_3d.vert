#version 460 core

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nrm;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_col;

struct TreeVolGpu {
    vec4 pos_h;     // x=east, y=ground_y, z=north, w=height_m
    vec4 meta_col;  // rgb=pnoa_linear, w=species_int + seed_frac
};

layout(std430, binding = 0) readonly buffer TreeVolBuf {
    TreeVolGpu trees[];
};
layout(std430, binding = 1) readonly buffer TreeIdxBuf {
    uint tree_indices[];
};

layout(binding = 5) uniform sampler2D u_dem; // F3-only: corridor DEM (R32F, metres MSL)

uniform mat4 u_vp;
uniform vec3 u_camera;
uniform float u_sway_phase;
uniform vec2 u_wind_en;
uniform float u_batch_fade;
uniform int u_base_offset = 0;
uniform float u_near_cut_m = 460.0;
uniform float u_cam_agl = 0.0;
uniform vec4 u_veg_fade = vec4(1750.0, 2500.0, 820.0, 1350.0);
uniform vec3 u_sun = vec3(0.4, 0.8, 0.4);
uniform int u_f3_traced_light = 0;
uniform vec4 u_dem_bounds = vec4(0.0, 0.0, 1.0, 1.0);
uniform int u_dem_enabled = 0;

out vec3 v_world_pos;
out vec3 v_nrm;
out vec2 v_uv;
out vec4 v_col;
out float v_local_y;
out float v_fade;
out float v_dist;
flat out vec4 v_meta;
flat out float v_ground_msl;
flat out float v_height;
flat out vec2 v_world_en;
flat out float v_dem_sun;

float dem_sun_occ_3d(vec2 en, float h_msl, vec3 dir) {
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
    uint tid = tree_indices[u_base_offset + gl_InstanceID];
    TreeVolGpu t = trees[tid];
    int code = int(floor(t.meta_col.w));
    int batch = code / 48;
    int sp = code % 16;
    float seed = fract(t.meta_col.w);
    t.meta_col.w = float(sp) + seed;
    float H_orig = t.pos_h.w;
    float yaw = seed * 6.2831853;
    float cy = cos(yaw), sy = sin(yaw);
    float w_scl = 0.85 + fract(seed * 17.31) * 0.34;

    vec3 base_cam0 = vec3(t.pos_h.x - u_camera.x, t.pos_h.y - u_camera.y, u_camera.z - t.pos_h.z);
    float dist0 = length(base_cam0);
    float out_dist = smoothstep(u_near_cut_m - 115.0, u_near_cut_m + 15.0, dist0);
    float out_agl = smoothstep(u_veg_fade.z * 0.72, u_veg_fade.w, u_cam_agl);
    float out_t = clamp(max(out_dist, out_agl), 0.0, 1.0);
    // Sink smoothly into rising deformed canopy relief as 3D trees hand off to fake parallax canopy.
    float H = H_orig * mix(1.0, 0.76, out_t);
    base_cam0.y -= out_t * H_orig * 0.26;

    vec3 p_loc = vec3(a_pos.x * w_scl, a_pos.y, a_pos.z * w_scl);
    if (a_uv.y >= 1.5 && a_pos.y < 0.05) p_loc.y -= 0.09;
    vec3 p_rot = vec3(p_loc.x * cy - p_loc.z * sy, p_loc.y, p_loc.x * sy + p_loc.z * cy);
    vec3 n_rot = normalize(vec3(a_nrm.x * cy - a_nrm.z * sy, a_nrm.y, a_nrm.x * sy + a_nrm.z * cy));

    vec2 bend = clamp(u_wind_en, vec2(-16.0), vec2(16.0)) * 0.002;
    float wave = 0.55 + 0.45 * sin(u_sway_phase + seed * 6.2831853);
    vec2 sway = bend * wave * (a_pos.y * a_pos.y);

    vec3 wpos = base_cam0 + vec3(p_rot.x * H + sway.x * H, p_rot.y * H, -p_rot.z * H - sway.y * H);
    float dist_approx = length(wpos);
    float flutter_f = (1.0 - smoothstep(45.0, 260.0, dist_approx)) * a_col.a;
    if (flutter_f > 0.01 && a_uv.y < 1.5) {
        float fl = sin(u_sway_phase * 2.6 + seed * 19.0 + a_pos.x * 16.0 + a_pos.z * 13.0);
        wpos += vec3(n_rot.x, n_rot.y * 0.4, -n_rot.z) * (fl * 0.012 * H * flutter_f);
    }
    float d2_xz = dot(wpos.xz, wpos.xz);
    wpos.y -= d2_xz / 12756274.0;

    float dist = length(wpos);
    float agl_fade = 1.0 - smoothstep(u_veg_fade.z * 0.78, u_veg_fade.w, u_cam_agl);
    float batch_eased = smoothstep(0.0, 1.0, u_batch_fade);
    float residency_fade = batch == 0 ? 1.0 : (batch == 1 ? batch_eased : 1.0 - batch_eased);
    v_fade = (1.0 - smoothstep(u_near_cut_m - 105.0, u_near_cut_m + 15.0, dist)) * agl_fade * residency_fade;
    v_world_pos = wpos;
    // Invert Z normal to match -p_rot.z camera-space axis mirror
    v_nrm = vec3(n_rot.x, n_rot.y, -n_rot.z);
    v_uv = a_uv;
    v_col = a_col;
    v_local_y = a_pos.y;
    v_dist = dist;
    v_meta = t.meta_col;
    v_ground_msl = t.pos_h.y;
    v_height = H;
    v_world_en = t.pos_h.xz;
    v_dem_sun = (u_dem_enabled == 1 && u_f3_traced_light == 1)
        ? dem_sun_occ_3d(t.pos_h.xz, t.pos_h.y + H * 0.55, normalize(u_sun))
        : 1.0;
    gl_Position = u_vp * vec4(wpos, 1.0);
}
