#version 460 core

layout(location = 0) in vec3 a_pos;

uniform mat4 u_shadow_vp;
uniform vec3 u_cam_enu;
uniform vec2 u_reg_offset = vec2(0.0, 0.0);
uniform vec2 u_reg_scale  = vec2(1.0, 1.0);

void main() {
    vec2 en_w = vec2(a_pos.x, a_pos.z) * u_reg_scale + u_reg_offset;
    float dx = en_w.x - u_cam_enu.x;
    float dn = en_w.y - u_cam_enu.z;
    float curv = (dx * dx + dn * dn) / (2.0 * 6378137.0);
    vec3 wpos = vec3(dx, a_pos.y - u_cam_enu.y - curv, -dn);
    gl_Position = u_shadow_vp * vec4(wpos, 1.0);
}
