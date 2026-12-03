#version 460 core

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nrm;

struct BldgGpu {
    vec4 pos_yaw;    // x=east_m, y=ground_m, z=north_m, w=yaw_rad
    vec4 scale_arch; // (width, height, depth), w=archetype + finish seed / 512
    vec4 roof_ao;    // x=roof_r, y=roof_g, z=roof_b, w=canyon_ao
};

layout(std430, binding = 0) readonly buffer AllBldgs { BldgGpu bldgs[]; };
layout(std430, binding = 5) readonly buffer Lod1Indices { uint lod1_idx[]; };

uniform mat4 u_vp;
uniform vec3 u_cam_enu;
uniform bool u_city_instances;
uniform int u_atlas_mode;
uniform vec2 u_city_offset;
uniform vec2 u_city_scale;

out vec3 v_world_pos;
out vec3 v_world_n;
out vec4 v_roof_ao;
out float v_is_roof;
out float v_elev_m;
out float v_dist;
flat out int v_archetype;
flat out float v_finish;
flat out ivec2 v_material_tile;
out vec2 v_material_uv;

void main() {
    uint id = u_city_instances ? uint(gl_BaseInstance + gl_InstanceID) : lod1_idx[gl_InstanceID];
    BldgGpu b = bldgs[id];

    v_archetype = int(b.scale_arch.w);
    v_finish = fract(b.scale_arch.w) * (512.0 / 255.0);
    float width = b.scale_arch.x;
    float height = b.scale_arch.y;
    float depth = b.scale_arch.z;
    // The footprint sidecar stores bounds and building type. Choose a simple
    // roof for that type while keeping the footprint and overall height.
    bool pitched = v_archetype <= 1 || v_archetype == 3 || v_archetype == 5;
    float cross_span = min(width, depth);
    float along_span = max(width, depth);
    float pitch = v_archetype == 0 ? 0.29 : 0.21;
    float rise = pitched ? min(cross_span * pitch, height * 0.34) : 0.0;
    bool hip = pitched && v_archetype <= 1 && along_span < cross_span * 1.8 && v_finish > 0.40;
    float ridge_inset = hip ? 0.21 : 0.0;
    bool ridge = a_pos.y > 0.99;
    bool roof = a_nrm.y > 0.5;
    vec3 sp = vec3(a_pos.x * (ridge ? 1.0 - 2.0 * ridge_inset : 1.0) * along_span,
                   (a_pos.y < 0.0) ? a_pos.y * height : 0.92 * height - (ridge ? 0.0 : rise),
                   a_pos.z * cross_span);
    vec3 normal = a_nrm;
    if (roof) {
        if (abs(a_nrm.x) > 0.5)
            normal = vec3(a_nrm.x * max(rise, 0.001), ridge_inset * along_span, 0.0);
        else
            normal = vec3(0.0, cross_span * 0.5, a_nrm.z * rise);
    }
    bool roof_material = roof && (abs(a_nrm.x) < 0.5 || hip);
    if (roof_material) {
        float warmth = b.roof_ao.r - b.roof_ao.b;
        int roof_tile = v_archetype == 2 ? 2 : (warmth >= 0.08 ? (v_finish < 0.5 ? 0 : 1) : 3);
        if (v_archetype == 4) roof_tile = u_atlas_mode == 1 ? 2 : 3;
        v_material_tile = ivec2(roof_tile, 0);
        v_material_uv = sp.xz * (roof_tile == 2 ? 0.08 : 0.21) + vec2(v_finish, v_finish * 0.7);
    } else {
        float along_wall = abs(a_nrm.x) > 0.5 ? sp.z : sp.x;
        int finish = min(3, int(v_finish * 4.0));
        if (u_atlas_mode == 1) {
            if (v_archetype == 4) v_material_tile = ivec2(3, 3);
            else if (v_archetype == 3 || v_archetype == 0) v_material_tile = ivec2(1 + finish % 2, 2);
            else if (v_archetype == 2) v_material_tile = ivec2(finish % 3, 3);
            else v_material_tile = ivec2(finish, 2);
        } else {
            if (v_archetype == 4) v_material_tile = ivec2(3, 3);
            else if (v_archetype == 3 || v_archetype == 0) v_material_tile = ivec2(3, 2);
            else if (v_archetype == 2) v_material_tile = ivec2(finish, finish == 3 ? 3 : 2);
            else v_material_tile = ivec2(finish % 2, finish >= 2 ? 3 : 2);
        }
        float window_span = v_archetype == 4 ? 17.0 : mix(10.0, 15.0, v_finish);
        v_material_uv = vec2(along_wall / window_span + v_finish, -max(0.0, sp.y) / 6.2);
    }
    if (depth > width) {
        sp = vec3(-sp.z, sp.y, sp.x);
        normal = vec3(-normal.z, normal.y, normal.x);
    }
    float c = cos(b.pos_yaw.w), s = sin(b.pos_yaw.w);
    vec3 rp = vec3(sp.x * c + sp.z * s, sp.y, -sp.x * s + sp.z * c);
    vec3 rn = normalize(vec3(normal.x * c + normal.z * s, normal.y, -normal.x * s + normal.z * c));

    vec2 en = b.pos_yaw.xz;
    if (u_city_instances) en = en * u_city_scale + u_city_offset;
    float dx = en.x - u_cam_enu.x;
    float dn = en.y - u_cam_enu.z;
    float curv = (dx * dx + dn * dn) / (2.0 * 6378137.0);
    vec3 wpos = vec3(dx + rp.x, b.pos_yaw.y - u_cam_enu.y - curv + rp.y, -dn + rp.z);

    v_world_pos = wpos;
    v_world_n = rn;
    v_roof_ao = b.roof_ao;
    v_is_roof = roof_material ? 1.0 : 0.0;
    v_elev_m = b.pos_yaw.y + sp.y;
    v_dist = length(wpos);
    gl_Position = u_vp * vec4(wpos, 1.0);
}
