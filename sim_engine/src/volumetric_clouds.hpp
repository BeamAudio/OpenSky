#pragma once

#include "gl_loader.hpp"
#include "math3d.hpp"
#include "regional_atmosphere.hpp"
#include "simulation_date_time.hpp"
#include "weather_snapshot.hpp"

#include <string>

namespace nsim {

struct AtmosphereState {
    Vec3 sun_dir{0.86f, 0.32f, 0.38f};
    Vec3 haze_cool{0.34f, 0.52f, 0.80f};
    Vec3 haze_warm{1.0f, 0.82f, 0.56f};
    Vec3 cloud_lit{1.0f, 0.96f, 0.90f};
    Vec3 cloud_shadow{0.44f, 0.52f, 0.68f};
    float haze_density = 0.000018f;
    float cloud_cov = 0.44f;
    float cloud_base_m = 2250.0f;
    float cloud_thick_m = 1650.0f;
    float precip = 0.0f;
    float exposure = 1.0f;
    float sun_elev_deg = 19.0f;
    int utc_minute = 9 * 60;
    bool is_night = false;
    bool fair_vfr = true;
    std::string hud_wx_line;
};

// Manages:
//  1. Simulated UTC solar position and compressed short-night cycle
//  2. Reverse-Z Main Scene FBO (GL_RGBA16F + GL_DEPTH_COMPONENT32F, quality-scaled 720p..1440p)
//  3. Quarter-Resolution Temporally Reprojected 3D Volumetric Raymarched Clouds (~0.35ms on iGPU, ZERO 2D sprites!)
//  4. Rayleigh + Mie Sky pass + AgX Filmic Tonemap + 1D Spain LUT Composite!
class SkyAndClouds {
public:
    SkyAndClouds() = default;
    ~SkyAndClouds();

    bool init(const std::string &shader_root, int win_w, int win_h, int quality,
              int pixel_percent = 60, int aa_mode = 2, int weather_detail = 0, int cloud_res_percent = 0);
    void shutdown();
    void resize_if_needed(int win_w, int win_h, int quality, int pixel_percent = 60, int aa_mode = 2,
                          int weather_detail = 0, int cloud_res_percent = 0);
    // Reconfigure only scene/post targets when the adaptive frame budget changes
    // internal resolution; cloud temporal history stays intact and never pops.
    void resize_scene_only(int pixel_percent, int aa_mode);

    void update_solar_and_weather(
        double ground_m, int tod_slot, double sim_time_sec,
        const SimulationDateTime &time, const SimulationSun &sun,
        float fog_regime_mult = 1.0f, float wx_advance01 = 0.28f,
        const WeatherSnapshot *baked = nullptr,
        const Vec2 *cloud_steer_wind_en_mps = nullptr,
        const LocalAirSample *local_air = nullptr,
        WeatherSource source = WeatherSource::Default,
        const Vec3 &ground_albedo = {0.18f, 0.16f, 0.12f},
        float water_frac = 0.0f,
        float cam_agl = 150.0f,
        float max_advect_dt = 2.0f
    );
    void reset_temporal_history() {
        history_valid_ = post_history_valid_ = prev_camera_valid_ = false;
        cloud_filter_time_ = -1.0;
    }
    void update_reflection_map_if_needed(double sim_time_sec,
                                         const Vec3 &ground_albedo = {0.18f, 0.16f, 0.12f},
                                         float water_frac = 0.0f,
                                         float cam_agl = 150.0f);

    void begin_scene_pass();
    // Fill the pixels left open by opaque terrain and scenery.
    void draw_sky_background(const Mat4 &inv_vp);
    // Snapshot opaque depth on the cloud ray grid before moving geometry draws.
    // Cloud history must not retain aircraft/car-shaped holes from prior frames.
    void capture_cloud_occlusion_depth();
    // Run 1/4-res temporally reprojected 3D volumetric cloud raymarch + AgX/LUT composite to backbuffer!
    void render_clouds_and_post(
        const Mat4 &vp, const Mat4 &inv_vp, const Mat4 &cloud_vp,
        const Vec3 &camera_forward,
        double cam_east_m, double cam_north_m, double cam_alt_m,
        GLuint cloud_noise_tex, GLuint cloud_vol_tex, GLuint cloud_detail_tex, GLuint lut_tex,
        GLuint atmo_field_tex, GLuint atmo_terrain_tex, const Vec4 &atmo_domain,
        GLuint local_atmo_field_tex, GLuint local_atmo_terrain_tex, const Vec4 &local_atmo_domain,
        float time_sec,
        const Vec4 &wx_fx = {0.0f, 0.0f, 0.0f, 0.0f},
        float step_scale = 1.0f,
        GLuint previous_field = 0, GLuint previous_local_field = 0, float field_blend = 1.0f,
        float max_domain_rain_mm_hr = 0.0f
    );
    // Draw a native-resolution cockpit over the reconstructed world image.
    void begin_native_cockpit_pass();
    void present(int x, int y, int width, int height, int window_w, int window_h) const;

    const AtmosphereState &atmo() const { return atmo_; }
    GLuint refl_env_tex() const { return refl_env_tex_; }
    GLuint world_hdr_tex() const { return post_history_tex_[1 - post_ping_]; }
    const Mat4 &prev_vp() const { return prev_vp_; }
    bool post_history_valid() const { return post_history_valid_; }
    Vec3 prev_cam_delta(double cam_e, double cam_n, double cam_alt) const {
        if (!prev_camera_valid_) return {0.0f, 0.0f, 0.0f};
        return {
            static_cast<float>(cam_e - prev_cam_east_m_),
            static_cast<float>(cam_alt - prev_cam_alt_m_),
            static_cast<float>(-(cam_n - prev_cam_north_m_))
        };
    }
    int scene_w() const { return scene_w_; }
    int scene_h() const { return scene_h_; }
    int cloud_w() const { return cloud_w_; }
    int cloud_h() const { return cloud_h_; }

private:
    void alloc_fbos(int win_w, int win_h, int quality, int pixel_percent, int aa_mode, int weather_detail, int cloud_res_percent = 0);
    void free_fbos();

    GLuint sky_prog_ = 0;
    GLuint cloud_prog_ = 0;
    GLuint post_prog_ = 0;
    GLuint refl_prog_ = 0;
    GLuint dummy_vao_ = 0;
    GLuint blue_noise_tex_ = 0;

    // Cached GL uniform locations (ZERO per-frame glGetUniformLocation string lookups!)
    GLint u_sky_inv_vp_ = -1, u_sky_sun_ = -1, u_sky_cool_ = -1, u_sky_warm_ = -1, u_sky_cov_ = -1;
    GLint u_cld_inv_vp_ = -1, u_cld_prev_vp_ = -1, u_cld_sun_ = -1, u_cld_cam_en_ = -1, u_cld_cam_alt_ = -1;
    GLint u_cld_cam_delta_ = -1;
    GLint u_cld_base_ = -1, u_cld_thick_ = -1, u_cld_cov_ = -1, u_cld_precip_ = -1, u_cld_time_ = -1;
    GLint u_cld_tblend_ = -1, u_cld_steps_ = -1;
    GLint u_cld_lit_ = -1, u_cld_sh_ = -1, u_cld_cool_ = -1, u_cld_warm_ = -1, u_cld_dom_ = -1, u_cld_local_dom_ = -1, u_cld_wx_fx_ = -1;
    GLint u_cld_advect_ = -1;
    GLint u_cld_field_blend_ = -1;
    GLint u_cld_fphase_ = -1;
    GLint u_cld_shaft_q_ = -1, u_cld_domain_rain_ = -1;
    uint32_t cloud_frame_idx_ = 0;
    GLint u_post_exp_ = -1, u_post_sun_uv_ = -1, u_post_warm_ = -1;
    GLint u_post_inv_vp_ = -1, u_post_prev_vp_ = -1, u_post_camera_delta_ = -1;
    GLint u_post_history_valid_ = -1, u_post_aa_mode_ = -1;
    // F3 solver-driven cloud-shadow uniforms (post pass).
    GLint u_post_cam_en_ = -1, u_post_cam_alt_ = -1, u_post_sun_dir_ = -1;
    GLint u_post_cloud_base_ = -1, u_post_cloud_cov_ = -1, u_post_cloud_advect_ = -1;
    GLint u_post_frame_phase_ = -1, u_post_cloud_shadow_enable_ = -1;
    GLint u_post_atmo_dom_ = -1, u_post_local_dom_ = -1, u_post_field_blend_ = -1;
    GLint u_refl_sun_ = -1, u_refl_cool_ = -1, u_refl_warm_ = -1, u_refl_lit_ = -1, u_refl_sh_ = -1, u_refl_cov_ = -1, u_refl_precip_ = -1;
    GLint u_refl_gnd_ = -1, u_refl_water_ = -1, u_refl_agl_ = -1;

    GLuint scene_fbo_ = 0;
    GLuint scene_col_ = 0;
    GLuint scene_depth_ = 0;
    GLuint cloud_occlusion_fbo_ = 0;
    GLuint cloud_occlusion_depth_ = 0;

    GLuint refl_fbo_ = 0;
    GLuint refl_env_tex_ = 0;
    int refl_w_ = 0, refl_h_ = 0;
    Vec3 refl_last_sun_{0.0f, -2.0f, 0.0f};
    float refl_last_cov_ = -1.0f;
    float refl_last_precip_ = -1.0f;
    Vec3 refl_last_cool_{-2.0f, 0.0f, 0.0f}, refl_last_warm_{-2.0f, 0.0f, 0.0f};
    Vec3 refl_last_cloud_lit_{-2.0f, 0.0f, 0.0f}, refl_last_cloud_shadow_{-2.0f, 0.0f, 0.0f};
    Vec3 refl_last_gnd_{0.18f, 0.16f, 0.12f};
    float refl_last_water_ = -1.0f;
    double refl_last_update_t_ = -1e9;

    GLuint cloud_fbo_[2]{};
    GLuint cloud_tex_[2]{};
    int cloud_ping_ = 0;
    bool history_valid_ = false;
    Mat4 prev_vp_ = Mat4::identity();
    Mat4 prev_cloud_vp_ = Mat4::identity();
    double prev_cam_east_m_ = 0.0, prev_cam_north_m_ = 0.0, prev_cam_alt_m_ = 0.0;
    Vec2 cloud_advect_en_{0.0f, 0.0f};
    Vec2 prev_cloud_advect_en_{0.0f, 0.0f};
    Vec2 cloud_steer_wind_en_{0.0f, 0.0f};
    bool cloud_steer_wind_init_ = false;
    double cloud_advect_time_ = -1.0;
    double cloud_filter_time_ = -1.0;
    float cloud_base_ = 0.0f, cloud_thickness_ = 0.0f, cloud_coverage_ = 0.0f, cloud_precip_ = 0.0f;
    Vec3 prev_camera_forward_{0.0f, 0.0f, -1.0f};
    bool prev_camera_valid_ = false;

    GLuint post_fbo_[2]{};
    GLuint display_fbo_ = 0;
    GLuint post_ldr_tex_ = 0;
    GLuint post_display_tex_ = 0;
    GLuint display_depth_ = 0;
    GLuint post_history_tex_[2]{};
    int post_ping_ = 0;
    bool post_history_valid_ = false;

    int scene_w_ = 0, scene_h_ = 0;
    int cloud_w_ = 0, cloud_h_ = 0;
    int cur_quality_ = -1;
    int cur_win_w_ = 0, cur_win_h_ = 0;
    int cloud_quality_ = 2;
    int cur_pixel_percent_ = 60, cur_aa_mode_ = 2;
    int cur_cloud_res_percent_ = 0;

    AtmosphereState atmo_{};
};

} // namespace nsim
