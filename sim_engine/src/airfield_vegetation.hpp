#pragma once

#include "gl_loader.hpp"
#include "math3d.hpp"
#include "pack_reader.hpp"
#include "volumetric_clouds.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nsim {

// Volumetric ray-cast ground-level vegetation (1 proxy quad / 2 tris per tree on Balanced iGPU),
// upgraded with real 3D multi-species botanical GLB meshes + shadows in the near field on High/Ultra dGPU.
class AirfieldVegetation {
public:
    ~AirfieldVegetation();
    bool init(const std::string &assets, const std::string &shaders);
    void prepare(const PackReader &pack, const AirportInfo &airport, int veg_detail = 2);
    void prepare_near(const PackReader &pack, double lat_deg, double lon_deg, int veg_detail = 2,
                      const char *label = nullptr);
    void update_around(const PackReader &pack, double lat_deg, double lon_deg, float agl, int veg_detail = 2,
                       float fwd_e = 0.0f, float fwd_n = 0.0f);
    void invalidate();
    void draw(const Mat4 &vp, Vec3 camera_enu, const AtmosphereState &atmo,
              float agl, float sway_phase, double transition_time, Vec2 wind_en, int season, float snowline_m,
              int veg_detail = 2, float density_scale = 1.0f,
              GLuint mtn_gi_tex = 0, Vec4 mtn_gi_bounds = {0.0f, 0.0f, 1.0f, 1.0f},
              GLuint dem_tex = 0, const Vec4 &dem_bounds = {0.0f, 0.0f, 1.0f, 1.0f},
              const Frustum *frustum = nullptr,
              GLuint sun_sh_tex = 0, const Mat4 *sun_sh_vp = nullptr, Vec4 sun_sh_bounds = {});
    void draw_shadow_casters(const Mat4 &light_vp, Vec3 camera_enu, Vec3 sun_center_rel, float sun_rad_m,
                             float agl, float sway_phase, Vec2 wind_en, int veg_detail, int season = 2);
    static Vec4 fade_params(int veg_detail);
    int instance_count() const { return count_; }

private:
    struct TreeVolGpu {
        float east, ground_y, north, height;
        float pnoa_r, pnoa_g, pnoa_b, species_seed;
    };
    struct Tree3dSubmesh {
        uint32_t first_index = 0;
        uint32_t index_count = 0;
    };

    void ensure_hq_resources();
    void release_hq_resources();
    void prepare_at(const PackReader &pack, const PackReader::WorldFrame &frame,
                    double center_lat, double center_lon, int veg_detail, const char *label,
                    std::vector<TreeVolGpu> *out_upload = nullptr, uint64_t expected_gen = 0);
    void worker_loop();
    GLuint load_tex2d(const std::string &path, bool srgb);
    GLuint load_bark_normal_tex(const std::string &bark_albedo_path);

    static constexpr int max_instances = 212000;
    static constexpr int kTree3dTypes = 6;
    std::string assets_root_;
    std::string shaders_root_;

    GLuint prog_ = 0;
    GLuint vao_ = 0;
    GLuint ssbo_[2]{};
    int active_ssbo_ = 0;
    GLuint vol_idx_ssbo_[3]{};
    GLuint leaf_albedo_ = 0;
    GLuint leaf_normal_ = 0;
    GLuint bark_albedo_ = 0;
    GLuint leaf_hq_albedo_ = 0;
    GLuint leaf_hq_normal_ = 0;
    GLuint bark_normal_ = 0;

    GLint u_vp_ = -1, u_cam_ = -1, u_agl_ = -1, u_time_ = -1, u_wind_ = -1;
    GLint u_sun_ = -1, u_cool_ = -1, u_warm_ = -1, u_haze_ = -1;
    GLint u_batch_fade_ = -1, u3_batch_fade_ = -1;
    GLint u_season_ = -1, u_snowline_ = -1, u_near_cut_ = -1, u_veg_q_ = -1, u_mb_ = -1;
    GLint u_cam_en_ = -1, u_db_ = -1, u_dem_en_ = -1, u_veg_fade_ = -1, u_tier_hi_ = -1;
    GLint u_sh_en_ = -1, u_sh_vp_ = -1, u_sh_b_ = -1;

    GLuint tree3d_prog_ = 0;
    GLuint tree3d_sh_prog_ = 0;
    GLuint tree3d_vao_ = 0, tree3d_vbo_ = 0, tree3d_ebo_ = 0;
    GLuint tree3d_idx_ssbo_[3]{};
    GLuint tree3d_sh_idx_ssbo_[3]{};
    int frame_ring_ = 0;
    int sh_ring_ = 0;
    Tree3dSubmesh tree3d_meshes_[kTree3dTypes]{};
    bool hq_attempted_ = false;
    bool tree3d_loaded_ = false;
    GLint u3_vp_ = -1, u3_cam_ = -1, u3_time_ = -1, u3_wind_ = -1, u3_base_ = -1, u3_near_cut_ = -1;
    GLint u3_sun_ = -1, u3_cool_ = -1, u3_warm_ = -1, u3_haze_ = -1, u3_season_ = -1, u3_snowline_ = -1, u3_mb_ = -1;
    GLint u3_f3_ = -1, u3_db_ = -1, u3_dem_en_ = -1, u3_cam_agl_ = -1, u3_veg_fade_ = -1, u3_tier_hi_ = -1;
    GLint u3_sh_en_ = -1, u3_sh_vp_ = -1, u3_sh_b_ = -1, u3_bark_nrm_en_ = -1;
    GLint u3s_vp_ = -1, u3s_cam_ = -1, u3s_time_ = -1, u3s_wind_ = -1, u3s_base_ = -1, u3s_season_ = -1;
    std::vector<TreeVolGpu> active_trees_;
    double batch_fade_start_ = -2.0;
    std::array<std::vector<uint32_t>, kTree3dTypes> tree3d_buckets_;
    std::array<std::vector<uint32_t>, kTree3dTypes> tree3d_sh_buckets_;
    std::vector<uint32_t> tree3d_flat_idx_;
    std::vector<uint32_t> tree3d_sh_flat_idx_;
    std::vector<uint32_t> vol_vis_idx_;

    Vec2 centre_{};
    Vec2 req_centre_{};
    int count_ = 0;
    bool prepared_ = false;
    bool req_pending_coords_ = false;
    int prepared_veg_detail_ = -1;
    int req_veg_detail_ = -1;

    const PackReader *worker_pack_ = nullptr;
    std::thread worker_;
    std::mutex mtx_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool job_queued_ = false;
    bool job_running_ = false;
    double job_lat_ = 0.0, job_lon_ = 0.0;
    int job_veg_detail_ = 2;
    uint64_t job_gen_ = 0;
    std::atomic<uint64_t> generation_{1};
    bool ready_upload_ = false;
    Vec2 ready_centre_{};
    int ready_veg_detail_ = 2;
    std::vector<TreeVolGpu> ready_data_;
};

} // namespace nsim
