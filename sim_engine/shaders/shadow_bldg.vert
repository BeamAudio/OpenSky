#version 460 core

layout(location = 0) in vec3 a_pos;

struct BldgGpu {
    vec4 pos_yaw;
    vec4 scale_arch;
    vec4 roof_ao;
};

layout(std430, binding = 0) readonly buffer AllBldgs { BldgGpu bldgs[]; };
layout(std430, binding = 2) readonly buffer VisIndices { uint vis_idx[]; };

uniform mat4 u_shadow_vp;
uniform vec3 u_cam_enu;

void main() {
    uint id = vis_idx[gl_BaseInstance + gl_InstanceID];
    BldgGpu b = bldgs[id];

    float c = cos(b.pos_yaw.w), s = sin(b.pos_yaw.w);
    vec3 sp = a_pos * b.scale_arch.xyz;
    vec3 rp = vec3(sp.x * c + sp.z * s, sp.y, -sp.x * s + sp.z * c);

    float dx = b.pos_yaw.x - u_cam_enu.x;
    float dn = b.pos_yaw.z - u_cam_enu.z;
    float curv = (dx * dx + dn * dn) / (2.0 * 6378137.0);
    vec3 wpos = vec3(dx, b.pos_yaw.y - u_cam_enu.y - curv, -dn) + rp;
    gl_Position = u_shadow_vp * vec4(wpos, 1.0);
}
