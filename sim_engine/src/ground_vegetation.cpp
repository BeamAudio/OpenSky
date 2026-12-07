#include "ground_vegetation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nsim {

GroundVegetation::~GroundVegetation() {
    release_resources();
}

bool GroundVegetation::init(const std::string &shaders) {
    shaders_root_ = shaders;
    return !shaders_root_.empty();
}

void GroundVegetation::invalidate() {
    occ_valid_ = false;
    occ_frame_ptr_ = nullptr;
}

void GroundVegetation::release_resources() {
    for (GLuint &b : close_node_ssbo_) {
        if (b) { glDeleteBuffers(1, &b); b = 0; }
    }
    if (clump_ssbo_) { glDeleteBuffers(1, &clump_ssbo_); clump_ssbo_ = 0; }
    if (indirect_ssbo_) { glDeleteBuffers(1, &indirect_ssbo_); indirect_ssbo_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    if (occ_tex_) { glDeleteTextures(1, &occ_tex_); occ_tex_ = 0; }
    if (comp_prog_) { glDeleteProgram(comp_prog_); comp_prog_ = 0; }
    if (draw_prog_) { glDeleteProgram(draw_prog_); draw_prog_ = 0; }
    occ_mask_.clear();
    occ_mask_.shrink_to_fit();
    occ_valid_ = false;
    occ_frame_ptr_ = nullptr;
    ready_ = false;
    attempted_ = false;
}

void GroundVegetation::ensure_resources() {
    if (attempted_ || shaders_root_.empty()) return;
    attempted_ = true;

    comp_prog_ = compile_compute_file(shaders_root_ + "/grass_scatter.comp");
    draw_prog_ = compile_program_files(shaders_root_ + "/grass_3d.vert", shaders_root_ + "/grass_3d.frag");
    if (!comp_prog_ || !draw_prog_) {
        std::fprintf(stderr, "[GRASS-3D] Shader unavailable; skipping 3D undergrowth.\n");
        if (comp_prog_) { glDeleteProgram(comp_prog_); comp_prog_ = 0; }
        if (draw_prog_) { glDeleteProgram(draw_prog_); draw_prog_ = 0; }
        return;
    }

    uc_node_cnt_   = glGetUniformLocation(comp_prog_, "u_node_count");
    uc_max_inst_   = glGetUniformLocation(comp_prog_, "u_max_instances");
    uc_base_cell_  = glGetUniformLocation(comp_prog_, "u_base_cell");
    uc_grid_cells_ = glGetUniformLocation(comp_prog_, "u_grid_cells");
    uc_step_m_     = glGetUniformLocation(comp_prog_, "u_step_m");
    uc_radius_m_   = glGetUniformLocation(comp_prog_, "u_radius_m");
    uc_snowline_   = glGetUniformLocation(comp_prog_, "u_snowline_m");
    uc_season_     = glGetUniformLocation(comp_prog_, "u_season");
    uc_cam_        = glGetUniformLocation(comp_prog_, "u_camera");
    uc_frustum_    = glGetUniformLocation(comp_prog_, "u_frustum_planes");
    uc_occ_b_      = glGetUniformLocation(comp_prog_, "u_occ_bounds");
    uc_gz_         = glGetUniformLocation(comp_prog_, "u_grass_zone");
    uc_gz_b_       = glGetUniformLocation(comp_prog_, "u_grass_zone_bounds");

    ud_vp_       = glGetUniformLocation(draw_prog_, "u_vp");
    ud_cam_      = glGetUniformLocation(draw_prog_, "u_camera");
    ud_agl_      = glGetUniformLocation(draw_prog_, "u_cam_agl");
    ud_time_     = glGetUniformLocation(draw_prog_, "u_time");
    ud_wind_     = glGetUniformLocation(draw_prog_, "u_wind_en");
    ud_ac_rel_   = glGetUniformLocation(draw_prog_, "u_ac_rel");
    ud_propwash_ = glGetUniformLocation(draw_prog_, "u_propwash");
    ud_radius_   = glGetUniformLocation(draw_prog_, "u_radius_m");
    ud_max_agl_  = glGetUniformLocation(draw_prog_, "u_max_agl");
    ud_sun_      = glGetUniformLocation(draw_prog_, "u_sun");
    ud_cool_     = glGetUniformLocation(draw_prog_, "u_haze_cool");
    ud_warm_     = glGetUniformLocation(draw_prog_, "u_haze_warm");
    ud_haze_     = glGetUniformLocation(draw_prog_, "u_haze_density");
    ud_season_   = glGetUniformLocation(draw_prog_, "u_season");
    ud_snowline_ = glGetUniformLocation(draw_prog_, "u_snowline_m");
    ud_mb_       = glGetUniformLocation(draw_prog_, "u_mtn_bounds");
    ud_sh_en_    = glGetUniformLocation(draw_prog_, "u_sun_shadow_enable");
    ud_sh_vp_    = glGetUniformLocation(draw_prog_, "u_sun_shadow_vp");
    ud_sh_b_     = glGetUniformLocation(draw_prog_, "u_sun_shadow_bounds");

    glCreateVertexArrays(1, &vao_);
    glCreateBuffers(3, close_node_ssbo_);
    for (int i = 0; i < 3; ++i) {
        glNamedBufferStorage(close_node_ssbo_[i],
                             static_cast<GLsizeiptr>(sizeof(CdlodNodeGpu) * kMaxCloseNodes),
                             nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    glCreateBuffers(1, &clump_ssbo_);
    glNamedBufferStorage(clump_ssbo_,
                         static_cast<GLsizeiptr>(sizeof(GrassClumpGpu) * kMaxClumps),
                         nullptr, 0);

    const uint32_t init_cmd[4] = {27u, 0u, 0u, 0u};
    glCreateBuffers(1, &indirect_ssbo_);
    glNamedBufferStorage(indirect_ssbo_, sizeof(init_cmd), init_cmd, GL_DYNAMIC_STORAGE_BIT);

    glCreateTextures(GL_TEXTURE_2D, 1, &occ_tex_);
    glTextureStorage2D(occ_tex_, 1, GL_R8, kOccRes, kOccRes);
    glTextureParameteri(occ_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(occ_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(occ_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(occ_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    occ_mask_.assign(static_cast<size_t>(kOccRes) * kOccRes, 0);

    ready_ = true;
}

void GroundVegetation::refresh_occupancy(const PackReader &pack, double cam_e, double cam_n) {
    const auto frame = pack.world_frame();
    if (!frame) return;
    if (occ_valid_ && occ_frame_ptr_ == frame.get()) {
        const float de = static_cast<float>(cam_e - occ_center_en_.x);
        const float dn = static_cast<float>(cam_n - occ_center_en_.y);
        if (de * de + dn * dn < 92.0f * 92.0f) return;
    }

    const double ce = std::round(cam_e);
    const double cn = std::round(cam_n);
    const double min_e = ce - static_cast<double>(kOccSpanM) * 0.5;
    const double min_n = cn - static_cast<double>(kOccSpanM) * 0.5;
    if (occ_mask_.size() != static_cast<size_t>(kOccRes) * kOccRes) {
        occ_mask_.assign(static_cast<size_t>(kOccRes) * kOccRes, 0);
    }
    pack.fill_cell_occupancy(min_e, min_n, kOccSpanM, kOccRes, occ_mask_.data(), true);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(occ_tex_, 0, 0, 0, kOccRes, kOccRes, GL_RED, GL_UNSIGNED_BYTE, occ_mask_.data());
    occ_center_en_ = {static_cast<float>(ce), static_cast<float>(cn)};
    occ_min_en_ = {static_cast<float>(min_e), static_cast<float>(min_n)};
    occ_frame_ptr_ = frame.get();
    occ_valid_ = true;
}

void GroundVegetation::draw(const PackReader &pack,
                            const AsyncTerrainStreamer &streamer,
                            const std::vector<CdlodNodeGpu> &visible_nodes,
                            const Mat4 &vp,
                            const Frustum &frustum,
                            Vec3 camera_enu,
                            float agl,
                            float sim_time_sec,
                            Vec2 wind_en,
                            const AtmosphereState &atmo,
                            int season,
                            float snowline_m,
                            int veg_detail,
                            const TerrainGrassZone &grass_zone,
                            Vec3 ac_rel,
                            float propwash01,
                            GLuint mtn_gi_tex,
                            Vec4 mtn_gi_bounds,
                            GLuint sun_sh_tex,
                            const Mat4 *sun_sh_vp,
                            Vec4 sun_sh_bounds) {
    if (veg_detail < 2) {
        if (ready_ || attempted_) release_resources();
        return;
    }

    const float radius_m = (veg_detail >= 3) ? 180.0f : 112.0f;
    const float step_m   = (veg_detail >= 3) ? 0.90f  : 1.18f;
    const float max_agl  = (veg_detail >= 3) ? 440.0f : 280.0f;
    if (agl > max_agl + 15.0f || agl < -50.0f || visible_nodes.empty()) return;

    ensure_resources();
    if (!ready_) return;

    refresh_occupancy(pack, static_cast<double>(camera_enu.x), static_cast<double>(camera_enu.z));

    close_nodes_.clear();
    const float pad = radius_m + 18.0f;
    for (const CdlodNodeGpu &nd : visible_nodes) {
        if (nd.world_min_e + nd.size_m < camera_enu.x - pad || nd.world_min_e > camera_enu.x + pad ||
            nd.world_min_n + nd.size_m < camera_enu.z - pad || nd.world_min_n > camera_enu.z + pad) {
            continue;
        }
        close_nodes_.push_back(nd);
    }
    if (close_nodes_.empty()) return;
    std::sort(close_nodes_.begin(), close_nodes_.end(), [](const CdlodNodeGpu &a, const CdlodNodeGpu &b) {
        return a.size_m < b.size_m;
    });
    if (static_cast<int>(close_nodes_.size()) > kMaxCloseNodes) {
        close_nodes_.resize(kMaxCloseNodes);
    }

    ring_ = (ring_ + 1) % 3;
    glNamedBufferSubData(close_node_ssbo_[ring_], 0,
                         static_cast<GLsizeiptr>(close_nodes_.size() * sizeof(CdlodNodeGpu)),
                         close_nodes_.data());

    const uint32_t reset_cmd[4] = {27u, 0u, 0u, 0u};
    glNamedBufferSubData(indirect_ssbo_, 0, sizeof(reset_cmd), reset_cmd);

    const int32_t base_ix = static_cast<int32_t>(std::floor((camera_enu.x - radius_m) / step_m));
    const int32_t base_iy = static_cast<int32_t>(std::floor((camera_enu.z - radius_m) / step_m));
    const int grid_cells = static_cast<int>(std::ceil((2.0f * radius_m) / step_m)) + 2;

    glUseProgram(comp_prog_);
    glUniform1i(uc_node_cnt_, static_cast<int>(close_nodes_.size()));
    glUniform1i(uc_max_inst_, kMaxClumps);
    glUniform2i(uc_base_cell_, base_ix, base_iy);
    glUniform1i(uc_grid_cells_, grid_cells);
    glUniform1f(uc_step_m_, step_m);
    glUniform1f(uc_radius_m_, radius_m);
    glUniform1f(uc_snowline_, std::clamp(snowline_m, 1000.0f, 5000.0f));
    glUniform1i(uc_season_, std::clamp(season, 0, 3));
    glUniform3f(uc_cam_, camera_enu.x, camera_enu.y, camera_enu.z);
    float fplanes[20]{};
    for (int i = 0; i < 5; ++i) {
        fplanes[i * 4 + 0] = frustum.planes[i].x;
        fplanes[i * 4 + 1] = frustum.planes[i].y;
        fplanes[i * 4 + 2] = frustum.planes[i].z;
        fplanes[i * 4 + 3] = frustum.planes[i].w;
    }
    glUniform4fv(uc_frustum_, 5, fplanes);
    glUniform4f(uc_occ_b_, occ_min_en_.x, occ_min_en_.y, kOccSpanM, occ_valid_ ? 1.0f : 0.0f);
    glUniform4f(uc_gz_, grass_zone.center_en.x, grass_zone.center_en.y, grass_zone.axis_en.x, grass_zone.axis_en.y);
    glUniform4f(uc_gz_b_, grass_zone.half_length_m, grass_zone.outer_half_width_m,
                grass_zone.runway_half_width_m, grass_zone.grass_runway ? 1.0f : 0.0f);

    glBindTextureUnit(0, streamer.height_array_tex());
    glBindTextureUnit(1, streamer.ortho_array_tex());
    glBindTextureUnit(2, streamer.norm_array_tex());
    glBindTextureUnit(3, streamer.surf_array_tex());
    glBindTextureUnit(4, occ_tex_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, close_node_ssbo_[ring_]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, clump_ssbo_);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, indirect_ssbo_);

    const GLuint groups = static_cast<GLuint>((grid_cells + 7) / 8);
    glDispatchCompute(groups, groups, 1);
    glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);

    glDisable(GL_CULL_FACE);
    glUseProgram(draw_prog_);
    glUniformMatrix4fv(ud_vp_, 1, GL_FALSE, vp.m);
    glUniform3f(ud_cam_, camera_enu.x, camera_enu.y, camera_enu.z);
    glUniform1f(ud_agl_, agl);
    glUniform1f(ud_time_, sim_time_sec);
    glUniform2f(ud_wind_, wind_en.x, wind_en.y);
    glUniform3f(ud_ac_rel_, ac_rel.x, ac_rel.y, ac_rel.z);
    glUniform1f(ud_propwash_, std::clamp(propwash01, 0.0f, 1.0f));
    glUniform1f(ud_radius_, radius_m);
    glUniform1f(ud_max_agl_, max_agl);
    glUniform3f(ud_sun_, atmo.sun_dir.x, atmo.sun_dir.y, atmo.sun_dir.z);
    glUniform3f(ud_cool_, atmo.haze_cool.x, atmo.haze_cool.y, atmo.haze_cool.z);
    glUniform3f(ud_warm_, atmo.haze_warm.x, atmo.haze_warm.y, atmo.haze_warm.z);
    glUniform1f(ud_haze_, atmo.haze_density);
    glUniform1i(ud_season_, std::clamp(season, 0, 3));
    glUniform1f(ud_snowline_, std::clamp(snowline_m, 1000.0f, 5000.0f));
    if (ud_mb_ >= 0) glUniform4f(ud_mb_, mtn_gi_bounds.x, mtn_gi_bounds.y, mtn_gi_bounds.z, mtn_gi_bounds.w);

    const bool use_rt_sh = (sun_sh_tex != 0 && sun_sh_vp != nullptr && sun_sh_bounds.w > 0.5f);
    if (ud_sh_en_ >= 0) glUniform1i(ud_sh_en_, use_rt_sh ? 1 : 0);
    if (use_rt_sh) {
        if (ud_sh_vp_ >= 0) glUniformMatrix4fv(ud_sh_vp_, 1, GL_FALSE, sun_sh_vp->m);
        if (ud_sh_b_ >= 0) glUniform4f(ud_sh_b_, sun_sh_bounds.x, sun_sh_bounds.y, sun_sh_bounds.z, sun_sh_bounds.w);
        glBindTextureUnit(6, sun_sh_tex);
    }
    if (mtn_gi_tex) glBindTextureUnit(3, mtn_gi_tex);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, clump_ssbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indirect_ssbo_);
    glDrawArraysIndirect(GL_TRIANGLES, nullptr);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
}

} // namespace nsim
