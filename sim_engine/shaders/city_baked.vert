#version 460 core

layout(location = 0) in vec3 a_pos;       // anchor-relative (East_m, Elev_m, North_m)
layout(location = 1) in vec3 a_nrm;       // normalized GL_BYTE outward normal in OpenGL (X=E, Y=Up, Z=-N)
layout(location = 2) in float a_flags;    // bit0=is_roof, bit1=is_parapet, bits2..4=style(0..7), bits5..7=roof_kind(0..3)
layout(location = 3) in vec2 a_uv;        // walls=(u_tile_bays, y_local_m), roofs=(wall_aligned_u, wall_aligned_v)
layout(location = 4) in uint a_bake_u32;  // 10-TOD packed GI: bits 0..19 = 10x2-bit sun vis, bits 20..27 = 8-bit Sky AO
layout(location = 5) in vec4 a_meta;      // walls=(bhash,eave_b,arch,0), roofs=(pnoa_r,pnoa_g,pnoa_b,bhash)

uniform mat4 u_vp;
uniform vec3 u_cam_enu; // x=east, y=alt, z=north
uniform float u_sun_phase10;
uniform vec2 u_reg_offset = vec2(0.0, 0.0);
uniform vec2 u_reg_scale  = vec2(1.0, 1.0);
uniform int u_atlas_mode;
uniform vec4 u_scenery_style; // Basque west/east/south in world metres, regional chunk style

out vec3 v_world_pos;
out vec3 v_world_n;
out vec2 v_world_en;
out vec2 v_uv;
out float v_sun_vis;
out float v_sky_ao;
out float v_night_light;
out vec4 v_meta;
flat out uint v_flags;
flat out int v_house_style;
flat out int v_facade_tile;
out float v_elev_m;
out float v_dist;

void main() {
    vec2 en_w = vec2(a_pos.x, a_pos.z) * u_reg_scale + u_reg_offset;
    float dx = en_w.x - u_cam_enu.x;
    float dn = en_w.y - u_cam_enu.z;
    float curv = (dx * dx + dn * dn) / (2.0 * 6378137.0);
    vec3 wpos = vec3(dx, a_pos.y - u_cam_enu.y - curv, -dn);

    float p = clamp(u_sun_phase10, 0.0, 9.0);
    uint k0 = uint(floor(p));
    uint k1 = min(9u, k0 + 1u);
    float s0 = float((a_bake_u32 >> (k0 * 2u)) & 3u) * (1.0 / 3.0);
    float s1 = float((a_bake_u32 >> (k1 * 2u)) & 3u) * (1.0 / 3.0);
    v_sun_vis = mix(s0, s1, p - float(k0));
    v_sky_ao = float((a_bake_u32 >> 20u) & 255u) * (1.0 / 255.0);
    v_night_light = float((a_bake_u32 >> 28u) & 15u) * (1.0 / 15.0);

    v_world_pos = wpos;
    v_world_n = normalize(a_nrm);
    v_world_en = en_w;
    v_uv = a_uv;
    v_meta = a_meta;
    v_flags = uint(a_flags + 0.5);
    v_house_style = 0;
    int zone = int(u_scenery_style.w);
    bool custom_z = (u_scenery_style.z > 0.5 && zone >= 2);
    if ((v_flags & 3u) == 0u) {
        float ground = a_pos.y - a_uv.y;
        int arch = int(a_meta.z + 0.5);
        float eave = a_meta.y * (64.0 / 255.0);
        bool house = arch <= 1;
        if (zone == 1 && en_w.x >= u_scenery_style.x &&
            en_w.x <= u_scenery_style.y && en_w.y >= u_scenery_style.z) {
            if (ground < 85.0 && arch <= 2 && eave < 17.0) v_house_style = 2; // coastal painted trim
            else if (house && eave < 11.5 && a_meta.x < 185.0) v_house_style = 1; // baserri
        } else if (zone == 2 && (custom_z || ground >= 800.0) && arch <= 4 && eave < 15.0) {
            v_house_style = 3; // Mountain / granite stone and timber
        } else if (zone == 3 && (custom_z || ground < 95.0) && arch <= 4 && eave < 13.5) {
            v_house_style = 4; // Coastal / whitewashed village core
        } else if (zone == 4 && arch <= 4 && eave < 13.5) {
            v_house_style = 5; // Heritage stone core
        } else if (zone == 5 && arch == 2 && eave >= 11.0 && eave < 32.0) {
            v_house_style = 6; // Urban apartment block
        } else if (zone == 6 && (custom_z || ground < 24.0) && arch <= 4 && eave < 10.5) {
            v_house_style = 7; // Low-rise valley / plaster housing
        } else if (zone == 7 && arch <= 2 && eave < 11.5) {
            v_house_style = 8; // Rural inland stone and plaster
        } else if (zone == 8 && (custom_z || ground < 24.0) && arch <= 4 && eave < 10.5) {
            v_house_style = 9; // Low-rise courtyard housing
        }
    } else if ((v_flags & 1u) != 0u) {
        int roof_kind = int((v_flags >> 5u) & 3u);
        if (zone == 2 && (custom_z || a_pos.y >= 800.0) && roof_kind != 2) v_house_style = 3;
        else if (zone == 3 && (custom_z || a_pos.y < 110.0)) v_house_style = 4;
        else if (zone == 4) v_house_style = 5;
        else if (zone == 5 && (roof_kind == 2 || a_nrm.y > 0.985)) v_house_style = 6;
        else if (zone == 6 && (custom_z || a_pos.y < 34.0) && roof_kind <= 1) v_house_style = 7;
        else if (zone == 7 && roof_kind <= 1) v_house_style = 8;
        else if (zone == 8 && (custom_z || a_pos.y < 34.0)) v_house_style = 9;
    } else if ((v_flags & 2u) != 0u) {
        if (zone == 2 && (custom_z || a_pos.y >= 800.0)) v_house_style = 3;
        else if (zone == 3 && (custom_z || a_pos.y < 110.0)) v_house_style = 4;
        else if (zone == 4) v_house_style = 5;
        else if (zone == 5) v_house_style = 6;
        else if (zone == 6 && (custom_z || a_pos.y < 34.0)) v_house_style = 7;
        else if (zone == 7) v_house_style = 8;
        else if (zone == 8 && (custom_z || a_pos.y < 34.0)) v_house_style = 9;
    }
    int facade = int((v_flags >> 2u) & 7u);
    v_facade_tile = 8 + facade;  // Standard atlas walls occupy rows 2 and 3.
    if (u_atlas_mode == 1 && (v_flags & 3u) == 0u) {
        const int arch = int(a_meta.z + 0.5);
        // Preserve the baked façade family on the regional atlas. The
        // district styles below are overrides for the matching building types.
        if (arch == 4) v_facade_tile = 15;             // industrial cladding
        else if (arch == 3 || arch == 0) v_facade_tile = (facade == 3) ? 10 : 9;
        else if (arch == 2) v_facade_tile = (facade == 2) ? 12 : ((facade == 1 || facade == 4) ? 14 : 13);
        else v_facade_tile = (facade == 1 || facade == 5) ? 9 : ((facade == 0) ? 8 : 14);
        if (v_house_style == 3) v_facade_tile = 10;
        else if (v_house_style == 4) v_facade_tile = 8;
        else if (v_house_style == 5) v_facade_tile = 9;
        else if (v_house_style == 7 || v_house_style == 9) v_facade_tile = 11;
    }
    v_elev_m = a_pos.y;
    v_dist = length(wpos);
    gl_Position = u_vp * vec4(wpos, 1.0);
}
