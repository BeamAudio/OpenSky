#include "volumetric_clouds.hpp"
#include "weather_dynamics.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace nsim {

namespace {
inline float smooth01(float lo, float hi, float v) {
    float t = std::clamp((v - lo) / std::max(1e-5f, hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Synthesizes a 64x64 tileable isotropic Void-and-Cluster Blue Noise mask (zero horizontal/Bayer bias).
std::vector<uint8_t> build_void_and_cluster_64() {
    constexpr int N = 64, N2 = N * N, R = 4, K = 9;
    float kern[K][K]{};
    for (int dy = -R; dy <= R; ++dy) {
        for (int dx = -R; dx <= R; ++dx) {
            kern[dy + R][dx + R] = std::exp(-static_cast<float>(dx * dx + dy * dy) / (2.0f * 1.5f * 1.5f));
        }
    }
    auto splat = [&](std::vector<float> &en, int px, int py, float s) {
        for (int dy = -R; dy <= R; ++dy) {
            const int yy = (py + dy + N) & 63;
            for (int dx = -R; dx <= R; ++dx) {
                const int xx = (px + dx + N) & 63;
                en[static_cast<size_t>(yy) * N + xx] += s * kern[dy + R][dx + R];
            }
        }
    };
    std::vector<uint8_t> st(N2, 0), st_dn(N2, 0);
    std::vector<float> en(N2, 0.0f), en_dn(N2, 0.0f);
    std::vector<int> ranks(N2, 0);
    uint32_t rng = 0x51a9d3u;
    auto rnd = [&]() {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        return static_cast<int>(rng & 4095u);
    };
    constexpr int INIT_PTS = 512;
    int placed = 0;
    while (placed < INIT_PTS) {
        const int p = rnd();
        if (!st[p]) { st[p] = 1; splat(en, p & 63, p >> 6, 1.0f); ++placed; }
    }
    for (int it = 0; it < 220; ++it) {
        int hi = -1, lo = -1; float he = -1e9f, le = 1e9f;
        for (int i = 0; i < N2; ++i) {
            if (st[i] && en[i] > he) { he = en[i]; hi = i; }
        }
        if (hi < 0) break;
        st[hi] = 0; splat(en, hi & 63, hi >> 6, -1.0f);
        for (int i = 0; i < N2; ++i) {
            if (!st[i] && en[i] < le) { le = en[i]; lo = i; }
        }
        if (lo == hi) { st[hi] = 1; splat(en, hi & 63, hi >> 6, 1.0f); break; }
        st[lo] = 1; splat(en, lo & 63, lo >> 6, 1.0f);
    }
    st_dn = st; en_dn = en;
    for (int r = INIT_PTS - 1; r >= 0; --r) {
        int hi = 0; float he = -1e9f;
        for (int i = 0; i < N2; ++i) if (st_dn[i] && en_dn[i] > he) { he = en_dn[i]; hi = i; }
        st_dn[hi] = 0; splat(en_dn, hi & 63, hi >> 6, -1.0f);
        ranks[hi] = r;
    }
    for (int r = INIT_PTS; r < N2 / 2; ++r) {
        int lo = 0; float le = 1e9f;
        for (int i = 0; i < N2; ++i) if (!st[i] && en[i] < le) { le = en[i]; lo = i; }
        st[lo] = 1; splat(en, lo & 63, lo >> 6, 1.0f);
        ranks[lo] = r;
    }
    std::fill(en.begin(), en.end(), 0.0f);
    for (int i = 0; i < N2; ++i) if (!st[i]) splat(en, i & 63, i >> 6, 1.0f);
    for (int r = N2 / 2; r < N2; ++r) {
        int hi = 0; float he = -1e9f;
        for (int i = 0; i < N2; ++i) if (!st[i] && en[i] > he) { he = en[i]; hi = i; }
        st[hi] = 1; splat(en, hi & 63, hi >> 6, -1.0f);
        ranks[hi] = r;
    }
    std::vector<uint8_t> out(N2);
    for (int i = 0; i < N2; ++i) out[i] = static_cast<uint8_t>((ranks[i] * 255 + 2047) / 4095);
    return out;
}
}

SkyAndClouds::~SkyAndClouds() {
    shutdown();
}

bool SkyAndClouds::init(const std::string &shader_root, int win_w, int win_h, int quality,
                        int pixel_percent, int aa_mode, int weather_detail, int cloud_res_percent) {
    sky_prog_   = compile_program_files(shader_root + "/fullscreen.vert", shader_root + "/sky.frag");
    cloud_prog_ = compile_program_files(shader_root + "/fullscreen.vert", shader_root + "/clouds_qres.frag");
    post_prog_  = compile_program_files(shader_root + "/fullscreen.vert", shader_root + "/post_tonemap.frag");
    refl_prog_  = compile_program_files(shader_root + "/fullscreen.vert", shader_root + "/env_reflect.frag");
    if (!sky_prog_ || !cloud_prog_ || !post_prog_ || !refl_prog_) return false;
    static_assert(kWeatherLevelCount == 8); // clouds_qres.frag binds two vec4 height groups.
    glUseProgram(cloud_prog_);
    glUniform4fv(glGetUniformLocation(cloud_prog_, "u_weather_heights[0]"), 2, kWeatherLevelAglM.data());
    glUseProgram(0);
    u_sky_inv_vp_  = glGetUniformLocation(sky_prog_, "u_inv_vp");
    u_sky_sun_     = glGetUniformLocation(sky_prog_, "u_sun_dir");
    u_sky_cool_    = glGetUniformLocation(sky_prog_, "u_haze_cool");
    u_sky_warm_    = glGetUniformLocation(sky_prog_, "u_haze_warm");
    u_sky_cov_     = glGetUniformLocation(sky_prog_, "u_cloud_cov");
    u_cld_inv_vp_  = glGetUniformLocation(cloud_prog_, "u_inv_vp");
    u_cld_prev_vp_ = glGetUniformLocation(cloud_prog_, "u_prev_vp");
    u_cld_cam_delta_ = glGetUniformLocation(cloud_prog_, "u_camera_delta");
    u_cld_sun_     = glGetUniformLocation(cloud_prog_, "u_sun_dir");
    u_cld_cam_en_  = glGetUniformLocation(cloud_prog_, "u_cam_en");
    u_cld_cam_alt_ = glGetUniformLocation(cloud_prog_, "u_cam_alt_m");
    u_cld_base_    = glGetUniformLocation(cloud_prog_, "u_cloud_base_m");
    u_cld_thick_   = glGetUniformLocation(cloud_prog_, "u_cloud_thick_m");
    u_cld_cov_     = glGetUniformLocation(cloud_prog_, "u_coverage");
    u_cld_precip_  = glGetUniformLocation(cloud_prog_, "u_precip");
    u_cld_time_    = glGetUniformLocation(cloud_prog_, "u_time");
    u_cld_tblend_  = glGetUniformLocation(cloud_prog_, "u_temporal_blend");
    u_cld_steps_   = glGetUniformLocation(cloud_prog_, "u_steps");
    u_cld_lit_     = glGetUniformLocation(cloud_prog_, "u_cloud_lit");
    u_cld_sh_      = glGetUniformLocation(cloud_prog_, "u_cloud_shadow");
    u_cld_cool_    = glGetUniformLocation(cloud_prog_, "u_haze_cool");
    u_cld_warm_    = glGetUniformLocation(cloud_prog_, "u_haze_warm");
    u_cld_dom_     = glGetUniformLocation(cloud_prog_, "u_atmo_domain");
    u_cld_local_dom_ = glGetUniformLocation(cloud_prog_, "u_atmo_local_domain");
    u_cld_wx_fx_   = glGetUniformLocation(cloud_prog_, "u_wx_fx");
    u_cld_advect_  = glGetUniformLocation(cloud_prog_, "u_cloud_advect");
    u_cld_field_blend_ = glGetUniformLocation(cloud_prog_, "u_field_blend");
    u_cld_fphase_  = glGetUniformLocation(cloud_prog_, "u_frame_phase");
    u_cld_shaft_q_ = glGetUniformLocation(cloud_prog_, "u_shaft_quality");
    u_cld_domain_rain_ = glGetUniformLocation(cloud_prog_, "u_max_domain_rain");
    u_post_exp_    = glGetUniformLocation(post_prog_, "u_exposure");
    u_post_sun_uv_ = glGetUniformLocation(post_prog_, "u_sun_uv_vis");
    u_post_warm_   = glGetUniformLocation(post_prog_, "u_haze_warm");
    u_post_inv_vp_ = glGetUniformLocation(post_prog_, "u_inv_vp");
    u_post_prev_vp_ = glGetUniformLocation(post_prog_, "u_prev_vp");
    u_post_camera_delta_ = glGetUniformLocation(post_prog_, "u_camera_delta");
    u_post_history_valid_ = glGetUniformLocation(post_prog_, "u_history_valid");
    u_post_aa_mode_ = glGetUniformLocation(post_prog_, "u_aa_mode");
    u_post_cam_en_ = glGetUniformLocation(post_prog_, "u_cam_en");
    u_post_cam_alt_ = glGetUniformLocation(post_prog_, "u_cam_alt_m");
    u_post_sun_dir_ = glGetUniformLocation(post_prog_, "u_sun_dir");
    u_post_cloud_base_ = glGetUniformLocation(post_prog_, "u_cloud_base_m");
    u_post_cloud_cov_ = glGetUniformLocation(post_prog_, "u_cloud_cov");
    u_post_cloud_advect_ = glGetUniformLocation(post_prog_, "u_cloud_advect");
    u_post_frame_phase_ = glGetUniformLocation(post_prog_, "u_frame_phase");
    u_post_cloud_shadow_enable_ = glGetUniformLocation(post_prog_, "u_cloud_shadow_enable");
    u_post_atmo_dom_ = glGetUniformLocation(post_prog_, "u_atmo_domain");
    u_post_local_dom_ = glGetUniformLocation(post_prog_, "u_atmo_local_domain");
    u_post_field_blend_ = glGetUniformLocation(post_prog_, "u_field_blend");
    u_refl_sun_    = glGetUniformLocation(refl_prog_, "u_sun_dir");
    u_refl_cool_   = glGetUniformLocation(refl_prog_, "u_haze_cool");
    u_refl_warm_   = glGetUniformLocation(refl_prog_, "u_haze_warm");
    u_refl_lit_    = glGetUniformLocation(refl_prog_, "u_cloud_lit");
    u_refl_sh_     = glGetUniformLocation(refl_prog_, "u_cloud_shadow");
    u_refl_cov_    = glGetUniformLocation(refl_prog_, "u_cloud_cov");
    u_refl_precip_ = glGetUniformLocation(refl_prog_, "u_precip");
    u_refl_gnd_    = glGetUniformLocation(refl_prog_, "u_ground_albedo");
    u_refl_water_  = glGetUniformLocation(refl_prog_, "u_water_frac");
    u_refl_agl_    = glGetUniformLocation(refl_prog_, "u_cam_agl");
    glCreateVertexArrays(1, &dummy_vao_);

    const std::vector<uint8_t> bn = build_void_and_cluster_64();
    glCreateTextures(GL_TEXTURE_2D, 1, &blue_noise_tex_);
    glTextureStorage2D(blue_noise_tex_, 1, GL_R8, 64, 64);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(blue_noise_tex_, 0, 0, 0, 64, 64, GL_RED, GL_UNSIGNED_BYTE, bn.data());
    glTextureParameteri(blue_noise_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(blue_noise_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(blue_noise_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(blue_noise_tex_, GL_TEXTURE_WRAP_T, GL_REPEAT);

    alloc_fbos(win_w, win_h, quality, pixel_percent, aa_mode, weather_detail, cloud_res_percent);
    return true;
}

void SkyAndClouds::shutdown() {
    free_fbos();
    if (refl_fbo_)       { glDeleteFramebuffers(1, &refl_fbo_); refl_fbo_ = 0; }
    if (refl_env_tex_)   { glDeleteTextures(1, &refl_env_tex_); refl_env_tex_ = 0; }
    if (blue_noise_tex_) { glDeleteTextures(1, &blue_noise_tex_); blue_noise_tex_ = 0; }
    if (sky_prog_)       { glDeleteProgram(sky_prog_);   sky_prog_ = 0; }
    if (cloud_prog_)     { glDeleteProgram(cloud_prog_); cloud_prog_ = 0; }
    if (post_prog_)      { glDeleteProgram(post_prog_);  post_prog_ = 0; }
    if (refl_prog_)      { glDeleteProgram(refl_prog_);  refl_prog_ = 0; }
    if (dummy_vao_)      { glDeleteVertexArrays(1, &dummy_vao_); dummy_vao_ = 0; }
}

void SkyAndClouds::free_fbos() {
    if (scene_fbo_)   { glDeleteFramebuffers(1, &scene_fbo_); scene_fbo_ = 0; }
    if (scene_col_)   { glDeleteTextures(1, &scene_col_);     scene_col_ = 0; }
    if (scene_depth_) { glDeleteTextures(1, &scene_depth_);   scene_depth_ = 0; }
    if (cloud_occlusion_fbo_) { glDeleteFramebuffers(1, &cloud_occlusion_fbo_); cloud_occlusion_fbo_ = 0; }
    if (cloud_occlusion_depth_) { glDeleteTextures(1, &cloud_occlusion_depth_); cloud_occlusion_depth_ = 0; }
    for (int i = 0; i < 2; i++) {
        if (cloud_fbo_[i]) { glDeleteFramebuffers(1, &cloud_fbo_[i]); cloud_fbo_[i] = 0; }
        if (cloud_tex_[i]) { glDeleteTextures(1, &cloud_tex_[i]);     cloud_tex_[i] = 0; }
        if (post_fbo_[i]) { glDeleteFramebuffers(1, &post_fbo_[i]); post_fbo_[i] = 0; }
        if (post_history_tex_[i]) { glDeleteTextures(1, &post_history_tex_[i]); post_history_tex_[i] = 0; }
    }
    if (display_fbo_) { glDeleteFramebuffers(1, &display_fbo_); display_fbo_ = 0; }
    if (post_ldr_tex_) { glDeleteTextures(1, &post_ldr_tex_); post_ldr_tex_ = 0; }
    if (post_display_tex_) { glDeleteTextures(1, &post_display_tex_); post_display_tex_ = 0; }
    if (display_depth_) { glDeleteTextures(1, &display_depth_); display_depth_ = 0; }
}

void SkyAndClouds::alloc_fbos(int win_w, int win_h, int quality, int pixel_percent, int aa_mode, int weather_detail, int cloud_res_percent) {
    free_fbos();
    cur_win_w_ = std::max(320, win_w);
    cur_win_h_ = std::max(240, win_h);
    static constexpr int kPresetToCloudQ[3] = {0, 4, 6};
    cur_quality_ = std::clamp(quality, 0, 2);
    const int want_rw = (cur_quality_ >= 2) ? 512 : 256;
    const int want_rh = (cur_quality_ >= 2) ? 256 : 128;
    const int want_rmips = (cur_quality_ >= 2) ? 9 : 8;
    if (refl_w_ != want_rw || refl_h_ != want_rh || !refl_env_tex_) {
        if (refl_fbo_) { glDeleteFramebuffers(1, &refl_fbo_); refl_fbo_ = 0; }
        if (refl_env_tex_) { glDeleteTextures(1, &refl_env_tex_); refl_env_tex_ = 0; }
        glCreateTextures(GL_TEXTURE_2D, 1, &refl_env_tex_);
        glTextureStorage2D(refl_env_tex_, want_rmips, GL_RGBA16F, want_rw, want_rh);
        glTextureParameteri(refl_env_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(refl_env_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(refl_env_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(refl_env_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glCreateFramebuffers(1, &refl_fbo_);
        glNamedFramebufferTexture(refl_fbo_, GL_COLOR_ATTACHMENT0, refl_env_tex_, 0);
        GLenum rdb = GL_COLOR_ATTACHMENT0;
        glNamedFramebufferDrawBuffers(refl_fbo_, 1, &rdb);
        refl_w_ = want_rw;
        refl_h_ = want_rh;
        refl_last_update_t_ = -1e9;
    }
    cloud_quality_ = weather_detail == 0 ? kPresetToCloudQ[cur_quality_] : std::clamp(weather_detail - 1, 0, 6);
    cur_pixel_percent_ = std::clamp(pixel_percent, 35, 150);
    cur_aa_mode_ = std::clamp(aa_mode, 0, 2);
    cur_cloud_res_percent_ = (cloud_res_percent <= 0) ? 0 : std::clamp(cloud_res_percent, 35, 100);

    // Keep the output native while letting users select the shaded pixel budget (down to 35% laptop / up to 150% SSAA).
    // sqrt maps the requested pixel-area percentage onto both buffer dimensions.
    float scale = std::sqrt(cur_pixel_percent_ / 100.0f);
    scene_w_ = std::max(320, static_cast<int>(cur_win_w_ * scale));
    scene_h_ = std::max(180, static_cast<int>(cur_win_h_ * scale));

    // Cloud resolution follows the output size and its own quality tier, NOT the
    // adaptive scene scale. Changing scene resolution must never reallocate cloud
    // history, which would make clouds pop every time the frame budget steps.
    static constexpr int kAutoCloudPct[7] = {32, 36, 42, 52, 68, 84, 100};
    const int auto_cloud_pct = kAutoCloudPct[std::clamp(cloud_quality_, 0, 6)];
    const int cloud_pct = cur_cloud_res_percent_ > 0 ? cur_cloud_res_percent_ : auto_cloud_pct;
    cloud_w_ = std::max(160, (cur_win_w_ * cloud_pct) / 100);
    cloud_h_ = std::max(90,  (cur_win_h_ * cloud_pct) / 100);

    glCreateTextures(GL_TEXTURE_2D, 1, &scene_col_);
    glTextureStorage2D(scene_col_, 1, GL_RGBA16F, scene_w_, scene_h_);
    glTextureParameteri(scene_col_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(scene_col_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(scene_col_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(scene_col_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glCreateTextures(GL_TEXTURE_2D, 1, &scene_depth_);
    glTextureStorage2D(scene_depth_, 1, GL_DEPTH_COMPONENT32F, scene_w_, scene_h_);
    glTextureParameteri(scene_depth_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(scene_depth_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(scene_depth_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(scene_depth_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glCreateTextures(GL_TEXTURE_2D, 1, &cloud_occlusion_depth_);
    glTextureStorage2D(cloud_occlusion_depth_, 1, GL_DEPTH_COMPONENT32F, cloud_w_, cloud_h_);
    glTextureParameteri(cloud_occlusion_depth_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(cloud_occlusion_depth_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(cloud_occlusion_depth_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(cloud_occlusion_depth_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateFramebuffers(1, &cloud_occlusion_fbo_);
    glNamedFramebufferTexture(cloud_occlusion_fbo_, GL_DEPTH_ATTACHMENT, cloud_occlusion_depth_, 0);
    const GLenum none = GL_NONE;
    glNamedFramebufferDrawBuffers(cloud_occlusion_fbo_, 1, &none);
    glNamedFramebufferReadBuffer(cloud_occlusion_fbo_, GL_NONE);

    glCreateFramebuffers(1, &scene_fbo_);
    glNamedFramebufferTexture(scene_fbo_, GL_COLOR_ATTACHMENT0, scene_col_, 0);
    glNamedFramebufferTexture(scene_fbo_, GL_DEPTH_ATTACHMENT, scene_depth_, 0);
    GLenum db = GL_COLOR_ATTACHMENT0;
    glNamedFramebufferDrawBuffers(scene_fbo_, 1, &db);

    for (int i = 0; i < 2; i++) {
        glCreateTextures(GL_TEXTURE_2D, 1, &cloud_tex_[i]);
        glTextureStorage2D(cloud_tex_[i], 1, GL_RGBA16F, cloud_w_, cloud_h_);
        glTextureParameteri(cloud_tex_[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(cloud_tex_[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(cloud_tex_[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(cloud_tex_[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glCreateFramebuffers(1, &cloud_fbo_[i]);
        glNamedFramebufferTexture(cloud_fbo_[i], GL_COLOR_ATTACHMENT0, cloud_tex_[i], 0);
        glNamedFramebufferDrawBuffers(cloud_fbo_[i], 1, &db);
    }

    // Full-resolution display target for native cockpit + UI; post/TAA runs at internal scene res.
    glCreateTextures(GL_TEXTURE_2D, 1, &post_display_tex_);
    glTextureStorage2D(post_display_tex_, 1, GL_RGBA8, cur_win_w_, cur_win_h_);
    glTextureParameteri(post_display_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(post_display_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCreateFramebuffers(1, &display_fbo_);
    glNamedFramebufferTexture(display_fbo_, GL_COLOR_ATTACHMENT0, post_display_tex_, 0);
    // Compact native-resolution reverse-Z depth is used only when rendering the
    // cockpit after reconstruction; the cockpit meshes are close to the camera.
    glCreateTextures(GL_TEXTURE_2D, 1, &display_depth_);
    glTextureStorage2D(display_depth_, 1, GL_DEPTH_COMPONENT16, cur_win_w_, cur_win_h_);
    glTextureParameteri(display_depth_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(display_depth_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTextureParameteri(display_depth_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(display_depth_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glNamedFramebufferTexture(display_fbo_, GL_DEPTH_ATTACHMENT, display_depth_, 0);
    glNamedFramebufferDrawBuffers(display_fbo_, 1, &db);

    const bool scaled_post = (scene_w_ != cur_win_w_ || scene_h_ != cur_win_h_);
    if (scaled_post) {
        glCreateTextures(GL_TEXTURE_2D, 1, &post_ldr_tex_);
        glTextureStorage2D(post_ldr_tex_, 1, GL_RGBA8, scene_w_, scene_h_);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    for (int i = 0; i < 2; i++) {
        glCreateTextures(GL_TEXTURE_2D, 1, &post_history_tex_[i]);
        glTextureStorage2D(post_history_tex_[i], 1, GL_RGBA16F, scene_w_, scene_h_);
        glTextureParameteri(post_history_tex_[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(post_history_tex_[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(post_history_tex_[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(post_history_tex_[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glCreateFramebuffers(1, &post_fbo_[i]);
        glNamedFramebufferTexture(post_fbo_[i], GL_COLOR_ATTACHMENT0,
                                  scaled_post ? post_ldr_tex_ : post_display_tex_, 0);
        glNamedFramebufferTexture(post_fbo_[i], GL_COLOR_ATTACHMENT1, post_history_tex_[i], 0);
        GLenum post_db[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        glNamedFramebufferDrawBuffers(post_fbo_[i], 2, post_db);
    }
    history_valid_ = false;
    post_history_valid_ = false;
    post_ping_ = 0;
}

void SkyAndClouds::resize_scene_only(int pixel_percent, int aa_mode) {
    pixel_percent = std::clamp(pixel_percent, 35, 150);
    if (pixel_percent == cur_pixel_percent_) return;
    cur_pixel_percent_ = pixel_percent;
    const float scale = std::sqrt(pixel_percent / 100.0f);
    const int old_w = scene_w_, old_h = scene_h_;
    scene_w_ = std::max(320, static_cast<int>(cur_win_w_ * scale));
    scene_h_ = std::max(180, static_cast<int>(cur_win_h_ * scale));

    glDeleteFramebuffers(1, &scene_fbo_); scene_fbo_ = 0;
    glDeleteTextures(1, &scene_col_); scene_col_ = 0;
    glDeleteTextures(1, &scene_depth_); scene_depth_ = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &scene_col_);
    glTextureStorage2D(scene_col_, 1, GL_RGBA16F, scene_w_, scene_h_);
    glTextureParameteri(scene_col_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(scene_col_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(scene_col_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(scene_col_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glCreateTextures(GL_TEXTURE_2D, 1, &scene_depth_);
    glTextureStorage2D(scene_depth_, 1, GL_DEPTH_COMPONENT32F, scene_w_, scene_h_);
    glTextureParameteri(scene_depth_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(scene_depth_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCreateFramebuffers(1, &scene_fbo_);
    glNamedFramebufferTexture(scene_fbo_, GL_COLOR_ATTACHMENT0, scene_col_, 0);
    glNamedFramebufferTexture(scene_fbo_, GL_DEPTH_ATTACHMENT, scene_depth_, 0);
    const GLenum db = GL_COLOR_ATTACHMENT0;
    glNamedFramebufferDrawBuffers(scene_fbo_, 1, &db);

    // Post color and history attachments must share the same dimensions. Cloud
    // history is already resolution-independent; preserve the post-TAA history
    // as well, otherwise every thermal resolution step drops all accumulated
    // samples and the clouds visibly pop on Balanced.
    const bool keep_history = post_history_valid_ && old_w > 0 && old_h > 0;
    unsigned int new_history[2] = {};
    unsigned int copy_fbo = 0;
    if (keep_history) glCreateFramebuffers(1, &copy_fbo);
    for (int i = 0; i < 2; ++i) {
        glCreateTextures(GL_TEXTURE_2D, 1, &new_history[i]);
        glTextureStorage2D(new_history[i], 1, GL_RGBA16F, scene_w_, scene_h_);
        glTextureParameteri(new_history[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(new_history[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(new_history[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(new_history[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (keep_history) {
            glNamedFramebufferTexture(copy_fbo, GL_COLOR_ATTACHMENT0, new_history[i], 0);
            glNamedFramebufferReadBuffer(post_fbo_[i], GL_COLOR_ATTACHMENT1);
            glBlitNamedFramebuffer(post_fbo_[i], copy_fbo,
                                   0, 0, old_w, old_h, 0, 0, scene_w_, scene_h_,
                                   GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glNamedFramebufferReadBuffer(post_fbo_[i], GL_COLOR_ATTACHMENT0);
        }
    }
    if (copy_fbo) glDeleteFramebuffers(1, &copy_fbo);

    const bool scaled_post = (scene_w_ != cur_win_w_ || scene_h_ != cur_win_h_);
    if (post_ldr_tex_) {
        glDeleteTextures(1, &post_ldr_tex_);
        post_ldr_tex_ = 0;
    }
    if (scaled_post) {
        glCreateTextures(GL_TEXTURE_2D, 1, &post_ldr_tex_);
        glTextureStorage2D(post_ldr_tex_, 1, GL_RGBA8, scene_w_, scene_h_);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(post_ldr_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    for (int i = 0; i < 2; ++i) {
        if (post_history_tex_[i]) glDeleteTextures(1, &post_history_tex_[i]);
        post_history_tex_[i] = new_history[i];
        glNamedFramebufferTexture(post_fbo_[i], GL_COLOR_ATTACHMENT0,
                                  scaled_post ? post_ldr_tex_ : post_display_tex_, 0);
        glNamedFramebufferTexture(post_fbo_[i], GL_COLOR_ATTACHMENT1, post_history_tex_[i], 0);
    }
    if (aa_mode != cur_aa_mode_) cur_aa_mode_ = aa_mode;
    if (!keep_history) post_history_valid_ = false;
    // post_ping_ is deliberately kept: the next frame must read the history we
    // just preserved, not restart the ping-pong sequence.
}

void SkyAndClouds::resize_if_needed(int win_w, int win_h, int quality, int pixel_percent, int aa_mode, int weather_detail, int cloud_res_percent) {
    pixel_percent = std::clamp(pixel_percent, 35, 150);
    aa_mode = std::clamp(aa_mode, 0, 2);
    const int norm_cloud_res = (cloud_res_percent <= 0) ? 0 : std::clamp(cloud_res_percent, 35, 100);
    static constexpr int kPresetToCloudQ[3] = {0, 4, 6};
    const int target_cloud_q = weather_detail == 0 ? kPresetToCloudQ[std::clamp(quality, 0, 2)] : std::clamp(weather_detail - 1, 0, 6);
    const bool structural = win_w != cur_win_w_ || win_h != cur_win_h_ || quality != cur_quality_ ||
                            cloud_quality_ != target_cloud_q || norm_cloud_res != cur_cloud_res_percent_;
    if (structural) {
        alloc_fbos(win_w, win_h, quality, pixel_percent, aa_mode, weather_detail, norm_cloud_res);
    } else if (pixel_percent != cur_pixel_percent_ || aa_mode != cur_aa_mode_) {
        // Adaptive resolution changes only the scene buffers. Cloud history keeps
        // accumulating, so the clouds evolve continuously instead of resetting.
        resize_scene_only(pixel_percent, aa_mode);
    }
}

void SkyAndClouds::update_solar_and_weather(
    double ground_m, int tod_slot, double sim_time_sec,
    const SimulationDateTime &time, const SimulationSun &sun, float fog_regime_mult, float wx_advance01,
    const WeatherSnapshot *baked,
    const Vec2 *cloud_steer_wind_en_mps,
    const LocalAirSample *local_air,
    WeatherSource source,
    const Vec3 &ground_albedo,
    float water_frac,
    float cam_agl,
    float max_advect_dt
) {
    atmo_.fair_vfr = (tod_slot < 0 || (tod_slot >= 0 && tod_slot <= 9));

    atmo_.utc_minute = time.utc_minute();
    atmo_.sun_dir = sun.direction;
    atmo_.sun_elev_deg = sun.elevation_deg;
    atmo_.is_night = sun.is_night;

    float wx = std::clamp(wx_advance01, 0.0f, 1.0f);
    if (cloud_advect_time_ < 0.0 || sim_time_sec + 1e-4 < cloud_advect_time_) {
        cloud_advect_en_ = {0.0f, 0.0f};
        cloud_steer_wind_init_ = false;
        cloud_advect_time_ = sim_time_sec;
    } else {
        const float adv_dt = static_cast<float>(std::clamp(sim_time_sec - cloud_advect_time_, 0.0, static_cast<double>(std::max(2.0f, max_advect_dt))));
        cloud_advect_time_ = sim_time_sec;
        float wx_u = 9.5f, wx_v = 4.2f;
        if (cloud_steer_wind_en_mps) {
            // Follow the exact mid-cloud steering wind (0.56*L1 + 0.44*L2) from the solved mesoscale weather field.
            wx_u = std::clamp(cloud_steer_wind_en_mps->x, -45.0f, 45.0f);
            wx_v = std::clamp(cloud_steer_wind_en_mps->y, -45.0f, 45.0f);
        } else if (baked) {
            const double dir = baked->wind_dir_from_deg * DEG2RAD_D;
            const float spd = std::clamp(baked->wind_speed_10m_mps * 1.08f, 1.5f, 35.0f);
            wx_u = static_cast<float>(-std::sin(dir) * spd);
            wx_v = static_cast<float>(-std::cos(dir) * spd);
        }
        if (!cloud_steer_wind_init_) {
            cloud_steer_wind_en_ = {wx_u, wx_v};
            cloud_steer_wind_init_ = true;
        } else if (adv_dt > 0.0f) {
            const float w_alpha = static_cast<float>(1.0 - std::exp(-adv_dt / 2.0f));
            cloud_steer_wind_en_.x = std::lerp(cloud_steer_wind_en_.x, wx_u, w_alpha);
            cloud_steer_wind_en_.y = std::lerp(cloud_steer_wind_en_.y, wx_v, w_alpha);
        }
        cloud_advect_en_.x += cloud_steer_wind_en_.x * adv_dt;
        cloud_advect_en_.y += cloud_steer_wind_en_.y * adv_dt;
    }
    if (baked) {
        atmo_.cloud_cov = std::clamp(baked->cloud_cov, 0.02f, 0.99f);
        atmo_.precip = baked->precip;
        atmo_.cloud_base_m = baked->cloud_base_m;
        atmo_.cloud_thick_m = baked->cloud_thick_m;
    } else {
        float dyn_osc = 0.055f * std::sin(static_cast<float>(sim_time_sec) * 0.028f) +
                        0.035f * std::cos(static_cast<float>(sim_time_sec) * 0.067f);
        wx = std::clamp(wx_advance01 + dyn_osc, 0.0f, 1.0f);
        atmo_.cloud_cov = std::lerp(0.16f, 0.94f, wx);
        atmo_.precip = std::clamp((wx - 0.56f) / 0.42f, 0.0f, 1.0f);
        double base_off = std::lerp(1350.0, 560.0, wx);
        atmo_.cloud_base_m = static_cast<float>(std::clamp(std::max(ground_m + base_off, std::lerp(2450.0, 1420.0, wx)), 1320.0, 2950.0));
        atmo_.cloud_thick_m = std::lerp(1450.0f, 2450.0f, wx);
    }
    char tod_tag[32];
    if (tod_slot >= 0 && tod_slot <= 9) {
        std::snprintf(tod_tag, sizeof(tod_tag), "TOD %d %s", tod_slot, kTodLabels[tod_slot]);
    } else if (tod_slot == 10) {
        std::snprintf(tod_tag, sizeof(tod_tag), "NIGHT RT-LIGHTS");
    } else {
        time.format_utc(tod_tag, sizeof(tod_tag));
    }

    float day_t = std::clamp((atmo_.sun_elev_deg + 2.0f) / 7.5f, 0.0f, 1.0f);
    float high_t = std::clamp(atmo_.sun_elev_deg / 26.0f, 0.0f, 1.0f);
    float storm_dim = std::lerp(1.0f, 0.66f, atmo_.precip);
    atmo_.haze_cool = mix(Vec3(0.004f, 0.008f, 0.022f), mix(Vec3(0.28f, 0.48f, 0.80f), Vec3(0.32f, 0.56f, 0.90f), high_t), day_t) * storm_dim;
    atmo_.haze_warm = mix(Vec3(0.014f, 0.016f, 0.028f), mix(Vec3(1.0f, 0.60f, 0.28f), Vec3(1.0f, 0.90f, 0.72f), high_t), day_t) * storm_dim;
    atmo_.cloud_lit = mix(Vec3(0.014f, 0.020f, 0.042f), mix(Vec3(1.32f, 0.86f, 0.50f), Vec3(1.26f, 1.22f, 1.15f), high_t), day_t);
    atmo_.cloud_shadow = mix(Vec3(0.004f, 0.007f, 0.016f), mix(Vec3(0.18f, 0.25f, 0.42f), Vec3(0.24f, 0.34f, 0.54f), high_t), day_t);
    float cloud_weather = std::clamp(smooth01(0.18f, 0.85f, atmo_.precip) * 0.56f +
                                     smooth01(0.76f, 0.98f, atmo_.cloud_cov) * 0.12f, 0.0f, 0.64f);
    atmo_.cloud_lit = mix(atmo_.cloud_lit, Vec3(0.84f, 0.90f, 0.98f) * std::lerp(0.78f, 1.0f, day_t), cloud_weather);
    atmo_.cloud_shadow = mix(atmo_.cloud_shadow, Vec3(0.09f, 0.115f, 0.165f) * std::lerp(0.72f, 1.0f, day_t), cloud_weather);
    // Haze is driven by the published weather model, not by a fixed constant.
    // Visibility sets the baseline extinction; cloud, precipitation, local cloud
    // fraction and humidity from the solver modulate it in real time.
    float rho = 0.32f / std::max(2500.0f, baked ? baked->visibility_m : 30000.0f);
    if (baked) rho *= 0.75f + 0.45f * baked->cloud_cov + 1.35f * baked->precip;
    if (local_air) {
        const float humid = static_cast<float>(std::clamp((local_air->relative_humidity - 0.55) / 0.45, 0.0, 1.0));
        const float drizzle = static_cast<float>(std::clamp(local_air->precipitation_mm_hr / 12.0, 0.0, 1.0));
        rho *= 0.85f + 0.90f * local_air->local_cloud_frac + 0.75f * humid + 0.35f * drizzle;
        if (local_air->in_cloud) rho = std::max(rho, 0.000060f);
    }
    rho *= fog_regime_mult * std::lerp(1.15f, 0.82f, high_t);
    atmo_.haze_density = std::clamp(rho, 0.000005f, 0.000120f);
    atmo_.exposure = std::lerp(1.12f, std::lerp(1.18f, 1.14f, high_t), day_t);

    char buf[160];
    const char *wx_tag = (atmo_.precip > 0.65f) ? "STORM!" : (atmo_.precip > 0.18f ? "RAIN+FOG" : (atmo_.cloud_cov > 0.72f ? "OVC" : (atmo_.cloud_cov > 0.46f ? "BKN" : "SCT")));
    std::snprintf(buf, sizeof(buf), "%s | SUN %+.1f deg | %s %d%% @ %dm | %s",
        tod_tag, atmo_.sun_elev_deg, wx_tag,
        static_cast<int>(atmo_.cloud_cov * 100.0f), static_cast<int>(atmo_.cloud_base_m),
        weather_source_label(source));
    atmo_.hud_wx_line = buf;
    update_reflection_map_if_needed(sim_time_sec, ground_albedo, water_frac, cam_agl);
}

void SkyAndClouds::update_reflection_map_if_needed(double sim_time_sec,
                                                 const Vec3 &ground_albedo,
                                                 float water_frac,
                                                 float cam_agl) {
    if (!refl_fbo_ || !refl_prog_) return;
    // Reflection radiance is only 256x128 (512x256 on F3), keep regeneration <= 0.5 Hz.
    if (std::abs(sim_time_sec - refl_last_update_t_) < 2.0) return;
    auto changed3 = [](const Vec3 &a, const Vec3 &b) {
        return std::abs(a.x-b.x) + std::abs(a.y-b.y) + std::abs(a.z-b.z) > 0.025f;
    };
    const bool changed = dot(atmo_.sun_dir, refl_last_sun_) <= 0.9999f ||
        std::abs(atmo_.cloud_cov - refl_last_cov_) >= 0.02f ||
        std::abs(atmo_.precip - refl_last_precip_) >= 0.035f ||
        std::abs(water_frac - refl_last_water_) >= 0.12f ||
        changed3(ground_albedo, refl_last_gnd_) ||
        changed3(atmo_.haze_cool, refl_last_cool_) || changed3(atmo_.haze_warm, refl_last_warm_) ||
        changed3(atmo_.cloud_lit, refl_last_cloud_lit_) || changed3(atmo_.cloud_shadow, refl_last_cloud_shadow_);
    if (!changed) return;
    refl_last_sun_ = atmo_.sun_dir;
    refl_last_cov_ = atmo_.cloud_cov;
    refl_last_precip_ = atmo_.precip;
    refl_last_water_ = water_frac;
    refl_last_gnd_ = ground_albedo;
    refl_last_cool_ = atmo_.haze_cool;
    refl_last_warm_ = atmo_.haze_warm;
    refl_last_cloud_lit_ = atmo_.cloud_lit;
    refl_last_cloud_shadow_ = atmo_.cloud_shadow;
    refl_last_update_t_ = sim_time_sec;

    glBindFramebuffer(GL_FRAMEBUFFER, refl_fbo_);
    glViewport(0, 0, refl_w_, refl_h_);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glUseProgram(refl_prog_);
    glUniform3f(u_refl_sun_, atmo_.sun_dir.x, atmo_.sun_dir.y, atmo_.sun_dir.z);
    glUniform3f(u_refl_cool_, atmo_.haze_cool.x, atmo_.haze_cool.y, atmo_.haze_cool.z);
    glUniform3f(u_refl_warm_, atmo_.haze_warm.x, atmo_.haze_warm.y, atmo_.haze_warm.z);
    glUniform3f(u_refl_lit_, atmo_.cloud_lit.x, atmo_.cloud_lit.y, atmo_.cloud_lit.z);
    glUniform3f(u_refl_sh_, atmo_.cloud_shadow.x, atmo_.cloud_shadow.y, atmo_.cloud_shadow.z);
    glUniform1f(u_refl_cov_, atmo_.cloud_cov);
    glUniform1f(u_refl_precip_, atmo_.precip);
    if (u_refl_gnd_ >= 0) glUniform3f(u_refl_gnd_, ground_albedo.x, ground_albedo.y, ground_albedo.z);
    if (u_refl_water_ >= 0) glUniform1f(u_refl_water_, std::clamp(water_frac, 0.0f, 1.0f));
    if (u_refl_agl_ >= 0) glUniform1f(u_refl_agl_, std::max(0.0f, cam_agl));
    glBindVertexArray(dummy_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glGenerateTextureMipmap(refl_env_tex_);
}

void SkyAndClouds::begin_scene_pass() {
    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_);
    glViewport(0, 0, scene_w_, scene_h_);
    // Reverse-Z clear depth to 0.0 (far infinity) + test GL_GREATER!
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glDepthMask(GL_TRUE);
    glClearDepth(0.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glDisable(GL_BLEND);
}

void SkyAndClouds::draw_sky_background(const Mat4 &inv_vp) {
    // The fullscreen triangle has reverse-Z depth zero, matching uncovered pixels.
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_EQUAL);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glUseProgram(sky_prog_);
    glUniformMatrix4fv(u_sky_inv_vp_, 1, GL_FALSE, inv_vp.m);
    glUniform3f(u_sky_sun_, atmo_.sun_dir.x, atmo_.sun_dir.y, atmo_.sun_dir.z);
    glUniform3f(u_sky_cool_, atmo_.haze_cool.x, atmo_.haze_cool.y, atmo_.haze_cool.z);
    glUniform3f(u_sky_warm_, atmo_.haze_warm.x, atmo_.haze_warm.y, atmo_.haze_warm.z);
    glUniform1f(u_sky_cov_, atmo_.cloud_cov);
    glBindVertexArray(dummy_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Restore the scene state for moving geometry and precipitation.
    glDepthFunc(GL_GREATER);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
}

void SkyAndClouds::capture_cloud_occlusion_depth() {
    glBlitNamedFramebuffer(scene_fbo_, cloud_occlusion_fbo_, 0, 0, scene_w_, scene_h_,
                           0, 0, cloud_w_, cloud_h_, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
}

void SkyAndClouds::render_clouds_and_post(
    const Mat4 &vp, const Mat4 &inv_vp, const Mat4 &cloud_vp,
    const Vec3 &camera_forward,
    double cam_east_m, double cam_north_m, double cam_alt_m,
    GLuint cloud_noise_tex, GLuint cloud_vol_tex, GLuint cloud_detail_tex, GLuint lut_tex,
    GLuint atmo_field_tex, GLuint atmo_terrain_tex, const Vec4 &atmo_domain,
    GLuint local_atmo_field_tex, GLuint local_atmo_terrain_tex, const Vec4 &local_atmo_domain,
    float time_sec, const Vec4 &wx_fx, float step_scale, GLuint previous_field, GLuint previous_local_field, float field_blend,
    float max_domain_rain_mm_hr
) {
    Vec3 camera_delta{0.0f, 0.0f, 0.0f};
    if (prev_camera_valid_) {
        camera_delta = {
            static_cast<float>(cam_east_m - prev_cam_east_m_),
            static_cast<float>(cam_alt_m - prev_cam_alt_m_),
            static_cast<float>(-(cam_north_m - prev_cam_north_m_))
        };
    }
    const double camera_step_m = std::sqrt(
        (cam_east_m - prev_cam_east_m_) * (cam_east_m - prev_cam_east_m_) +
        (cam_north_m - prev_cam_north_m_) * (cam_north_m - prev_cam_north_m_) +
        (cam_alt_m - prev_cam_alt_m_) * (cam_alt_m - prev_cam_alt_m_));
    const float forward_dot = std::clamp(
        camera_forward.x * prev_camera_forward_.x +
        camera_forward.y * prev_camera_forward_.y +
        camera_forward.z * prev_camera_forward_.z,
        -1.0f, 1.0f);
    const float camera_turn_rad = prev_camera_valid_ ? std::acos(forward_dot) : 0.0f;
    const auto smooth01 = [](float lo, float hi, float x) {
        const float u = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
        return u * u * (3.0f - 2.0f * u);
    };
    // Fast camera moves fade accumulation gradually instead of dropping all history
    // in one frame; this keeps cloud interiors smooth without visible ghost trails.
    const float temporal_blend = !history_valid_
        ? 0.0f
        : std::clamp(0.86f - static_cast<float>(camera_step_m) * 0.004f - camera_turn_rad * 1.2f, 0.58f, 0.86f) *
          (1.0f - smooth01(25.0f, 120.0f, static_cast<float>(camera_step_m)));
    const float frame_phase = static_cast<float>(std::fmod(static_cast<double>(cloud_frame_idx_++) * 0.618033988749895, 1.0));
    // Blend the cloud renderer's inputs between weather solves. The model
    // snapshot used for flight dynamics and weather readouts stays intact.
    const double cloud_dt = time_sec - cloud_filter_time_;
    // A long frame or a time scrub must never snap cloud parameters to their new
    // values; cap the per-frame step and let the 1.5 s filter converge naturally.
    const float blend = cloud_filter_time_ >= 0.0 && cloud_dt >= 0.0
        ? std::min(static_cast<float>(1.0 - std::exp(-cloud_dt / 1.5)),
                   cloud_dt >= 4.0 ? 0.25f : 1.0f) : 1.0f;
    cloud_base_ = std::lerp(cloud_base_, atmo_.cloud_base_m, blend);
    cloud_thickness_ = std::lerp(cloud_thickness_, atmo_.cloud_thick_m, blend);
    cloud_coverage_ = std::lerp(cloud_coverage_, atmo_.cloud_cov, blend);
    cloud_precip_ = std::lerp(cloud_precip_, atmo_.precip, blend);
    cloud_filter_time_ = time_sec;

    // 1. Quarter-Resolution Temporally Reprojected Living 3D Volumetric Cloud Pass (~0.35ms on Renoir iGPU!)
    int dst_idx = cloud_ping_;
    int src_idx = 1 - cloud_ping_;
    glBindFramebuffer(GL_FRAMEBUFFER, cloud_fbo_[dst_idx]);
    glViewport(0, 0, cloud_w_, cloud_h_);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    glUseProgram(cloud_prog_);
    // The terrain samples subpixels for TAA. Keep rays through the volume
    // stable and reproject along the motion of the cloud field itself.
    const Mat4 inv_cloud_vp = cloud_vp.inverse();
    glUniformMatrix4fv(u_cld_inv_vp_, 1, GL_FALSE, inv_cloud_vp.m);
    glUniformMatrix4fv(u_cld_prev_vp_, 1, GL_FALSE, prev_cloud_vp_.m);
    const Vec2 advect_delta = cloud_advect_en_ - prev_cloud_advect_en_;
    glUniform3f(u_cld_cam_delta_, camera_delta.x - advect_delta.x, camera_delta.y, camera_delta.z + advect_delta.y);
    glUniform3f(u_cld_sun_, atmo_.sun_dir.x, atmo_.sun_dir.y, atmo_.sun_dir.z);
    glUniform2f(u_cld_cam_en_, static_cast<float>(cam_east_m), static_cast<float>(cam_north_m));
    glUniform1f(u_cld_cam_alt_, static_cast<float>(cam_alt_m));
    glUniform1f(u_cld_base_, cloud_base_);
    glUniform1f(u_cld_thick_, cloud_thickness_);
    glUniform1f(u_cld_cov_, cloud_coverage_);
    glUniform1f(u_cld_precip_, cloud_precip_);
    glUniform1f(u_cld_time_, time_sec);
    glUniform1f(u_cld_tblend_, temporal_blend);
    static constexpr GLint kCloudSteps[7] = {18, 22, 26, 32, 38, 44, 52};
    const int base_steps = kCloudSteps[std::clamp(cloud_quality_, 0, 6)];
    const int scaled_steps = std::clamp(static_cast<int>(std::lround(base_steps * std::clamp(step_scale, 0.78f, 1.05f))), 16, 52);
    glUniform1i(u_cld_steps_, scaled_steps);
    glUniform3f(u_cld_lit_, atmo_.cloud_lit.x, atmo_.cloud_lit.y, atmo_.cloud_lit.z);
    glUniform3f(u_cld_sh_, atmo_.cloud_shadow.x, atmo_.cloud_shadow.y, atmo_.cloud_shadow.z);
    glUniform3f(u_cld_cool_, atmo_.haze_cool.x, atmo_.haze_cool.y, atmo_.haze_cool.z);
    glUniform3f(u_cld_warm_, atmo_.haze_warm.x, atmo_.haze_warm.y, atmo_.haze_warm.z);
    glUniform4f(u_cld_dom_, atmo_domain.x, atmo_domain.y, atmo_domain.z, atmo_domain.w);
    glUniform4f(u_cld_local_dom_, local_atmo_domain.x, local_atmo_domain.y,
                local_atmo_domain.z, local_atmo_domain.w);
    glUniform4f(u_cld_wx_fx_, wx_fx.x, wx_fx.y, wx_fx.z, wx_fx.w);
    glUniform2f(u_cld_advect_, -cloud_advect_en_.x, -cloud_advect_en_.y);
    glUniform1f(u_cld_field_blend_, field_blend);
    glBindTextureUnit(10, previous_field);
    glBindTextureUnit(11, previous_local_field);
    glUniform1f(u_cld_fphase_, frame_phase);
    if (u_cld_shaft_q_ >= 0) glUniform1i(u_cld_shaft_q_, cur_quality_);
    if (u_cld_domain_rain_ >= 0) glUniform1f(u_cld_domain_rain_, max_domain_rain_mm_hr);

    glBindTextureUnit(0, cloud_noise_tex);
    glBindTextureUnit(1, cloud_vol_tex);
    glBindTextureUnit(2, cloud_tex_[src_idx]);
    glBindTextureUnit(3, cloud_occlusion_depth_);
    glBindTextureUnit(4, atmo_field_tex);
    glBindTextureUnit(5, atmo_terrain_tex);
    glBindTextureUnit(6, cloud_detail_tex);
    glBindTextureUnit(7, local_atmo_field_tex);
    glBindTextureUnit(8, local_atmo_terrain_tex);
    glBindTextureUnit(9, blue_noise_tex_);
    glBindVertexArray(dummy_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    history_valid_ = true;
    cloud_ping_ = 1 - cloud_ping_;

    // 2. Reprojected temporal AA + AgX/LUT composite at internal scene resolution.
    // The history matches the scene jitter grid and stores linear HDR + reverse-Z depth.
    int post_dst = post_ping_;
    int post_src = 1 - post_ping_;
    glBindFramebuffer(GL_FRAMEBUFFER, post_fbo_[post_dst]);
    glViewport(0, 0, scene_w_, scene_h_);
    glUseProgram(post_prog_);
    glUniform1f(u_post_exp_, atmo_.exposure);
    glUniformMatrix4fv(u_post_inv_vp_, 1, GL_FALSE, inv_vp.m);
    glUniformMatrix4fv(u_post_prev_vp_, 1, GL_FALSE, prev_vp_.m);
    glUniform3f(u_post_camera_delta_, camera_delta.x, camera_delta.y, camera_delta.z);
    glUniform1i(u_post_history_valid_, post_history_valid_ ? 1 : 0);
    glUniform1i(u_post_aa_mode_, cur_aa_mode_);
    // F3 solver-driven cloud shadows. The post shader early-outs for F1/F2,
    // so none of these samplers or uniforms cost anything on the iGPU tier.
    glUniform2f(u_post_cam_en_, static_cast<float>(cam_east_m), static_cast<float>(cam_north_m));
    glUniform1f(u_post_cam_alt_, static_cast<float>(cam_alt_m));
    glUniform3f(u_post_sun_dir_, atmo_.sun_dir.x, atmo_.sun_dir.y, atmo_.sun_dir.z);
    glUniform1f(u_post_cloud_base_, cloud_base_);
    glUniform1f(u_post_cloud_cov_, cloud_coverage_);
    glUniform2f(u_post_cloud_advect_, -cloud_advect_en_.x, -cloud_advect_en_.y);
    glUniform1f(u_post_frame_phase_, frame_phase);
    glUniform1f(u_post_field_blend_, field_blend);
    glUniform4f(u_post_atmo_dom_, atmo_domain.x, atmo_domain.y, atmo_domain.z, atmo_domain.w);
    glUniform4f(u_post_local_dom_, local_atmo_domain.x, local_atmo_domain.y,
                local_atmo_domain.z, local_atmo_domain.w);
    glUniform1i(u_post_cloud_shadow_enable_, cur_quality_ >= 2 ? 1 : 0);
    // Project directional sun (at 100 km) into screen UV for lightweight Reverse-Z crepuscular scattering shafts!
    Vec4 sc = vp.mul({atmo_.sun_dir.x * 100000.0f, atmo_.sun_dir.y * 100000.0f, atmo_.sun_dir.z * 100000.0f, 1.0f});
    float su = 0.5f, sv = 0.5f, svis = 0.0f;
    if (sc.w > 0.001f) {
        su = (sc.x / sc.w) * 0.5f + 0.5f;
        sv = (sc.y / sc.w) * 0.5f + 0.5f;
        svis = std::clamp(1.25f - std::hypot(su - 0.5f, sv - 0.5f) * 0.85f, 0.0f, 1.0f);
    }
    float sun_el_vis = std::clamp((atmo_.sun_dir.y + 0.06f) / 0.22f, 0.0f, 1.0f);
    glUniform4f(u_post_sun_uv_, su, sv, svis, sun_el_vis);
    glUniform3f(u_post_warm_, atmo_.haze_warm.x, atmo_.haze_warm.y, atmo_.haze_warm.z);
    glBindTextureUnit(0, scene_col_);
    glBindTextureUnit(1, cloud_tex_[dst_idx]);
    glBindTextureUnit(2, lut_tex);
    glBindTextureUnit(3, scene_depth_);
    glBindTextureUnit(4, post_history_tex_[post_src]);
    glBindTextureUnit(5, cloud_occlusion_depth_);
    glBindTextureUnit(6, atmo_field_tex);
    glBindTextureUnit(7, previous_field);
    glBindTextureUnit(8, local_atmo_field_tex);
    glBindTextureUnit(9, previous_local_field);
    glBindVertexArray(dummy_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    if (post_ldr_tex_) {
        glBlitNamedFramebuffer(post_fbo_[post_dst], display_fbo_,
                               0, 0, scene_w_, scene_h_,
                               0, 0, cur_win_w_, cur_win_h_,
                               GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }

    // Draw HUD and read captures from the resolved image. The display FBO
    // shares the color target and has no temporal history attachment.
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glViewport(0, 0, cur_win_w_, cur_win_h_);
    glBindVertexArray(0);
    post_history_valid_ = true;
    post_ping_ = post_src;
    prev_vp_ = vp;
    prev_cloud_vp_ = cloud_vp;
    prev_cloud_advect_en_ = cloud_advect_en_;
    prev_cam_east_m_ = cam_east_m;
    prev_cam_north_m_ = cam_north_m;
    prev_cam_alt_m_ = cam_alt_m;
    prev_camera_forward_ = camera_forward;
    prev_camera_valid_ = true;
}

void SkyAndClouds::begin_native_cockpit_pass() {
    glBindFramebuffer(GL_FRAMEBUFFER, display_fbo_);
    glViewport(0, 0, cur_win_w_, cur_win_h_);
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    glDepthMask(GL_TRUE);
    glClearDepth(0.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
}

void SkyAndClouds::present(int x, int y, int width, int height, int window_w, int window_h) const {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (width < window_w || height < window_h) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    // PixelRect uses top-left coordinates like the X11 pointer. GL uses bottom-left.
    const int bottom = window_h - y - height;
    glBlitNamedFramebuffer(display_fbo_, 0, 0, 0, cur_win_w_, cur_win_h_,
        x, bottom, x + width, bottom + height, GL_COLOR_BUFFER_BIT, GL_LINEAR);
}

} // namespace nsim
