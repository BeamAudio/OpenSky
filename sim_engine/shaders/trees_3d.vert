#version 460 core

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nrm;
layout(location = 2) in vec2 a_uv;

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

uniform mat4 u_vp;
uniform vec3 u_camera;
uniform float u_time;
uniform vec2 u_wind_en;
uniform int u_base_offset = 0;
uniform float u_near_cut_m = 240.0;

out vec3 v_world_pos;
out vec3 v_nrm;
out vec2 v_uv;
out float v_local_y;
out float v_rad_ao;
out float v_fade;
out float v_dist;
flat out vec4 v_meta;
flat out float v_ground_msl;
flat out vec2 v_world_en;

void main() {
    uint tid = tree_indices[u_base_offset + gl_InstanceID];
    TreeVolGpu t = trees[tid];
    float H = t.pos_h.w;
    float seed = fract(t.meta_col.w);
    float yaw = seed * 6.2831853;
    float cy = cos(yaw), sy = sin(yaw);
    float w_scl = 0.85 + fract(seed * 17.31) * 0.34;

    vec3 p_loc = vec3(a_pos.x * w_scl, a_pos.y, a_pos.z * w_scl);
    vec3 p_rot = vec3(p_loc.x * cy - p_loc.z * sy, p_loc.y, p_loc.x * sy + p_loc.z * cy);
    vec3 n_rot = normalize(vec3(a_nrm.x * cy - a_nrm.z * sy, a_nrm.y, a_nrm.x * sy + a_nrm.z * cy));

    float wspd = length(u_wind_en);
    float wphase = u_time * (1.4 + clamp(wspd * 0.14, 0.0, 2.5)) + seed * 6.283;
    vec2 sway = (u_wind_en * 0.006 + vec2(0.008, 0.005)) * sin(wphase) * clamp(0.35 + wspd * 0.12, 0.35, 1.4) * (a_pos.y * a_pos.y);

    vec3 base_cam = vec3(t.pos_h.x - u_camera.x, t.pos_h.y - u_camera.y, u_camera.z - t.pos_h.z);
    vec3 wpos = base_cam + vec3(p_rot.x * H + sway.x * H, p_rot.y * H, -p_rot.z * H - sway.y * H);
    float d2_xz = dot(wpos.xz, wpos.xz);
    wpos.y -= d2_xz / 12756274.0;

    float dist = length(wpos);
    v_fade = 1.0 - smoothstep(u_near_cut_m - 30.0, u_near_cut_m + 10.0, dist);
    v_world_pos = wpos;
    v_nrm = n_rot;
    v_uv = a_uv;
    v_local_y = a_pos.y;
    v_rad_ao = clamp(length(a_pos - vec3(0.0, 0.60, 0.0)) / 0.44, 0.34, 1.0);
    v_dist = dist;
    v_meta = t.meta_col;
    v_ground_msl = t.pos_h.y;
    v_world_en = t.pos_h.xz;
    gl_Position = u_vp * vec4(wpos, 1.0);
}
