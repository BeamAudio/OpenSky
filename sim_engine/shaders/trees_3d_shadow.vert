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
layout(std430, binding = 1) readonly buffer ShadowTreeIdxBuf {
    uint tree_indices[];
};

uniform mat4 u_vp;
uniform vec3 u_camera;
uniform float u_sway_phase;
uniform vec2 u_wind_en;
uniform int u_base_offset = 0;

out vec2 v_uv;
flat out float v_meta_w;

void main() {
    uint tid = tree_indices[u_base_offset + gl_InstanceID];
    TreeVolGpu t = trees[tid];
    float seed = fract(t.meta_col.w);
    float H = t.pos_h.w;
    float yaw = seed * 6.2831853;
    float cy = cos(yaw), sy = sin(yaw);
    float w_scl = 0.85 + fract(seed * 17.31) * 0.34;

    vec3 p_loc = vec3(a_pos.x * w_scl, a_pos.y, a_pos.z * w_scl);
    if (a_uv.y >= 1.5 && a_pos.y < 0.05) p_loc.y -= 0.09;
    vec3 p_rot = vec3(p_loc.x * cy - p_loc.z * sy, p_loc.y, p_loc.x * sy + p_loc.z * cy);

    vec2 bend = clamp(u_wind_en, vec2(-16.0), vec2(16.0)) * 0.002;
    float wave = 0.55 + 0.45 * sin(u_sway_phase + seed * 6.2831853);
    vec2 sway = bend * wave * (a_pos.y * a_pos.y);

    vec3 base_cam = vec3(t.pos_h.x - u_camera.x, t.pos_h.y - u_camera.y, u_camera.z - t.pos_h.z);
    vec3 wpos = base_cam + vec3(p_rot.x * H + sway.x * H, p_rot.y * H, -p_rot.z * H - sway.y * H);
    float d2_xz = dot(wpos.xz, wpos.xz);
    wpos.y -= d2_xz / 12756274.0;

    v_uv = a_uv;
    v_meta_w = float(int(floor(t.meta_col.w)) % 16) + seed;
    gl_Position = u_vp * vec4(wpos, 1.0);
}
