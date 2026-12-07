#include "aircraft_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

namespace {
inline float det_hash2(int x, int y, int mask, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x & mask) * 374761393u +
                 static_cast<uint32_t>(y & mask) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFu) * (1.0f / 65536.0f);
}

inline float det_noise(float u, float v, int period, uint32_t seed) {
    const float fx = u * static_cast<float>(period);
    const float fy = v * static_cast<float>(period);
    const int ix = static_cast<int>(std::floor(fx));
    const int iy = static_cast<int>(std::floor(fy));
    const float tx = fx - ix;
    const float ty = fy - iy;
    const float sx = tx * tx * (3.0f - 2.0f * tx);
    const float sy = ty * ty * (3.0f - 2.0f * ty);
    const int mask = period - 1;
    const float a = det_hash2(ix, iy, mask, seed);
    const float b = det_hash2(ix + 1, iy, mask, seed);
    const float c = det_hash2(ix, iy + 1, mask, seed);
    const float d = det_hash2(ix + 1, iy + 1, mask, seed);
    return std::lerp(std::lerp(a, b, sx), std::lerp(c, d, sx), sy);
}

int classify_cockpit_material(const GlbSubmesh &sm, const AircraftPackage &pkg) {
    if (const auto it = pkg.material_classes.find(sm.material_name); it != pkg.material_classes.end()) {
        return it->second;
    }
    const auto &n = sm.material_name;
    if (n.find("Leather") != std::string::npos || n.find("Glare") != std::string::npos ||
        n.find("Yoke") != std::string::npos || n.find("Seat") != std::string::npos ||
        n.find("vinyl") != std::string::npos || n.find("Vinyl") != std::string::npos ||
        n.find("upholstery") != std::string::npos) {
        return 0; // Pebble leather / glareshield vinyl
    }
    if (n.find("Panel") != std::string::npos || n.find("Avionics") != std::string::npos ||
        n.find("Brushed") != std::string::npos || n.find("powder coat") != std::string::npos) {
        return 1; // Brushed anodized aluminum panel
    }
    if (n.find("Bezel") != std::string::npos || n.find("Knob") != std::string::npos ||
        n.find("fittings") != std::string::npos || sm.metallic >= 0.30f) {
        return 3; // Machined / powder-coated metal
    }
    return 2; // Molded ABS / headliner fabric
}
} // namespace

void AircraftAndHud::ensure_cockpit_detail_textures() {
    if (cockpit_detail_arr_) return;
    constexpr int kSz = 512;
    constexpr int kLayers = 4;
    std::vector<float> height(kSz * kSz);
    std::vector<uint8_t> rgba(static_cast<size_t>(kSz) * kSz * kLayers * 4);

    for (int layer = 0; layer < kLayers; ++layer) {
        for (int y = 0; y < kSz; ++y) {
            const float v = static_cast<float>(y) / static_cast<float>(kSz);
            for (int x = 0; x < kSz; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(kSz);
                float h = 0.5f;
                if (layer == 0) {
                    // Pebble leather / vinyl grain
                    const float n0 = det_noise(u, v, 64, 11u);
                    const float n1 = det_noise(u, v, 128, 29u);
                    const float dome = 1.0f - std::abs(n0 * 2.0f - 1.0f);
                    h = dome * 0.68f + n1 * 0.32f;
                } else if (layer == 1) {
                    // Directional brushed anodized aluminum
                    const float streak = det_noise(u * 0.25f, v, 256, 47u);
                    const float fine = det_noise(u, v, 256, 73u);
                    h = streak * 0.72f + fine * 0.28f;
                } else if (layer == 2) {
                    // Molded ABS / fine headliner twill weave
                    const float tw_a = std::sin((u + v) * 128.0f * 6.2831853f) * 0.5f + 0.5f;
                    const float tw_b = std::sin((u - v) * 128.0f * 6.2831853f) * 0.5f + 0.5f;
                    const float n = det_noise(u, v, 128, 91u);
                    h = (tw_a * 0.35f + tw_b * 0.35f + n * 0.30f);
                } else {
                    // Satin machined metal micro-finish
                    const float rad = det_noise(u, v * 0.5f, 256, 113u);
                    const float bead = det_noise(u, v, 256, 137u);
                    h = rad * 0.55f + bead * 0.45f;
                }
                height[static_cast<size_t>(y) * kSz + x] = h;
            }
        }
        const float n_scale = (layer == 0) ? 4.2f : (layer == 1 ? 2.4f : (layer == 2 ? 3.0f : 1.8f));
        for (int y = 0; y < kSz; ++y) {
            const int ym = (y - 1 + kSz) & (kSz - 1);
            const int yp = (y + 1) & (kSz - 1);
            for (int x = 0; x < kSz; ++x) {
                const int xm = (x - 1 + kSz) & (kSz - 1);
                const int xp = (x + 1) & (kSz - 1);
                const float h = height[static_cast<size_t>(y) * kSz + x];
                const float dx = (height[static_cast<size_t>(y) * kSz + xp] - height[static_cast<size_t>(y) * kSz + xm]) * n_scale;
                const float dy = (height[static_cast<size_t>(yp) * kSz + x] - height[static_cast<size_t>(ym) * kSz + x]) * n_scale;
                const float inv_l = 1.0f / std::sqrt(dx * dx + dy * dy + 1.0f);
                const float nx = (-dx * inv_l) * 0.5f + 0.5f;
                const float ny = (-dy * inv_l) * 0.5f + 0.5f;
                const float rough_d = std::clamp(0.5f + (0.5f - h) * 0.45f, 0.0f, 1.0f);
                const float ao = std::clamp(0.84f + h * 0.16f, 0.0f, 1.0f);
                const size_t dst = (static_cast<size_t>(layer) * kSz * kSz + static_cast<size_t>(y) * kSz + x) * 4;
                rgba[dst + 0] = static_cast<uint8_t>(std::clamp(nx, 0.0f, 1.0f) * 255.0f);
                rgba[dst + 1] = static_cast<uint8_t>(std::clamp(ny, 0.0f, 1.0f) * 255.0f);
                rgba[dst + 2] = static_cast<uint8_t>(rough_d * 255.0f);
                rgba[dst + 3] = static_cast<uint8_t>(ao * 255.0f);
            }
        }
    }

    int mips = 1;
    for (int m = kSz; m > 1; m >>= 1) ++mips;
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &cockpit_detail_arr_);
    glTextureStorage3D(cockpit_detail_arr_, mips, GL_RGBA8, kSz, kSz, kLayers);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage3D(cockpit_detail_arr_, 0, 0, 0, 0, kSz, kSz, kLayers, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glGenerateTextureMipmap(cockpit_detail_arr_);
    glTextureParameteri(cockpit_detail_arr_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(cockpit_detail_arr_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(cockpit_detail_arr_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(cockpit_detail_arr_, GL_TEXTURE_WRAP_T, GL_REPEAT);
    float max_aniso = 4.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &max_aniso);
    glTextureParameterf(cockpit_detail_arr_, GL_TEXTURE_MAX_ANISOTROPY, std::clamp(max_aniso, 4.0f, 16.0f));
}

std::string AircraftAndHud::visual_node_name(const GlbMeshData &mesh, const char *fallback) const {
    const bool cockpit = &mesh == &ckpt_mesh_;
    const std::string key = std::string("node.") + (cockpit ? "cockpit_" : "exterior_") + fallback;
    if (const auto it = aircraft_.nodes.find(key.substr(5)); it != aircraft_.nodes.end()) return it->second;
    return fallback;
}


void AircraftAndHud::draw_glb(
    const GlbMeshData &mesh,
    const Mat4 &vp, const Mat4 &root_world, const Mat4 &root_cam_rel,
    const std::vector<Mat4> &node_anim,
    const std::vector<float> &node_alpha,
    const std::vector<float> &node_emiss,
    const AtmosphereState &atmo, GLuint refl_env_tex, bool is_interior, float sim_time_sec,
    bool output_resolution,
    GLuint ext_hdr_tex, const Mat4 *ext_refl_vp
) {
    if (!mesh.vao || mesh.submeshes.empty() || mesh.nodes.empty()) return;

    // Resolve hierarchical node world matrices once per frame (reusing scratch buffers -> zero heap allocs!)
    const size_t nn = mesh.nodes.size();
    thread_local std::vector<Mat4> local_m, world_m;
    thread_local std::vector<uint8_t> done;
    local_m.resize(nn);
    world_m.resize(nn);
    done.assign(nn, 0);
    for (size_t i = 0; i < nn; i++) {
        local_m[i] = (i < node_anim.size()) ? (mesh.nodes[i].base_local * node_anim[i]) : mesh.nodes[i].base_local;
    }
    auto eval_node = [&](auto &&self, size_t i) -> const Mat4 & {
        if (done[i]) return world_m[i];
        int p = mesh.nodes[i].parent;
        world_m[i] = (p >= 0 && static_cast<size_t>(p) < nn) ? (self(self, static_cast<size_t>(p)) * local_m[i]) : local_m[i];
        done[i] = 1;
        return world_m[i];
    };
    for (size_t i = 0; i < nn; i++) eval_node(eval_node, i);
    if (is_interior) {
        last_ckpt_vp_ = vp;
        last_ckpt_root_ = root_world;
        last_ckpt_world_m_ = world_m;
        last_ckpt_valid_ = true;
    }

    glUseProgram(ac_prog_);
    glUniform3f(u_ac_sun_, atmo.sun_dir.x, atmo.sun_dir.y, atmo.sun_dir.z);
    glUniform3f(u_ac_cool_, atmo.haze_cool.x, atmo.haze_cool.y, atmo.haze_cool.z);
    glUniform3f(u_ac_warm_, atmo.haze_warm.x, atmo.haze_warm.y, atmo.haze_warm.z);
    glUniform1f(u_ac_int_, is_interior ? 1.0f : 0.0f);
    glUniform1i(u_ac_detail_, graphics_settings_.aircraft_detail);
    glUniform1i(u_ac_native_output_, output_resolution ? 1 : 0);
    glUniform1f(u_ac_output_exposure_, atmo.exposure);
    glUniform1i(u_ac_output_lut_, 6);
    const bool f3_ultra = graphics_settings_.quality_preset == 2;
    if (u_ac_ultra_ >= 0) glUniform1i(u_ac_ultra_, f3_ultra ? 1 : 0);
    if (u_ac_sun_ac_ >= 0) {
        const Vec3 sx{root_world.m[0], root_world.m[1], root_world.m[2]};
        const Vec3 sy{root_world.m[4], root_world.m[5], root_world.m[6]};
        const Vec3 sz{root_world.m[8], root_world.m[9], root_world.m[10]};
        const Vec3 sun_ac = normalize(Vec3{dot(sx, atmo.sun_dir), dot(sy, atmo.sun_dir), dot(sz, atmo.sun_dir)});
        glUniform3f(u_ac_sun_ac_, sun_ac.x, sun_ac.y, sun_ac.z);
    }
    const bool ext_ssr_on = !is_interior && f3_ultra && ext_hdr_tex != 0 && ext_refl_vp != nullptr;
    if (ext_ssr_on) {
        if (u_ac_refl_vp_ >= 0) glUniformMatrix4fv(u_ac_refl_vp_, 1, GL_FALSE, ext_refl_vp->m);
        glBindTextureUnit(7, ext_hdr_tex);
    } else {
        const Vec3 refl_cam_off{
            root_world.m[12] - root_cam_rel.m[12],
            root_world.m[13] - root_cam_rel.m[13],
            root_world.m[14] - root_cam_rel.m[14]
        };
        const Mat4 refl_vp = vp * Mat4::translate(refl_cam_off);
        if (u_ac_refl_vp_ >= 0) glUniformMatrix4fv(u_ac_refl_vp_, 1, GL_FALSE, refl_vp.m);
    }
    const int gi_tier = (output_resolution && is_interior && ssr_backdrop_valid_)
        ? std::clamp(graphics_settings_.quality_preset, 0, 2)
        : -1;
    const bool ssr_on = (gi_tier >= 1);
    if (u_ac_ssr_enabled_ >= 0) glUniform1i(u_ac_ssr_enabled_, ssr_on ? 1 : 0);
    if (u_ac_gi_tier_ >= 0) glUniform1i(u_ac_gi_tier_, gi_tier);
    if (u_ac_ext_ssr_ >= 0) glUniform1i(u_ac_ext_ssr_, ext_ssr_on ? 1 : 0);
    if (u_ac_canopy_center_ >= 0) glUniform3f(u_ac_canopy_center_, canopy_center_ac_.x, canopy_center_ac_.y, canopy_center_ac_.z);
    if (u_ac_canopy_inv_ext_ >= 0) glUniform3f(u_ac_canopy_inv_ext_, canopy_inv_ext_ac_.x, canopy_inv_ext_ac_.y, canopy_inv_ext_ac_.z);
    if (u_ac_canopy_continuous_ >= 0) glUniform1i(u_ac_canopy_continuous_, aircraft_.canopy_continuous ? 1 : 0);
    const float ckpt_lit = is_interior
        ? (systems_.is_light_powered(4) ? (systems_.is_starter_cranking() ? 0.56f : 1.0f) : 0.0f)
        : 1.0f;
    if (u_ac_ckpt_lit_ >= 0) glUniform1f(u_ac_ckpt_lit_, ckpt_lit);
    glUniform1i(u_ac_rain_luts_, (windshield_rain_front_tex_ ? 1 : 0) | (windshield_rain_side_tex_ ? 2 : 0));
    if (is_interior && graphics_settings_.aircraft_detail != 0) {
        ensure_cockpit_detail_textures();
        if (cockpit_detail_arr_) glBindTextureUnit(11, cockpit_detail_arr_);
        if (u_ac_ckpt_detail_arr_ >= 0) glUniform1i(u_ac_ckpt_detail_arr_, 11);
    }
    glBindVertexArray(mesh.vao);
    // Pass full coupled body-axis airflow (JSBSim TAS + ambient wind + propwash) computed in render_aircraft_3d.
    const float relative_airspeed = rain_airspeed_mps_;

    // Pass 0: opaque submeshes; Pass 1: translucent glass, sun visors & spinning prop blur disc
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
        }
        for (const auto &sm : mesh.submeshes) {
            size_t ni = static_cast<size_t>(std::max(0, sm.node_idx));
            float amul = (ni < node_alpha.size()) ? node_alpha[ni] : 1.0f;
            if (amul < 0.02f) continue;
            bool trans = (sm.base_color.w * amul) < 0.96f;
            if ((pass == 0 && trans) || (pass == 1 && !trans)) continue;

            Mat4 m_world = root_world * world_m[ni];
            Mat4 m_cam   = root_cam_rel * world_m[ni];
            Mat4 mvp     = vp * m_world;
            float emul = (ni < node_emiss.size()) ? node_emiss[ni] : 1.0f;

            glUniformMatrix4fv(u_ac_mvp_,   1, GL_FALSE, mvp.m);
            glUniformMatrix4fv(u_ac_model_, 1, GL_FALSE, m_cam.m);
            if (u_ac_node_ >= 0) glUniformMatrix4fv(u_ac_node_, 1, GL_FALSE, world_m[ni].m);
            const float d_nose = static_cast<float>(std::clamp(std::max(dmg_nose_, prop_nicks_ * 0.45), 0.0, 1.0));
            const float d_wl   = static_cast<float>(std::clamp(dmg_wing_l_, 0.0, 1.0));
            const float d_wr   = static_cast<float>(std::clamp(dmg_wing_r_, 0.0, 1.0));
            const float d_tail = static_cast<float>(std::clamp(dmg_tail_, 0.0, 1.0));
            const float scorch = static_cast<float>(std::clamp(
                dmg_nose_ * 0.65 + (systems_.get_cht_f() > 445.0 ? (systems_.get_cht_f() - 445.0) / 55.0 : 0.0) +
                systems_.get_cylinder_wear() * 0.40 + (systems_.has_overtemp_failure() ? 0.85 : 0.0), 0.0, 1.0));
            if (u_ac_dmg_zones_ >= 0) glUniform4f(u_ac_dmg_zones_, d_nose, d_wl, d_wr, d_tail);
            if (u_ac_dmg_extra_ >= 0) {
                glUniform4f(u_ac_dmg_extra_, static_cast<float>(std::clamp(damage_, 0.0, 1.0)),
                            static_cast<float>(std::clamp(windshield_crack_, 0.0, 1.0)),
                            scorch, is_interior ? 1.0f : 0.0f);
            }
            glBindTextureUnit(0, sm.albedo_tex ? sm.albedo_tex : white_tex_);
            glBindTextureUnit(1, sm.normal_tex ? sm.normal_tex : white_tex_);
            glBindTextureUnit(2, sm.mr_tex     ? sm.mr_tex     : white_tex_);
            glBindTextureUnit(3, refl_env_tex  ? refl_env_tex  : white_tex_);
            glBindTextureUnit(4, windshield_rain_front_tex_ ? windshield_rain_front_tex_ : white_tex_);
            glBindTextureUnit(5, windshield_rain_side_tex_ ? windshield_rain_side_tex_ : white_tex_);
            // Pair electrical bus, avionics master, and starter voltage dip directly to 3D cockpit visuals!
            Vec4 tint = sm.base_color;
            Vec3 em_ovr{sm.emissive_col.x * emul, sm.emissive_col.y * emul, sm.emissive_col.z * emul};
            if (is_interior) {
                const bool avn1_on = systems_.is_avionics_bus_powered(1);
                const bool avn2_on = systems_.is_avionics_bus_powered(2);
                const bool inst_lit = systems_.is_light_powered(4);
                const float crank_dip = systems_.is_starter_cranking() ? 0.56f : 1.0f;
                if (sm.material_name == "AvionicsStack") {
                    if (!avn1_on && !avn2_on) {
                        tint.x *= 0.14f; tint.y *= 0.14f; tint.z *= 0.16f;
                        em_ovr = {};
                    } else {
                        em_ovr = em_ovr * crank_dip;
                    }
                } else if (sm.material_name == "SteamDials" || sm.material_name == "GaugeNeedle" ||
                           sm.material_name == "RotatingCards") {
                    em_ovr = em_ovr * (inst_lit ? crank_dip : 0.0f);
                } else if (inst_lit &&
                           (sm.emissive_col.x + sm.emissive_col.y + sm.emissive_col.z) <= 0.01f &&
                           (sm.material_name.find("instrument") != std::string::npos ||
                            sm.material_name.find("operational") != std::string::npos ||
                            sm.material_name.find("normal operating") != std::string::npos ||
                            sm.material_name.find("safety controls") != std::string::npos)) {
                    em_ovr = Vec3{tint.x * 0.85f, tint.y * 0.72f, tint.z * 0.52f} * crank_dip;
                }
            }
            glUniform4f(u_ac_tint_, tint.x, tint.y, tint.z, tint.w);
            if (u_ac_ckpt_mat_class_ >= 0) glUniform1i(u_ac_ckpt_mat_class_, is_interior ? classify_cockpit_material(sm, aircraft_) : 2);
            glUniform4f(u_ac_pbr_, sm.metallic, sm.roughness, sm.normal_tex ? 1.0f : 0.0f, sm.mr_tex ? 1.0f : 0.0f);
            glUniform3f(u_ac_em_, em_ovr.x, em_ovr.y, em_ovr.z);
            glUniform1f(u_ac_alpha_, amul);
            const float livery_id = (sm.material_name == "Fuselage paint and continuous coachline")
                ? 2.0f
                : (!is_interior
                       ? (sm.material_name == "Warm white painted aluminum"
                              ? 2.0f
                              : ((sm.material_name == "C172_Airframe_CCBY" || ni == 0) ? 1.0f : 0.0f))
                       : 0.0f);
            glUniform1f(u_ac_livery_, livery_id);
            glUniform1i(u_ac_unlit_, sm.unlit);
            glUniform1f(u_ac_baked_reflection_,
                (sm.material_name == "C172S baked cabin" ||
                 sm.material_name == "C172S baked PBR instrument panel") ? 1.0f : 0.0f);
            const int glass_mode = is_interior
                ? (mesh.nodes[ni].name == visual_node_name(mesh, "Windshield") ? 2 :
                   mesh.nodes[ni].name == visual_node_name(mesh, "Cabin glazing") ? 1 : 0)
                : 0;
            glUniform1i(u_ac_cabin_glass_, glass_mode);
            const float glass_rain_mm = (last_air_.precipitation_mm_hr >= 0.70) ? static_cast<float>(last_air_.precipitation_mm_hr) : 0.0f;
            glUniform3f(u_ac_glass_weather_, glass_rain_mm, sim_time_sec, relative_airspeed);
            if (u_ac_glass_flow_f_ >= 0) {
                glUniform4f(u_ac_glass_flow_f_, rain_flow_front_.x, rain_flow_front_.y,
                            rain_vel_front_.x, rain_vel_front_.y);
            }
            if (u_ac_glass_flow_s_ >= 0) {
                glUniform4f(u_ac_glass_flow_s_, rain_flow_side_.x, rain_flow_side_.y,
                            rain_vel_side_.x, rain_vel_side_.y);
            }
            const float defrost_clear = std::clamp(static_cast<float>((systems_.get_oil_temp_f() - 120.0) / 55.0), 0.0f, 1.0f);
            const float wet_sheen = std::clamp(static_cast<float>(last_air_.precipitation_mm_hr / 6.0), 0.0f, 1.0f);
            glUniform4f(u_ac_glass_fx_, windscreen_frost_, cabin_mist_,
                        static_cast<float>(windshield_dirt_), last_air_.snow_factor);
            glUniform4f(u_ac_plane_wx_, airframe_ice01_, last_air_.lightning_flash, defrost_clear, wet_sheen);
            if (u_ac_glass_wiper_ >= 0) {
                glUniform4f(u_ac_glass_wiper_, wiper_pos_, std::fmod(wiper_phase_, 2.0f * PI_F),
                            wiper_park_age_s_, std::min(wiper_phase_, 14.0f));
            }
            if (u_ac_win_sim_ >= 0) glUniform1i(u_ac_win_sim_, 8);
            if (u_ac_win_sim_s_ >= 0) glUniform1i(u_ac_win_sim_s_, 9);
            if (u_ac_win_sim_r_ >= 0) glUniform1i(u_ac_win_sim_r_, 10);
            glBindTextureUnit(8, windshield_sim_tex_[0][win_sim_ping_[0]] ? windshield_sim_tex_[0][win_sim_ping_[0]] : white_tex_);
            glBindTextureUnit(9, windshield_sim_tex_[1][win_sim_ping_[1]] ? windshield_sim_tex_[1][win_sim_ping_[1]] : white_tex_);
            glBindTextureUnit(10, windshield_sim_tex_[2][win_sim_ping_[2]] ? windshield_sim_tex_[2][win_sim_ping_[2]] : white_tex_);

            if (sm.double_sided || glass_mode != 0) glDisable(GL_CULL_FACE);
            else glEnable(GL_CULL_FACE);
            glDrawElementsBaseVertex(
                GL_TRIANGLES, static_cast<GLsizei>(sm.index_count), GL_UNSIGNED_INT,
                reinterpret_cast<const void *>(static_cast<uintptr_t>(sm.first_index) * sizeof(uint32_t)),
                sm.base_vertex
            );
        }
        if (pass == 0 && is_interior && aircraft_.has_wipers && wiper_vao_ && wiper_idx_count_ > 0) {
            draw_wipers(vp, root_world, root_cam_rel);
        }
        if (pass == 1) {
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
        }
    }
    glEnable(GL_CULL_FACE);
    glBindVertexArray(0);
}

void AircraftAndHud::apply_damage_rig(std::vector<Mat4> &anim, float flaps_rad, float ail, float elv, float trm, float rud) const {
    auto set_node = [this](const GlbMeshData &m, std::vector<Mat4> &dst, const char *name, const Mat4 &xf) {
        const std::string mapped = visual_node_name(m, name);
        auto it = m.node_index.find(mapped);
        if (it != m.node_index.end() && static_cast<size_t>(it->second) < dst.size()) dst[static_cast<size_t>(it->second)] = xf;
    };
    const float pn = static_cast<float>(std::clamp(prop_nicks_, 0.0, 1.0));
    const float ga = static_cast<float>(std::clamp(gear_alignment_, -1.0, 1.0));
    const float wl = static_cast<float>(std::clamp(dmg_wing_l_, 0.0, 1.0));
    const float wr = static_cast<float>(std::clamp(dmg_wing_r_, 0.0, 1.0));
    const float td = static_cast<float>(std::clamp(dmg_tail_, 0.0, 1.0));
    const float gd = static_cast<float>(std::clamp(std::max(std::abs(ga) * 0.8, damage_ * 0.45), 0.0, 1.0));

    // Real structural node deformation, gear collapse, wing G-flex & detached ballistic tumbling debris!
    auto find_broken = [&](const char *name) -> const BrokenPart * {
        for (const auto &bp : broken_parts_) {
            if (bp.detached && bp.node == name) return &bp;
        }
        return nullptr;
    };
    const float g_flex = static_cast<float>(std::clamp((fdm_.state().g_load - 1.0) * 0.018, -0.04, 0.09));

    auto is_child_of = [this](const GlbMeshData &m, const char *child, const char *parent) {
        auto ci = m.node_index.find(visual_node_name(m, child));
        auto pi = m.node_index.find(visual_node_name(m, parent));
        return ci != m.node_index.end() && pi != m.node_index.end() &&
               static_cast<size_t>(ci->second) < m.nodes.size() &&
               m.nodes[static_cast<size_t>(ci->second)].parent == pi->second;
    };
    const float wob = (pn > 0.06f && prop_angle_rad_ > 0.0f && !broken_prop_) ? (pn * 0.045f) : 0.0f;
    set_node(ext_mesh_, anim, "PropHub",
             Mat4::rotate_yxz(wob, wob * 0.6f, broken_prop_ ? 0.35f : prop_angle_rad_));
    if (const auto *bp = find_broken("PropBlades")) {
        set_node(ext_mesh_, anim, "PropBlades",
                 Mat4::translate(bp->pos_off) * Mat4::rotate_yxz(bp->rot.y, bp->rot.x, bp->rot.z));
    } else if (broken_prop_) {
        set_node(ext_mesh_, anim, "PropBlades", Mat4::rotate_yxz(0.23f, 0.78f, -0.37f));
    } else if (is_child_of(ext_mesh_, "PropBlades", "PropHub")) {
        // PropBlades is parented under PropHub and inherits its Z-axis spin.
        set_node(ext_mesh_, anim, "PropBlades", Mat4::identity());
    } else {
        // Sibling PropBlades: share the JSBSim propeller shaft Z-rotation.
        set_node(ext_mesh_, anim, "PropBlades", Mat4::rotate_yxz(wob, wob * 0.6f, prop_angle_rad_));
    }

    if (const auto *bp = find_broken("Wing_L")) {
        set_node(ext_mesh_, anim, "Wing_L",
                 Mat4::translate(bp->pos_off) * Mat4::rotate_yxz(bp->rot.y, bp->rot.x, bp->rot.z));
    } else {
        set_node(ext_mesh_, anim, "Wing_L", Mat4::rotate_yxz(-wl * 0.14f, wl * 0.08f, -(g_flex + wl * 0.22f)));
    }
    if (const auto *bp = find_broken("Wing_R")) {
        set_node(ext_mesh_, anim, "Wing_R",
                 Mat4::translate(bp->pos_off) * Mat4::rotate_yxz(bp->rot.y, bp->rot.x, bp->rot.z));
    } else {
        set_node(ext_mesh_, anim, "Wing_R", Mat4::rotate_yxz(+wr * 0.14f, wr * 0.08f, +(g_flex + wr * 0.22f)));
    }
    if (const auto *bp = find_broken("Tail")) {
        set_node(ext_mesh_, anim, "Tail",
                 Mat4::translate(bp->pos_off) * Mat4::rotate_yxz(bp->rot.y, bp->rot.x, bp->rot.z));
    } else if (td > 0.02f) {
        set_node(ext_mesh_, anim, "Tail", Mat4::rotate_yxz(td * 0.16f, td * 0.18f, td * 0.14f));
    }

    if (const auto *bp = find_broken("NoseGear")) {
        set_node(ext_mesh_, anim, "NoseGear",
                 Mat4::translate(bp->pos_off) * Mat4::rotate_yxz(bp->rot.y, bp->rot.x, bp->rot.z));
    } else if (broken_gear_n_) {
        set_node(ext_mesh_, anim, "NoseGear", Mat4::translate({0.0f, 0.34f, 0.28f}) * Mat4::rotate_yxz(0.25f, 1.25f, 0.20f));
    } else {
        set_node(ext_mesh_, anim, "NoseGear",
                 Mat4::rotate_yxz(-rud * 18.0f * DEG2RAD_F + ga * 0.46f, gd * 0.18f, gd * 0.28f));
    }
    if (broken_gear_l_) {
        set_node(ext_mesh_, anim, "Gear_L", Mat4::translate({0.22f, 0.42f, 0.18f}) * Mat4::rotate_yxz(-0.20f, 0.35f, -1.18f));
    }
    if (broken_gear_r_) {
        set_node(ext_mesh_, anim, "Gear_R", Mat4::translate({-0.22f, 0.42f, 0.18f}) * Mat4::rotate_yxz(+0.20f, 0.35f, +1.18f));
    }

    set_node(ext_mesh_, anim, "Flap_L",    Mat4::rotate_yxz(0.0f, flaps_rad + wl * 0.16f, wl * 0.08f));
    set_node(ext_mesh_, anim, "Flap_R",    Mat4::rotate_yxz(0.0f, flaps_rad + wr * 0.16f, -wr * 0.08f));
    set_node(ext_mesh_, anim, "Aileron_L", Mat4::rotate_yxz(0.0f, +ail * 20.0f * DEG2RAD_F - wl * 0.20f, 0.0f));
    set_node(ext_mesh_, anim, "Aileron_R", Mat4::rotate_yxz(0.0f, -ail * 20.0f * DEG2RAD_F - wr * 0.20f, 0.0f));
    set_node(ext_mesh_, anim, "Elevator",  Mat4::rotate_yxz(0.0f, -elv * 22.0f * DEG2RAD_F + td * 0.14f, td * 0.06f));
    set_node(ext_mesh_, anim, "TrimTab",   Mat4::rotate_yxz(0.0f, +trm * 15.0f * DEG2RAD_F, 0.0f));
    set_node(ext_mesh_, anim, "Rudder",    Mat4::rotate_yxz(+rud * 24.0f * DEG2RAD_F + td * 0.18f, 0.0f, td * 0.05f));
}

void AircraftAndHud::render_aircraft_shadow(GLuint prog, GLint u_model, GLint u_use_model,
                                            const Vec3 &ac_offset, float heading_deg, float pitch_deg, float roll_deg) {
    if (!prog || !ext_mesh_.vao || ext_mesh_.submeshes.empty() || ext_mesh_.nodes.empty()) return;
    const size_t nn = ext_mesh_.nodes.size();
    thread_local std::vector<Mat4> local_m, world_m, node_anim;
    thread_local std::vector<uint8_t> done;
    node_anim.assign(nn, Mat4::identity());
    apply_damage_rig(node_anim, 0.0f,
                     static_cast<float>(st_.aileron), static_cast<float>(st_.elevator),
                     0.0f, static_cast<float>(st_.rudder));
    local_m.resize(nn);
    world_m.resize(nn);
    done.assign(nn, 0);
    for (size_t i = 0; i < nn; ++i) {
        local_m[i] = ext_mesh_.nodes[i].base_local * node_anim[i];
    }
    auto eval_node = [&](auto &&self, size_t i) -> const Mat4 & {
        if (done[i]) return world_m[i];
        int p = ext_mesh_.nodes[i].parent;
        world_m[i] = (p >= 0 && static_cast<size_t>(p) < nn) ? (self(self, static_cast<size_t>(p)) * local_m[i]) : local_m[i];
        done[i] = 1;
        return world_m[i];
    };
    for (size_t i = 0; i < nn; ++i) eval_node(eval_node, i);

    const Mat4 root = Mat4::translate(ac_offset) *
                      Mat4::rotate_yxz(-heading_deg * DEG2RAD_F, pitch_deg * DEG2RAD_F, -roll_deg * DEG2RAD_F);
    glUseProgram(prog);
    glUniform1i(u_use_model, 1);
    glBindVertexArray(ext_mesh_.vao);
    for (const auto &sm : ext_mesh_.submeshes) {
        if (sm.base_color.w < 0.90f) continue;
        size_t ni = static_cast<size_t>(std::max(0, sm.node_idx));
        Mat4 m = root * world_m[ni];
        glUniformMatrix4fv(u_model, 1, GL_FALSE, m.m);
        glDrawElements(GL_TRIANGLES, sm.index_count, GL_UNSIGNED_INT,
                       reinterpret_cast<const void *>(static_cast<size_t>(sm.first_index) * sizeof(uint32_t)));
    }
}

void AircraftAndHud::render_aircraft_3d(const Mat4 &vp, const Vec3 &cam_off, const AtmosphereState &atmo,
                                        GLuint refl_env_tex, float sim_time_sec,
                                        bool output_resolution, GLuint output_lut_tex,
                                        GLuint backdrop_hdr_tex,
                                        GLuint ext_hdr_tex, const Mat4 *ext_refl_vp) {
    if (st_.view_mode == 2) return; // Free cam
    update_windshield_sim_buffers();
    Mat4 ac_rot = Mat4::rotate_yxz(
        static_cast<float>(-st_.heading_deg * DEG2RAD_D),
        static_cast<float>(st_.pitch_deg * DEG2RAD_D),
        static_cast<float>(-st_.roll_deg * DEG2RAD_D)
    );

    const nspain::FlightState &fs = fdm_.state();
    const float rdt = (prev_render_t_ >= 0.0f) ? std::clamp(sim_time_sec - prev_render_t_, 0.0f, 0.08f) : 0.016f;
    prev_render_t_ = sim_time_sec;
    const bool cranking = systems_.is_starter_cranking();
    const bool sputtering = systems_.is_sputtering();
    float rpm = (st_.visual_rpm_override >= 0.0)
        ? static_cast<float>(st_.visual_rpm_override)
        : static_cast<float>(std::max(0.0, fs.rpm));
    // Real continuous propeller spin: frozen when stopped, rhythmic compression-stroke chug when cranking!
    float eff_prop_rpm = rpm;
    if (st_.visual_rpm_override < 0.0 && cranking && eff_prop_rpm < 140.0f) {
        eff_prop_rpm = 115.0f * (0.55f + 0.45f * std::sin(sim_time_sec * 13.0f));
    }
    if (eff_prop_rpm > 5.0f) {
        prop_angle_rad_ = std::fmod(prop_angle_rad_ + rdt * eff_prop_rpm * (2.0f * PI_F / 60.0f), 2.0f * PI_F);
    }
    {
        // Physically coupled windshield & side-window rain flow from 3D attitude (gravity projection),
        // true body-frame airspeed + ambient atmospheric wind (headwind, crosswind, updrafts), and propwash.
        const Vec3 body_right{ac_rot.m[0], ac_rot.m[1], ac_rot.m[2]};
        const Vec3 body_up{ac_rot.m[4], ac_rot.m[5], ac_rot.m[6]};
        const Vec3 body_fwd{-ac_rot.m[8], -ac_rot.m[9], -ac_rot.m[10]};
        const Vec3 v_wind_gl{
            static_cast<float>(last_air_.wind_east_mps),
            static_cast<float>(last_air_.wind_up_mps),
            static_cast<float>(-last_air_.wind_north_mps)
        };
        const Vec3 v_ac_gl{
            static_cast<float>(st_.vel_east_mps),
            static_cast<float>(st_.vsi_mps),
            static_cast<float>(-st_.vel_north_mps)
        };
        const Vec3 rel_air_gl = v_wind_gl - v_ac_gl; // Air velocity relative to aircraft in GL ENU
        const float kin_cross = dot(rel_air_gl, body_right);
        const float kin_head  = -dot(rel_air_gl, body_fwd);
        const float kin_up    = dot(rel_air_gl, body_up);

        const float jsb_tas = st_.slew_fast
            ? static_cast<float>(std::max(0.0, st_.speed_mps))
            : static_cast<float>(std::max(0.0, fs.tas_kt) * 0.514444);
        const float beta_r = st_.slew_fast ? 0.0f : static_cast<float>(std::clamp(fs.beta_deg, -45.0, 45.0) * DEG2RAD_D);
        const float jsb_cross = st_.slew_fast ? kin_cross : -std::sin(beta_r) * jsb_tas;

        // Unify parked/static/slew relative wind with JSBSim flight airspeed & real-time atmospheric gusts
        const float air_active = std::clamp((jsb_tas - 3.0f) / 10.0f, 0.0f, 1.0f);
        const float fwd_air_mps = (std::max)(std::lerp(kin_head, jsb_tas, air_active), -14.0f);
        const float gust_u = static_cast<float>(last_air_.p_turb_rps * 3.2 + last_air_.r_turb_rps * 2.4);
        const float gust_v = static_cast<float>(last_air_.q_turb_rps * 2.6);
        const float cross_air_mps = std::lerp(kin_cross, jsb_cross, air_active * 0.65f) + gust_u;

        const float prop01 = st_.slew_fast ? 0.0f : std::clamp((eff_prop_rpm - 420.0f) / 1880.0f, 0.0f, 1.0f);
        const float propwash_mps = prop01 * 16.5f;
        const float v_axial_front = std::max(0.0f, fwd_air_mps + propwash_mps - 0.35f * std::max(0.0f, -kin_up));
        const float v_total_front = std::hypot(v_axial_front, cross_air_mps * 0.65f);
        const float v_side_eff    = std::max(0.0f, fwd_air_mps) + propwash_mps * 0.30f + std::abs(cross_air_mps) * 0.28f;

        rain_airspeed_mps_ = v_total_front;
        rain_cross_mps_    = cross_air_mps;
        rain_propwash01_   = prop01;
        rain_speed01_      = std::clamp((v_total_front - 3.5f) / 50.0f, 0.0f, 1.0f);

        const float grav_front_u = -body_right.y;
        const float grav_front_v = 0.75f * (-body_up.y) + 0.66f * body_fwd.y; // +v downward along sloped windshield
        const float q_front = std::pow(std::clamp(v_axial_front / 26.0f, 0.0f, 3.8f), 1.45f);
        const float q_cross = cross_air_mps * (0.015f + 0.012f * std::sqrt(v_axial_front + std::abs(cross_air_mps) + 1.0f));
        const float q_side  = std::pow(std::clamp(v_side_eff / 26.0f, 0.0f, 3.8f), 1.45f);

        rain_vel_front_ = {
            grav_front_u * 0.16f + q_cross * 0.85f,
            grav_front_v * 0.18f - q_front * 0.34f + gust_v * 0.08f
        };
        // Side simulation U points aft and V points down in aircraft space.
        rain_vel_side_ = {
            0.09f * body_fwd.y + q_side * 0.38f + gust_u * 0.06f,
            0.16f * body_up.y + gust_v * 0.06f
        };
        if (last_air_.precipitation_mm_hr >= 0.35) {
            auto wrap = [](float v) {
                v = std::fmod(v, 64.0f);
                return (v < 0.0f) ? (v + 64.0f) : v;
            };
            rain_flow_front_.x = wrap(rain_flow_front_.x + rain_vel_front_.x * rdt);
            rain_flow_front_.y = wrap(rain_flow_front_.y + rain_vel_front_.y * rdt);
            rain_flow_side_.x  = wrap(rain_flow_side_.x  + rain_vel_side_.x  * rdt);
            rain_flow_side_.y  = wrap(rain_flow_side_.y  + rain_vel_side_.y  * rdt);
        }
        const float glass_rain = (last_air_.precipitation_mm_hr >= 0.20) ? static_cast<float>(last_air_.precipitation_mm_hr) : 0.0f;
        update_wipers(rdt, glass_rain);
        const float defrost_c = std::clamp(static_cast<float>((systems_.get_oil_temp_f() - 120.0) / 55.0), 0.0f, 1.0f);
        step_windshield_sim(0, rdt, glass_rain, v_total_front, sim_time_sec, defrost_c,
                            rain_vel_front_, cross_air_mps, prop01);
        step_windshield_sim(1, rdt, glass_rain, v_side_eff, sim_time_sec, 0.0f,
                            rain_vel_side_, cross_air_mps, prop01 * 0.30f);
        const Vec2 rear_flow{-body_right.y * 0.10f, -body_up.y * 0.16f - q_side * 0.03f};
        step_windshield_sim(2, rdt, glass_rain, v_side_eff * 0.8f, sim_time_sec, 0.0f,
                            rear_flow, cross_air_mps * 0.6f, 0.0f);
    }
    // Engine-driven vacuum pump spools the attitude & directional gyros upright above 2.2 inHg, tumbles when off!
    const float gyro_target = (rpm > 450.0f && systems_.get_vacuum_inhg() >= 2.2) ? 1.0f : 0.0f;
    ai_gyro_spool_ += (gyro_target - ai_gyro_spool_) * std::min(1.0f, rdt * (gyro_target > 0.5f ? 0.55f : 0.25f));
    float blur_t = (eff_prop_rpm < 20.0f) ? 0.0f : std::clamp((eff_prop_rpm - 260.0f) / 850.0f, cranking ? 0.18f : 0.0f, 1.0f);
    if (st_.visual_rpm_override < 0.0 && sputtering) blur_t *= 0.68f + 0.32f * std::sin(sim_time_sec * 19.0f);
    float flaps_rad = static_cast<float>(
        (st_.visual_rpm_override >= 0.0 ? st_.visual_flaps_deg : systems_.get_flaps_actual_deg()) * DEG2RAD_D);
    float ail = static_cast<float>(st_.aileron);
    float elv = static_cast<float>(st_.elevator);
    float rud = static_cast<float>(st_.rudder);
    float trm = static_cast<float>(st_.trim);
    const float idle_vib = (rpm > 120.0f && rpm < 950.0f) ? ((950.0f - rpm) / 830.0f) : (cranking ? 0.95f : 0.0f);

    auto set_node = [this](const GlbMeshData &m, std::vector<Mat4> &anim, const char *name, const Mat4 &xf) {
        const std::string mapped = visual_node_name(m, name);
        auto it = m.node_index.find(mapped);
        if (it != m.node_index.end()) anim[static_cast<size_t>(it->second)] = xf;
    };
    auto set_f = [this](const GlbMeshData &m, std::vector<float> &arr, const char *name, float v) {
        const std::string mapped = visual_node_name(m, name);
        auto it = m.node_index.find(mapped);
        if (it != m.node_index.end()) arr[static_cast<size_t>(it->second)] = v;
    };

    if (st_.view_mode == 0) {
        update_avionics_display_texture(sim_time_sec, atmo);
        update_davtron_and_steam_textures(sim_time_sec, atmo);
        // Pilot seated eye framing: crisp unobstructed 3D 6-pack + Nav/GPS/AP stack + cowling + spinning prop veil
        // The cockpit model is framed around the pilot's eye; place both it
        // and the camera at the eye height above JSBSim's centre of gravity.
        Mat4 ckpt_root = ac_rot * Mat4::translate({0.0f, static_cast<float>(aircraft_.cockpit_eye_height_m) + 0.034f, -0.120f});
        size_t nn = ckpt_mesh_.nodes.size();
        std::vector<Mat4> anim(nn, Mat4::identity());
        std::vector<float> alpha(nn, 1.0f);
        std::vector<float> emiss(nn, 1.0f);

        // Animated spinning prop motion veil visible through front windshield (spin around -Z thrust axis)
        auto is_ckpt_child = [this](const char *child, const char *parent) {
            auto ci = ckpt_mesh_.node_index.find(visual_node_name(ckpt_mesh_, child));
            auto pi = ckpt_mesh_.node_index.find(visual_node_name(ckpt_mesh_, parent));
            return ci != ckpt_mesh_.node_index.end() && pi != ckpt_mesh_.node_index.end() &&
                   static_cast<size_t>(ci->second) < ckpt_mesh_.nodes.size() &&
                   ckpt_mesh_.nodes[static_cast<size_t>(ci->second)].parent == pi->second;
        };
        const bool has_ckpt_blur = ckpt_mesh_.node_index.count(visual_node_name(ckpt_mesh_, "PropBlurDisc")) > 0;
        set_node(ckpt_mesh_, anim, "PropHub", Mat4::rotate_yxz(0.0f, 0.0f, prop_angle_rad_));
        set_node(ckpt_mesh_, anim, "PropBlades",
                 is_ckpt_child("PropBlades", "PropHub") ? Mat4::identity() : Mat4::rotate_yxz(0.0f, 0.0f, prop_angle_rad_));
        set_node(ckpt_mesh_, anim, "PropBlurDisc", Mat4::rotate_yxz(0.0f, 0.0f, prop_angle_rad_));
        set_f(ckpt_mesh_, alpha, "PropBlades", has_ckpt_blur ? (1.0f - blur_t * 0.88f) : (1.0f - blur_t * 0.72f));
        // Keep the spinning propeller subtle through the windshield. An opaque
        // disc here obscures the view and reads like a rectangular reflection.
        set_f(ckpt_mesh_, alpha, "PropBlurDisc", blur_t * 0.045f);

        // Live 3D flight controls: Ram's-horn Yoke (with idle/crank shudder), Pedals + Toe Brakes, Knobs, Fuel Shutoff!
        const float y_vib = idle_vib * 0.0022f * std::sin(sim_time_sec * 37.0f);
        Mat4 yoke_xf = Mat4::translate({y_vib, y_vib * 0.6f, elv * 0.055f}) * Mat4::rotate_yxz(0.0f, 0.0f, -ail * 55.0f * DEG2RAD_F);
        set_node(ckpt_mesh_, anim, "Yoke", yoke_xf);
        set_node(ckpt_mesh_, anim, "YokeCopilot", yoke_xf);
        if (systems_.is_rotax_912()) {
            const Mat4 stick = Mat4::rotate_yxz(0.0f, elv * 0.35f, -ail * 0.4f);
            set_node(ckpt_mesh_, anim, "StickPilot", stick);
            set_node(ckpt_mesh_, anim, "StickCopilot", stick);
        }
        const float brk_l = static_cast<float>(fdm_.controls().brake_left);
        const float brk_r = static_cast<float>(fdm_.controls().brake_right);
        set_node(ckpt_mesh_, anim, "RudderPedal_L", Mat4::translate({0.0f, 0.0f, +rud * 0.036f}) * Mat4::rotate_yxz(0.0f, -brk_l * 18.0f * DEG2RAD_F, 0.0f));
        set_node(ckpt_mesh_, anim, "RudderPedal_R", Mat4::translate({0.0f, 0.0f, -rud * 0.036f}) * Mat4::rotate_yxz(0.0f, -brk_r * 18.0f * DEG2RAD_F, 0.0f));
        set_node(ckpt_mesh_, anim, "ThrottleKnob", Mat4::translate({0.0f, 0.0f, static_cast<float>((1.0 - st_.throttle) * 0.055)}));
        if (systems_.is_rotax_912()) {
            set_node(ckpt_mesh_, anim, "ThrottleKnobLeft", Mat4::translate({0, 0, static_cast<float>((1.0 - st_.throttle) * 0.055)}));
            set_node(ckpt_mesh_, anim, "ChokeKnob", Mat4::translate({0, 0, systems_.get_choke() ? 0.032f : 0.0f}));
            set_node(ckpt_mesh_, anim, "IgnitionLeft", Mat4::rotate_yxz(0, systems_.ignition_circuit_on(true) ? 0.28f : 0.0f, 0));
            set_node(ckpt_mesh_, anim, "IgnitionRight", Mat4::rotate_yxz(0, systems_.ignition_circuit_on(false) ? 0.28f : 0.0f, 0));
            set_node(ckpt_mesh_, anim, "FuelValveLeft", Mat4::rotate_yxz(0, systems_.fuel_valve_open(true) ? 0.0f : PI_F * 0.5f, 0));
            set_node(ckpt_mesh_, anim, "FuelValveRight", Mat4::rotate_yxz(0, systems_.fuel_valve_open(false) ? 0.0f : PI_F * 0.5f, 0));
        } else {
            set_node(ckpt_mesh_, anim, "MixtureKnob", Mat4::translate({0, 0, static_cast<float>((1.0 - st_.mixture) * 0.055)}));
        }
        set_node(ckpt_mesh_, anim, "CarbHeatKnob", Mat4::translate({0.0f, 0.0f, static_cast<float>(systems_.get_carb_heat() * 0.042)}));
        set_node(ckpt_mesh_, anim, "ParkingBrake", Mat4::translate({0.0f, 0.0f, st_.parking_brake ? 0.032f : 0.0f}));
        {
            static constexpr float sel_ang[4] = {180.0f, -65.0f, 0.0f, 65.0f}; // OFF, LEFT, BOTH, RIGHT
            const int fsel = std::clamp(systems_.get_fuel_selector(), 0, 3);
            set_node(ckpt_mesh_, anim, "FuelSelector", Mat4::rotate_yxz(sel_ang[fsel] * DEG2RAD_F, 0.0f, 0.0f));
            set_node(ckpt_mesh_, anim, "FuelShutoff",  Mat4::translate({0.0f, 0.0f, fsel == 0 ? 0.028f : 0.0f}));
        }
        set_node(ckpt_mesh_, anim, "TrimWheel",    Mat4::rotate_yxz(0.0f, trm * 2.2f, 0.0f));
        set_node(ckpt_mesh_, anim, "FlapLever",    Mat4::rotate_yxz(0.0f, flaps_rad * 0.9f, 0.0f));
        set_node(ckpt_mesh_, anim, "CompassCard",  Mat4::rotate_yxz(static_cast<float>(st_.heading_deg * DEG2RAD_D), 0.0f, 0.0f));

        // Live 3D Steam Gauge Needles & Rotating Cards (clockwise = -Z rotation in PanelGroup local frame!)
        // The Sierra ASI's lower scale stop is 20 kt; a blocked pitot pegs there.
        float ias_kt = systems_.is_pitot_blocked()
            ? 20.0f
            : std::clamp(static_cast<float>(fs.ias_kt), 20.0f, 160.0f);
        float asi_cw = 25.0f + (ias_kt - 20.0f) / 140.0f * 310.0f;
        set_node(ckpt_mesh_, anim, "Needle_ASI", Mat4::rotate_yxz(0.0f, 0.0f, -asi_cw * DEG2RAD_F));

        // Vacuum-driven AI tumbles gently when engine is stopped and erects smoothly as vacuum builds!
        const float ai_roll_deg = std::lerp(16.0f, static_cast<float>(st_.roll_deg), ai_gyro_spool_);
        const float ai_pitch_deg = std::lerp(-8.0f, static_cast<float>(st_.pitch_deg), ai_gyro_spool_);
        float pitch_off = -std::clamp(ai_pitch_deg, -20.0f, 20.0f) * 0.00065f;
        set_node(ckpt_mesh_, anim, "Card_AI",
                 Mat4::rotate_yxz(0.0f, 0.0f, ai_roll_deg * DEG2RAD_F) *
                 Mat4::translate({0.0f, pitch_off, 0.0f}));

        double alt_ft = std::max(0.0, st_.alt_msl_m * 3.28084 + (systems_.get_baro_hpa() - last_air_.qnh_hpa) * 27.3);
        float alt100_cw  = static_cast<float>(std::fmod(alt_ft, 1000.0)  / 1000.0  * 360.0);
        float alt1000_cw = static_cast<float>(std::fmod(alt_ft, 10000.0) / 10000.0 * 360.0);
        set_node(ckpt_mesh_, anim, "Needle_ALT_100",  Mat4::rotate_yxz(0.0f, 0.0f, -alt100_cw  * DEG2RAD_F));
        set_node(ckpt_mesh_, anim, "Needle_ALT_1000", Mat4::rotate_yxz(0.0f, 0.0f, -alt1000_cw * DEG2RAD_F));

        const bool tc_powered = systems_.is_circuit_powered(nspain::CB_TURN_COORD);
        float tc_bank = tc_powered ? std::clamp(static_cast<float>(fs.r_rps * RAD2DEG_D * 6.0), -26.0f, 26.0f) : 0.0f;
        set_node(ckpt_mesh_, anim, "Card_TC",  Mat4::rotate_yxz(0.0f, 0.0f, -tc_bank * DEG2RAD_F));
        const double hdg_disp_deg = st_.heading_deg + (1.0f - ai_gyro_spool_) * 18.0;
        set_node(ckpt_mesh_, anim, "Card_HDG", Mat4::rotate_yxz(0.0f, 0.0f, static_cast<float>(hdg_disp_deg * DEG2RAD_D)));

        float hfpm = std::clamp(static_cast<float>(st_.vsi_mps * 196.85 / 100.0), -20.0f, 20.0f);
        float vsi_cw = 270.0f + (hfpm / 20.0f) * 165.0f;
        set_node(ckpt_mesh_, anim, "Needle_VSI", Mat4::rotate_yxz(0.0f, 0.0f, -vsi_cw * DEG2RAD_F));

        const bool geared_tachometer = systems_.is_rotax_912();
        const float indicated_rpm = geared_tachometer && st_.visual_rpm_override < 0.0
            ? static_cast<float>(fs.engine_rpm) : eff_prop_rpm;
        const float rpm_disp = indicated_rpm + (sputtering ? (std::sin(sim_time_sec * 17.0f) * 160.0f) : 0.0f);
        const float rpm_scale = geared_tachometer ? 7000.0f : 3500.0f;
        const float rpm_cw = 230.0f + std::clamp(rpm_disp / rpm_scale, 0.0f, 1.0f) * 260.0f;
        set_node(ckpt_mesh_, anim, "Needle_RPM", Mat4::rotate_yxz(0.0f, 0.0f, -rpm_cw * DEG2RAD_F));

        ssr_backdrop_valid_ = output_resolution && backdrop_hdr_tex != 0;
        if (output_resolution && output_lut_tex) glBindTextureUnit(6, output_lut_tex);
        glBindTextureUnit(7, ssr_backdrop_valid_ ? backdrop_hdr_tex : white_tex_);
        Mat4 cockpit_cam_rel = Mat4::translate({-cam_off.x, -cam_off.y, -cam_off.z}) * ckpt_root;
        draw_glb(ckpt_mesh_, vp, ckpt_root, cockpit_cam_rel, anim, alpha, emiss, atmo, refl_env_tex, true,
                 sim_time_sec, output_resolution);
    } else if (st_.view_mode == 1) {
        size_t nn = ext_mesh_.nodes.size();
        std::vector<Mat4> anim(nn, Mat4::identity());
        std::vector<float> alpha(nn, 1.0f);
        std::vector<float> emiss(nn, 1.0f);

        // Live animated exterior control surfaces, chrome spinner + soft fading PropBlades + PropBlurDisc & aviation lights!
        apply_damage_rig(anim, flaps_rad, ail, elv, trm, rud);
        const bool has_ext_blur = ext_mesh_.node_index.count(visual_node_name(ext_mesh_, "PropBlurDisc")) > 0;
        set_node(ext_mesh_, anim, "PropBlurDisc", Mat4::rotate_yxz(0.0f, 0.0f, prop_angle_rad_ * 1.37f));
        set_f(ext_mesh_, alpha,   "PropBlades",   has_ext_blur ? (1.0f - blur_t * 0.85f) : (1.0f - blur_t * 0.48f));
        set_f(ext_mesh_, alpha,   "PropBlurDisc", blur_t * 0.42f);

        // Exterior aviation lights coupled 100% to electrical bus, breakers & switches (all dark when Cold & Dark!)
        const float bus_mul = cranking ? 0.56f : 1.0f;
        float cyc = std::fmod(sim_time_sec, 1.25f);
        bool strobe_on = (cyc < 0.065f) || (cyc > 0.16f && cyc < 0.225f);
        float bcn_pulse = 0.25f + 2.5f * std::pow(0.5f + 0.5f * std::sin(sim_time_sec * 5.8f), 4.0f);
        set_f(ext_mesh_, emiss, "BeaconRed",    systems_.is_light_powered(0) ? (bcn_pulse * bus_mul) : 0.0f);
        set_f(ext_mesh_, emiss, "NavLightRed",  systems_.is_light_powered(2) ? (2.4f * bus_mul) : 0.0f);
        set_f(ext_mesh_, emiss, "NavLightGreen", systems_.is_light_powered(2) ? (2.4f * bus_mul) : 0.0f);
        set_f(ext_mesh_, emiss, "StrobeWhite",  systems_.is_light_powered(3) ? ((strobe_on ? 3.5f : 0.08f) * bus_mul) : 0.0f);
        set_f(ext_mesh_, emiss, "LandingLight", systems_.is_light_powered(1) ? (4.2f * bus_mul) : 0.0f);

        // Align visual tire bottom (-1.358 m in exterior GLB) with JSBSim static bogey height (~1.20 m);
        // drop hull onto belly/wing when landing gear has collapsed!
        const float belly_drop = (fs.on_ground && (broken_gear_n_ || broken_gear_l_ || broken_gear_r_)) ? -0.46f : 0.0f;
        const float tilt_roll = (fs.on_ground && broken_gear_l_ && !broken_gear_r_) ? -0.22f
                              : ((fs.on_ground && broken_gear_r_ && !broken_gear_l_) ? +0.22f : 0.0f);
        const float tilt_pitch = (fs.on_ground && broken_gear_n_ && !broken_gear_l_) ? -0.20f : 0.0f;
        const Mat4 hull_rot = ac_rot * Mat4::rotate_yxz(0.0f, tilt_pitch, tilt_roll);
        Mat4 root_cam_rel = Mat4::translate({-cam_off.x, -cam_off.y + 0.16f + belly_drop, -cam_off.z}) * hull_rot;
        draw_glb(ext_mesh_, vp, hull_rot, root_cam_rel, anim, alpha, emiss, atmo, refl_env_tex, false,
                 sim_time_sec, output_resolution, ext_hdr_tex, ext_refl_vp);
    }
}


void AircraftAndHud::render_parked_aircraft(const Mat4 &vp, Vec3 offset, float heading,
                                          const AtmosphereState &atmo, GLuint reflection, GLuint lut,
                                          GLuint ext_hdr_tex, const Mat4 *ext_refl_vp) {
    const Mat4 model = Mat4::translate(offset) * Mat4::rotate_yxz(-heading * DEG2RAD_F, 0, 0);
    ssr_backdrop_valid_ = false; // walkaround preview never has the native cockpit HDR backdrop
    if (lut) glBindTextureUnit(6, lut);
    std::vector<Mat4> anim(ext_mesh_.nodes.size(), Mat4::identity());
    apply_damage_rig(anim, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    std::vector<float> alpha(ext_mesh_.nodes.size(), 1.0f);
    const auto blur = ext_mesh_.node_index.find(visual_node_name(ext_mesh_, "PropBlurDisc"));
    if (blur != ext_mesh_.node_index.end()) alpha[blur->second] = 0.0f;
    draw_glb(ext_mesh_, vp, model, model, anim, alpha, {}, atmo, reflection, false, 0.0f, lut != 0,
             ext_hdr_tex, ext_refl_vp);
}


} // namespace nsim
