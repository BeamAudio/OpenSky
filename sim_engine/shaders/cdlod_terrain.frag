#version 460 core
layout(binding = 0) uniform sampler2DArray u_height_arr;

layout(binding = 1) uniform sampler2DArray u_ortho_arr;   // 256x256 SRGB8_ALPHA8 (linearized by hardware!)
layout(binding = 2) uniform sampler2DArray u_norm_arr;    // 65x65 R=nx, G=nz, B=cavity_ao
layout(binding = 3) uniform sampler2DArray u_surf_arr;    // 65x65 R=forest, G=prebaked sun shadow, B=IGN water, A=PMRF OSM buildings
layout(binding = 4) uniform sampler2DArray u_sat_arr;     // 16 layers x 256x256 real Northern Spain IGN PNOA patterns (hardware mipmaps + repeat!)
layout(binding = 5) uniform sampler2D u_rock_albedo;      // SRGB linearized
layout(binding = 6) uniform sampler2D u_rock_normal;
layout(binding = 7) uniform sampler2D u_cloud_noise;
layout(binding = 8) uniform sampler2D u_micro_detail;     // R=grass, G=sand, B=canopy height, A=leaf transmission
layout(binding = 9) uniform sampler2D u_grass_albedo;     // 1024x1024 CC0 Poly Haven close-up grass albedo (SRGB)
layout(binding = 10) uniform sampler2D u_grass_normal;    // 1024x1024 CC0 Poly Haven close-up grass normal
layout(binding = 11) uniform sampler2D u_gravel_normal;   // 1024x1024 CC0 Poly Haven close-up gravel/dirt normal
layout(binding = 12) uniform sampler2D u_gravel_albedo;   // 1024x1024 CC0 Poly Haven pebbles/soil/asphalt grit (SRGB)
layout(binding = 13) uniform sampler2D u_refl_env;        // Pre-baked 256x128 RGBA16F IBL reflection map + mip roughness chain!
layout(binding = 14) uniform sampler2DShadow u_sun_shadow; // F2/F3 real-time building/landmark/tree/aircraft sun shadow map
layout(binding = 15) uniform sampler2DArray u_water_states;
layout(binding = 16) uniform sampler2DArray u_mat_alb_arr; // F2/F3 lazy 4-biome PBR albedo+POM height (grass/gravel/forest/farm)
layout(binding = 17) uniform sampler2DArray u_mat_nrm_arr; // F2/F3 lazy 4-biome normal.xy + AO.b + rough.a
layout(binding = 18) uniform sampler2DArray u_canopy_biome_arr; // 6 Iberian climate-specific canopy relief+normal+leaf layers

uniform float u_cam_alt_m;
uniform vec3 u_sun_dir;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform float u_cloud_cov;
uniform float u_time;
uniform float u_detail_strength;
uniform vec2 u_wind_en; // Live RegionalAtmosphere local wind (East, North m/s) -> wind-driven water waves & chop!
uniform int u_quality; // F3 High uses baked light + compact material lookups at native resolution.
uniform int u_solver_cloud_shadow; // 1 = post pass owns cloud shadows from the published solver field (F3)
uniform int u_veg_detail; // 0=Minimal, 1=Standard, 2=High, 3=Dense forest detail
uniform int u_season; // 0 winter, 1 spring, 2 summer, 3 autumn; sourced from the regional weather library.
uniform float u_snowline_m; // Season- and weather-specific regional snowline above MSL.
uniform vec4 u_grass_zone;        // EN center, then runway direction (E,N).
uniform vec4 u_grass_zone_bounds; // half length, outer half width, runway half width, grass-surface flag.
uniform vec4 u_wx_env;            // x=ground_wetness01, y=snow_factor01, z=lightning_flash01, w=storm_int01
uniform float u_debug_lod;        // >0 overlays quadtree LOD heatmap, morph zones & patch wireframe grid
uniform int u_sun_shadow_enable = 0;
uniform int u_water_states_enabled = 0;
uniform int u_dgpu_mats_enabled = 0;
uniform int u_canopy_biome_enabled = 0;
uniform vec2 u_anchor_latlon = vec2(42.10, -0.30);
uniform float u_water_rain = 0.0;
uniform mat4 u_sun_shadow_vp;
uniform vec4 u_sun_shadow_bounds = vec4(0.0, 0.0, 540.0, 0.0);

#include "sun_shadow.glsl"

in vec3 v_world_pos;
in vec2 v_world_en;
in vec2 v_child_uv;
in vec2 v_parent_uv;
in float v_page_slice;
in float v_parent_slice;
in float v_morph;
in float v_fade_in;
in float v_elev_m;
in float v_dist;
in float v_node_size;
in float v_canopy_h;
in float v_crown_id;

layout(location = 0) out vec4 frag_color;

float hash21(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
        mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

vec2 rot27(vec2 p) {
    return vec2(p.x * 0.8910 - p.y * 0.4540, p.x * 0.4540 + p.y * 0.8910);
}

vec4 baked_wave(vec2 uv, float time, float bank, float mip) {
    float frame = fract(time / 12.0) * 48.0;
    float i = floor(frame);
    vec4 a = textureLod(u_water_states, vec3(uv, bank * 48.0 + i), mip);
    vec4 b = textureLod(u_water_states, vec3(uv, bank * 48.0 + mod(i + 1.0, 48.0)), mip);
    vec4 s = mix(a, b, fract(frame));
    return vec4((s.rg - vec2(0.5)) * 1.30, s.b, (s.a - 0.5) * 6.0);
}

vec4 directional_wave(vec2 en, float angle, float state, float span, float footprint) {
    vec2 axis = vec2(cos(angle), sin(angle));
    mat2 local_to_world = mat2(axis, vec2(-axis.y, axis.x));
    vec2 uv = transpose(local_to_world) * en / span;
    float mip = max(0.0, log2(max(1.0, footprint * 128.0 / span)));
    float lower = floor(state);
    vec4 a = baked_wave(uv, u_time, lower, mip);
    vec4 b = baked_wave(uv, u_time, min(3.0, lower + 1.0), mip);
    vec4 wave = mix(a, b, fract(state));
    wave.xy = local_to_world * wave.xy;
    return wave;
}

float upwind_relief(vec2 en, float distance_m) {
    // Sample the lower-detail parent so the shelter fades with terrain residency.
    vec2 uv = v_parent_uv - en * (distance_m / max(1.0, 2.0 * v_node_size));
    vec2 margin = min(uv, 1.0 - uv);
    float coverage = smoothstep(0.0, 0.12, min(margin.x, margin.y));
    vec2 tex_uv = (vec2(1.5) + clamp(uv, 0.0, 1.0) * 64.0) / 67.0;
    float ridge = textureLod(u_height_arr, vec3(tex_uv, v_parent_slice), 0.0).r - v_elev_m;
    return smoothstep(4.0, 36.0, ridge) * coverage;
}

// Smooth geographic + elevation + aridity climate classifier for 6 canopy archetypes:
//  0=Atlantic Broadleaf, 1=Montane Pine/Fir, 2=Subalpine Pine, 3=Med Stone Pine/Holm Oak, 4=Dry Maquis, 5=Riparian
void select_canopy_biomes(vec2 en, float elev_m, float canopy_h01, vec3 ortho, vec3 world_n,
                          out int b0, out int b1, out float mix_t) {
    float lat = u_anchor_latlon.x + en.y / 111132.0;
    float lon = u_anchor_latlon.y + en.x / max(52000.0, 111320.0 * cos(radians(lat)));
    float atlantic = clamp(smoothstep(42.55, 43.30, lat) * smoothstep(0.6, -2.2, lon) + smoothstep(-5.2, -8.2, lon), 0.0, 1.0);
    float subalp   = smoothstep(1540.0, 1920.0, elev_m);
    float montane  = smoothstep(820.0, 1260.0, elev_m) * (1.0 - smoothstep(1520.0, 1900.0, elev_m));
    float humid_g  = smoothstep(0.014, 0.048, ortho.g - ortho.r) * smoothstep(0.86, 0.96, world_n.y);
    float rip      = clamp(humid_g * (1.0 - smoothstep(650.0, 1180.0, elev_m)) * (1.0 - atlantic * 0.55), 0.0, 1.0);
    float scrub    = (1.0 - smoothstep(0.08, 0.24, canopy_h01)) * (1.0 - atlantic * 0.70) * (1.0 - montane);

    // Base lowland biome: 0 Atlantic Broadleaf vs 3 Med Umbrella vs 4 Dry Maquis vs 5 Riparian
    int low_b = (atlantic > 0.5) ? 0 : ((scrub > 0.5) ? 4 : 3);
    int high_b = (subalp > 0.5) ? 2 : 1;
    if (rip > 0.45 && elev_m < 950.0) {
        b0 = (atlantic > 0.5) ? 0 : 3;
        b1 = 5;
        mix_t = clamp((rip - 0.45) * 1.8, 0.0, 1.0);
    } else if (montane > 0.05 || subalp > 0.05) {
        b0 = low_b;
        b1 = (subalp > 0.35 && elev_m > 1520.0) ? 2 : 1;
        mix_t = clamp(max(montane, subalp), 0.0, 1.0);
        if (subalp > 0.1 && subalp < 0.9 && elev_m > 1450.0) {
            b0 = 1; b1 = 2; mix_t = subalp;
        }
    } else if (atlantic > 0.15 && atlantic < 0.85) {
        b0 = (scrub > 0.5) ? 4 : 3;
        b1 = 0;
        mix_t = smoothstep(0.15, 0.85, atlantic);
    } else {
        b0 = low_b;
        b1 = (low_b == 3 && scrub > 0.2) ? 4 : low_b;
        mix_t = (b0 == b1) ? 0.0 : clamp((scrub - 0.2) * 2.5, 0.0, 1.0);
    }
}

vec4 sample_biome_canopy(vec2 uv, int b0, int b1, float mix_t) {
    vec4 s0 = texture(u_canopy_biome_arr, vec3(uv, float(b0)));
    if (b0 == b1 || mix_t <= 0.02) return s0;
    vec4 s1 = texture(u_canopy_biome_arr, vec3(uv, float(b1)));
    return mix(s0, s1, mix_t);
}

void sample_canopy_carpet(vec2 en, float dist, vec3 view_dir, float elev_m, float canopy_h01, vec3 ortho, vec3 world_n,
                          out vec2 dome_g, out float dome_h, out float leaf_mask) {
    // View-ray heightfield parallax + 6 climate-specific canopy relief+normal archetypes.
    const float du = 0.011;
    vec2 warp = vec2(sin(en.y * 0.017) * 0.35 + sin(en.x * 0.0073) * 0.22,
                     cos(en.x * 0.019) * 0.35 + cos(en.y * 0.0067) * 0.22);
    float far_t = smoothstep(550.0, 3400.0, dist);
    float par_lim = (u_veg_detail >= 2) ? 4200.0 : 2200.0;
    float par_w = (1.0 - smoothstep(par_lim * 0.55, par_lim, dist));
    vec2 en_p = en;

    if (u_canopy_biome_enabled == 1) {
        int b0, b1; float bt;
        select_canopy_biomes(en, elev_m, canopy_h01, ortho, world_n, b0, b1, bt);
        if (par_w > 0.02) {
            vec2 ray_en = clamp(vec2(view_dir.x, -view_dir.z) / max(abs(view_dir.y), 0.36), vec2(-2.2), vec2(2.2));
            float h0 = texture(u_canopy_biome_arr, vec3(rot27(en + warp * 14.0) * 0.0115, float(b0))).b;
            float par_depth = mix(11.5, 5.0, far_t) * par_w;
            en_p = en - ray_en * ((1.0 - h0) * par_depth);
            if (u_quality >= 1 && dist < 2400.0) {
                float h1 = texture(u_canopy_biome_arr, vec3(rot27(en_p + warp * 14.0) * 0.0115, float(b0))).b;
                en_p = en - ray_en * ((1.0 - 0.5 * (h0 + h1)) * par_depth);
            }
        }
        vec4 c_near = (far_t < 0.99) ? sample_biome_canopy(rot27(en_p + warp * 14.0) * 0.0115, b0, b1, bt) : vec4(0.5);
        const mat2 rot_b = mat2(0.7986, -0.6018, 0.6018, 0.7986);
        vec4 c_far  = (far_t > 0.01) ? sample_biome_canopy((rot_b * (en_p - warp * 18.0)) * vec2(0.0053, 0.0041), b0, b1, bt) : vec4(0.5);
        vec4 c = mix(c_near, c_far, far_t);
        float horizon_damp = 1.0 - smoothstep(3200.0, 12000.0, dist) * 0.45;
        float slope_gain = mix(2.15, 1.35, far_t) * horizon_damp;
        dome_g = (c.rg - vec2(0.5)) * slope_gain;
        dome_h = c.b;
        leaf_mask = c.a;
        return;
    }

    if (par_w > 0.02) {
        vec2 ray_en = clamp(vec2(view_dir.x, -view_dir.z) / max(abs(view_dir.y), 0.36), vec2(-2.2), vec2(2.2));
        float h0 = texture(u_micro_detail, rot27(en + warp * 14.0) * 0.0115).b;
        float par_depth = mix(11.5, 5.0, far_t) * par_w;
        en_p = en - ray_en * ((1.0 - h0) * par_depth);
        if (u_quality >= 1 && dist < 2400.0) {
            float h1 = texture(u_micro_detail, rot27(en_p + warp * 14.0) * 0.0115).b;
            en_p = en - ray_en * ((1.0 - 0.5 * (h0 + h1)) * par_depth);
        }
    }
    float c0 = 0.0, ce = 0.0, cn = 0.0, leaf_acc = 0.0;
    if (far_t < 0.99) {
        vec2 uv_a = rot27(en_p + warp * 14.0) * 0.0115;
        vec2 ba = texture(u_micro_detail, uv_a).ba;
        float ce_a = texture(u_micro_detail, uv_a + rot27(vec2(du, 0.0))).b;
        float cn_a = texture(u_micro_detail, uv_a + rot27(vec2(0.0, du))).b;
        c0 = ba.x; ce = ce_a; cn = cn_a; leaf_acc = ba.y;
    }
    if (far_t > 0.01) {
        const mat2 rot_b = mat2(0.7986, -0.6018, 0.6018, 0.7986);
        vec2 uv_b = (rot_b * (en_p - warp * 18.0)) * vec2(0.0053, 0.0041);
        vec2 bb = texture(u_micro_detail, uv_b).ba;
        float ce_b = texture(u_micro_detail, uv_b + vec2(0.7986, -0.6018) * du).b;
        float cn_b = texture(u_micro_detail, uv_b + vec2(0.6018, 0.7986) * du).b;
        c0 = mix(c0, bb.x, far_t);
        ce = mix(ce, ce_b, far_t);
        cn = mix(cn, cn_b, far_t);
        leaf_acc = mix(leaf_acc, bb.y, far_t);
    }
    float horizon_damp = 1.0 - smoothstep(3200.0, 12000.0, dist) * 0.45;
    float slope_gain = mix(4.6, 2.9, far_t) * horizon_damp;
    dome_g = vec2(c0 - ce, cn - c0) * slope_gain;
    dome_h = c0;
    leaf_mask = leaf_acc;
}

// iGPU-tuned interlocking crown volume + smooth 2-tap LiDAR canopy normal perturbation.
// Uses the real PNOA orthophoto + climate canopy array (6 biomes, 2-3 taps max!).
void apply_canopy_volume(inout vec3 albedo, inout vec3 normal, float strength, float canopy_h01,
                         vec2 aux_uv_c, float page_slice, vec2 aux_uv_p, float parent_slice, float tex_morph,
                         vec3 view_dir, vec3 sun_dir, vec3 ortho) {
    vec2 canopy_dx = dFdx(v_world_en);
    vec2 canopy_dy = dFdy(v_world_en);
    if (strength <= 0.01) return;
    vec3 crown_n = normal;
    // 1. Smooth 2-tap forward-difference LiDAR canopy gradient (blended smoothly across parent/child transitions)
    float lidar_range = (u_veg_detail >= 3) ? 4500.0 : (u_veg_detail == 2 ? 1800.0 : (u_veg_detail == 1 ? 950.0 : 0.0));
    if (v_dist < lidar_range) {
        float near_grad = 1.0 - smoothstep(lidar_range * 0.45, lidar_range, v_dist);
        float step_u = 1.0 / 129.0;
        float tex_m = max(v_node_size / 128.0, 2.5);
        float gx = 0.0;
        float gn = 0.0;
        if (tex_morph <= 0.01) {
            float h_e = textureLod(u_surf_arr, vec3(min(aux_uv_c.x + step_u, 0.996), aux_uv_c.y, page_slice), 0.0).r;
            float h_n = textureLod(u_surf_arr, vec3(aux_uv_c.x, min(aux_uv_c.y + step_u, 0.996), page_slice), 0.0).r;
            gx = (h_e - canopy_h01) * 14.0 / tex_m;
            gn = (h_n - canopy_h01) * 14.0 / tex_m;
        } else if (tex_morph >= 0.99) {
            float h_e = textureLod(u_surf_arr, vec3(min(aux_uv_p.x + step_u, 0.996), aux_uv_p.y, parent_slice), 0.0).r;
            float h_n = textureLod(u_surf_arr, vec3(aux_uv_p.x, min(aux_uv_p.y + step_u, 0.996), parent_slice), 0.0).r;
            gx = (h_e - canopy_h01) * 14.0 / (tex_m * 2.0);
            gn = (h_n - canopy_h01) * 14.0 / (tex_m * 2.0);
        } else {
            float h_ec = textureLod(u_surf_arr, vec3(min(aux_uv_c.x + step_u, 0.996), aux_uv_c.y, page_slice), 0.0).r;
            float h_nc = textureLod(u_surf_arr, vec3(aux_uv_c.x, min(aux_uv_c.y + step_u, 0.996), page_slice), 0.0).r;
            float h_ep = textureLod(u_surf_arr, vec3(min(aux_uv_p.x + step_u, 0.996), aux_uv_p.y, parent_slice), 0.0).r;
            float h_np = textureLod(u_surf_arr, vec3(aux_uv_p.x, min(aux_uv_p.y + step_u, 0.996), parent_slice), 0.0).r;
            gx = mix((h_ec - canopy_h01) * 14.0 / tex_m, (h_ep - canopy_h01) * 14.0 / (tex_m * 2.0), tex_morph);
            gn = mix((h_nc - canopy_h01) * 14.0 / tex_m, (h_np - canopy_h01) * 14.0 / (tex_m * 2.0), tex_morph);
        }
        vec3 lidar_n = normalize(vec3(-gx, 1.0, gn));
        crown_n = normalize(mix(normal, lidar_n, strength * near_grad * 0.72));
    }

    // 2. Near-field parallax foliage (< crown_par_range) crossfading into unified dense canopy carpet (.. 18 km) across all tiers.
    vec2 dome_g = vec2(0.0);
    float dome_h = 0.5;
    float leaf_mask = 0.5;
    float horizon_range = clamp(sqrt(max(u_cam_alt_m, 100.0) * 12756274.0), 80000.0, 180000.0);
    float dist_fade = 1.0 - smoothstep(2400.0, horizon_range, v_dist);
    float crown_par_range = (u_veg_detail >= 3) ? 950.0 : (u_veg_detail == 2 ? 780.0 : (u_veg_detail == 1 ? 650.0 : 0.0));
    float carpet_w = 0.0;
    if (v_dist < crown_par_range) {
        vec2 uv_near = rot27(v_world_en) * 0.024;
        vec4 m_near = texture(u_micro_detail, uv_near);
        vec2 ray = rot27(vec2(view_dir.x, -view_dir.z)) / max(abs(view_dir.y), 0.42);
        vec2 crown_p = texture(u_micro_detail, uv_near - ray * (0.016 * m_near.b)).ba;
        if (u_canopy_biome_enabled == 1) {
            int nb0, nb1; float nbt;
            select_canopy_biomes(v_world_en, v_elev_m, canopy_h01, ortho, crown_n, nb0, nb1, nbt);
            vec4 b_near = sample_biome_canopy(uv_near, nb0, nb1, nbt);
            vec4 b_par = sample_biome_canopy(uv_near - ray * (0.016 * b_near.b), nb0, nb1, nbt);
            float close_leaf = 1.0 - smoothstep(140.0, 900.0, v_dist);
            dome_g = (b_near.rg - vec2(0.5)) * (2.6 + 0.7 * close_leaf);
            dome_h = mix(b_near.b, b_par.b, 0.72);
            leaf_mask = b_par.a;
        } else {
            float close_leaf = 1.0 - smoothstep(140.0, 900.0, v_dist);
            dome_g = (m_near.rg - vec2(0.5)) * (1.55 + 0.45 * close_leaf);
            dome_h = mix(m_near.b, crown_p.x, 0.72);
            leaf_mask = crown_p.y;
        }
        // Ground-sight volumetric foliage shading (active out to 540 m across entire airfields!):
        // Uses 3D triplanar multi-shell leaf-cluster parallax + deep bough shadow cavities +
        // shaded vertical bark/trunk understory (NEVER brown dead-leaf grass_albedo.jpg!).
        float ground_foliage = (1.0 - smoothstep(160.0, 540.0, v_dist)) * strength;
        if (ground_foliage > 0.02) {
            float close_f = 1.0 - smoothstep(40.0, 260.0, v_dist);
            float side_w = smoothstep(0.05, 0.38, 1.0 - crown_n.y);
            // Triplanar projection along steep deformed tree walls eliminates top-down ortho stretch!
            vec2 top_p = rot27(v_world_en);
            vec2 side_p = vec2(v_world_en.x * 0.74 + v_world_en.y * 0.67, v_elev_m + v_canopy_h);
            vec2 proj_p = mix(top_p, side_p, side_w);
            vec2 par_dir = mix(rot27(vec2(view_dir.x, -view_dir.z)),
                               vec2(view_dir.x * 0.74 - view_dir.z * 0.67, view_dir.y), side_w);

            // 2-shell parallax-occluded leafy bough clusters (~2m boughs + ~0.6m leaf tufts)
            vec4 bough0 = texture(u_micro_detail, proj_p * 0.14);
            vec2 p_shell1 = proj_p - par_dir * ((1.0 - bough0.b) * (0.55 * (0.45 + 0.55 * close_f)));
            vec4 bough1 = texture(u_micro_detail, p_shell1 * 0.42 + vec2(0.17, 0.43));
            vec4 twig   = texture(u_micro_detail, rot27(p_shell1) * 1.65);

            // Distinct rounded leafy bough height & crisp shadow gaps between clusters
            float cluster_h = clamp(bough0.b * 0.48 + bough1.b * 0.36 + twig.b * 0.16, 0.0, 1.0);
            float cavity_ao = mix(0.56, 1.20, smoothstep(0.18, 0.82, cluster_h));
            // Per-bough 3D normal perturbation so sunlit bough faces pop vividly from dark foliage recesses!
            vec2 bough_n = (bough0.rg - 0.5) * 1.45 + (bough1.rg - 0.5) * 1.85 + (twig.rg - 0.5) * (1.25 * close_f);
            dome_g += bough_n * (ground_foliage * (1.0 + 0.55 * side_w));

            // Per-crown natural Northern Spain species tint (pine / olive oak / sunlit poplar) anchored to PNOA
            vec3 sp_tint = mix(vec3(0.82, 0.94, 0.88), vec3(1.16, 1.12, 0.82), v_crown_id);
            float sunlit_tip = smoothstep(0.55, 0.92, cluster_h) * clamp(dot(crown_n, sun_dir) * 0.6 + 0.4, 0.0, 1.0);
            vec3 leafy_col = albedo * sp_tint * cavity_ao * mix(vec3(0.88, 0.94, 0.96), vec3(1.12, 1.16, 0.88), sunlit_tip);

            // Shaded under-canopy skirt + dark vertical tree-trunk / woody stem bands on bottom 2.2 m!
            float skirt = (1.0 - smoothstep(0.35, 2.35, v_canopy_h)) * smoothstep(0.08, 0.45, v_canopy_h) * (0.35 + 0.65 * side_w);
            float trunk_wave = smoothstep(0.68, 0.90, vnoise(vec2((v_world_en.x + v_world_en.y) * 0.85, (v_elev_m + v_canopy_h) * 0.12)));
            vec3 understory = mix(leafy_col * 0.48, vec3(0.068, 0.050, 0.034), trunk_wave * 0.78);
            leafy_col = mix(leafy_col, understory, skirt * (0.65 + 0.30 * close_f));

            // Subtle fine leaf grain at close walkaround range (<90m)
            float fine_leaf = (1.0 - smoothstep(20.0, 95.0, v_dist)) * strength;
            if (fine_leaf > 0.02) {
                float leaf_speck = vnoise(p_shell1 * 6.5);
                leafy_col *= mix(1.0, 0.78 + 0.44 * leaf_speck, fine_leaf * 0.65);
            }
            albedo = mix(albedo, leafy_col, ground_foliage * 0.94);
        }
        carpet_w = smoothstep(crown_par_range * 0.48, crown_par_range * 0.96, v_dist);
        if (carpet_w > 0.01) {
            vec2 cg; float ch, cl;
            sample_canopy_carpet(v_world_en, v_dist, view_dir, v_elev_m, canopy_h01, ortho, crown_n, cg, ch, cl);
            dome_g = mix(dome_g, cg, carpet_w);
            dome_h = mix(dome_h, ch, carpet_w);
            leaf_mask = mix(leaf_mask, cl, carpet_w);
        }
    } else if (v_dist < 18000.0) {
        sample_canopy_carpet(v_world_en, v_dist, view_dir, v_elev_m, canopy_h01, ortho, crown_n, dome_g, dome_h, leaf_mask);
        carpet_w = 1.0;
    } else if (v_dist < horizon_range) {
        // Horizon HLOD: a mip-filtered canopy relief field gives forested slopes
        // a soft 3D mass at pixel scale while retaining the photographed PNOA hue.
        float screen_world = max(length(canopy_dx), length(canopy_dy)) * 0.0015;
        float macro_lod = clamp(log2(max(1.0, screen_world * float(textureSize(u_micro_detail, 0).x))),
                                0.0, float(textureQueryLevels(u_micro_detail) - 1));
        vec4 macro_canopy = textureLod(u_micro_detail, v_world_en * 0.0015, macro_lod);
        dome_g = (macro_canopy.rg - vec2(0.5)) * 0.58;
        dome_h = macro_canopy.b;
        leaf_mask = macro_canopy.a;
    }
    float far_soft_w = smoothstep(3200.0, 12000.0, v_dist);
    float dome_soft = mix(mix(1.0, 0.56, smoothstep(700.0, 2400.0, v_dist)),
                          mix(1.0, 0.52, far_soft_w), carpet_w);
    crown_n = normalize(crown_n + vec3(dome_g.x, 0.0, dome_g.y) * (strength * 0.84 * dist_fade * dome_soft));
    normal = crown_n;

    // Soft canopy-skirt terrain blending + directional sunlit crown tops + deep inter-crown crevice pockets
    float crown_edge = smoothstep(0.05, 0.24, canopy_h01);
    float sun_crown = clamp(dot(crown_n, sun_dir) * 0.58 + 0.42, 0.16, 1.22);
    float par_ao = mix(0.74, 1.18, smoothstep(0.16, 0.86, dome_h) * (0.50 + 0.50 * crown_edge));
    float carpet_ao = mix(mix(0.68, 1.22, smoothstep(0.18, 0.86, dome_h) * (0.55 + 0.45 * crown_edge)),
                          mix(0.82, 1.12, smoothstep(0.18, 0.86, dome_h)), far_soft_w * 0.65);
    float under_ao = mix(par_ao, carpet_ao, carpet_w);
    float leaf_grain = clamp((leaf_mask - dome_h * 0.65) * 0.36, -0.14, 0.14);
    float backlight = max(dot(view_dir, sun_dir), 0.0) * smoothstep(0.0, 0.42, sun_dir.y);
    float det_cap = mix(mix(0.24, 0.16, smoothstep(700.0, 2200.0, v_dist)),
                        mix(0.22, 0.13, far_soft_w), carpet_w);
    float detail = clamp((under_ao * (0.88 + 0.26 * sun_crown) - 1.0) +
                         leaf_grain * (0.24 * (1.0 - far_soft_w * 0.55)) +
                         leaf_mask * backlight * 0.10, -det_cap, det_cap);
    albedo *= (1.0 + detail * strength * dist_fade);
}

// At eye level the ortho has no resolved blades or grit. Reuse the existing
// material atlas at a real surface scale, keeping the ortho's local color.
float airport_turf_mask() {
    if (u_grass_zone_bounds.x <= 0.0) return 0.0;
    vec2 axis = normalize(u_grass_zone.zw);
    vec2 delta = v_world_en - u_grass_zone.xy;
    float along = abs(dot(delta, axis));
    float across = abs(delta.x * axis.y - delta.y * axis.x);
    float along_mask = 1.0 - smoothstep(u_grass_zone_bounds.x - 8.0,
                                        u_grass_zone_bounds.x + 22.0, along);
    float across_mask = 1.0 - smoothstep(u_grass_zone_bounds.y - 14.0,
                                         u_grass_zone_bounds.y + 12.0, across);
    float runway_clear = mix(smoothstep(u_grass_zone_bounds.z + 8.0,
                                        u_grass_zone_bounds.z + 25.0, across),
                             1.0, u_grass_zone_bounds.w);
    return along_mask * across_mask * runway_clear;
}

void ground_relief(inout vec3 albedo, inout vec3 normal, float vegetation, float water, vec3 view_dir) {
    float airport_turf = airport_turf_mask();
    float natural_veg = smoothstep(.08, .32, vegetation);
    float grass_cover = max(natural_veg, airport_turf);
    float agl_here = max(0.0, u_cam_alt_m - v_elev_m);
    // Compute exact grass-runway strip coordinates when near a grass airfield (e.g. Castejon ES-0205)
    float grass_rwy = 0.0;
    float rwy_across = 999.0;
    float rwy_along = 999.0;
    if (u_grass_zone_bounds.x > 0.0 && u_grass_zone_bounds.w > 0.5) {
        vec2 axis = normalize(u_grass_zone.zw);
        vec2 delta = v_world_en - u_grass_zone.xy;
        rwy_along = abs(dot(delta, axis));
        rwy_across = abs(delta.x * axis.y - delta.y * axis.x);
        float al_m = 1.0 - smoothstep(u_grass_zone_bounds.x - 6.0, u_grass_zone_bounds.x + 12.0, rwy_along);
        float ac_m = 1.0 - smoothstep(u_grass_zone_bounds.z - 2.0, u_grass_zone_bounds.z + 3.5, rwy_across);
        grass_rwy = al_m * ac_m;
    }
    float near_ground = (1.0 - smoothstep(48.0, mix(195.0, 280.0, grass_rwy), v_dist)) *
                        (1.0 - smoothstep(12.0, mix(38.0, 68.0, grass_rwy), agl_here)) *
                        smoothstep(.52, .90, normal.y) * (1.0 - smoothstep(.08, .25, water));
    if (near_ground <= .01) return;

    // Eye-level walkaround & taxi zone (<115m, <28m AGL): crisp parallax grass tufts, mowed runway stripes,
    // worn main-gear tyre tracks, and velvety grazing grass sheen (0 KB extra VRAM, zero 3D grass cost!).
    float eye_w = (1.0 - smoothstep(18.0, 115.0, v_dist)) * (1.0 - smoothstep(5.0, 28.0, agl_here));
    float grass_w = smoothstep(.12, .42, max(grass_cover, grass_rwy));

    // Subtle 1-step blade-height parallax on close grass gives real velocity & depth cues during taxi/takeoff!
    vec2 par_en = v_world_en;
    if (grass_w > .5 && eye_w > .05) {
        float h_g = texture(u_micro_detail, v_world_en * 0.48).b;
        vec2 ray_en = vec2(view_dir.x, -view_dir.z) / max(abs(view_dir.y), 0.35);
        par_en -= clamp(ray_en, vec2(-2.2), vec2(2.2)) * ((1.0 - h_g) * 0.085 * eye_w);
    }
    vec2 uv_macro = rot27(par_en) * (grass_w > .5 ? 1.15 : .42);
    vec2 uv_micro = par_en * (grass_w > .5 ? 3.25 : 2.15);
    float break_tile = textureLod(u_cloud_noise, par_en * .018, 0.0).r;

    vec3 mat_col;
    vec3 mat_nrm;
    float ref_luma;
    if (grass_w > .5) {
        vec3 g0 = texture(u_grass_albedo, uv_macro).rgb;
        vec3 g1 = texture(u_grass_albedo, uv_micro).rgb;
        vec3 n0 = texture(u_grass_normal, uv_macro).rgb * 2.0 - 1.0;
        vec3 n1 = texture(u_grass_normal, uv_micro).rgb * 2.0 - 1.0;
        float mb = mix(.45, .75, break_tile);
        mat_col = mix(g0, g1, mb);
        mat_nrm = normalize(mix(n0, n1, .65));
        ref_luma = .244;
    } else {
        vec3 r0 = texture(u_gravel_albedo, uv_macro * .85).rgb;
        vec3 r1 = texture(u_gravel_albedo, uv_micro * .95).rgb;
        vec3 n0 = texture(u_gravel_normal, uv_macro * .85).rgb * 2.0 - 1.0;
        vec3 n1 = texture(u_gravel_normal, uv_micro * .95).rgb * 2.0 - 1.0;
        float mb = mix(.40, .70, break_tile);
        mat_col = mix(r0, r1, mb);
        mat_nrm = normalize(mix(n0, n1, .65));
        ref_luma = .145;
    }

    float src_luma = max(.015, dot(mat_col, vec3(.2126, .7152, .0722)));
    float lo_c = mix(.92, grass_w > .5 ? .84 : .64, eye_w);
    float hi_c = mix(1.08, grass_w > .5 ? 1.16 : 1.36, eye_w);
    float luma_scale = (grass_w > .5) ? (1.0 + (src_luma / ref_luma - 1.0) * 0.42) : (src_luma / ref_luma);
    float detail_gain = clamp(luma_scale, lo_c, hi_c);
    // Crisp high-frequency grass-blade grain + velvety grazing sheen on close turf (no dark Worley patches!)
    float blade_sheen = 0.0;
    if (grass_w > .5 && eye_w > .04) {
        float tuft = texture(u_micro_detail, par_en * 0.48).b;
        float blade = vnoise(par_en * 6.8);
        float fine_b = vnoise(rot27(par_en) * 16.0);
        detail_gain *= mix(1.0, (0.90 + 0.13 * blade + 0.08 * fine_b + 0.06 * (tuft - 0.5)), eye_w * 0.72);
        float graz = pow(1.0 - clamp(dot(normal, -view_dir), 0.0, 1.0), 2.8);
        blade_sheen = graz * eye_w * (0.10 + 0.08 * tuft);
    }
    vec3 pasture_tint = (grass_w > .5)
        ? mix(vec3(0.93, 1.01, 0.92), vec3(1.01, 1.03, 0.92), break_tile)
        : clamp(mat_col / vec3(src_luma), vec3(.84), vec3(1.18));
    vec3 textured_albedo = albedo * detail_gain * mix(vec3(1.0), pasture_tint, eye_w * (grass_w > .5 ? .36 : .55));

    // Grass-runway visual landmarks: mowed 4.2m strips + worn C172 dual main-gear wheel ruts (+-1.35m)
    if (grass_rwy > 0.02) {
        float mow_band = 0.5 + 0.5 * sin(rwy_across * (3.14159265 / 4.2));
        float mow_gain = mix(0.92, 1.09, smoothstep(0.15, 0.85, mow_band));
        float rut_l = exp(-pow((rwy_across - 1.35) / 0.72, 2.0));
        float rut_c = exp(-pow(rwy_across / 0.55, 2.0)) * 0.45;
        float wear_noise = 0.65 + 0.35 * textureLod(u_cloud_noise, par_en * 0.035, 0.0).r;
        float rut_w = clamp((rut_l + rut_c) * wear_noise, 0.0, 1.0) * grass_rwy;
        // Touchdown zone wear slightly stronger near both ends
        float td_zone = smoothstep(u_grass_zone_bounds.x * 0.45, u_grass_zone_bounds.x * 0.88, rwy_along);
        rut_w = clamp(rut_w * (0.72 + 0.42 * td_zone), 0.0, 0.85);
        vec3 soil_rut = textured_albedo * vec3(1.16, 1.00, 0.76) * 0.86;
        textured_albedo = mix(textured_albedo * mow_gain, soil_rut, rut_w * 0.68);
        // Subtle crisp darker mowed border transition along grass runway edges
        float edge_cut = exp(-pow((rwy_across - u_grass_zone_bounds.z) / 1.2, 2.0)) * grass_rwy;
        textured_albedo *= (1.0 - edge_cut * 0.14);
    }
    textured_albedo += textured_albedo * vec3(0.32, 0.40, 0.18) * blade_sheen;
    albedo = mix(albedo, textured_albedo, near_ground);
    float nrm_strength = mix(.20, grass_w > .5 ? .50 : .78, eye_w);
    normal = normalize(normal + vec3(mat_nrm.x, 0.0, mat_nrm.y) * (near_ground * nrm_strength));
}

// Analytic sub-meter capillary wind-ripple normals (< 750 m, zero texture fetches, smooth fade beyond!)
vec2 capillary_wave_n(vec2 en, float dist, float t) {
    float fade = 1.0 - smoothstep(90.0, 740.0, dist);
    if (fade <= 0.01) return vec2(0.0);
    float a = dot(en, vec2(3.7, 2.1)) + t * 2.9;
    float b = dot(en, vec2(-2.9, 4.4)) - t * 3.4;
    float c = dot(en, vec2(7.3, -6.1)) + t * 4.8;
    vec2 g = vec2(3.7, 2.1) * cos(a) * 0.045
           + vec2(-2.9, 4.4) * cos(b) * 0.032
           + vec2(7.3, -6.1) * cos(c) * 0.016;
    return g * fade;
}

// Shared seasonal vegetation & snowpack transform across F1, F2, and F3 (post forest-floor mix!).
void apply_seasonal_terrain(inout vec3 col, float meadow_w, float farm_w, float forest_w, float water_m,
                            float n_macro, float n_meso, float n_fine, float slope, float ridge_cv,
                            vec3 world_n, vec3 sdir, float detail_r, out float out_snow) {
    float dry = 1.0 - water_m;
    float luma = max(0.015, dot(col, vec3(0.2126, 0.7152, 0.0722)));
    float north_aspect = smoothstep(-0.30, 0.60, world_n.z);
    float sun_aspect = clamp(dot(world_n, sdir), -0.35, 0.85);

    if (u_season == 0) {
        // Winter: dormant golden-buff pastures, bare winter deciduous woodland floor/crowns + evergreen pines
        vec3 dorm_meadow = mix(vec3(luma) * vec3(1.06, 0.96, 0.78), col * vec3(0.92, 0.88, 0.76), 0.36);
        col = mix(col, dorm_meadow, clamp((meadow_w * 0.74 + farm_w * 0.35) * dry, 0.0, 0.85));
        if (forest_w > 0.01) {
            float conifer_zone = smoothstep(1050.0, 1650.0, v_elev_m) * 0.55 + smoothstep(0.45, 0.82, n_macro) * 0.45;
            vec3 bare_wood = mix(vec3(0.11, 0.09, 0.07), vec3(0.17, 0.14, 0.11), n_meso) * (0.72 + 0.52 * n_fine);
            vec3 winter_forest = mix(bare_wood, col * vec3(0.84, 0.90, 0.95), clamp(conifer_zone, 0.18, 0.88));
            col = mix(col, winter_forest, forest_w * dry * 0.82);
        }
    } else if (u_season == 1) {
        // Spring: fresh lush emerald valleys & vivid bright leaf-bud shoot flush
        vec3 spring_m = mix(col * vec3(0.95, 1.16, 0.74), vec3(dot(col, vec3(0.2126, 0.7152, 0.0722))) * vec3(0.86, 1.32, 0.54), 0.28);
        col = mix(col, spring_m, clamp((meadow_w * 0.68 + farm_w * 0.28 + forest_w * 0.42) * dry, 0.0, 0.82));
    } else if (u_season == 2) {
        vec3 sum_m = col * vec3(1.045, 0.99, 0.86);
        col = mix(col, sum_m, clamp((meadow_w * 0.32 + farm_w * 0.18) * dry, 0.0, 0.50));
    } else {
        // Autumn: golden cured meadows & striking Pyrenean beech/oak amber-copper mixed with evergreen pine!
        vec3 aut_m = col * vec3(1.14, 0.90, 0.64);
        col = mix(col, aut_m, clamp((meadow_w * 0.64 + farm_w * 0.38) * dry, 0.0, 0.78));
        if (forest_w > 0.01) {
            float dec_patch = smoothstep(0.28, 0.74, n_macro * 0.62 + n_meso * 0.38);
            vec3 aut_pal = mix(vec3(0.98, 0.72, 0.20), vec3(0.82, 0.32, 0.14), smoothstep(0.35, 0.85, n_meso));
            vec3 aut_canopy = mix(col * vec3(0.94, 0.94, 0.84), aut_pal * (luma * 1.42), dec_patch * 0.82);
            col = mix(col, aut_canopy, forest_w * dry * 0.82);
        }
    }

    // Physically drifted alpine & valley snowpack: aspect-modulated, scoured ridges, gullies & crystal micro-detail
    float season_melt_bias = (u_season == 1) ? -sun_aspect * 240.0 : ((u_season == 0) ? 140.0 : 0.0);
    float snow_strata = (n_meso - 0.5) * 230.0 + (n_fine - 0.5) * 110.0;
    float snow_h = v_elev_m + north_aspect * 220.0 + season_melt_bias + (n_macro - 0.35) * 260.0 +
                   snow_strata - ridge_cv * 250.0;
    float snow_cov = smoothstep(u_snowline_m - 260.0, u_snowline_m + 140.0, snow_h) *
                     (1.0 - smoothstep(0.09, 0.22, slope)) * dry;
    // Cold winter hoarfrost / light frost dust on shaded pastures well below peak snowline
    float valley_frost = (u_season == 0)
        ? smoothstep(u_snowline_m - 680.0, u_snowline_m - 190.0, v_elev_m + north_aspect * 210.0) *
          (1.0 - smoothstep(0.08, 0.22, slope)) * smoothstep(0.38, 0.78, n_meso) * 0.38 * dry
        : 0.0;
    out_snow = clamp(max(snow_cov, valley_frost), 0.0, 1.0);
    if (out_snow > 0.01) {
        vec3 alpine_r = vec3(0.16, 0.17, 0.19) * (0.76 + 0.48 * detail_r);
        float crystal = clamp(0.86 + (n_fine - 0.5) * 0.28 + (detail_r - 1.0) * 0.24, 0.72, 1.22);
        vec3 s_col = vec3(0.86, 0.91, 0.97) * crystal;
        col = mix(mix(col, alpine_r, smoothstep(0.08, 0.21, slope) * snow_cov * 0.68), s_col, out_snow * 0.92);
    }
}

// Shared water-channel, river, and sea-cove mask across F1-F3 (stops inland meadow/slope puddles while sealing sea reefs)
float terrain_water_raw(vec3 ortho, float ortho_water, vec4 surf, vec3 world_n, float elev_m, out float dry_aqua_w) {
    float o_luma = dot(ortho, vec3(0.2126, 0.7152, 0.0722));
    bool dry_sand = (elev_m <= 0.20)
        ? (ortho.r - ortho.g > 0.042 && ortho.r - ortho.b > 0.12 && o_luma > 0.22)
        : (ortho.r > ortho.b + 0.032 && o_luma > 0.18);
    bool veg_green = (elev_m <= 0.20)
        ? (ortho.g > ortho.r + 0.032 && ortho.g > ortho.b + 0.062 && o_luma > 0.16)
        : (ortho.g > ortho.r + 0.009 && ortho.g > ortho.b + 0.015);
    bool dry_sand_or_veg = dry_sand || veg_green;
    float inland_w = smoothstep(0.5, 2.5, elev_m);
    float slope_gate = mix(smoothstep(0.78, 0.91, world_n.y), smoothstep(0.89, 0.96, world_n.y), inland_w);
    float forest_suppress = mix(1.0, 1.0 - smoothstep(0.08, 0.24, surf.r), inland_w);
    float coarse_spill = mix(1.0, smoothstep(0.62, 0.86, surf.b), inland_w * (1.0 - smoothstep(0.014, 0.042, ortho.b - ortho.r)));
    float surf_b_eff = surf.b * slope_gate * forest_suppress * coarse_spill *
                       mix(1.0, 0.12, float(dry_sand_or_veg) * (1.0 - smoothstep(0.84, 0.95, surf.b)));
    float aqua_hint = (elev_m <= 0.18)
        ? (dry_sand_or_veg ? 0.0 : smoothstep(0.70, 0.90, ortho.b / max(0.015, ortho.r)))
        : (smoothstep(0.014, 0.052, ortho.b - ortho.r) * (1.0 - smoothstep(0.018, 0.055, ortho.g - ortho.b)));
    dry_aqua_w = aqua_hint * slope_gate;
    float sea_reef_cue = dry_sand_or_veg ? 0.0 : ((elev_m <= 0.12 || o_luma < 0.26) ? 1.0 : aqua_hint);
    // Offshore DEM noise lifts dark reefs to ~0.5-2 m; keep dark, non-vegetated sea pixels as water there too.
    float dark_sea = (!dry_sand_or_veg && o_luma < 0.14 && ortho.b >= ortho.r * 0.95) ? 1.0 - smoothstep(1.9, 3.0, elev_m) : 0.0;
    float sea_cove = max(1.0 - smoothstep(0.02, 0.18, elev_m), dark_sea) * smoothstep(0.92, 0.985, world_n.y) *
                     (1.0 - smoothstep(0.24, 0.42, surf.r)) * (1.0 - smoothstep(0.05, 0.25, surf.a)) *
                     sea_reef_cue;
    float ortho_w_eff = (dry_sand_or_veg ? ortho_water * 0.14 : ortho_water) *
                        mix(1.0, forest_suppress * coarse_spill, inland_w * (1.0 - smoothstep(0.84, 0.95, ortho_water)));
    return max(max(surf_b_eff, ortho_w_eff * slope_gate * 0.96),
               max(smoothstep(0.06, 0.26, surf.b) * forest_suppress * aqua_hint * slope_gate * 0.95,
                   sea_cove * 0.90));
}

void main() {
    float n_macro = 0.5;
    float n_meso = 0.5;
    bool need_morph_noise = (v_morph > 0.001 && v_morph < 0.999) || (v_fade_in < 0.999);
    if (need_morph_noise || v_elev_m >= u_snowline_m - 680.0 || v_dist < 1800.0 ||
        u_season == 0 || u_season == 3 || u_quality >= 2) {
        n_macro = textureLod(u_cloud_noise, v_world_en * 0.00018 + vec2(0.17, 0.43), 0.0).r;
        n_meso  = textureLod(u_cloud_noise, v_world_en * 0.00095 + vec2(n_macro * 0.15, -n_macro * 0.12), 0.0).r;
    }

    // 1. Organic Noise-Modulated Stochastic CDLOD Parent <-> Child Dissolve (ZERO boxy or jaggy tile inclusions!)
    // New high-res tiles flow naturally across ridges & fields via Perlin-modulated smoothstep!
    float org_n = (n_macro * 0.58 + n_meso * 0.42 - 0.50);
    // Keep both endpoints exact and let the entire fade contribute to the blend.
    float arrival_blend = v_fade_in + org_n * v_fade_in * (1.0 - v_fade_in) * 0.65;
    float morph_soft    = smoothstep(0.0, 1.0, clamp(v_morph * 1.24 + org_n * 0.24 - 0.12, 0.0, 1.0));
    float tex_morph     = need_morph_noise ? clamp(max(morph_soft, 1.0 - arrival_blend), 0.0, 1.0) : v_morph;

    vec2 ortho_c_uv = (vec2(0.5) + v_child_uv * 511.0) / 512.0;
    vec2 ortho_p_uv = (vec2(0.5) + v_parent_uv * 511.0) / 512.0;
    vec2 aux_c_uv   = (vec2(0.5) + v_child_uv * 128.0) / 129.0;
    vec2 aux_p_uv   = (vec2(0.5) + v_parent_uv * 128.0) / 129.0;

    vec2 ortho_c_dx = dFdx(ortho_c_uv), ortho_c_dy = dFdy(ortho_c_uv);
    vec2 ortho_p_dx = dFdx(ortho_p_uv), ortho_p_dy = dFdy(ortho_p_uv);
    vec4 ortho_rgba;
    vec4 nao_v;
    vec4 surf;
    if (tex_morph <= 0.001) {
        ortho_rgba = textureGrad(u_ortho_arr, vec3(ortho_c_uv, v_page_slice), ortho_c_dx, ortho_c_dy);
        nao_v = textureLod(u_norm_arr, vec3(aux_c_uv, v_page_slice), 0.0);
        surf = textureLod(u_surf_arr, vec3(aux_c_uv, v_page_slice), 0.0);
    } else if (tex_morph >= 0.999) {
        ortho_rgba = textureGrad(u_ortho_arr, vec3(ortho_p_uv, v_parent_slice), ortho_p_dx, ortho_p_dy);
        nao_v = textureLod(u_norm_arr, vec3(aux_p_uv, v_parent_slice), 0.0);
        surf = textureLod(u_surf_arr, vec3(aux_p_uv, v_parent_slice), 0.0);
    } else {
        ortho_rgba = mix(textureGrad(u_ortho_arr, vec3(ortho_c_uv, v_page_slice), ortho_c_dx, ortho_c_dy),
                         textureGrad(u_ortho_arr, vec3(ortho_p_uv, v_parent_slice), ortho_p_dx, ortho_p_dy), tex_morph);
        nao_v = mix(textureLod(u_norm_arr, vec3(aux_c_uv, v_page_slice), 0.0),
                    textureLod(u_norm_arr, vec3(aux_p_uv, v_parent_slice), 0.0), tex_morph);
        surf = mix(textureLod(u_surf_arr, vec3(aux_c_uv, v_page_slice), 0.0),
                   textureLod(u_surf_arr, vec3(aux_p_uv, v_parent_slice), 0.0), tex_morph);
    }
    vec3 ortho = ortho_rgba.rgb;
    float ortho_water = ortho_rgba.a;
    vec3 nao = nao_v.rgb;
    float rt_night = nao_v.a; // Pre-baked 3.9m/px 2.5D DSM ray-traced night local streetlamp irradiance!

    float nx = nao.r * 2.0 - 1.0;
    float nz = nao.g * 2.0 - 1.0;
    float ny = sqrt(max(0.02, 1.0 - nx * nx - nz * nz));
    vec3 world_n = normalize(vec3(nx, ny, nz));
    float cavity_ao = mix(0.44, 1.24, nao.b);
    float slope = 1.0 - world_n.y;

    vec3 sdir = normalize(u_sun_dir);
    vec3 view_dir = normalize(v_world_pos);
    vec3 pmrf_em = vec3(0.0);

    // Native-resolution iGPU path (Low/Balanced F1 <= 1): fast baked light + 512x512 crisp rivers/coasts,
    // sub-500m capillary ripples & micro-relief, and full 4-season alpine/forest transform (F2/F3 enter full PBR!).
    if (u_quality <= 1) {
        // Keep urban park & roadside LiDAR trees intact (only suppress over water).
        float forest_fast = smoothstep(0.05, 0.18, surf.r) *
                            (1.0 - smoothstep(0.18, 0.42, surf.b));
        float green_fast = clamp((ortho.g - ortho.r * 0.82) * 11.0 + (ortho.g - ortho.b) * 2.6, 0.0, 1.0);
        float slope_fast = 1.0 - world_n.y;
        float rock_fast = smoothstep(0.20, 0.38, slope_fast) * smoothstep(480.0, 720.0, v_elev_m);
        float veg_fast = clamp(max(forest_fast, green_fast * (1.0 - rock_fast)), 0.0, 1.0);
        vec3 fast_albedo = ortho;
        // Skip u_sat_arr lookup on dense forest canopy or distant atmospheric haze (ortho + LiDAR canopy volume supplies detail).
        if (forest_fast < (u_veg_detail == 0 ? 0.50 : 0.82) && v_dist < 10500.0) {
            int layer_fast = (rock_fast > 0.42) ? ((v_elev_m > 1650.0) ? 13 : 12) :
                             (forest_fast > 0.28) ? ((v_elev_m > 1080.0) ? 9 : 6) :
                             (green_fast > 0.42) ? 2 : 4;
            float layer_scale = mix(180.0, 420.0, smoothstep(900.0, 12000.0, v_dist));
            vec3 baked_detail = textureLod(u_sat_arr, vec3(v_world_en / layer_scale, float(layer_fast)),
                                          clamp(log2(max(1.0, v_dist / 260.0)) * 0.72, 0.0, 4.2)).rgb;
            fast_albedo *= clamp(vec3(1.0) + (baked_detail - vec3(0.5)) * 0.24, vec3(0.88), vec3(1.12));
        }

        // Shared coastal/river mask + F1 wet shore band
        float dry_aqua_f = 0.0;
        float water_raw_fast = terrain_water_raw(ortho, ortho_water, surf, world_n, v_elev_m, dry_aqua_f);
        float water_mask_fast = smoothstep(0.30, 0.48, water_raw_fast);
        float wet_bank_fast = smoothstep(0.16, 0.32, water_raw_fast) * (1.0 - water_mask_fast);
        vec3 normal_fast = world_n;

        // Crisp < 500m micro-relief on F1 (skipped at cruise altitudes >= 500m -> zero cruise perf penalty!)
        float near_w_fast = 1.0 - smoothstep(45.0, 560.0, v_dist);
        if (near_w_fast > 0.01 && water_mask_fast < 0.15) {
            vec2 micro_uv = rot27(v_world_en * 0.24) + vec2(n_meso - 0.5) * 0.14;
            vec3 close_tex = (veg_fast > 0.38)
                ? texture(u_grass_albedo, micro_uv).rgb
                : texture(u_gravel_albedo, micro_uv).rgb;
            float close_luma = dot(close_tex, vec3(0.2126, 0.7152, 0.0722));
            float close_grain = clamp(1.0 + (close_luma - 0.42) * 0.34, 0.84, 1.18);
            fast_albedo *= mix(1.0, close_grain, near_w_fast * 0.82);
            if (v_dist < 440.0 && forest_fast < 0.74) {
                vec3 mn = (veg_fast > 0.38)
                    ? texture(u_grass_normal, micro_uv).rgb * 2.0 - 1.0
                    : texture(u_gravel_normal, micro_uv).rgb * 2.0 - 1.0;
                float n_f = (1.0 - smoothstep(90.0, 440.0, v_dist)) * near_w_fast;
                normal_fast = normalize(normal_fast + vec3(mn.x, 0.0, mn.y) * (n_f * 0.42));
            }
        }
        // Subtle procedural cliff ledge contrast on F1 without expensive triplanar fetches
        if (rock_fast > 0.04 && water_mask_fast < 0.20) {
            float strata_f = sin(v_elev_m * 0.18 + n_meso * 4.2) * 0.5 + 0.5;
            fast_albedo *= mix(1.0, 0.84 + 0.30 * strata_f * nao.b, rock_fast * 0.45);
        }

        // Darken wet river/coastal margins cleanly (no chalky gray band)
        if (wet_bank_fast > 0.01) {
            fast_albedo *= mix(1.0, 0.56, wet_bank_fast);
        }

        ground_relief(fast_albedo, normal_fast, green_fast * (1.0 - forest_fast), water_mask_fast, view_dir);
        float forest_vis = forest_fast * (1.0 - water_mask_fast);
        fast_albedo = mix(fast_albedo, ortho, forest_vis * 0.78);
        float snow_fast = 0.0;
        apply_seasonal_terrain(fast_albedo, green_fast * (1.0 - forest_fast), (1.0 - green_fast) * (1.0 - rock_fast),
                               forest_fast, water_mask_fast, n_macro, n_meso, n_meso, slope_fast,
                               smoothstep(0.52, 0.80, nao.b), world_n, sdir, 1.0, snow_fast);
        float canopy_w_fast = forest_fast * (1.0 - snow_fast);
        apply_canopy_volume(fast_albedo, normal_fast, canopy_w_fast, surf.r,
                            aux_c_uv, v_page_slice, aux_p_uv, v_parent_slice, tex_morph, view_dir, sdir, ortho);

        // 1-tap LiDAR canopy contact shadow on adjacent sunlit ground/streets (iGPU friendly, zero shadow map!)
        float canopy_vis_fast = 1.0;
        float par_lim = (u_veg_detail <= 1) ? 800.0 : 1400.0;
        if (v_dist < par_lim && sdir.y > 0.10 && water_mask_fast < 0.15 && surf.r < 0.12) {
            float parallax_m = clamp(6.0 / max(sdir.y, 0.14), 3.0, 40.0);
            vec2 sun_en = vec2(sdir.x, -sdir.z);
            float caster = 0.0;
            if (tex_morph < 0.99) {
                vec2 p_uv_c = aux_c_uv + sun_en * (parallax_m / max(v_node_size, 1.0)) * (128.0 / 129.0);
                if (all(greaterThanEqual(p_uv_c, vec2(0.004))) && all(lessThanEqual(p_uv_c, vec2(0.996)))) {
                    caster = textureLod(u_surf_arr, vec3(p_uv_c, v_page_slice), 0.0).r;
                }
            }
            if (tex_morph > 0.01) {
                vec2 p_uv_p = aux_p_uv + sun_en * (parallax_m / max(v_node_size * 2.0, 1.0)) * (128.0 / 129.0);
                if (all(greaterThanEqual(p_uv_p, vec2(0.004))) && all(lessThanEqual(p_uv_p, vec2(0.996)))) {
                    float c_p = textureLod(u_surf_arr, vec3(p_uv_p, v_parent_slice), 0.0).r;
                    caster = (tex_morph >= 0.99) ? c_p : mix(caster, c_p, tex_morph);
                }
            }
            float fade_p = 1.0 - smoothstep(par_lim * 0.62, par_lim, v_dist);
            canopy_vis_fast = 1.0 - smoothstep(0.08, 0.34, caster) * 0.34 * fade_p;
        }

        float cloud_shadow_fast = 1.0;
        float sun_vis_fast = clamp((sdir.y + 0.08) / 0.24, 0.0, 1.0);
        if (sun_vis_fast > 0.01) {
            // Match clouds_qres.frag wind_base & MACRO_FREQ so terrain shadows track overhead cumulus & storm cells!
            vec2 flow_fast = vec2(u_time * 9.5, u_time * 4.2);
            vec2 shadow_uv_fast = (v_world_en + vec2(sdir.x, -sdir.z) * (1200.0 / max(sdir.y, 0.22)) + flow_fast) * 0.000112;
            float shadow_noise_fast = textureLod(u_cloud_noise, shadow_uv_fast, 0.5).r;
            float threshold_fast = mix(0.75, 0.34, clamp(u_cloud_cov, 0.06, 0.96));
            float sh_depth = mix(0.46, 0.68, clamp(u_wx_env.w, 0.0, 1.0));
            cloud_shadow_fast = 1.0 - smoothstep(threshold_fast - 0.04, threshold_fast + 0.18, shadow_noise_fast) *
                                      sh_depth * sun_vis_fast;
        }
        // F3 hands cloud shadowing to the single solver-driven post pass; keep the
        // legacy noise approximation only for F1/F2 so it is never applied twice.
        cloud_shadow_fast = mix(cloud_shadow_fast, 1.0, float(u_solver_cloud_shadow));
        // Rain-wet surface darkening (asphalt runways, aprons, roads & rock darken realistically when soaked!)
        float wet01 = clamp(u_wx_env.x, 0.0, 1.0) * (1.0 - water_mask_fast) * (1.0 - snow_fast);
        float puddle_mask = wet01 * smoothstep(0.86, 0.97, world_n.y) * (1.0 - forest_fast * 0.85);
        fast_albedo *= mix(1.0, 0.58, wet01 * (1.0 - forest_fast * 0.45));

        float baked_shadow_fast = mix(0.46, 1.0, surf.g) * canopy_vis_fast;
        float wrapped_fast = clamp((dot(normal_fast, sdir) + mix(0.08, 0.25, veg_fast)) /
                                   (1.0 + mix(0.08, 0.25, veg_fast)), 0.0, 1.0);
        float day_fast = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
        vec3 sun_fast = (sdir.y >= -0.025)
            ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.96, 0.88), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.38, day_fast)
            : vec3(0.14, 0.20, 0.34) * 0.14;
        vec3 sky_amb_fast = mix(vec3(0.014, 0.020, 0.044), mix(vec3(0.32, 0.37, 0.44), u_haze_cool * 0.80, 0.50), day_fast) * mix(0.36, 0.54, u_cloud_cov);
        vec3 gnd_amb_fast = mix(vec3(0.006, 0.007, 0.011), vec3(0.16, 0.14, 0.10), day_fast);
        vec3 ambient_fast = mix(gnd_amb_fast, sky_amb_fast, normal_fast.y * 0.5 + 0.5);
        float ao_fast = mix(cavity_ao, 1.0, water_mask_fast);
        vec3 fast_lit = fast_albedo * (ambient_fast * ao_fast + sun_fast * (wrapped_fast * baked_shadow_fast * cloud_shadow_fast * ao_fast));
        // Wet rain-slicked runway/road/ground Fresnel sky reflection & puddle sheen!
        if (puddle_mask > 0.02) {
            float ndv_p = clamp(dot(normal_fast, -view_dir), 0.0, 1.0);
            float fres_p = 0.03 + 0.55 * pow(1.0 - ndv_p, 4.0);
            float p_patch = smoothstep(0.34, 0.72, textureLod(u_cloud_noise, v_world_en * 0.045, 0.0).r);
            float wet_spec = pow(max(0.0, dot(reflect(view_dir, normal_fast), sdir)), 38.0) * sun_vis_fast * cloud_shadow_fast;
            vec3 sky_r = mix(u_haze_cool * 0.65, vec3(0.70, 0.78, 0.88), 0.35) * max(0.15, day_fast);
            fast_lit = mix(fast_lit, sky_r, fres_p * puddle_mask * (0.28 + 0.42 * p_patch)) + sun_fast * (wet_spec * puddle_mask * 0.25);
        }
        // Synchronized Poisson storm lightning illumination across terrain & valley walls!
        if (u_wx_env.z > 0.02) {
            fast_lit += fast_albedo * vec3(0.68, 0.80, 1.15) * (u_wx_env.z * (0.35 + 0.65 * max(0.0, normal_fast.y)));
        }
        float sss_fast = pow(max(0.0, dot(-normal_fast, sdir)), 1.8) * veg_fast * day_fast;
        fast_lit += fast_albedo * vec3(0.22, 0.34, 0.14) * (sss_fast * 0.34);

        if (water_mask_fast > 0.01) {
            vec2 cap_n = capillary_wave_n(v_world_en, v_dist, u_time);
            vec3 wn_fast = normalize(vec3(-cap_n.x, 1.0, cap_n.y));
            float ndv_w = clamp(dot(wn_fast, -view_dir), 0.0, 1.0);
            float fres_w = 0.04 + 0.56 * pow(1.0 - ndv_w, 3.8);
            float sea_fast = 1.0 - smoothstep(3.0, 12.0, v_elev_m);
            vec3 water_deep = mix(mix(vec3(0.018, 0.048, 0.032), vec3(0.020, 0.074, 0.072), clamp((v_elev_m - 360.0) / 480.0, 0.0, 1.0)),
                                  vec3(0.012, 0.056, 0.080), sea_fast);
            vec3 sky_r = mix(u_haze_cool * 0.66, vec3(0.70, 0.80, 0.90), 0.30);
            vec3 water_fast_col = mix(water_deep, sky_r, fres_w * (0.26 + 0.36 * day_fast));
            float deep_w = smoothstep(0.32, 0.74, water_raw_fast);
            float glint_fast = pow(max(0.0, dot(reflect(view_dir, wn_fast), sdir)), 64.0) * (1.0 - u_cloud_cov * 0.55);
            vec3 water_out = water_fast_col + u_haze_warm * (glint_fast * 0.42);
            fast_lit = mix(fast_lit, water_out, water_mask_fast * clamp(0.42 + deep_w * 0.58, 0.0, 1.0));
        }

        float night_fast = clamp((0.06 - sdir.y) / 0.12, 0.0, 1.0);
        fast_lit += vec3(1.0, 0.48, 0.14) * smoothstep(0.08, 0.82, rt_night) * night_fast * 0.70;

        // Elevation-aware 2-layer exponential height fog (preserves clear downward/mid-range PNOA color!)
        float dy_f = v_elev_m - u_cam_alt_m;
        float h_cam_vf = max(0.0, u_cam_alt_m - 320.0);
        float d_ov_hvf = dy_f / 290.0;
        float int_vf = exp(-h_cam_vf / 290.0) * ((abs(d_ov_hvf) < 0.02) ? (1.0 - 0.5 * d_ov_hvf) : ((1.0 - exp(-d_ov_hvf)) / d_ov_hvf));
        float h_cam_af = max(0.0, u_cam_alt_m);
        float d_ov_haf = dy_f / 2800.0;
        float int_af = exp(-h_cam_af / 2800.0) * ((abs(d_ov_haf) < 0.02) ? (1.0 - 0.5 * d_ov_haf) : ((1.0 - exp(-d_ov_haf)) / d_ov_haf));
        float rho_f = max(u_haze_density, 0.000006);
        float tau_f = v_dist * rho_f * (0.58 * clamp(int_vf, 0.0, 1.45) + 0.55 * clamp(int_af, 0.0, 1.35));
        float fog_fast = clamp(1.0 - exp(-tau_f), 0.0, 0.76);
        float cos_th_f = max(0.0, dot(view_dir, sdir));
        float mie_f = clamp(pow(cos_th_f, 4.0) * 0.48 * sun_vis_fast, 0.0, 0.65);
        vec3 haze_f = mix(u_haze_cool * 0.88, u_haze_warm * 1.16, mie_f);
        fast_lit = mix(fast_lit, haze_f, fog_fast * 0.84);
        frag_color = vec4(fast_lit, 1.0);
        return;
    }

    // 2. Linear-space Regional Land-Cover Classification
    float ortho_luma = max(0.015, dot(ortho, vec3(0.2126, 0.7152, 0.0722)));
    float ortho_max = max(ortho.r, max(ortho.g, ortho.b));
    float ortho_min = min(ortho.r, min(ortho.g, ortho.b));
    float ortho_sat = (ortho_max - ortho_min) / max(0.04, ortho_max);

    float ridge_crest = smoothstep(0.72, 0.90, nao.b) * smoothstep(0.26, 0.44, slope);
    float alpine_rock_zone = smoothstep(1680.0, 2120.0, v_elev_m) * smoothstep(0.16, 0.32, slope);
    float w_cliff = clamp(max(smoothstep(0.30, 0.50, slope), max(ridge_crest * 0.65, alpine_rock_zone * 0.88)), 0.0, 1.0);
    float w_shingle = smoothstep(0.20, 0.42, ortho_luma) * (1.0 - smoothstep(0.14, 0.30, ortho_sat)) * (1.0 - smoothstep(0.02, 0.09, slope)) * 0.70;
    float w_rock = clamp(max(w_cliff, w_shingle), 0.0, 1.0);

    float w_forest = smoothstep(0.12, 0.48, surf.r) * (1.0 - w_rock);
    float green_dom = clamp((ortho.g - ortho.r * 0.80) * 14.0 + (ortho.g - ortho.b) * 3.5, 0.0, 1.0);
    float rem = max(0.0, 1.0 - w_rock - w_forest);
    float w_meadow = rem * green_dom;
    float w_farm = rem * (1.0 - green_dom);

    float n_fine  = (v_dist < 3600.0) ? texture(u_micro_detail, v_world_en * 0.012).r : n_meso;
    float n_ultra = (v_dist < 1400.0) ? texture(u_micro_detail, v_world_en * 0.065).g : n_fine;

    // 3. Early IGN Hydrography + Full-Res 512x512 Water Mask + Coastal Sea Level (reef-complete & dry-meadow safe)
    float dry_aqua_w = 0.0;
    float shore_jitter = (n_fine - 0.5) * 0.035 + (n_ultra - 0.5) * 0.020;
    float water_raw = terrain_water_raw(ortho, ortho_water, surf, world_n, v_elev_m, dry_aqua_w);
    float wet_bank = smoothstep(0.16, 0.30, water_raw + shore_jitter);
    float water_mask = smoothstep(0.26, 0.44, water_raw + shore_jitter);

    // One height-field parallax lookup approximates the short contact shadow
    // cast by a nearby crown. The lookup runs only on close, sunlit ground;
    // it uses the baked LiDAR canopy heights instead of a live shadow map.
    float canopy_parallax_vis = 1.0;
    if (u_quality >= 1 && v_dist < 2200.0 && sdir.y > 0.10 && water_mask < 0.15 && surf.r < 0.12) {
        float parallax_m = clamp(6.0 / max(sdir.y, 0.14), 3.0, 42.0);
        float parent_page = (tex_morph >= 0.5) ? 2.0 : 1.0;
        vec2 sun_en = vec2(sdir.x, -sdir.z);
        vec2 parallax_uv = sun_en * (parallax_m / max(v_node_size * parent_page, 1.0)) * (128.0 / 129.0);
        vec2 sample_uv = (tex_morph >= 0.5) ? (aux_p_uv + parallax_uv) : (aux_c_uv + parallax_uv);
        float in_page = step(0.004, sample_uv.x) * step(sample_uv.x, 0.996) *
                        step(0.004, sample_uv.y) * step(sample_uv.y, 0.996);
        vec4 blocker;
        if (tex_morph >= 0.5)
            blocker = textureLod(u_surf_arr, vec3(clamp(sample_uv, 0.004, 0.996), v_parent_slice), 0.0);
        else
            blocker = textureLod(u_surf_arr, vec3(clamp(sample_uv, 0.004, 0.996), v_page_slice), 0.0);
        float crown_height_m = blocker.r * 25.0;
        float crown_cover = smoothstep(0.025, 0.11, blocker.r) * (1.0 - smoothstep(0.08, 0.35, blocker.a));
        float projected_contact = smoothstep(3.8, 7.2, crown_height_m);
        float sun_visibility = clamp((sdir.y + 0.08) / 0.24, 0.0, 1.0);
        float shadow_strength = 0.25 * sun_visibility * (1.0 - u_cloud_cov * 0.55);
        canopy_parallax_vis = 1.0 - in_page * crown_cover * projected_contact * shadow_strength;
    }

    // 4. 16-Pattern Real Northern Spain / Aragon Distance-Locked Texture2DArray Cascade (0m .. 64km!)
    // Native GL_TEXTURE_2D_ARRAY hardware mipmaps + GL_REPEAT -> ZERO manual atlas margins or seams!
    float sat_fade     = clamp(1.0 - v_dist / 64000.0, 0.18, 1.0) * u_detail_strength;
    float mid_fade     = clamp(1.0 - v_dist / 3600.0,  0.0,  1.0) * u_detail_strength;
    float ultra_fade   = clamp(1.0 - v_dist / 1200.0,  0.0,  1.0) * u_detail_strength;
    float far_nrm_fade = clamp(1.0 - v_dist / 58000.0, 0.16, 1.0) * u_detail_strength;

    vec3 base_col = ortho;
    vec3 virt_nrm = vec3(0.0, 0.0, 1.0);
    float detail_ratio = 1.0;
    vec3 crag_n_add = vec3(0.0);
    float rock_cavity_ao = 1.0;
    float snow_mask = 0.0;
    float pat_scale_active = 200.0;
    vec2 uv_warp = vec2(n_macro - 0.5, n_meso - 0.5) * 0.09;

    {
        int slot_a = 0, slot_b = 1;
        float mix_ab = 0.0;
        float pat_scale = 230.0;

        bool near_water = (surf.b > 0.015) || (w_shingle > 0.35);
        bool is_urban   = (slope < 0.055) && (w_forest < 0.12) && (ortho_sat < 0.155) && (ortho_luma > 0.08) && (ortho_luma < 0.42);
        bool is_badland = (v_elev_m < 680.0) && (slope > 0.11) && (ortho_luma > 0.22) && (ortho_sat < 0.28);
        bool is_talus   = (v_elev_m > 750.0) && (nao.b < 0.44) && (slope > 0.16) && (w_forest < 0.20);

        if (near_water) {
            slot_a = 8; slot_b = (v_elev_m > 620.0) ? 7 : 2; mix_ab = clamp(1.0 - surf.b * 4.5, 0.0, 0.55); pat_scale = 175.0;
        } else if (v_elev_m > 2020.0 && slope < 0.28) {
            slot_a = 14; slot_b = 13; mix_ab = smoothstep(0.14, 0.28, slope); pat_scale = 220.0;
        } else if (v_elev_m > 1950.0 && slope >= 0.22) {
            slot_a = 13; slot_b = 12; mix_ab = (1.0 - smoothstep(0.34, 0.48, nao.b)) * 0.65; pat_scale = 240.0;
        } else if (is_talus) {
            slot_a = 12; slot_b = 10; mix_ab = smoothstep(0.24, 0.44, slope); pat_scale = 200.0;
        } else if (is_badland) {
            slot_a = 4; slot_b = 5; mix_ab = smoothstep(0.10, 0.24, ortho_sat) * 0.65; pat_scale = 210.0;
        } else if (w_cliff > 0.28) {
            slot_a = 10; slot_b = (v_elev_m > 1650.0) ? 13 : 12; mix_ab = (1.0 - smoothstep(0.30, 0.46, nao.b)) * 0.55; pat_scale = 225.0;
        } else if (w_forest > 0.20) {
            slot_a = 6; slot_b = 9; mix_ab = smoothstep(820.0, 1180.0, v_elev_m); pat_scale = 190.0;
        } else if (v_elev_m > 1580.0) {
            slot_a = 11; slot_b = 10; mix_ab = smoothstep(0.16, 0.32, slope); pat_scale = 205.0;
        } else if (is_urban) {
            slot_a = 15; slot_b = 0; mix_ab = smoothstep(0.11, 0.155, ortho_sat) * 0.5; pat_scale = 165.0;
        } else if (v_elev_m > 620.0 && (w_meadow >= w_farm || green_dom > 0.42)) {
            slot_a = 7; slot_b = 5; mix_ab = smoothstep(0.08, 0.22, slope); pat_scale = 215.0;
        } else if (v_elev_m <= 620.0 && green_dom > 0.42) {
            slot_a = 2; slot_b = 0; mix_ab = 1.0 - smoothstep(0.42, 0.68, green_dom); pat_scale = 200.0;
        } else if (v_elev_m > 420.0 && slope > 0.065) {
            slot_a = 5; slot_b = (v_elev_m < 850.0) ? 3 : 6; mix_ab = smoothstep(0.06, 0.20, w_forest) * 0.65; pat_scale = 185.0;
        } else if (v_elev_m > 320.0 && v_elev_m < 880.0 && (slope > 0.022 || n_macro > 0.56)) {
            slot_a = 3; slot_b = (ortho.r - ortho.g > 0.042) ? 1 : 0; mix_ab = clamp(0.65 - n_macro * 0.75, 0.0, 0.70); pat_scale = 190.0;
        } else if (ortho.r - ortho.g > 0.042 * max(0.3, ortho_luma * 2.5)) {
            slot_a = 1; slot_b = 0; mix_ab = smoothstep(0.35, 0.75, n_macro) * 0.45; pat_scale = 210.0;
        } else {
            slot_a = 0; slot_b = 3; mix_ab = smoothstep(0.58, 0.85, n_macro) * 0.45; pat_scale = 225.0;
        }

        float oct = clamp(log2(max(220.0, v_dist) * 0.004545), 0.0, 6.0);
        float oct0 = floor(oct);
        float oct_f = fract(oct);
        float scale0 = pat_scale * exp2(oct0);
        float scale1 = scale0 * 2.0;
        pat_scale_active = scale0;

        vec2 uv0 = v_world_en * (1.0 / scale0) + uv_warp * 0.30;
        vec2 uv1 = rot27(v_world_en * (1.0 / scale1)) - uv_warp * 0.45;
        int slot_hi = (mix_ab > 0.25) ? slot_b : slot_a;
        vec3 s0 = textureLod(u_sat_arr, vec3(uv0, float(slot_a)),  0.30 + oct_f * 0.65).rgb;
        vec3 s1 = textureLod(u_sat_arr, vec3(uv1, float(slot_hi)), 0.15 + (1.0 - oct_f) * 0.55).rgb;
        vec3 sat_hp = mix(s0, s1, mix(0.28, 0.72, oct_f));

        // SATELLITE-FIRST PRINCIPLE: Real IGN PNOA & Z17/Z18 ortho is the primary albedo everywhere (0..64km)!
        // u_sat_arr provides ONLY subtle sub-texel grain (+/-7%) — NEVER overwrites or embosses fake autogen blotches!
        float sat_luma = dot(sat_hp, vec3(0.299, 0.587, 0.114));
        float urban_tame = clamp(max(smoothstep(0.02, 0.18, surf.a), is_urban ? 0.90 : 0.0), 0.0, 1.0) * (1.0 - w_rock) * (1.0 - w_forest);
        float sat_gain = mix(0.04, 0.10, smoothstep(900.0, 14000.0, v_dist)) * mix(1.0, 0.12, urban_tame);
        detail_ratio = clamp(1.0 + (sat_luma - 0.50) * (sat_gain * 1.10), 0.92, 1.08);
        vec3 sat_mult = clamp(vec3(1.0) + (sat_hp - vec3(0.50)) * sat_gain, vec3(0.93), vec3(1.07));
        base_col = mix(base_col, base_col * sat_mult, sat_fade * 0.36);

        float dx_n = (s0.r - s1.r) * 0.13 + (sat_hp.r - 0.50) * 0.08;
        float dy_n = (s0.g - s1.g) * 0.13 + (sat_hp.g - 0.50) * 0.08;
        float slope_n_boost = 0.35 + 0.65 * smoothstep(0.08, 0.30, slope);
        virt_nrm = normalize(vec3(dx_n * slope_n_boost, dy_n * slope_n_boost, 1.0));
    }

    // 4b. High-Fidelity dGPU Close-Up PBR + Parallax Occlusion Mapping (< 1km, F2/F3!)
    float pbr_rough = 0.84;
    float dgpu_mat_ao = 1.0;
    if (v_dist < 1050.0 && water_mask < 0.95) {
        float close_w = clamp(1.0 - v_dist / 1000.0, 0.0, 1.0) * u_detail_strength * (1.0 - water_mask);
        if (close_w > 0.01) {
            float near_w = 1.0 - smoothstep(80.0, u_quality >= 3 ? 620.0 : 400.0, v_dist);
            float urban_zone = clamp(smoothstep(0.03, 0.18, surf.a), 0.0, 1.0) * (1.0 - w_rock) * (1.0 - w_forest);

            if (u_dgpu_mats_enabled == 1) {
                // Layers: 0=grass, 1=gravel, 2=forest, 3=farm
                float l_layer = (w_forest > 0.25) ? 2.0 : ((w_shingle > 0.35 || green_dom < 0.22) ? 1.0 : ((w_meadow > 0.36) ? 0.0 : 3.0));
                float t_freq = (l_layer == 1.0) ? 0.38 : ((l_layer == 2.0) ? 0.56 : 0.68);
                vec2 warp_m = vec2(n_meso - 0.5, n_fine - 0.5) * 0.18;
                vec2 uv_p = v_world_en * t_freq + warp_m;
                // Parallax Occlusion Mapping on close ground (< 320m)
                float pom_w = (1.0 - smoothstep(70.0, u_quality >= 3 ? 340.0 : 210.0, v_dist)) * (1.0 - urban_zone * 0.85);
                if (pom_w > 0.02) {
                    int pom_steps = (u_quality >= 3) ? 5 : 3;
                    vec2 ray_uv = clamp(vec2(view_dir.x, -view_dir.z) / max(0.32, abs(view_dir.y)), vec2(-2.0), vec2(2.0)) * (0.045 * pom_w);
                    vec2 step_uv = ray_uv / float(pom_steps);
                    float cur_z = 1.0;
                    float dz = 1.0 / float(pom_steps);
                    vec2 cur_uv = uv_p;
                    for (int pi = 0; pi < pom_steps; ++pi) {
                        cur_uv -= step_uv;
                        cur_z -= dz;
                        float h_m = textureLod(u_mat_alb_arr, vec3(cur_uv, l_layer), 0.0).a;
                        if (h_m >= cur_z) break;
                    }
                    uv_p = mix(uv_p, cur_uv, pom_w);
                }
                vec4 a0 = texture(u_mat_alb_arr, vec3(uv_p, l_layer));
                vec4 n0 = texture(u_mat_nrm_arr, vec3(uv_p, l_layer));
                if (near_w > 0.01) {
                    vec2 uv_2 = rot27(v_world_en * (t_freq * 2.15)) - warp_m * 0.45;
                    vec4 a1 = texture(u_mat_alb_arr, vec3(uv_2, l_layer));
                    vec4 n1 = texture(u_mat_nrm_arr, vec3(uv_2, l_layer));
                    a0 = mix(a0, a1, 0.44 * near_w);
                    n0 = mix(n0, n1, 0.44 * near_w);
                }
                float mat_l = dot(a0.rgb, vec3(0.2126, 0.7152, 0.0722));
                float det_mod = clamp(1.0 + (mat_l - 0.16) * 0.85, 0.78, 1.24);
                float mod_w = close_w * (0.28 + 0.28 * near_w) * (1.0 - urban_zone * 0.68);
                base_col *= mix(1.0, det_mod, mod_w);
                vec2 mn = n0.rg * 2.0 - 1.0;
                virt_nrm.xy += mn * (close_w * (0.42 + 0.34 * near_w) * (1.0 - urban_zone * 0.72) * (1.0 - w_cliff * 0.60));
                dgpu_mat_ao = mix(1.0, smoothstep(0.28, 0.96, n0.b), close_w * 0.62 * (1.0 - urban_zone * 0.55));
                pbr_rough = mix(pbr_rough, clamp(n0.a, 0.42, 0.94), close_w);
            } else {
                float veg_mix = clamp(w_meadow * 1.15 + w_forest * 0.95 + green_dom * 0.45, 0.0, 1.0) * (1.0 - w_rock) * (1.0 - urban_zone * 0.85);
                vec2 uv_a = v_world_en * (veg_mix > 0.35 ? 0.72 : 0.32) + uv_warp * 0.04;
                vec2 uv_b = rot27(v_world_en * (veg_mix > 0.35 ? 1.95 : 0.88));
                bool use_grass = (veg_mix > 0.35 && urban_zone < 0.45);
                vec3 det_alb = use_grass ? texture(u_grass_albedo, uv_a).rgb : texture(u_gravel_albedo, uv_a).rgb;
                vec3 micro_n = (use_grass ? texture(u_grass_normal, uv_a).rgb : texture(u_gravel_normal, uv_a).rgb) * 2.0 - 1.0;
                if (near_w > 0.01) {
                    vec3 alb_b = use_grass ? texture(u_grass_albedo, uv_b).rgb : texture(u_gravel_albedo, uv_b).rgb;
                    vec3 nrm_b = (use_grass ? texture(u_grass_normal, uv_b).rgb : texture(u_gravel_normal, uv_b).rgb) * 2.0 - 1.0;
                    det_alb = mix(det_alb, alb_b, 0.45 * near_w);
                    micro_n = normalize(mix(micro_n, nrm_b, 0.45 * near_w));
                }
                float det_luma = dot(det_alb, vec3(0.30, 0.59, 0.11)) / (use_grass ? 0.235 : 0.205);
                float micro_mod = clamp(1.0 + (det_luma - 1.0) * 0.22, 0.86, 1.14);
                float det_strength = close_w * (0.24 + 0.18 * near_w) * (1.0 - urban_zone * 0.65);
                base_col *= mix(1.0, micro_mod, det_strength);
                virt_nrm.xy += micro_n.xy * (close_w * (0.32 + 0.26 * near_w) * (1.0 - urban_zone * 0.70)) * (1.0 - w_cliff * 0.60);
                pbr_rough = mix(pbr_rough, mix(0.72, 0.86, veg_mix), close_w);
            }
        }
    }

    float nrm_str = clamp(far_nrm_fade * 1.25 + mid_fade * 0.65 + ultra_fade * 0.55, 0.0, 2.05) * (1.0 - water_mask);

    // 5. Volumetric Mountain Rock PBR & Triplanar Normal Maps (zero UV stretch across cliffs, crevice AO & mineral specular)
    float crag_dist_w = clamp(1.0 - v_dist / 58000.0, 0.0, 1.0);
    float rock_flank = smoothstep(0.15, 0.36, slope) * smoothstep(620.0, 1220.0, v_elev_m) * (1.0 - w_forest * 0.78);
    float mtn_rock_w = clamp(max(max(w_cliff, rock_flank), smoothstep(0.20, 0.40, slope)), 0.0, 1.0) * crag_dist_w;
    if (mtn_rock_w > 0.01) {
        float rib1 = n_meso;
        float rib_dx = 0.0, rib_dz = 0.0;
        if (v_dist < 42000.0) {
            float f_sc = (v_dist > 8000.0) ? 0.0085 : 0.016;
            vec2 fuv = vec2(v_world_en.x * f_sc + v_world_en.y * (f_sc * 0.65), v_elev_m * (f_sc * 0.85) + n_macro * 1.8);
            rib1 = vnoise(fuv);
            rib_dx = (vnoise(fuv + vec2(0.16, 0.0)) - rib1) * 3.1;
            rib_dz = (vnoise(fuv + vec2(0.0, 0.16)) - rib1) * 2.5;
        }
        crag_n_add = vec3(rib_dx, 0.0, rib_dz) * (mtn_rock_w * 0.72);

        float rock_pbr_w = clamp(max(w_cliff, rock_flank), 0.0, 1.0) * (1.0 - water_mask);
        if (rock_pbr_w > 0.04) {
            // Smooth quadratic triplanar blend across E/W cliffs, N/S cliffs, and rocky alpine caps (hardware mipmapped).
            vec3 tri = abs(world_n);
            tri = tri * tri;
            tri /= max(1e-4, tri.x + tri.y + tri.z);
            vec2 cw = vec2(n_macro - 0.5, n_meso - 0.5) * 0.20;
            float rock_freq = mix(0.046, 0.015, smoothstep(900.0, 6500.0, v_dist));
            vec2 uv_x = vec2(v_world_en.y * rock_freq, v_elev_m * (rock_freq * 1.45)) + cw;
            vec2 uv_z = vec2(v_world_en.x * rock_freq, v_elev_m * (rock_freq * 1.45)) + cw.yx;
            vec2 uv_y = rot27(v_world_en) * rock_freq + cw;

            vec3 cliff_tex = vec3(0.0);
            vec4 cliff_na = vec4(0.0);
            vec3 tri_n_world = vec3(0.0);
            float tri_sum = 0.0;
            if (tri.x > 0.10) {
                vec4 sx = texture(u_rock_normal, uv_x);
                vec3 ax = texture(u_rock_albedo, uv_x).rgb;
                vec2 nx_v = sx.xy * 2.0 - 1.0;
                float nxz = sqrt(max(0.05, 1.0 - dot(nx_v, nx_v)));
                cliff_tex += ax * tri.x;
                cliff_na += sx * tri.x;
                tri_n_world += vec3(sign(world_n.x) * (nxz - 0.5) * 0.45, nx_v.y, nx_v.x) * tri.x;
                tri_sum += tri.x;
            }
            if (tri.z > 0.10) {
                vec4 sz = texture(u_rock_normal, uv_z);
                vec3 az = texture(u_rock_albedo, uv_z).rgb;
                vec2 nz_v = sz.xy * 2.0 - 1.0;
                float nzz = sqrt(max(0.05, 1.0 - dot(nz_v, nz_v)));
                cliff_tex += az * tri.z;
                cliff_na += sz * tri.z;
                tri_n_world += vec3(nz_v.x, nz_v.y, sign(world_n.z) * (nzz - 0.5) * 0.45) * tri.z;
                tri_sum += tri.z;
            }
            if (tri.y > 0.10) {
                vec4 sy = texture(u_rock_normal, uv_y);
                vec3 ay = texture(u_rock_albedo, uv_y).rgb;
                vec2 ny_v = sy.xy * 2.0 - 1.0;
                cliff_tex += ay * tri.y;
                cliff_na += sy * tri.y;
                tri_n_world += vec3(ny_v.x, 0.0, -ny_v.y) * tri.y;
                tri_sum += tri.y;
            }
            float inv_ts = 1.0 / max(1e-4, tri_sum);
            cliff_tex *= inv_ts;
            cliff_na *= inv_ts;
            tri_n_world *= inv_ts;

            // Macro mountain crag & boulder relief octave (<18 km) for sculptural ledges across entire peaks
            if (v_dist < 18000.0) {
                vec2 uv_m = (tri.x >= tri.z) ? (uv_x * 0.27 + vec2(0.31, 0.19)) : (uv_z * 0.27 + vec2(0.19, 0.31));
                vec4 sm = texture(u_rock_normal, uv_m);
                vec2 nm_v = sm.xy * 2.0 - 1.0;
                float macro_w = 1.0 - smoothstep(6000.0, 18000.0, v_dist);
                tri_n_world += ((tri.x >= tri.z) ? vec3(0.0, nm_v.y, nm_v.x) : vec3(nm_v.x, nm_v.y, 0.0)) * (0.70 * macro_w);
                cliff_na.ba = mix(cliff_na.ba, sm.ba, 0.42 * macro_w);
            }

            float rock_ao = smoothstep(0.40, 0.96, cliff_na.b); // packed rock_arm.r
            float rock_rough_v = cliff_na.a;                    // packed rock_arm.g
            float rock_pbr_rough = clamp(0.34 + 0.58 * smoothstep(0.58, 0.96, rock_rough_v), 0.34, 0.92);
            pbr_rough = mix(pbr_rough, rock_pbr_rough, rock_pbr_w * crag_dist_w);
            rock_cavity_ao = mix(1.0, mix(0.52, 1.12, rock_ao), rock_pbr_w * crag_dist_w * (1.0 - smoothstep(14000.0, 48000.0, v_dist) * 0.55));

            float nrm_fade_rock = 1.0 - smoothstep(14000.0, 52000.0, v_dist) * 0.60;
            crag_n_add += tri_n_world * (rock_pbr_w * crag_dist_w * 1.50 * nrm_fade_rock);

            float cliff_luma = clamp(dot(cliff_tex, vec3(0.2126, 0.7152, 0.0722)) / 0.161, 0.68, 1.32) * mix(0.78, 1.08, rock_ao);
            float strata_warm = smoothstep(0.28, 0.74, vnoise(vec2(v_elev_m * 0.018 + n_macro * 1.2, v_world_en.x * 0.001)));
            // True linear Pyrenees limestone / granite rock albedo (avoids chalky 0.41 linear washout!)
            vec3 weathered_rock = mix(vec3(0.145, 0.150, 0.160), vec3(0.21, 0.17, 0.13), strata_warm * 0.45) * cliff_luma;

            // Anchor color to real IGN PNOA rock ortho while letting carved limestone & mineral PBR read clearly
            vec3 harmonized_rock = mix(ortho * cliff_luma, weathered_rock, 0.28 * smoothstep(0.22, 0.50, slope));
            base_col = mix(base_col, harmonized_rock, rock_pbr_w * crag_dist_w * 0.62 * smoothstep(0.16, 0.42, slope));
        }
        base_col *= mix(1.0, clamp(0.90 + (rib1 - 0.5) * 0.28, 0.80, 1.16), mtn_rock_w * 0.48);
    }

    // 6. Subtle Far Forest Canopy Bump beyond Far-LOD 3D Impostors (3.5..58km) + Horizon Village Hints beyond 18km!
    float far_mtn_fade = clamp(1.0 - v_dist / 58000.0, 0.0, 1.0);
    float dist_mtn_w = smoothstep(550.0, 1650.0, v_dist) * far_mtn_fade;
    float rock_macro = n_macro * 0.26 + n_meso * 0.08;
    if (dist_mtn_w > 0.01) {
        float treeline = clamp((2240.0 - v_elev_m) / 280.0, 0.0, 1.0);
        float forest_mass = clamp(w_forest * 1.45, 0.0, 1.0) * treeline * (1.0 - w_rock * 0.88);
        if (forest_mass > 0.03) {
            float sun_tilt = clamp(dot(virt_nrm.xy, vec2(sdir.x, -sdir.z)) * 0.85, -0.35, 0.45);
            float crown_h = clamp((detail_ratio - 0.78) * 1.85 + (n_meso - 0.5) * 0.30, 0.0, 1.0);
            float crown_sh = mix(0.76, 1.18, smoothstep(0.18, 0.82, crown_h)) * (1.0 + sun_tilt * 0.28);
            // Modulate REAL IGN PNOA forest satellite imagery gently (NEVER paint solid green over it!)
            base_col = mix(base_col, base_col * crown_sh, forest_mass * dist_mtn_w * 0.68);
            virt_nrm.xy += vec2((crown_h - 0.5) * 1.8, (n_meso - 0.5) * 1.4) * (forest_mass * dist_mtn_w);
        }
    }

    // Real 3D GPU LOD1 Buildings now render all the way to 22km -> PMRF only gently blends horizon towns > 17km!
    float far_bldg_w = smoothstep(17000.0, 21500.0, v_dist) * smoothstep(0.08, 0.30, surf.a) * (1.0 - water_mask);
    if (far_bldg_w > 0.01) {
        float b_ang = floor(n_macro * 6.0) * 0.5236;
        float ca = cos(b_ang), sb = sin(b_ang);
        mat2 b_rot = mat2(vec2(ca, -sb), vec2(sb, ca));
        float cell_m_b = mix(15.0, 48.0, clamp((v_dist - 2000.0) / 36000.0, 0.0, 1.0));
        float b_h = 8.5 * clamp(surf.a * 1.35, 0.35, 1.15);
        vec2 par_b = clamp(-view_dir.xz / max(0.32, abs(view_dir.y)), vec2(-1.4), vec2(1.4)) * b_h;
        vec2 buv_r = (b_rot * (v_world_en + par_b)) / cell_m_b;
        vec2 buv_b = (b_rot * v_world_en) / cell_m_b;
        vec2 buv_s = (b_rot * (v_world_en + vec2(sdir.x, -sdir.z) * (b_h * 1.35))) / cell_m_b;
        vec2 fr = fract(buv_r), fb = fract(buv_b), fs = fract(buv_s);
        float id_h = hash21(floor(buv_r));
        float in_r = step(0.14, fr.x) * step(fr.x, 0.86) * step(0.16, fr.y) * step(fr.y, 0.84) * step(0.14, id_h);
        float in_b = step(0.14, fb.x) * step(fb.x, 0.86) * step(0.16, fb.y) * step(fb.y, 0.84);
        float in_s = step(0.14, fs.x) * step(fs.x, 0.86) * step(0.16, fs.y) * step(fs.y, 0.84);
        base_col *= (1.0 - in_s * (1.0 - in_r) * 0.52 * far_bldg_w);
        float is_w = in_b * (1.0 - in_r);
        if (is_w > 0.5) {
            vec3 wcol = mix(vec3(0.46, 0.40, 0.31), vec3(0.32, 0.31, 0.29), smoothstep(750.0, 1150.0, v_elev_m));
            base_col = mix(base_col, wcol * 0.85, far_bldg_w * 0.85);
        }
        if (in_r > 0.5) {
            float ps = (fr.y < 0.5) ? 1.0 : -1.0;
            float rlit = clamp(0.42 + 0.92 * max(0.0, dot(normalize(vec3(0.0, 0.88, ps * 0.47)), sdir)), 0.30, 1.35);
            vec3 rbase = mix(mix(vec3(0.38, 0.19, 0.12), vec3(0.28, 0.16, 0.11), fract(id_h * 7.3)), vec3(0.14, 0.16, 0.19), smoothstep(820.0, 1180.0, v_elev_m));
            base_col = mix(base_col, mix(ortho * 1.05, rbase, 0.58) * rlit, far_bldg_w * 0.92);
            virt_nrm.xy += vec2(0.0, ps * 1.4) * far_bldg_w;
        }
        float night_vis = clamp((0.08 - sdir.y) / 0.14, 0.0, 1.0);
        if (night_vis > 0.01 && (in_r > 0.5 || is_w > 0.5)) {
            pmrf_em += vec3(1.15, 0.72, 0.32) * (step(0.45, fract(id_h * 13.7)) * night_vis * far_bldg_w * 0.85);
        }
    }

    float forest_floor = smoothstep(0.05, 0.18, surf.r) *
                         (1.0 - smoothstep(0.18, 0.42, surf.b));
    base_col = mix(base_col, ortho, forest_floor * (1.0 - water_mask) * 0.78);
    apply_seasonal_terrain(base_col, w_meadow, w_farm, w_forest, water_mask,
                           n_macro, n_meso, n_fine, slope, smoothstep(0.52, 0.80, nao.b),
                           world_n, sdir, detail_ratio, snow_mask);

    float dry_aqua = dry_aqua_w * (1.0 - water_mask) * (1.0 - smoothstep(535.0, 565.0, v_elev_m));
    if (dry_aqua > 0.01) {
        base_col = mix(base_col, vec3(0.30, 0.29, 0.26) * (0.85 + 0.30 * n_fine), dry_aqua * 0.80);
    }

    vec3 final_n = normalize(vec3(
        world_n.x + virt_nrm.x * nrm_str + crag_n_add.x,
        world_n.y + crag_n_add.y * (1.0 - water_mask),
        world_n.z - virt_nrm.y * nrm_str + crag_n_add.z
    ));
    ground_relief(base_col, final_n, green_dom * (1.0 - forest_floor), water_mask, view_dir);
    apply_canopy_volume(base_col, final_n, forest_floor * (1.0 - snow_mask), surf.r,
                        aux_c_uv, v_page_slice, aux_p_uv, v_parent_slice, tex_morph, view_dir, sdir, ortho);

    // 7. Natural Wet Shorelines & Glacial/Coastal Water (ZERO chalky halos, sub-500m capillary waves + Beer-Lambert shallows!)
    vec3 water_glint = vec3(0.0);
    if (wet_bank > 0.01) {
        vec3 peb = texture(u_rock_albedo, v_world_en * 0.38).rgb;
        float peb_mod = clamp(0.76 + dot(peb, vec3(0.299, 0.587, 0.114)) * 1.15, 0.68, 1.16);
        vec3 wet_shore_col = base_col * mix(0.68, 0.44, smoothstep(0.18, 0.36, water_raw + shore_jitter)) * peb_mod;
        base_col = mix(base_col, wet_shore_col, wet_bank * (1.0 - water_mask) * 0.85);
    }
    vec2 wave_dx = dFdx(v_world_en);
    vec2 wave_dy = dFdy(v_world_en);
    float wave_footprint = max(length(wave_dx), length(wave_dy));
    vec2 hydro_delta = vec2(dFdx(surf.b), dFdy(surf.b));
    if (water_mask > 0.01) {
        float wspd = length(u_wind_en);
        float sea = 1.0 - smoothstep(4.0, 14.0, v_elev_m);
        float rain = smoothstep(0.0, 18.0, u_water_rain);
        float shallow_t = 1.0 - smoothstep(0.36, 0.88, water_raw);
        float wind_energy = smoothstep(0.5, 17.0, wspd);
        vec4 wave = vec4(0.0);
        float state = 0.0;
        if (u_water_states_enabled == 1) {
            vec2 wind = (wspd > 0.1) ? u_wind_en / wspd : vec2(1.0, 0.0);
            float shelter = max(upwind_relief(wind, 95.0), upwind_relief(wind, 210.0) * 0.8);
            float surface_wind = wspd * mix(1.0, 0.38, shelter) * mix(0.67, 1.0, sea);
            state = smoothstep(1.0, 5.0, surface_wind) + smoothstep(5.0, 10.0, surface_wind) +
                    smoothstep(10.0, 17.0, surface_wind);
            wind_energy = state / 3.0;
            float jacobian = wave_dx.x * wave_dy.y - wave_dx.y * wave_dy.x;
            if (abs(jacobian) > 0.0001) {
                vec2 shore = -vec2(hydro_delta.x * wave_dy.y - hydro_delta.y * wave_dx.y,
                                   wave_dx.x * hydro_delta.y - wave_dy.x * hydro_delta.x) / jacobian;
                float shore_w = sea * shallow_t * smoothstep(0.001, 0.035, length(shore)) * 0.62;
                wind = mix(wind, shore / max(0.001, length(shore)), shore_w);
            }
            const float sector_angle = 0.78539816;
            float sector = atan(wind.y, wind.x) / sector_angle;
            float heading = floor(sector) * sector_angle;
            float span = mix(77.0, 160.0, sea);
            vec4 a = directional_wave(v_world_en, heading, state, span, wave_footprint);
            vec4 b = directional_wave(v_world_en, heading + sector_angle, state, span, wave_footprint);
            wave = mix(a, b, smoothstep(0.0, 1.0, fract(sector)));
            vec4 cross_wave = directional_wave(v_world_en + vec2(41.7, -96.3), heading + 1.5707963,
                                               state * 0.78, span * 0.67, wave_footprint);
            wave += cross_wave * (0.25 * sin(3.14159265 * fract(sector)));
            if (rain > 0.001 && wave_footprint < 0.65) {
                float rain_mip = max(0.0, log2(max(1.0, wave_footprint * 40.0)));
                vec2 ripples = baked_wave(v_world_en / 3.2, u_time, 4.0, rain_mip).xy;
                wave.xy += ripples * rain * (1.0 - smoothstep(0.12, 0.65, wave_footprint));
            }
        }
        // Layer crisp sub-500m capillary wave normal over 77-160m swell atlas
        wave.xy += capillary_wave_n(v_world_en, v_dist, u_time) * mix(0.85, 1.25, wind_energy);
        vec3 wave_n = normalize(vec3(-wave.x, 1.0, wave.y));
        final_n = normalize(mix(final_n, wave_n, water_mask));

        float ndv = clamp(dot(final_n, -view_dir), 0.0, 1.0);
        float fresnel = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);
        // True linear Iberian water reflectance: deep olive-emerald Ebro lowlands -> deep glacial alpine teal in Pyrenees!
        vec3 deep_low  = vec3(0.018, 0.045, 0.026);
        vec3 deep_pyre = vec3(0.012, 0.068, 0.074);
        vec3 shal_col  = mix(vec3(0.038, 0.072, 0.044), vec3(0.034, 0.125, 0.112), clamp((v_elev_m - 360.0) / 480.0, 0.0, 1.0));
        vec3 body = mix(
            mix(deep_low, deep_pyre, clamp((v_elev_m - 360.0) / 480.0, 0.0, 1.0)),
            shal_col, shallow_t * 0.72
        );
        body = mix(body, mix(vec3(0.010, 0.056, 0.077), vec3(0.031, 0.112, 0.114), shallow_t), sea);
        // Beer-Lambert shallow riverbed / sand bed visibility where water depth is thin (< ~1.5m)
        float bed_trans = shallow_t * shallow_t * (1.0 - smoothstep(0.45, 0.80, water_raw)) * 0.58;
        vec3 bed_tinted = ortho * exp(-vec3(0.65, 0.30, 0.24) * (1.8 * (1.0 - shallow_t)));
        body = mix(body, bed_tinted, bed_trans);
        float overcast = smoothstep(0.18, 0.92, u_cloud_cov);
        vec3 overcast_body = body * vec3(0.70, 0.80, 0.91);
        vec3 rain_body = mix(overcast_body * 0.67, vec3(0.053, 0.061, 0.047), shallow_t * 0.65);
        body = mix(mix(body, overcast_body, overcast), rain_body, rain * 0.82);
        body *= 1.0 + clamp(wave.w * (0.11 + 0.04 * state), -0.18, 0.21);
        vec3 refl = reflect(view_dir, final_n);
        vec2 ruv = vec2(atan(refl.z, refl.x) * (0.5 / 3.14159265) + 0.5, asin(clamp(refl.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
        float reflection_lod = 0.35 + wind_energy * 0.85 + rain * 0.85 +
                               0.60 * smoothstep(0.6, 6.0, wave_footprint);
        vec3 sky_refl = textureLod(u_refl_env, ruv, reflection_lod).rgb;
        vec2 rcld_uv = (v_world_en + refl.xz * (1800.0 / max(0.18, abs(refl.y))) + vec2(u_time * 22.0, u_time * 8.0)) * 0.000118;
        float rcld = smoothstep(0.62 - u_cloud_cov * 0.36, 0.82 - u_cloud_cov * 0.36, texture(u_cloud_noise, rcld_uv).r);
        sky_refl = mix(sky_refl, mix(u_haze_warm, vec3(0.95, 0.94, 0.92), 0.55), rcld * 0.34);
        float mtn_occ = clamp((1.0 - surf.g) * 0.78 + (1.0 - smoothstep(0.45, 0.92, water_raw)) * 0.42, 0.0, 0.85);
        sky_refl = mix(sky_refl, mix(vec3(0.015, 0.042, 0.038), u_haze_cool * 0.28, 0.35), mtn_occ * 0.68);

        vec3 wcol = mix(body, sky_refl, clamp(fresnel * 0.86, 0.04, 0.94));
        float swash_wave = sin(water_raw * 24.0 - u_time * 1.9 + n_fine * 5.0) * 0.5 + 0.5;
        float shore_band = smoothstep(0.32, 0.52, water_raw) * (1.0 - smoothstep(0.62, 0.86, water_raw));
        float shore_foam = shore_band * sea * (0.28 * swash_wave + smoothstep(0.16, 0.92, wave.w) * (0.19 + 0.25 * wind_energy));
        float foam = clamp(wave.z * mix(0.40, 1.0, sea) + shore_foam, 0.0, 0.62);
        wcol = mix(wcol, mix(vec3(0.64, 0.72, 0.71), vec3(0.28, 0.36, 0.37), max(rain, overcast * 0.6)), foam);
        float spec_angle = max(0.0, dot(refl, sdir));
        float sun_spec_core = pow(spec_angle, mix(120.0, 52.0, wind_energy));
        float sun_spec_sheen = pow(spec_angle, 18.0);
        float sun_spec = (sun_spec_core * 0.60 + sun_spec_sheen * 0.13) * (1.0 - max(overcast, rain) * 0.84) *
                         (1.0 - mtn_occ * 0.75) * (1.0 - foam);
        water_glint = u_haze_warm * sun_spec * 1.15 * water_mask;
        base_col = mix(base_col, wcol, water_mask);
    }

    // 8. Physically-Based Cook-Torrance GGX PBR + Pre-Baked 50km Horizon Shadows + Sky/Ground IBL!
    // Lively, crisp IGN PNOA satellite color fidelity with punchy sun-vs-shadow relief!
    float bc_luma = dot(base_col, vec3(0.2126, 0.7152, 0.0722));
    vec3 sat_bc = max(vec3(0.0), mix(vec3(bc_luma), base_col, 1.20)) * 0.96;
    base_col = mix(sat_bc, base_col, water_mask);
    float sun_vis = clamp((sdir.y + 0.08) / 0.24, 0.0, 1.0);
    float day_t = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float mtn_shadow = 1.0 - (1.0 - surf.g) * 0.74 * clamp(1.15 - u_cloud_cov * 0.48, 0.42, 1.0);
    // Match clouds_qres.frag wind_base & MACRO_FREQ so terrain shadows track overhead clouds coherently.
    vec2 shadow_light_en = vec2(sdir.x, -sdir.z) * (1350.0 / max(sdir.y, 0.22));
    vec2 cloud_flow_en = vec2(u_time * 9.5, u_time * 4.2);
    vec2 shadow_uv = (v_world_en + shadow_light_en + cloud_flow_en) * 0.000112;
    float shadow_cloud_noise = textureLod(u_cloud_noise, shadow_uv, 0.0).r;
    float shadow_threshold = mix(0.71, 0.27, clamp(u_cloud_cov, 0.06, 0.96));
    float cloud_umbra = smoothstep(shadow_threshold - 0.02, shadow_threshold + 0.15, shadow_cloud_noise);
    float cld_sh = 1.0 - u_cloud_cov * 0.035 - cloud_umbra * 0.40 * sun_vis;
    // F3: the post pass supplies the real cloud shadow; drop the noise umbra here.
    cld_sh = mix(cld_sh, 1.0 - u_cloud_cov * 0.035, float(u_solver_cloud_shadow));

    // Physically-calibrated material roughness across snow, wet shingle, limestone rock, soil & vegetation!
    float wet01 = clamp(u_wx_env.x, 0.0, 1.0) * (1.0 - water_mask) * (1.0 - snow_mask);
    float puddle = 0.0;
    if (wet01 > 0.02) {
        float flat_mask = smoothstep(0.86, 0.985, world_n.y);
        float p_noise = texture(u_cloud_noise, v_world_en * 0.011).r;
        puddle = smoothstep(0.58 - wet01 * 0.22, 0.74 - wet01 * 0.18, p_noise) * flat_mask * wet01;
        base_col *= mix(1.0, 0.68, wet01 * 0.65 + puddle * 0.35);
        final_n = normalize(mix(final_n, vec3(0.0, 1.0, 0.0), puddle * 0.82));
    }
    pbr_rough = mix(pbr_rough, 0.22, wet_bank * (1.0 - water_mask));
    pbr_rough = mix(pbr_rough, 0.26, wet01 * 0.55);
    pbr_rough = mix(pbr_rough, 0.05, puddle * 0.90);
    pbr_rough = mix(pbr_rough, 0.36, snow_mask);
    pbr_rough = mix(pbr_rough, 0.06, water_mask);

    vec3 light_dir = (sdir.y >= -0.025) ? sdir : normalize(vec3(-sdir.x, max(0.45, -sdir.y * 2.5), -sdir.z));
    vec3 sun_col = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.95, 0.86), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.46, day_t)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    float veg_cov = clamp(w_meadow + w_forest, 0.0, 1.0) * (1.0 - w_rock);
    float wrap = mix(0.08, 0.26, veg_cov);
    float ndl = clamp((dot(final_n, light_dir) + wrap) / (1.0 + wrap), 0.0, 1.0);
    float ndl_raw = max(0.0, dot(final_n, light_dir));
    float ndv_l = max(0.001, dot(final_n, -view_dir));
    vec3 H_l = normalize(-view_dir + light_dir);
    float ndh_l = max(0.0, dot(final_n, H_l));

    // Cook-Torrance GGX direct specular (wet river shingle glint, rock mineral specular, snow micro-sparkle!)
    float a_r = max(0.04, pbr_rough * pbr_rough);
    float a2_r = a_r * a_r;
    float dn_r = ndh_l * ndh_l * (a2_r - 1.0) + 1.0;
    float D_r = a2_r / (3.14159265 * dn_r * dn_r + 1e-5);
    float k_r = (pbr_rough + 1.0) * (pbr_rough + 1.0) * 0.125;
    float G_r = (ndv_l / (ndv_l * (1.0 - k_r) + k_r)) * (max(0.001, ndl_raw) / (max(0.001, ndl_raw) * (1.0 - k_r) + k_r));
    float F_r = 0.035 + 0.965 * pow(1.0 - max(0.0, dot(H_l, -view_dir)), 5.0);
    float ggx_s = clamp((D_r * G_r * F_r) / (4.0 * ndv_l * max(0.001, ndl_raw) + 1e-4), 0.0, 2.8) * (1.0 - water_mask);

    vec3 sky_amb = mix(vec3(0.012, 0.018, 0.042), mix(vec3(0.30, 0.35, 0.42), u_haze_cool * 0.78, 0.52), day_t) * mix(0.34, 0.52, u_cloud_cov);
    vec3 gnd_amb = mix(vec3(0.005, 0.006, 0.010), vec3(0.14, 0.12, 0.09), day_t);
    vec3 amb_col = mix(gnd_amb, sky_amb, final_n.y * 0.5 + 0.5);

    float rt_sh = sample_rt_sun_shadow(v_world_pos, final_n, light_dir);
    float sh_tot = mtn_shadow * cld_sh * canopy_parallax_vis * rt_sh;
    float ao_eff = mix(cavity_ao * rock_cavity_ao * dgpu_mat_ao, 1.0, water_mask);

    vec3 lit = base_col * (amb_col * ao_eff + sun_col * (ndl * sh_tot * ao_eff)) +
               sun_col * (ggx_s * ndl_raw * sh_tot * 0.65);
    // Grazing vegetation velvet scatter + pre-baked IBL reflection sheen on wet rocks, snow & urban streets (skip on matte grass/dirt!)
    lit += base_col * vec3(0.24, 0.34, 0.16) * (pow(1.0 - ndv_l, 2.8) * veg_cov * (1.0 - water_mask) * day_t * 0.28);
    if (pbr_rough < 0.78 && water_mask < 0.99) {
        vec3 l_refl = reflect(view_dir, final_n);
        vec2 l_ruv = vec2(atan(l_refl.z, l_refl.x) * (0.5 / 3.14159265) + 0.5, asin(clamp(l_refl.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
        vec3 land_env = textureLod(u_refl_env, l_ruv, pbr_rough * 5.2).rgb;
        float refl_boost = mix(0.26, 0.72, puddle);
        lit += land_env * ((1.0 - pbr_rough) * pow(1.0 - ndv_l, mix(3.5, 2.2, puddle)) * (1.0 - water_mask) * refl_boost * mix(0.25, 1.0, day_t));
    }
    if (u_wx_env.z > 0.02) {
        lit += base_col * vec3(0.68, 0.80, 1.15) * (u_wx_env.z * (0.35 + 0.65 * max(0.0, final_n.y)));
    }

    // 3-Layer (0m Ground + 5m & 10m Elevated Volumetric Canyon Layers) Pre-Baked 2.5D DSM Ray-Traced Night Lights!
    float night_t = clamp((0.06 - sdir.y) / 0.12, 0.0, 1.0);
    if (night_t > 0.01 && rt_night > 0.030 && water_mask < 0.85) {
        // Layer 0 (0m ground): sharp streetlamp pools; Layers 1 & 2 (5m + 10m): soft volumetric air glow above streets!
        float nl_0m  = pow(smoothstep(0.08, 0.98, rt_night), 1.85);
        float nl_vol = pow(smoothstep(0.03, 0.92, rt_night), 1.20);
        vec2 lamp_cell = fract(v_world_en * (1.0 / 12.0));
        float d_pt = length(lamp_cell - vec2(0.5));
        float lamp_spot = exp(-d_pt * d_pt * 14.0);
        float pinpoint = mix(0.42 + 0.98 * lamp_spot, 0.88, smoothstep(900.0, 3400.0, v_dist));
        float pool_i = nl_0m * pinpoint * (1.0 - water_mask);
        vec3 lamp_c = mix(vec3(1.00, 0.52, 0.14), vec3(1.00, 0.84, 0.48), clamp(pool_i * 1.10, 0.0, 1.0));
        float hotspot = pow(max(0.0, nl_0m * lamp_spot), 2.2) * 0.55;
        vec3 vol_bloom = mix(vec3(1.00, 0.50, 0.12), vec3(1.00, 0.78, 0.38), nl_vol) * (nl_vol * 0.22 * (1.0 - water_mask));
        pmrf_em += ((base_col * (3.85 * pool_i) + lamp_c * (0.10 * pool_i + hotspot)) * lamp_c + vol_bloom) * night_t;
    }

    // 9. True 3-Layer Analytic Exponential Height Fog + Orographic Peak Mist + Natural Peak Light-Bending!
    //    Layer A: Low-altitude Pyrenean Valley & River Mist (H_v = 290m -> pools luminous mist in valleys & basins!)
    //    Layer B: Tropospheric Regional Aerial Perspective (H_a = 2800m -> crisp multi-range mountain depth separation!)
    //    Layer C: Orographic Mountain Peak & Saddle Fog (1150m..2950m) + Natural Light Bending Around Ridges!
    float dy = v_elev_m - u_cam_alt_m;
    float H_v = 290.0;
    float h_cam_v = max(0.0, u_cam_alt_m - 320.0);
    float d_ov_hv = dy / H_v;
    float int_v = exp(-h_cam_v / H_v) * ((abs(d_ov_hv) < 0.02) ? (1.0 - 0.5 * d_ov_hv) : ((1.0 - exp(-d_ov_hv)) / d_ov_hv));

    float H_a = 2800.0;
    float h_cam_a = max(0.0, u_cam_alt_m);
    float d_ov_ha = dy / H_a;
    float int_a = exp(-h_cam_a / H_a) * ((abs(d_ov_ha) < 0.02) ? (1.0 - 0.5 * d_ov_ha) : ((1.0 - exp(-d_ov_ha)) / d_ov_ha));

    float basin_hum = 1.0 + 0.45 * smoothstep(0.02, 0.35, surf.b) + 0.35 * smoothstep(0.0, 0.55, 1.0 - nao.b);
    float rho = max(u_haze_density, 0.000007);
    float tau_valley = v_dist * (rho * 1.45) * clamp(int_v, 0.0, 1.85) * basin_hum;
    float tau_atmo   = v_dist * (rho * 0.92) * clamp(int_a, 0.0, 1.50);

    // Layer C: Drifting translucent orographic mist hugging Pyrenean peaks, saddles & upper flanks!
    float peak_elev = smoothstep(1150.0, 2150.0, v_elev_m);
    float peak_dist = smoothstep(850.0, 4800.0, v_dist);
    float peak_wisp = 0.58 + 0.84 * textureLod(u_cloud_noise, (v_world_en + vec2(u_time * 12.0, -u_time * 5.0)) * 0.00014, 0.0).r;
    float crest_wrap = smoothstep(0.42, 0.88, nao.b) * smoothstep(0.10, 0.40, slope);
    float peak_band = peak_elev * peak_dist * mix(0.68, 1.38, crest_wrap) * peak_wisp;
    float tau_peak = v_dist * (rho * 1.55) * peak_band * (0.68 + 0.52 * u_cloud_cov);

    float fog_a = clamp(1.0 - exp(-(tau_valley + tau_atmo + tau_peak)), 0.0, 0.90);
    float valley_frac = clamp((tau_valley + tau_peak * 0.72) / max(0.0001, tau_valley + tau_atmo + tau_peak), 0.0, 1.0);

    float cos_th = max(0.0, dot(view_dir, sdir));
    float rayleigh = 0.75 * (1.0 + cos_th * cos_th);
    // Dual-lobe Henyey-Greenstein Mie forward-scattering + Natural Ridge-Wrap Light Bending around mountain peaks!
    float hg_wide  = (1.0 - 0.3844) / (4.0 * 3.14159 * pow(max(0.04, 1.3844 - 1.24 * cos_th), 1.5));
    float hg_tight = (1.0 - 0.7744) / (4.0 * 3.14159 * pow(max(0.02, 1.7744 - 1.76 * cos_th), 1.5));
    float horizon_lift = pow(1.0 - clamp(abs(view_dir.y) * 2.4, 0.0, 1.0), 2.2) * 0.38 * sun_vis;
    float ridge_graz = pow(1.0 - ndv_l, 2.2) * peak_elev * peak_dist;
    float light_bend = (hg_wide * 0.45 + hg_tight * 0.34) * (0.35 + 1.15 * ridge_graz + 0.65 * crest_wrap) * peak_band * sun_vis;
    float sun_shaft = mix(0.46, 1.28, sh_tot);
    float mie_w = clamp((hg_wide * 0.52 + hg_tight * 0.14) * sun_vis * sun_shaft + light_bend + horizon_lift, 0.0, 1.65);

    vec3 ray_col = mix(u_haze_cool * (0.62 + 0.22 * rayleigh), mix(u_haze_cool, vec3(0.78, 0.86, 0.94), 0.42), valley_frac * 0.68);
    vec3 inscatter = mix(ray_col, u_haze_warm * (1.36 * mix(sun_shaft, 1.25, peak_band * 0.55)), clamp(mie_w * 0.82, 0.0, 0.94));
    // Silky luminous diffraction glow bending across backlit & grazing Pyrenean peak silhouettes!
    vec3 peak_rim_bend = u_haze_warm * (light_bend * 0.42 * (1.0 - water_mask));

    vec3 out_col = mix(lit, inscatter, fog_a * 0.90) + peak_rim_bend + (water_glint + pmrf_em) * (1.0 - fog_a * 0.80);
    if (u_debug_lod > 0.005) {
        float lod_f = clamp(round(log2(163840.0 / max(v_node_size, 160.0))), 0.0, 10.0);
        vec3 lod_c = (lod_f >= 9.5) ? vec3(0.95, 0.98, 1.00) : // L10 160m: Ice-White
                     (lod_f >= 8.5) ? vec3(0.08, 0.96, 1.00) : // L9 320m: Cyan
                     (lod_f >= 7.5) ? vec3(0.20, 0.94, 0.46) : // L8 640m: Emerald
                     (lod_f >= 6.5) ? vec3(0.98, 0.80, 0.16) : // L7 1.28km: Gold
                     (lod_f >= 5.5) ? vec3(1.00, 0.42, 0.14) : // L6 2.56km: Orange
                                      vec3(0.64, 0.36, 1.00);  // L<=5 Horizon: Violet
        vec3 diag_tint = mix(lod_c, vec3(1.00, 0.22, 0.78), clamp(v_morph * 0.85, 0.0, 1.0));
        float edge_d = min(min(v_child_uv.x, 1.0 - v_child_uv.x), min(v_child_uv.y, 1.0 - v_child_uv.y));
        float tile_bw = max(fwidth(v_child_uv.x), fwidth(v_child_uv.y)) * 1.7 + 0.003;
        float tile_line = 1.0 - smoothstep(0.0, tile_bw, edge_d);
        vec2 grid_uv = fract(v_child_uv * 16.0);
        float gd = min(min(grid_uv.x, 1.0 - grid_uv.x), min(grid_uv.y, 1.0 - grid_uv.y));
        float gw = max(fwidth(grid_uv.x), fwidth(grid_uv.y)) * 1.15 + 0.01;
        float sub_line = (1.0 - smoothstep(0.0, gw, gd)) * 0.46 * (1.0 - smoothstep(14000.0, 32000.0, v_dist));
        float shade = clamp(dot(final_n, normalize(sdir)) * 0.58 + 0.46, 0.26, 1.0);
        vec3 mixed = mix(out_col, diag_tint * shade, clamp(u_debug_lod * 0.62, 0.0, 0.85));
        mixed = mix(mixed, vec3(1.0, 0.98, 0.92), clamp((tile_line + sub_line) * min(1.0, u_debug_lod * 1.35), 0.0, 1.0));
        out_col = mixed;
    }
    frag_color = vec4(out_col, 1.0);
}
