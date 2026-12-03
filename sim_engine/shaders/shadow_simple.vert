#version 460 core

layout(location = 0) in vec3 a_pos;

uniform mat4 u_shadow_vp;
uniform vec3 u_cam_enu;
uniform mat4 u_model = mat4(1.0);
uniform int u_use_model = 0;

void main() {
    vec3 wpos;
    if (u_use_model != 0) {
        wpos = (u_model * vec4(a_pos, 1.0)).xyz;
    } else {
        float dx = a_pos.x - u_cam_enu.x;
        float dn = a_pos.z - u_cam_enu.z;
        float curv = (dx * dx + dn * dn) / (2.0 * 6378137.0);
        wpos = vec3(dx, a_pos.y - u_cam_enu.y - curv, -dn);
    }
    gl_Position = u_shadow_vp * vec4(wpos, 1.0);
}
