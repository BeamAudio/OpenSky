#version 460 core

layout(binding = 0) uniform sampler2D u_atlas_albedo;
layout(binding = 1) uniform sampler2D u_atlas_normal;
layout(binding = 2) uniform sampler2D u_atlas_orm;
layout(binding = 3) uniform sampler2D u_interior_rooms;
layout(binding = 4) uniform sampler2D u_mtn_gi;   // 512x384 RG8: R=50km mountain 10-TOD shadow, G=valley Sky AO
layout(binding = 5) uniform sampler2D u_refl_env; // Pre-baked 256x128 RGBA16F equirectangular reflection map + mip chain!
layout(binding = 6) uniform sampler2DShadow u_sun_shadow;

uniform vec3 u_sun_dir;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform float u_cam_alt_m;
uniform vec4 u_mtn_bounds; // (min_e, min_n, inv_span_e, inv_span_n)
uniform int u_atlas_mode = 0; // 0 = baseline Spanish atlas, 1 = curated Catalan 4x4 atlas
uniform int u_detail_tier = 1; // <= 1 Balanced iGPU, >= 2 High/Ultra dGPU
uniform float u_wx_wetness = 0.0;
uniform int u_sun_shadow_enable = 0;
uniform mat4 u_sun_shadow_vp;
uniform vec4 u_sun_shadow_bounds = vec4(0.0, 0.0, 540.0, 0.0);

float sample_rt_sun_shadow(vec3 rel_pos, vec3 N, vec3 L) {
    if (u_sun_shadow_enable == 0) return 1.0;
    float d = length(rel_pos.xz - u_sun_shadow_bounds.xy);
    float fade = 1.0 - smoothstep(u_sun_shadow_bounds.z * 0.78, u_sun_shadow_bounds.z * 0.96, d);
    if (fade <= 0.01) return 1.0;
    vec3 pb = rel_pos + N * (0.28 + 0.55 * (1.0 - max(0.0, dot(N, L)))) + L * 0.18;
    vec4 sc = u_sun_shadow_vp * vec4(pb, 1.0);
    vec3 suv = sc.xyz / max(1e-5, sc.w);
    suv.xy = suv.xy * 0.5 + 0.5;
    if (any(lessThan(suv.xy, vec2(0.002))) || any(greaterThan(suv.xy, vec2(0.998))) || suv.z <= 0.0 || suv.z >= 1.0) return 1.0;
    const float t = 1.15 / 2048.0;
    float pcf = 0.25 * (
        texture(u_sun_shadow, vec3(suv.xy + vec2(-0.7, -0.4) * t, suv.z)) +
        texture(u_sun_shadow, vec3(suv.xy + vec2( 0.7,  0.4) * t, suv.z)) +
        texture(u_sun_shadow, vec3(suv.xy + vec2(-0.4,  0.7) * t, suv.z)) +
        texture(u_sun_shadow, vec3(suv.xy + vec2( 0.4, -0.7) * t, suv.z))
    );
    return mix(1.0, mix(0.18, 1.0, pcf), fade);
}

in vec3 v_world_pos;
in vec3 v_world_n;
in vec2 v_world_en;
in vec2 v_uv;
in float v_sun_vis;
in float v_sky_ao;
in float v_night_light;
in vec4 v_meta;
flat in uint v_flags;
flat in int v_house_style;
flat in int v_facade_tile;
in float v_elev_m;
in float v_dist;

layout(location = 0) out vec4 frag_color;

float hash21(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float vnoise2(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
        mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

vec3 perturb_normal(vec3 N, vec3 pos, vec2 cont_uv, vec3 map_n, float strength) {
    vec3 dp1 = dFdx(pos);
    vec3 dp2 = dFdy(pos);
    vec2 duv1 = dFdx(cont_uv);
    vec2 duv2 = dFdy(cont_uv);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-8);
    mat3 TBN = mat3(T * invmax, B * invmax, N);
    vec3 tn = normalize(vec3(map_n.xy * strength, max(0.15, map_n.z)));
    return normalize(TBN * tn);
}

void sample_atlas_tile(int col, int row, vec2 cont_uv, out vec3 alb, out vec3 map_n, out vec3 orm) {
    vec2 f = clamp(fract(cont_uv), vec2(0.008), vec2(0.992));
    vec2 tuv = (vec2(float(col), float(row)) + f) * 0.25;
    vec2 gx = dFdx(cont_uv) * 0.25;
    vec2 gy = dFdy(cont_uv) * 0.25;
    alb   = textureGrad(u_atlas_albedo, tuv, gx, gy).rgb;
    map_n = textureGrad(u_atlas_normal, tuv, gx, gy).rgb * 2.0 - 1.0;
    orm   = textureGrad(u_atlas_orm,    tuv, gx, gy).rgb;
}

void sample_atlas_tile_tiered(int col, int row, vec2 cont_uv, vec3 N, vec3 pos, vec3 view_dir, float dist_m,
                              out vec3 alb, out vec3 map_n, out vec3 orm) {
    vec2 uv_q = cont_uv;
    if (u_detail_tier >= 2 && dist_m < 420.0) {
        // 2-step tangent-space Parallax Occlusion offset using orm.r (height/AO proxy) on dGPU High/Ultra.
        vec2 f0 = clamp(fract(uv_q), vec2(0.008), vec2(0.992));
        vec2 tuv0 = (vec2(float(col), float(row)) + f0) * 0.25;
        float h0 = texture(u_atlas_orm, tuv0).r;
        vec3 dp1 = dFdx(pos);
        vec3 dp2 = dFdy(pos);
        vec2 duv1 = dFdx(uv_q);
        vec2 duv2 = dFdy(uv_q);
        vec3 dp2p = cross(dp2, N);
        vec3 dp1p = cross(N, dp1);
        vec3 T = dp2p * duv1.x + dp1p * duv2.x;
        vec3 B = dp2p * duv1.y + dp1p * duv2.y;
        float invm = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-8);
        vec3 V = -view_dir;
        vec2 v_tan = vec2(dot(V, T * invm), dot(V, B * invm));
        float p_fade = (1.0 - smoothstep(140.0, 420.0, dist_m)) * 0.028;
        int pom_steps = (u_detail_tier >= 3) ? 4 : 2;
        float step_w = (u_detail_tier >= 3) ? 0.42 : 1.0;
        for (int s = 0; s < pom_steps; ++s) {
            vec2 fs = clamp(fract(uv_q), vec2(0.008), vec2(0.992));
            float hs = (s == 0) ? h0 : texture(u_atlas_orm, (vec2(float(col), float(row)) + fs) * 0.25).r;
            uv_q -= v_tan * ((1.0 - hs) * p_fade * (s == 0 ? step_w : step_w * 0.65));
        }
    }
    sample_atlas_tile(col, row, uv_q, alb, map_n, orm);
}

vec3 building_patina(float h, int style) {
    float t = fract(h * 13.37);
    if (style == 0 || style == 6) {
        int k = int(floor(t * 4.0));
        if (k == 0) return vec3(1.08, 0.96, 0.90);
        if (k == 1) return vec3(0.96, 0.86, 0.80);
        if (k == 2) return vec3(1.14, 1.04, 0.84);
        return vec3(1.00, 0.92, 0.88);
    }
    if (style == 1 || style == 4 || style == 5) {
        int k = int(floor(t * 6.0));
        if (k == 0) return vec3(1.07, 1.00, 0.90);
        if (k == 1) return vec3(1.08, 0.90, 0.72);
        if (k == 2) return vec3(1.04, 0.82, 0.70);
        if (k == 3) return vec3(0.96, 0.95, 0.92);
        if (k == 4) return vec3(0.98, 0.88, 0.76);
        return vec3(0.92, 0.86, 0.79);
    }
    return mix(vec3(0.92, 0.93, 0.94), vec3(1.08, 1.04, 0.97), t);
}

float stone_courses(vec3 normal, float building, float y_m, float detail) {
    if (detail < 0.02) return 1.0;
    float along = dot(v_world_en, vec2(-normal.z, -normal.x)) + building * 4.0;
    float row_pos = y_m * 3.2;
    float row = floor(row_pos);
    float block = along * 1.8 + mod(row, 2.0) * 0.51 + hash21(vec2(row, building)) * 0.37;
    float mortar = min(abs(fract(block) - 0.5), abs(fract(row_pos) - 0.5));
    float joint = smoothstep(0.014, 0.07, mortar);
    float face = 0.79 + 0.30 * hash21(vec2(floor(block + 0.5), row));
    return mix(1.0, mix(0.69, face, joint), detail);
}

void main() {
    // Near-field city pass only draws chunks <= near_cut (~720-2500 m); keeping zero discard preserves Hardware Early-Z.
    bool is_roof    = ((v_flags & 1u) != 0u);
    bool flag_par   = ((v_flags & 2u) != 0u);
    int style       = int((v_flags >> 2u) & 7u);
    int roof_kind   = int((v_flags >> 5u) & 3u);

    vec3 geom_n   = normalize(v_world_n);
    vec3 sdir     = normalize(u_sun_dir);
    vec3 view_dir = normalize(v_world_pos);
    float day_t   = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float night_t = clamp((0.06 - sdir.y) / 0.12, 0.0, 1.0);

    vec3 col = vec3(0.45);
    vec3 map_n = vec3(0.0, 0.0, 1.0);
    vec3 orm = vec3(1.0, 0.84, 0.0);
    vec2 cont_uv = v_uv;
    float rough = 0.84;
    float metal = 0.0;
    vec3 emiss = vec3(0.0);
    bool is_parapet = flag_par;
    float y_local = is_roof ? 10.0 : v_uv.y;

    // Subtle close-up masonry / plaster / terracotta micro-grain (< 340m) keeps buildings razor-sharp at 30m AGL!
    float close_g = 1.0 - smoothstep(90.0, 340.0, v_dist);
    float micro_g = (close_g > 0.01) ? (vnoise2(v_world_en * 2.2 + vec2(v_elev_m * 1.9)) * 0.65 + vnoise2(v_world_en * 7.5 + vec2(v_elev_m * 6.5)) * 0.35) : 0.5;

    if (is_roof) {
        vec3 pnoa_lin = pow(max(v_meta.rgb / 255.0, vec3(0.05)), vec3(2.2));
        float bhash = v_meta.a / 255.0;
        bool is_pyr_slate = v_house_style == 3 || (roof_kind == 3 && v_elev_m > 780.0);
        int sample_rk = is_pyr_slate ? 3 : roof_kind;
        if (u_atlas_mode == 1) {
            if (v_house_style == 3) sample_rk = 3;
            else if (v_house_style == 6 && (roof_kind == 2 || geom_n.y > 0.985)) sample_rk = 2;
            else if (v_house_style == 5 || v_house_style == 8) sample_rk = 1;
            else if (v_house_style >= 4) sample_rk = 0;
            else if (sample_rk == 3 && !is_pyr_slate) sample_rk = 2;
        } else {
            sample_rk = is_pyr_slate ? 1 : roof_kind;
        }
        float tile_scale = (sample_rk == 2) ? 12.5 : (is_pyr_slate ? 3.8 : ((sample_rk == 3) ? 6.2 : 4.2));
        cont_uv = v_uv / tile_scale + vec2(bhash * 0.73, fract(bhash * 5.3));

        vec3 tile_alb;
        sample_atlas_tile_tiered(sample_rk, 0, cont_uv, geom_n, v_world_pos, view_dir, v_dist, tile_alb, map_n, orm);
        if (u_atlas_mode == 0 && is_pyr_slate) {
            float sl_luma = clamp(dot(tile_alb, vec3(0.299, 0.587, 0.114)) / 0.24, 0.55, 1.45);
            tile_alb = vec3(0.11, 0.125, 0.15) * sl_luma;
        } else if (u_atlas_mode == 0 && v_house_style >= 4) {
            vec3 clay = (v_house_style == 4) ? vec3(0.39, 0.18, 0.11) :
                        ((v_house_style == 5) ? vec3(0.34, 0.17, 0.10) : vec3(0.37, 0.19, 0.12));
            float detail = clamp(dot(tile_alb, vec3(0.299, 0.587, 0.114)) / 0.24, 0.65, 1.34);
            tile_alb = mix(tile_alb, clay * detail, 0.40);
        }
        float tile_luma = max(0.08, dot(tile_alb, vec3(0.299, 0.587, 0.114)));
        vec3 pnoa_harm = clamp(pnoa_lin * clamp(tile_luma * 2.15, 0.58, 1.55), vec3(0.04), vec3(0.82));
        float harm_w = (u_atlas_mode == 1)
            ? ((sample_rk == 2) ? 0.68 : (is_pyr_slate ? 0.16 : 0.24))
            : (is_pyr_slate ? 0.22 : ((roof_kind == 3) ? 0.42 : ((roof_kind == 2) ? 0.46 : 0.38)));
        col = mix(tile_alb, pnoa_harm, harm_w);
        col *= mix(vec3(0.88, 0.86, 0.83), vec3(1.14, 1.07, 0.96), fract(bhash * 7.13));
        col *= mix(1.0, 0.86 + 0.28 * micro_g, close_g * 0.65);
        rough = is_pyr_slate ? 0.66 : clamp(orm.g, 0.26, 0.94);
        metal = (u_atlas_mode == 0 && roof_kind == 3 && !is_pyr_slate) ? clamp(orm.b * 0.65, 0.0, 0.55) : 0.0;
    } else {
        float bhash  = v_meta.x / 255.0;
        float eave_h = max(3.2, (v_meta.y / 255.0) * 64.0);
        int arch     = int(v_meta.z + 0.5);
        float y_m    = v_uv.y;
        float u_tile = v_uv.x;

        if (flag_par || y_m > eave_h) {
            is_parapet = true;
            vec3 trim_c = (style == 0 || style == 6) ? vec3(0.45, 0.26, 0.19)
                        : ((style == 2 || style == 7) ? vec3(0.58, 0.57, 0.54)
                        : ((style == 4) ? vec3(0.60, 0.44, 0.36) : vec3(0.56, 0.51, 0.42)));
            if (v_house_style == 3) {
                trim_c = mix(vec3(0.24, 0.21, 0.17), vec3(0.32, 0.28, 0.23), bhash) * stone_courses(geom_n, bhash, y_m, close_g);
            } else if (v_house_style == 4 || v_house_style == 9) {
                trim_c = mix(vec3(0.76, 0.74, 0.68), vec3(0.86, 0.84, 0.77), bhash);
            } else if (v_house_style == 5) {
                trim_c = mix(vec3(0.48, 0.38, 0.25), vec3(0.58, 0.47, 0.33), bhash) * stone_courses(geom_n, bhash, y_m, close_g);
            } else if (v_house_style == 6) {
                trim_c = mix(vec3(0.62, 0.54, 0.44), vec3(0.54, 0.46, 0.38), bhash);
            } else if (v_house_style == 7 || v_house_style == 8) {
                trim_c = mix(vec3(0.60, 0.54, 0.45), vec3(0.68, 0.62, 0.52), bhash);
            }
            col = trim_c * (0.88 + 0.24 * micro_g);
            orm = vec3(0.92, 0.86, 0.0);
            rough = 0.86;
        } else if (u_atlas_mode == 1) {
            // Curated photo-scanned Catalan 4x4 atlas with per-parcel townhouse subdivision (zero extra taps!).
            float parcel_id = floor(u_tile * 0.44 + bhash * 13.0);
            float ph = hash21(vec2(parcel_id, floor(bhash * 255.0)));
            float bay_s = (v_house_style == 6) ? mix(0.86, 1.18, bhash) : mix(0.70, 0.96, bhash);
            float u_p = u_tile * bay_s + ph * 0.37;

            float gf_h = (eave_h > 5.8 && arch != 4 && arch != 5) ? 3.5 : 0.0;
            vec3 alb;
            if (gf_h > 0.5 && y_m < gf_h) {
                int gf_col = (v_house_style == 3) ? 3
                           : ((v_house_style == 6) ? 2
                           : ((v_house_style == 5 || v_house_style == 8) ? 1 : 0));
                cont_uv = vec2(u_p * 1.12, clamp(1.0 - (y_m / gf_h), 0.01, 0.99));
                sample_atlas_tile_tiered(gf_col, 1, cont_uv, geom_n, v_world_pos, view_dir, v_dist, alb, map_n, orm);
            } else {
                float up_span = max(2.8, eave_h - gf_h);
                float n_stories = max(1.0, floor(up_span / 3.1 + 0.5));
                float y_frac = clamp((y_m - gf_h) / up_span, 0.0, 1.0);
                int uc = v_facade_tile & 3;
                int ur = v_facade_tile >> 2;
                if (v_house_style == 6 && uc < 2 && ph < 0.24) uc = 1 - uc;
                cont_uv = vec2(u_p, (1.0 - y_frac) * (n_stories * 0.5));
                sample_atlas_tile_tiered(uc, ur, cont_uv, geom_n, v_world_pos, view_dir, v_dist, alb, map_n, orm);
            }
            col = alb;
            rough = clamp(orm.g, 0.08, 0.96);
            float wall_bright = smoothstep(0.10, 0.30, dot(alb, vec3(0.3, 0.59, 0.11)));

            vec3 parcel_tint = vec3(1.0);
            if (v_house_style == 4 || v_house_style == 7 || v_house_style == 9) {
                parcel_tint = (ph < 0.34) ? vec3(1.03, 1.01, 0.96)
                            : ((ph < 0.68) ? vec3(0.98, 0.95, 0.89) : vec3(0.97, 0.91, 0.82));
            } else if (v_house_style == 5) {
                parcel_tint = mix(vec3(0.92, 0.90, 0.86), vec3(1.08, 1.04, 0.96), ph);
            } else if (v_house_style == 3) {
                parcel_tint = mix(vec3(0.90, 0.90, 0.92), vec3(1.12, 1.08, 1.02), ph);
            } else if (v_house_style == 6) {
                parcel_tint = (ph < 0.33) ? vec3(1.06, 1.03, 0.96)
                            : ((ph < 0.66) ? vec3(1.02, 0.94, 0.86) : vec3(0.94, 0.89, 0.84));
            } else {
                parcel_tint = mix(vec3(0.93, 0.92, 0.90), vec3(1.06, 1.03, 0.98), ph);
            }
            col = mix(col, col * parcel_tint, wall_bright * 0.88);
            col *= mix(1.0, 0.89 + 0.22 * micro_g, close_g * wall_bright * 0.55);
            float eave_sh = 1.0 - smoothstep(eave_h - 0.55, eave_h, y_m) * 0.28;
            col *= eave_sh;
        } else {
            float gf_h = (eave_h > 5.8 && arch != 5) ? 3.4 : 0.0;
            int facade = style;
            float bay = u_tile;
            if (v_house_style == 3 || v_house_style == 5) {
                // Rural houses alternate a spare narrow opening with two
                // closely spaced bays. Granaries and barns keep their bake.
                facade = bhash < 0.29 ? 3 : (bhash < 0.62 ? 5 : 1);
                bay *= bhash < 0.35 ? 0.74 : (bhash < 0.72 ? 1.09 : 1.36);
            } else if (v_house_style == 4 || v_house_style == 9) {
                facade = (bhash < 0.31) ? 5 : ((bhash < 0.68) ? 1 : 4);
                bay *= bhash < 0.40 ? 0.82 : 1.23;
            } else if (v_house_style == 6) {
                // Apartment blocks vary between shopfronts, paired balconies
                // and narrow window rhythms without adding geometry per floor.
                facade = bhash < 0.32 ? 2 : (bhash < 0.66 ? 6 : 4);
                bay *= bhash < 0.32 ? 0.86 : (bhash < 0.66 ? 1.06 : 1.28);
                gf_h = 3.5 + 0.8 * bhash;
            }
            vec3 alb;
            if (gf_h > 0.5 && y_m < gf_h) {
                int gf_col = (arch == 4) ? 3 : ((facade == 2 || facade == 6) ? 2 : ((facade == 3 || facade == 5) ? 1 : 0));
                cont_uv = vec2(bay, clamp(1.0 - (y_m / gf_h), 0.01, 0.99));
                sample_atlas_tile(gf_col, 1, cont_uv, alb, map_n, orm);
            } else {
                float up_span = max(2.8, eave_h - gf_h);
                float n_stories = max(1.0, floor(up_span / 3.1 + 0.5));
                float y_frac = clamp((y_m - gf_h) / up_span, 0.0, 1.0);
                cont_uv = vec2(bay, (1.0 - y_frac) * (n_stories * 0.5));
                sample_atlas_tile(facade & 3, (facade < 4) ? 2 : 3, cont_uv, alb, map_n, orm);
            }
            col = alb;
            rough = clamp(orm.g, 0.08, 0.96);
            float wall_bright = smoothstep(0.12, 0.30, dot(alb, vec3(0.3, 0.59, 0.11)));
            col = mix(col, col * building_patina(bhash, style), wall_bright * 0.80);
            // Crisp close-up stucco/brick micro-grain + subtle eaves shadow right beneath roofline!
            col *= mix(1.0, 0.88 + 0.24 * micro_g, close_g * wall_bright * 0.62);
            float eave_sh = 1.0 - smoothstep(eave_h - 0.55, eave_h, y_m) * 0.26;
            col *= eave_sh;

            if (v_house_style != 0 && orm.b <= 0.45) {
                float luma = clamp(dot(alb, vec3(0.30, 0.59, 0.11)) / 0.32, 0.60, 1.42);
                if (v_house_style == 1) {
                    float masonry = 1.0 - smoothstep(2.40, 2.75, y_m);
                    vec3 plaster = mix(vec3(0.67, 0.62, 0.52), vec3(0.34, 0.29, 0.23), masonry);
                    float beam = 1.0 - smoothstep(0.06, 0.15, abs(fract(u_tile * 7.0) - 0.5));
                    float girt = 1.0 - smoothstep(0.05, 0.12, abs(y_m - 3.35));
                    col = mix(plaster, vec3(0.24, 0.075, 0.045),
                              max(beam * smoothstep(3.1, 3.6, y_m), girt) * 0.80) * luma;
                } else if (v_house_style == 2) {
                    vec3 trim = bhash < 0.33 ? vec3(0.16, 0.32, 0.22) :
                               bhash < 0.66 ? vec3(0.17, 0.26, 0.43) : vec3(0.37, 0.12, 0.10);
                    float rail = 1.0 - smoothstep(0.04, 0.09, abs(fract(y_m / 3.12) - 0.34));
                    float shutters = 1.0 - smoothstep(0.04, 0.10, abs(fract(u_tile * 4.0) - 0.28));
                    float above_base = smoothstep(2.5, 3.8, y_m);
                    col = mix(vec3(0.59, 0.54, 0.44), trim, above_base * max(rail * 0.80, shutters * 0.58)) * luma;
                } else if (v_house_style == 3) {
                    vec3 stone = mix(vec3(0.29, 0.28, 0.24), vec3(0.47, 0.42, 0.34), bhash);
                    stone *= stone_courses(geom_n, bhash, y_m, close_g);
                    float timber = smoothstep(eave_h - 0.92, eave_h - 0.51, y_m);
                    float fascia = smoothstep(eave_h - 0.38, eave_h - 0.22, y_m);
                    col = mix(stone, vec3(0.15, 0.092, 0.057), max(timber * 0.52, fascia * 0.77)) * luma;
                } else if (v_house_style == 4 || v_house_style == 7 || v_house_style == 9) {
                    bool coast = v_house_style == 4;
                    bool whitewash = coast || v_house_style == 9;
                    vec3 lime = mix(vec3(0.70, 0.67, 0.60), vec3(0.86, 0.84, 0.75), bhash);
                    vec3 pastel = mix(vec3(0.58, 0.53, 0.43), vec3(0.74, 0.70, 0.62), bhash);
                    vec3 trim = coast ? mix(vec3(0.16, 0.25, 0.30), vec3(0.23, 0.34, 0.23), bhash)
                                      : vec3(0.42, 0.29, 0.20);
                    float skirt = 1.0 - smoothstep(0.25, 0.58, y_m);
                    float sill = (1.0 - smoothstep(0.018, 0.065, abs(fract(y_m / 3.15) - 0.37))) *
                                 smoothstep(2.4, 3.3, y_m);
                    col = mix(whitewash ? lime : pastel, trim, max(skirt * 0.54, sill * 0.34)) * luma;
                    rough = mix(rough, 0.83, 0.55);
                } else if (v_house_style == 6) {
                    vec3 stucco = bhash < 0.32 ? vec3(0.56, 0.44, 0.33) :
                                  (bhash < 0.66 ? vec3(0.69, 0.59, 0.46) : vec3(0.58, 0.39, 0.29));
                    float string_course = 1.0 - smoothstep(0.028, 0.077, abs(fract(y_m / 3.15) - 0.14));
                    float plinth = 1.0 - smoothstep(2.75, 3.25, y_m);
                    col = mix(stucco, vec3(0.40, 0.36, 0.31), max(plinth * 0.56, string_course * 0.32)) * luma;
                } else {
                    vec3 stone = mix(vec3(0.42, 0.31, 0.20), vec3(0.59, 0.48, 0.34), bhash);
                    bool heritage = v_house_style == 5;
                    stone = mix(alb * vec3(1.14, 1.03, 0.86), stone * luma, heritage ? 0.89 : 0.54);
                    col = stone * stone_courses(geom_n, bhash, y_m, close_g * (heritage ? 1.0 : 0.61));
                }
                col *= eave_sh;
            }
        }
        if (!is_parapet) {
            if (orm.b > 0.45 && v_dist < 4000.0) {
                vec2 win_cell = floor(cont_uv * vec2(4.0, 2.0));
                vec2 win_uv = fract(cont_uv * vec2(4.0, 2.0));
                float r_id = hash21(win_cell + vec2(bhash * 71.0, float(style) * 13.0));
                vec2 par = clamp(vec2(dot(view_dir, cross(geom_n, vec3(0.0, 1.0, 0.0))), view_dir.y) * 0.28, vec2(-0.22), vec2(0.22));
                float rcol = floor(fract(r_id * 4.0) * 4.0);
                float rrow = floor(fract(r_id * 16.0) * 4.0);
                vec2 room_uv = (vec2(rcol, rrow) + clamp(win_uv + par, vec2(0.05), vec2(0.95))) * 0.25;
                vec3 room = texture(u_interior_rooms, room_uv).rgb;
                col = room * 0.60 + vec3(0.03, 0.035, 0.045);
                rough = 0.07;
                metal = 0.06;
                map_n = vec3(0.0, 0.0, 1.0);
                emiss += room * vec3(1.65, 1.08, 0.52) * (step(0.42, r_id) * night_t * 1.55);
            } else if (orm.b > 0.45) {
                col *= 0.44;
                rough = 0.12;
                emiss += vec3(1.30, 0.82, 0.38) * (step(0.45, fract(bhash * 17.3)) * night_t * 0.65);
            }
        }
    }

    vec3 nrm = (v_dist < 2200.0 && !is_parapet && (map_n.x != 0.0 || map_n.y != 0.0))
             ? perturb_normal(geom_n, v_world_pos, cont_uv, map_n, is_roof ? 0.96 : 1.02)
             : geom_n;
    // Ultra-crisp < 260m tactile micro-relief normal perturbation on stucco, brick, terracotta & Pyrenean slate!
    if (close_g > 0.02 && rough > 0.25) {
        vec2 mpos = v_world_en * 2.8 + vec2(v_elev_m * 2.3);
        float gx_m = vnoise2(mpos + vec2(0.18, 0.0)) - vnoise2(mpos - vec2(0.18, 0.0));
        float gy_m = vnoise2(mpos + vec2(0.0, 0.18)) - vnoise2(mpos - vec2(0.0, 0.18));
        nrm = normalize(nrm + vec3(gx_m, gy_m * (is_roof ? 0.2 : 0.45), gy_m) * (close_g * 0.22));
    }

    // PRE-BAKED 10-TIME-OF-DAY RAY-TRACED SHADOWS (Local Buildings x 50km Pyrenees Mountains!) + HEMISPHERE SKY AO + BOUNCE GI!
    vec2 mtn_uv = clamp((v_world_en - u_mtn_bounds.xy) * u_mtn_bounds.zw, vec2(0.002), vec2(0.998));
    vec2 mtn_gi = texture(u_mtn_gi, mtn_uv).rg;
    float sun_comb = clamp(v_sun_vis, 0.0, 1.0) * mtn_gi.r;
    sun_comb = min(sun_comb, sample_rt_sun_shadow(v_world_pos, nrm, sdir));
    float ao_comb  = clamp(v_sky_ao, 0.0, 1.0) * mix(0.65, 1.0, mtn_gi.g);
    float baked_sun_vis = mix(0.12, 1.0, sun_comb);
    float baked_sky_ao  = mix(0.36, 1.0, ao_comb);

    float base_contact = is_roof ? 1.0 : mix(0.62, 1.0, smoothstep(0.0, 1.8, max(0.0, y_local)));
    float ao_tot = baked_sky_ao * mix(0.60, 1.0, orm.r) * base_contact;

    float canyon_bounce = (1.0 - ao_comb) * (1.0 - abs(geom_n.y)) * day_t;
    vec3 bounce_gi = vec3(0.30, 0.23, 0.15) * canyon_bounce * 0.62;

    vec3 ldir = (sdir.y >= -0.025) ? sdir : normalize(vec3(-sdir.x, 0.55, -sdir.z));
    vec3 sun_c = (sdir.y >= -0.025)
        // Match the terrain's calibrated daylight response so cities and ortho blend seamlessly.
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.95, 0.86), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.42, day_t)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    vec3 sky_amb = mix(vec3(0.012, 0.018, 0.042), mix(vec3(0.36, 0.42, 0.50), u_haze_cool * 0.86, 0.56), day_t);
    vec3 gnd_amb = mix(vec3(0.005, 0.006, 0.010), vec3(0.28, 0.24, 0.18), day_t);
    vec3 amb_c = mix(gnd_amb, sky_amb, nrm.y * 0.5 + 0.5) * 0.58;

    vec3 V = -view_dir;
    vec3 H = normalize(V + ldir);
    float ndl = max(0.0, dot(nrm, ldir));
    float ndv = max(0.001, dot(nrm, V));
    float ndh = max(0.0, dot(nrm, H));
    float a = max(0.04, rough * rough);
    float a2 = a * a;
    float dn = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * dn * dn + 1e-5);
    float k = (rough + 1.0) * (rough + 1.0) * 0.125;
    float G = (ndv / (ndv * (1.0 - k) + k)) * (max(0.001, ndl) / (max(0.001, ndl) * (1.0 - k) + k));
    vec3 F0 = mix(vec3(0.04), col, metal);
    vec3 F = F0 + (1.0 - F0) * pow(1.0 - max(0.0, dot(H, V)), 5.0);
    vec3 spec = clamp((D * G * F) / (4.0 * ndv * max(0.001, ndl) + 1e-4), vec3(0.0), vec3(4.5));
    vec3 kD = (vec3(1.0) - F) * (1.0 - metal);

    vec3 refl = reflect(view_dir, nrm);
    vec2 ruv = vec2(atan(refl.z, refl.x) * (0.5 / 3.14159265) + 0.5, asin(clamp(refl.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
    vec3 ibl_env = textureLod(u_refl_env, ruv, rough * 5.6).rgb;
    vec3 F_ibl = F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - ndv, 4.0);

    float direct_vis = baked_sun_vis * ndl;
    float wet_f = clamp(u_wx_wetness, 0.0, 1.0);
    if (wet_f > 0.02) {
        float w_surf = wet_f * (is_roof ? 0.85 : 0.45);
        col *= mix(1.0, 0.72, w_surf * 0.75);
        rough = mix(rough, 0.14, w_surf);
        ibl_env = textureLod(u_refl_env, ruv, rough * 5.6).rgb;
        F_ibl = F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - ndv, 4.0);
    }
    vec3 lit = kD * col * (amb_c * ao_tot + bounce_gi + sun_c * direct_vis) +
               sun_c * (spec * direct_vis * 0.45) +
               ibl_env * F_ibl * ((0.64 + wet_f * 0.35) * ao_tot * mix(0.25, 1.0, day_t));
    // 3-Layer (0m Ground, 5m Mid-Canyon, 10m Upper-Canyon) Pre-Baked 2.5D DSM Ray-Traced Volumetric Night Light!
    if (!is_roof && night_t > 0.01 && v_night_light > 0.02) {
        float h_agl = max(0.0, y_local);
        // Reconstruct 0m, 5m, and 10m volumetric light bands + aerial scatter inside the street canyon
        float w_0m  = exp(-h_agl * 0.26);
        float w_5m  = exp(-pow((h_agl - 5.0) / 3.4, 2.0));
        float w_10m = exp(-pow((h_agl - 10.0) / 4.2, 2.0));
        float layer_comb = clamp(0.52 * w_0m + 0.32 * w_5m + 0.20 * w_10m, 0.18, 1.15);
        float nl = pow(clamp(v_night_light, 0.0, 1.0), 1.45) * layer_comb;
        vec3 nl_col = mix(vec3(1.0, 0.54, 0.15), vec3(1.0, 0.84, 0.48), clamp(nl * 1.1, 0.0, 1.0));
        // Direct facade illumination + 3-layer (0m/5m/10m) volumetric street-canyon air bloom!
        float vol_air = pow(clamp(v_night_light, 0.0, 1.0), 1.15) * (0.45 * w_0m + 0.38 * w_5m + 0.25 * w_10m);
        lit += kD * col * nl_col * (nl * night_t * 3.15) + nl_col * (F_ibl * nl * night_t * 0.40);
        emiss += nl_col * (vol_air * night_t * 0.28);
    }

    // EXACT Terrain-Matched 3-Layer Analytic Height Fog (Valley + Tropospheric + Orographic Mountain Peak Mist!)
    float cos_th = max(0.0, dot(view_dir, sdir));
    float sun_vis_f = clamp((sdir.y + 0.08) / 0.24, 0.0, 1.0);
    float dy = v_elev_m - u_cam_alt_m;
    float H_v = 290.0;
    float h_cam_v = max(0.0, u_cam_alt_m - 320.0);
    float d_ov_hv = dy / H_v;
    float int_v = exp(-h_cam_v / H_v) * ((abs(d_ov_hv) < 0.02) ? (1.0 - 0.5 * d_ov_hv) : ((1.0 - exp(-d_ov_hv)) / d_ov_hv));
    float H_a = 2800.0;
    float h_cam_a = max(0.0, u_cam_alt_m);
    float d_ov_ha = dy / H_a;
    float int_a = exp(-h_cam_a / H_a) * ((abs(d_ov_ha) < 0.02) ? (1.0 - 0.5 * d_ov_ha) : ((1.0 - exp(-d_ov_ha)) / d_ov_ha));
    float rho = max(u_haze_density, 0.000007);
    float tau_v = v_dist * (rho * 1.45) * clamp(int_v, 0.0, 1.85);
    float tau_a = v_dist * (rho * 0.92) * clamp(int_a, 0.0, 1.50);
    float peak_band = smoothstep(1150.0, 2150.0, v_elev_m) * smoothstep(850.0, 4800.0, v_dist);
    float tau_p = v_dist * (rho * 1.45) * peak_band;
    float mist = clamp(1.0 - exp(-(tau_v + tau_a + tau_p)), 0.0, 0.90);
    float valley_frac = clamp((tau_v + tau_p * 0.72) / max(0.0001, tau_v + tau_a + tau_p), 0.0, 1.0);
    float rayleigh = 0.75 * (1.0 + cos_th * cos_th);
    float hg_w = (1.0 - 0.3844) / (4.0 * 3.14159 * pow(max(0.04, 1.3844 - 1.24 * cos_th), 1.5));
    float mie = clamp(hg_w * (0.52 + 0.55 * peak_band) * sun_vis_f + pow(1.0 - clamp(abs(view_dir.y) * 2.4, 0.0, 1.0), 2.2) * 0.32 * sun_vis_f, 0.0, 1.55);
    vec3 ray_col = mix(u_haze_cool * (0.62 + 0.22 * rayleigh), mix(u_haze_cool, vec3(0.76, 0.84, 0.92), 0.40), valley_frac * 0.65);
    vec3 insc = mix(ray_col, u_haze_warm * (1.32 + 0.22 * peak_band), clamp(mie * 0.80, 0.0, 0.92));

    frag_color = vec4(mix(lit, insc, mist * 0.90) + emiss * (1.0 - mist * 0.6), 1.0);
}
