#pragma once

#include "async_streamer.hpp"
#include "cdlod_terrain.hpp"
#include "gl_loader.hpp"
#include "math3d.hpp"
#include "pack_reader.hpp"
#include "volumetric_clouds.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace nsim {

// GPU-scattered 3D meadow grass tufts, forest ferns/undergrowth, dry steppe bunchgrass & alpine cushions.
// Lazy-initialized strictly on High (F2) and Ultra (F3); pays 0 ms and 0 VRAM on Balanced (F1).
class GroundVegetation {
public:
    ~GroundVegetation();

    bool init(const std::string &shaders);
    void invalidate();
    void draw(const PackReader &pack,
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
              GLuint mtn_gi_tex = 0,
              Vec4 mtn_gi_bounds = {0.0f, 0.0f, 1.0f, 1.0f},
              GLuint sun_sh_tex = 0,
              const Mat4 *sun_sh_vp = nullptr,
              Vec4 sun_sh_bounds = {});

private:
    struct alignas(16) GrassClumpGpu {
        float east, ground_y, north, height_m;
        float ortho_r, ortho_g, ortho_b, biome_seed;
    };

    void ensure_resources();
    void release_resources();
    void refresh_occupancy(const PackReader &pack, double cam_e, double cam_n);

    static constexpr int kMaxClumps = 160000;
    static constexpr int kMaxCloseNodes = 64;
    static constexpr int kOccRes = 512;
    static constexpr float kOccSpanM = 512.0f;

    std::string shaders_root_;
    bool attempted_ = false;
    bool ready_ = false;

    GLuint comp_prog_ = 0;
    GLuint draw_prog_ = 0;
    GLuint vao_ = 0;
    GLuint close_node_ssbo_[3]{};
    GLuint clump_ssbo_ = 0;
    GLuint indirect_ssbo_ = 0;
    GLuint occ_tex_ = 0;
    int ring_ = 0;

    // Occupancy cache (~512m world-locked 1m/px road/building/runway exclusion)
    bool occ_valid_ = false;
    const void *occ_frame_ptr_ = nullptr;
    Vec2 occ_min_en_{};
    Vec2 occ_center_en_{};
    std::vector<uint8_t> occ_mask_;
    std::vector<CdlodNodeGpu> close_nodes_;

    // Compute uniforms
    GLint uc_node_cnt_ = -1, uc_max_inst_ = -1, uc_base_cell_ = -1, uc_grid_cells_ = -1;
    GLint uc_step_m_ = -1, uc_radius_m_ = -1, uc_snowline_ = -1, uc_season_ = -1;
    GLint uc_cam_ = -1, uc_frustum_ = -1, uc_occ_b_ = -1, uc_gz_ = -1, uc_gz_b_ = -1;

    // Draw uniforms
    GLint ud_vp_ = -1, ud_cam_ = -1, ud_agl_ = -1, ud_time_ = -1, ud_wind_ = -1;
    GLint ud_ac_rel_ = -1, ud_propwash_ = -1, ud_radius_ = -1, ud_max_agl_ = -1;
    GLint ud_sun_ = -1, ud_cool_ = -1, ud_warm_ = -1, ud_haze_ = -1;
    GLint ud_season_ = -1, ud_snowline_ = -1, ud_mb_ = -1;
    GLint ud_sh_en_ = -1, ud_sh_vp_ = -1, ud_sh_b_ = -1;
};

} // namespace nsim
