#include "aircraft_hud.hpp"
#include "../third_party/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

AircraftAndHud::~AircraftAndHud() {
    shutdown();
}


bool AircraftAndHud::init(const PackReader *pack, const std::string &asset_root, const AircraftPackage &aircraft,
                          const std::string &shader_root) {
    pack_ = pack;
    aircraft_ = aircraft;
    saitek_panels_.rescan();
    ac_prog_  = compile_program_files(shader_root + "/aircraft.vert", shader_root + "/aircraft.frag");
    hud_prog_ = compile_program_files(shader_root + "/hud.vert", shader_root + "/hud.frag");
    precip_prog_ = compile_program_files(shader_root + "/precip.vert", shader_root + "/precip.frag");
    if (!ac_prog_ || !hud_prog_) return false;
    u_ac_mvp_   = glGetUniformLocation(ac_prog_, "u_mvp");
    u_ac_model_ = glGetUniformLocation(ac_prog_, "u_model");
    u_ac_node_  = glGetUniformLocation(ac_prog_, "u_ac_node");
    u_ac_sun_   = glGetUniformLocation(ac_prog_, "u_sun_dir");
    u_ac_cool_  = glGetUniformLocation(ac_prog_, "u_haze_cool");
    u_ac_warm_  = glGetUniformLocation(ac_prog_, "u_haze_warm");
    u_ac_tint_  = glGetUniformLocation(ac_prog_, "u_base_tint");
    u_ac_pbr_   = glGetUniformLocation(ac_prog_, "u_pbr_factors");
    u_ac_em_    = glGetUniformLocation(ac_prog_, "u_emissive_col");
    u_ac_int_   = glGetUniformLocation(ac_prog_, "u_is_interior");
    u_ac_alpha_ = glGetUniformLocation(ac_prog_, "u_alpha_mul");
    u_ac_livery_ = glGetUniformLocation(ac_prog_, "u_livery");
    u_ac_unlit_ = glGetUniformLocation(ac_prog_, "u_unlit");
    u_ac_cabin_glass_ = glGetUniformLocation(ac_prog_, "u_cabin_glass");
    u_ac_glass_weather_ = glGetUniformLocation(ac_prog_, "u_glass_weather");
    u_ac_glass_flow_f_ = glGetUniformLocation(ac_prog_, "u_glass_flow_front");
    u_ac_glass_flow_s_ = glGetUniformLocation(ac_prog_, "u_glass_flow_side");
    u_ac_rain_luts_ = glGetUniformLocation(ac_prog_, "u_rain_luts");
    u_ac_glass_fx_ = glGetUniformLocation(ac_prog_, "u_glass_fx");
    u_ac_plane_wx_ = glGetUniformLocation(ac_prog_, "u_plane_wx");
    u_ac_glass_wiper_ = glGetUniformLocation(ac_prog_, "u_glass_wiper");
    u_ac_win_sim_ = glGetUniformLocation(ac_prog_, "u_windshield_sim");
    u_ac_win_sim_s_ = glGetUniformLocation(ac_prog_, "u_windshield_sim_side");
    u_ac_win_sim_r_ = glGetUniformLocation(ac_prog_, "u_windshield_sim_rear");
    win_sim_prog_ = compile_program_files(shader_root + "/fullscreen.vert", shader_root + "/windshield_rain_sim.frag");
    if (win_sim_prog_) {
        u_ws_flow_ = glGetUniformLocation(win_sim_prog_, "u_flow_params");
        u_ws_wiper_ = glGetUniformLocation(win_sim_prog_, "u_wiper_params");
        u_ws_env_ = glGetUniformLocation(win_sim_prog_, "u_env_params");
        u_ws_pane_ = glGetUniformLocation(win_sim_prog_, "u_sim_pane");
        glCreateVertexArrays(1, &win_sim_vao_);
        update_windshield_sim_buffers();
    }
    u_ac_dmg_zones_ = glGetUniformLocation(ac_prog_, "u_dmg_zones");
    u_ac_dmg_extra_ = glGetUniformLocation(ac_prog_, "u_dmg_extra");
    u_ac_baked_reflection_ = glGetUniformLocation(ac_prog_, "u_baked_reflection");
    u_ac_detail_ = glGetUniformLocation(ac_prog_, "u_aircraft_detail");
    u_ac_native_output_ = glGetUniformLocation(ac_prog_, "u_native_output");
    u_ac_output_exposure_ = glGetUniformLocation(ac_prog_, "u_output_exposure");
    u_ac_output_lut_ = glGetUniformLocation(ac_prog_, "u_output_lut");
    u_ac_refl_vp_ = glGetUniformLocation(ac_prog_, "u_refl_vp");
    u_ac_ssr_enabled_ = glGetUniformLocation(ac_prog_, "u_ssr_enabled");
    u_ac_ultra_ = glGetUniformLocation(ac_prog_, "u_ac_ultra");
    u_ac_sun_ac_ = glGetUniformLocation(ac_prog_, "u_sun_ac");
    u_ac_ext_ssr_ = glGetUniformLocation(ac_prog_, "u_ext_ssr_enabled");
    u_ac_ckpt_detail_arr_ = glGetUniformLocation(ac_prog_, "u_cockpit_detail_arr");
    u_ac_ckpt_mat_class_ = glGetUniformLocation(ac_prog_, "u_cockpit_mat_class");
    u_ac_gi_tier_ = glGetUniformLocation(ac_prog_, "u_cockpit_gi_tier");
    u_ac_canopy_center_ = glGetUniformLocation(ac_prog_, "u_canopy_center_ac");
    u_ac_canopy_inv_ext_ = glGetUniformLocation(ac_prog_, "u_canopy_inv_ext_ac");
    u_ac_canopy_continuous_ = glGetUniformLocation(ac_prog_, "u_canopy_continuous");
    u_ac_ckpt_lit_ = glGetUniformLocation(ac_prog_, "u_ckpt_lit");
    u_hud_scr_  = glGetUniformLocation(hud_prog_, "u_screen_size");
    u_hud_tex_mode_ = glGetUniformLocation(hud_prog_, "u_tex_mode");
    if (precip_prog_) {
        u_pr_vp_    = glGetUniformLocation(precip_prog_, "u_vp");
        u_pr_cam_   = glGetUniformLocation(precip_prog_, "u_cam_world");
        u_pr_vel_   = glGetUniformLocation(precip_prog_, "u_rel_vel");
        u_pr_right_ = glGetUniformLocation(precip_prog_, "u_cam_right");
        u_pr_up_    = glGetUniformLocation(precip_prog_, "u_cam_up");
        u_pr_time_  = glGetUniformLocation(precip_prog_, "u_time");
        u_pr_snow_  = glGetUniformLocation(precip_prog_, "u_snow");
        u_pr_int_   = glGetUniformLocation(precip_prog_, "u_intensity");
        u_pr_col_   = glGetUniformLocation(precip_prog_, "u_color");
        glCreateVertexArrays(1, &precip_vao_);
    }

    uint8_t wpix[4] = {255, 255, 255, 255};
    glCreateTextures(GL_TEXTURE_2D, 1, &white_tex_);
    glTextureStorage2D(white_tex_, 1, GL_RGBA8, 1, 1);
    glTextureSubImage2D(white_tex_, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, wpix);
    glTextureParameteri(white_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureParameteri(white_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    // Two physically simulated weather LUT volumes hold four precipitation
    // regimes each. Runtime glass shading selects/interpolates a 3D slice; no
    // particle simulation or per-frame texture upload runs in the game.
    auto load_rain_lut = [&](const std::string &path) -> GLuint {
        int rw = 0, rh = 0, rc = 0;
        unsigned char *rpix = stbi_load(path.c_str(), &rw, &rh, &rc, 4);
        if (rpix && rw == 512 && rh == 512 * 4) {
            GLuint tex = 0;
            glCreateTextures(GL_TEXTURE_3D, 1, &tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTextureStorage3D(tex, 1, GL_RGBA8, rw, rh / 4, 4);
            glTextureSubImage3D(tex, 0, 0, 0, 0, rw, rh / 4, 4,
                                GL_RGBA, GL_UNSIGNED_BYTE, rpix);
            glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
            stbi_image_free(rpix);
            return tex;
        } else {
            if (rpix) stbi_image_free(rpix);
            std::fprintf(stderr, "[AIRCRAFT] Warning: invalid rain LUT volume %s (%dx%d; expected 512x2048)\n",
                         path.c_str(), rw, rh);
            return 0;
        }
    };
    std::filesystem::path rain_front, rain_side;
    std::string asset_error;
    if (!resolve_aircraft_asset(aircraft_, aircraft_.rain_front, asset_root, rain_front, asset_error) ||
        !resolve_aircraft_asset(aircraft_, aircraft_.rain_side, asset_root, rain_side, asset_error)) {
        std::fprintf(stderr, "[AIRCRAFT] Invalid optional package texture: %s\n", asset_error.c_str());
        return false;
    }
    if (!rain_front.empty()) windshield_rain_front_tex_ = load_rain_lut(rain_front.string());
    if (!rain_side.empty()) windshield_rain_side_tex_ = load_rain_lut(rain_side.string());
    if (windshield_rain_front_tex_ && windshield_rain_side_tex_)
        std::printf("[AIRCRAFT] 512x512x4 physically simulated rain LUTs loaded (front + side glass).\n");

    if (!init_physics(pack, aircraft.flight_model_dir.string())) return false;
    opentrack_.start_listening(4242);

    std::filesystem::path exterior_path, cockpit_path;
    if (!resolve_aircraft_asset(aircraft_, aircraft_.exterior_model, asset_root, exterior_path, asset_error) ||
        !WorldObjects::load_colored_glb(exterior_path.string(), ext_mesh_)) {
        std::fprintf(stderr, "[AIRCRAFT] Unable to load aircraft exterior (%s): %s\n",
                     aircraft_.id.c_str(), asset_error.c_str());
        return false;
    }
    if (!aircraft_.cockpit_model.empty() &&
        (!resolve_aircraft_asset(aircraft_, aircraft_.cockpit_model, asset_root, cockpit_path, asset_error) ||
         !WorldObjects::load_colored_glb(cockpit_path.string(), ckpt_mesh_, true))) {
        std::fprintf(stderr, "[AIRCRAFT] Unable to load aircraft cockpit (%s): %s\n",
                     aircraft_.id.c_str(), asset_error.c_str());
        return false;
    }
    init_avionics_display_texture();
    const std::string windshield_node = visual_node_name(ckpt_mesh_, "Windshield");
    if (auto wi = ckpt_mesh_.node_index.find(windshield_node); wi != ckpt_mesh_.node_index.end()) {
        size_t count = 0;
        float material_alpha = 1.0f;
        for (const auto &sm : ckpt_mesh_.submeshes) if (sm.node_idx == wi->second) {
            ++count;
            material_alpha = sm.base_color.w;
        }
        std::printf("[AIRCRAFT] Cockpit windshield node %d: %zu draw part(s), GLTF alpha %.3f, rain %s.\n",
                    wi->second, count, material_alpha,
                    windshield_rain_front_tex_ && windshield_rain_side_tex_ ? "ready" : "unavailable");
    } else {
        if (!aircraft_.cockpit_model.empty())
            std::fprintf(stderr, "[AIRCRAFT] Optional windshield node '%s' is missing; cockpit rain effects are disabled.\n",
                         windshield_node.c_str());
    }

    // Load the League Spartan SemiBold HiDPI atlas (1024x576, 16x6 cells, with a soft dark drop shadow).
    {
        int fw = 0, fh = 0, fch = 0;
        std::string fpath = asset_root + "/pbr/hud_font.png";
        unsigned char *fpix = stbi_load(fpath.c_str(), &fw, &fh, &fch, 4);
        if (fpix && fw > 0 && fh > 0) {
            int mips = 1;
            for (int m = std::max(fw, fh); m > 1; m >>= 1) mips++;
            glCreateTextures(GL_TEXTURE_2D, 1, &hud_font_tex_);
            glTextureStorage2D(hud_font_tex_, mips, GL_RGBA8, fw, fh);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTextureSubImage2D(hud_font_tex_, 0, 0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, fpix);
            glGenerateTextureMipmap(hud_font_tex_);
            glTextureParameteri(hud_font_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTextureParameteri(hud_font_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTextureParameteri(hud_font_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTextureParameteri(hud_font_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            stbi_image_free(fpix);
        } else {
            if (fpix) stbi_image_free(fpix);
            std::fprintf(stderr, "[HUD] Warning: failed to load %s\n", fpath.c_str());
        }
    }

    glCreateVertexArrays(1, &hud_vao_);
    glCreateBuffers(1, &hud_vbo_);
    hud_vbo_cap_ = 32768;
    glNamedBufferData(hud_vbo_, static_cast<GLsizeiptr>(hud_vbo_cap_ * sizeof(HudVert)), nullptr, GL_STREAM_DRAW);
    glVertexArrayVertexBuffer(hud_vao_, 0, hud_vbo_, 0, sizeof(HudVert));
    glEnableVertexArrayAttrib(hud_vao_, 0); glVertexArrayAttribFormat(hud_vao_, 0, 2, GL_FLOAT, GL_FALSE, 0); glVertexArrayAttribBinding(hud_vao_, 0, 0);
    glEnableVertexArrayAttrib(hud_vao_, 1); glVertexArrayAttribFormat(hud_vao_, 1, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float)); glVertexArrayAttribBinding(hud_vao_, 1, 0);
    glEnableVertexArrayAttrib(hud_vao_, 2); glVertexArrayAttribFormat(hud_vao_, 2, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float)); glVertexArrayAttribBinding(hud_vao_, 2, 0);
    hud_verts_.reserve(8192);
    init_wiper_mesh();
    return true;
}

bool AircraftAndHud::init_physics(const PackReader *pack, const std::string &aircraft_dir) {
    if (!pack) return false;
    pack_ = pack;
    fdm_.set_ground_provider([this](double lat, double lon) {
        nspain::FlightGround ground{};
        double runway_elev = 0.0, friction = ground.friction, roughness = ground.roughness;
        std::string runway_id;
        if (pack_ && pack_->query_runway(lat, lon, runway_elev, friction, roughness, runway_id)) {
            ground.elev_m = runway_elev + 0.35;
            ground.friction = friction;
            ground.roughness = roughness;
            ground.solid = true;
        } else if (pack_ && pack_->query_airport_pad(lat, lon, runway_elev, friction, roughness)) {
            ground.elev_m = runway_elev;
            ground.friction = friction;
            ground.roughness = roughness;
            ground.solid = true;
        } else if (pack_) {
            ground.elev_m = pack_->sample_elevation(lat, lon);
            ground.friction = 0.58;
            ground.roughness = 0.36;
            ground.solid = pack_->sample_surface(lat, lon).z <= 0.35f;
        }
        // Weather-coupled surface grip: rain lowers braking friction (wet runway), freezing rain/snow turns slick!
        if (ground_wetness_ > 0.02) {
            const bool icy = (last_air_.oat_c < 0.5 && ground_wetness_ > 0.15);
            const double grip_mult = icy ? std::lerp(1.0, 0.38, ground_wetness_) : std::lerp(1.0, 0.62, ground_wetness_);
            ground.friction = std::max(0.20, ground.friction * grip_mult);
        }
        last_surf_friction_ = ground.friction;
        return ground;
    });
    if (!fdm_.load(aircraft_dir)) {
        std::fprintf(stderr, "[JSBSIM] Aircraft package '%s' failed to load from %s\n",
                     aircraft_.id.c_str(), aircraft_dir.c_str());
        return false;
    }
    std::printf("[JSBSIM] Upstream JSBSim %s | aircraft package %s (%s)\n",
                nspain::FlightModel::version().c_str(), aircraft_.id.c_str(), aircraft_.name.c_str());
    nspain::PistonSystemsConfig systems_config{};
    systems_config.left_tank_capacity_gal = aircraft_.left_tank_capacity_gal;
    systems_config.right_tank_capacity_gal = aircraft_.right_tank_capacity_gal;
    systems_config.oil_capacity_quarts = aircraft_.oil_capacity_quarts;
    systems_config.max_flaps_deg = aircraft_.max_flaps_deg;
    systems_config.bus_voltage = aircraft_.bus_voltage;
    if (aircraft_.uses_rotax_912()) systems_config.profile = nspain::PistonSystemsProfile::Rotax912UlsV1;
    systems_.configure(systems_config);
    if (aircraft_.starts_cold_and_dark) systems_.reset_cold_and_dark();
    else systems_.reset_to_running_default();
    reset_flight(st_.lat_deg, st_.lon_deg, st_.alt_msl_m, st_.heading_deg, st_.speed_mps * 1.94384, false);
    return true;
}

void AircraftAndHud::shutdown() {
    opentrack_.stop_listening();
    yoke_.shutdown();
    saitek_panels_.shutdown();
    auto del_g = [](GlbMeshData &m) {
        if (m.vao) { glDeleteVertexArrays(1, &m.vao); m.vao = 0; }
        if (m.vbo) { glDeleteBuffers(1, &m.vbo); m.vbo = 0; }
        if (m.ebo) { glDeleteBuffers(1, &m.ebo); m.ebo = 0; }
        for (GLuint t : m.owned_textures) if (t) glDeleteTextures(1, &t);
        m.owned_textures.clear();
    };
    del_g(ext_mesh_);
    del_g(ckpt_mesh_);
    avionics_tex_ = 0;
    avionics_base_rgba_.clear();
    avionics_work_rgba_.clear();
    panel_face_tex_ = 0;
    davtron_base_rgba_.clear();
    davtron_work_rgba_.clear();
    steam_dials_tex_ = 0;
    steam_base_rgba_.clear();
    steam_cell_rgba_.clear();
    if (windshield_rain_front_tex_) { glDeleteTextures(1, &windshield_rain_front_tex_); windshield_rain_front_tex_ = 0; }
    if (windshield_rain_side_tex_) { glDeleteTextures(1, &windshield_rain_side_tex_); windshield_rain_side_tex_ = 0; }
    if (cockpit_detail_arr_) { glDeleteTextures(1, &cockpit_detail_arr_); cockpit_detail_arr_ = 0; }
    if (white_tex_)    { glDeleteTextures(1, &white_tex_); white_tex_ = 0; }
    if (hud_font_tex_) { glDeleteTextures(1, &hud_font_tex_); hud_font_tex_ = 0; }
    if (ac_prog_)  { glDeleteProgram(ac_prog_); ac_prog_ = 0; }
    if (precip_prog_) { glDeleteProgram(precip_prog_); precip_prog_ = 0; }
    if (precip_vao_)  { glDeleteVertexArrays(1, &precip_vao_); precip_vao_ = 0; }
    if (hud_prog_) { glDeleteProgram(hud_prog_); hud_prog_ = 0; }
    if (hud_vao_)  { glDeleteVertexArrays(1, &hud_vao_); hud_vao_ = 0; }
    if (hud_vbo_)  { glDeleteBuffers(1, &hud_vbo_); hud_vbo_ = 0; hud_vbo_cap_ = 0; }
    if (wiper_vao_) { glDeleteVertexArrays(1, &wiper_vao_); wiper_vao_ = 0; }
    if (wiper_vbo_) { glDeleteBuffers(1, &wiper_vbo_); wiper_vbo_ = 0; }
    if (wiper_ebo_) { glDeleteBuffers(1, &wiper_ebo_); wiper_ebo_ = 0; }
    wiper_idx_count_ = 0;
    for (int pane = 0; pane < 3; ++pane) {
        if (windshield_sim_fbo_[pane][0]) {
            glDeleteFramebuffers(2, windshield_sim_fbo_[pane]);
            windshield_sim_fbo_[pane][0] = windshield_sim_fbo_[pane][1] = 0;
        }
        if (windshield_sim_tex_[pane][0]) {
            glDeleteTextures(2, windshield_sim_tex_[pane]);
            windshield_sim_tex_[pane][0] = windshield_sim_tex_[pane][1] = 0;
        }
        win_sim_valid_[pane] = false;
    }
    if (win_sim_vao_) { glDeleteVertexArrays(1, &win_sim_vao_); win_sim_vao_ = 0; }
    if (win_sim_prog_) { glDeleteProgram(win_sim_prog_); win_sim_prog_ = 0; }
    win_sim_quality_ = win_sim_requested_quality_ = -1;
}

void AircraftAndHud::reset_flight(double lat, double lon, double alt_m, double hdg_deg, double ias_kt, bool on_ground) {
    st_.runway_tracking = false;
    mouse_yoke_roll_ = mouse_yoke_pitch_ = 0.0;
    raw_yoke_x_ = raw_yoke_y_ = 0.0;
    yoke_anchor_valid_ = false;
    kb_bank_cmd_ = kb_pitch_cmd_ = 0.0;
    st_.aileron = st_.elevator = st_.rudder = st_.trim = 0.0;
    st_.autotrim = false;
    st_.autotrim_bank_deg = 0.0;
    st_.autotrim_pitch_deg = 3.0;
    st_.cockpit_fov_zoom_deg = -1.0f;
    ap_cmd_ail_ = ap_cmd_elv_ = ap_cmd_rud_ = 0.0;
    ap_cmd_bank_deg_ = 0.0;
    ap_cmd_vsi_fpm_ = 0.0;
    ap_cmd_pitch_deg_ = 2.2;
    throttle_hw_active_ = mixture_hw_active_ = false;
    throttle_hw_last_ = mixture_hw_last_ = -1.0;
    st_.ap_master = false;
    st_.ap_vs_hold = false;
    st_.ap_alt_hold = false;
    st_.ap_alt_arm = false;
    st_.ap_vs_fpm = 0.0;
    st_.ap_disconnect_warn_s = 0.0f;
    st_.ap_trim_annunc = 0;
    st_.ap_hdg_deg = hdg_deg;
    if (!aircraft_.has_wipers) st_.wiper_mode = 0;
    st_.ap_alt_ft = std::round(alt_m * 3.28084 / 100.0) * 100.0;
    st_.ind_alt_ft = alt_m * 3.28084 + (systems_.get_baro_hpa() - 1013.25) * 27.3;
    ai_gyro_spool_ = systems_.is_engine_running() ? 1.0f : 0.0f;
    wiper_phase_ = 0.0f;
    wiper_pos_ = 0.0f;
    wiper_prev_pos_ = 0.0f;
    wiper_park_age_s_ = 12.0f;
    wiper_freq_ = 0.0f;
    for (int pane = 0; pane < 3; ++pane) {
        win_sim_dry_s_[pane] = 10.0f;
        if (!win_sim_valid_[pane] || !windshield_sim_tex_[pane][0]) continue;
        static const float kZero4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        glClearTexImage(windshield_sim_tex_[pane][0], 0, GL_RGBA, GL_FLOAT, kZero4);
        glClearTexImage(windshield_sim_tex_[pane][1], 0, GL_RGBA, GL_FLOAT, kZero4);
        win_sim_valid_[pane] = false;
    }
    prev_ground_coll_ = on_ground;
    prev_vsi_coll_ = 0.0;
    impact_cooldown_s_ = 0.0;
    impact_fx_s_ = 0.0f;
    collision_msg_.clear();
    collision_msg_s_ = 0.0;
    broken_parts_.clear();
    broken_wing_l_ = broken_wing_r_ = broken_tail_ = broken_prop_ = false;
    broken_gear_n_ = broken_gear_l_ = broken_gear_r_ = false;
    airframe_destroyed_ = false;
    if (!owned_mode_) {
        damage_ = prop_nicks_ = gear_alignment_ = windshield_crack_ = 0.0;
        dmg_nose_ = dmg_wing_l_ = dmg_wing_r_ = dmg_tail_ = 0.0;
    }
    taxi_hold_hdg_deg_ = hdg_deg;
    taxi_hold_valid_ = true;
    st_.lat_deg = lat;
    st_.lon_deg = lon;
    st_.ground_m = pack_->sample_elevation(lat, lon);
    if (on_ground) {
        double mlat, mlon;
        nspain::meters_per_degree(lat, mlat, mlon);
        const double hr = hdg_deg * DEG2RAD_D;
        const double fe = std::sin(hr), fn = std::cos(hr);
        const double re = std::cos(hr), rn = -std::sin(hr);
        const double pts[4][2] = {{0.0, 0.0}, {fe * 2.0, fn * 2.0}, {-fe * 0.6 + re * 1.5, -fn * 0.6 + rn * 1.5},
                                  {-fe * 0.6 - re * 1.5, -fn * 0.6 - rn * 1.5}};
        for (const auto &p : pts) {
            const double plat = lat + p[1] / mlat;
            const double plon = lon + p[0] / mlon;
            st_.ground_m = std::max(st_.ground_m, pack_->sample_elevation(plat, plon));
            double runway_elev, friction, roughness;
            std::string runway_id;
            if (pack_->query_runway(plat, plon, runway_elev, friction, roughness, runway_id))
                st_.ground_m = std::max(st_.ground_m, runway_elev + 0.35);
        }
    }
    st_.alt_msl_m = std::max(st_.ground_m + (on_ground ? 1.42 : 35.0), alt_m);
    st_.heading_deg = std::fmod(hdg_deg + 360.0, 360.0);
    st_.pitch_deg = on_ground ? 0.0 : 3.0;
    st_.roll_deg = 0.0;
    st_.speed_mps = ias_kt * 0.514444;
    double hr = st_.heading_deg * DEG2RAD_D;
    st_.vel_east_mps = std::sin(hr) * st_.speed_mps;
    st_.vel_north_mps = std::cos(hr) * st_.speed_mps;
    st_.vsi_mps = 0.0;
    st_.look_yaw_deg = 0.0f;
    st_.look_pitch_deg = 0.0f;
    st_.throttle = on_ground ? 0.0 : 0.62;
    nspain::FlightEnvironment env{};
    env.terrain_elev_m = st_.ground_m;
    fdm_.set_environment(env);
    nspain::FlightControls controls{};
    controls.aileron = st_.aileron;
    controls.elevator = st_.elevator;
    controls.rudder = st_.rudder;
    controls.elevator_trim = st_.trim;
    controls.throttle = st_.throttle;
    controls.mixture = systems_.mixture_command(st_.mixture);
    controls.brake_left = controls.brake_right = st_.parking_brake ? 1.0 : 0.0;
    controls.flaps = systems_.get_flaps01();
    fdm_.set_controls(controls);
    nspain::FlightEngineInputs engine{};
    engine.pressure_compensated_mixture = systems_.is_rotax_912();
    engine.idle_rpm = systems_.is_rotax_912() ? 1400.0 : 600.0;
    engine.left_fuel_gal = systems_.get_left_tank_gal();
    engine.right_fuel_gal = systems_.get_right_tank_gal();
    engine.magnetos = systems_.get_magnetos();
    engine.power_multiplier = systems_.get_engine_power_mult() *
                              (1.0 - damage_ * 0.55) * (1.0 - prop_nicks_ * 0.12);
    engine.starter = systems_.is_starter_cranking();
    engine.fuel_starved = systems_.is_fuel_starved();
    engine.running = systems_.is_engine_running();
    fdm_.set_engine(engine);
    if (!fdm_.initialize(st_.lat_deg, st_.lon_deg, st_.alt_msl_m, st_.heading_deg, ias_kt, on_ground)) {
        std::fprintf(stderr, "[JSBSIM] Could not initialize package '%s' at %.5f, %.5f / %.0f m\n",
                     aircraft_.id.c_str(), lat, lon, st_.alt_msl_m);
        return;
    }
    const auto &fs = fdm_.state();
    st_.lat_deg = fs.lat_deg; st_.lon_deg = fs.lon_deg; st_.alt_msl_m = fs.alt_msl_m;
    st_.ground_m = pack_->sample_elevation(fs.lat_deg, fs.lon_deg);
    st_.heading_deg = fs.heading_deg; st_.pitch_deg = fs.pitch_deg; st_.roll_deg = fs.roll_deg;
    st_.speed_mps = fs.ground_speed_mps; st_.vel_east_mps = fs.vel_east_mps;
    st_.vel_north_mps = fs.vel_north_mps; st_.vsi_mps = fs.vsi_mps;
    st_.trim = fdm_.controls().elevator_trim;
    st_.autotrim_bank_deg = std::clamp(fs.roll_deg, -25.0, 25.0);
    st_.autotrim_pitch_deg = std::clamp(fs.pitch_deg, -6.0, 14.0);
    ap_cmd_vsi_fpm_ = fs.vsi_mps * 196.85;
    ap_cmd_pitch_deg_ = std::clamp(fs.pitch_deg, -11.0, 12.5);
}

void AircraftAndHud::teleport_to_airport(const AirportInfo &ap, double approach_dist_m, double agl_m) {
    double dn = (ap.rwy_lat_b - ap.rwy_lat_a) * 111132.0;
    double de = (ap.rwy_lon_b - ap.rwy_lon_a) * 111320.0 * std::cos(ap.rwy_lat_a * DEG2RAD_D);
    double hdg = std::atan2(de, dn);
    double hdg_deg = std::fmod(hdg * RAD2DEG_D + 360.0, 360.0);
    double lat = ap.rwy_lat_a - std::cos(hdg) * approach_dist_m / 111132.0;
    double lon = ap.rwy_lon_a - std::sin(hdg) * approach_dist_m / (111320.0 * std::cos(ap.rwy_lat_a * DEG2RAD_D));
    double gnd = pack_->sample_elevation(lat, lon);
    reset_flight(lat, lon, std::max(gnd + 40.0, ap.rwy_elev_a + agl_m), hdg_deg, 100.0, false);
    st_.pitch_deg = -5.0;
}


void AircraftAndHud::start_owned_flight(double lat, double lon, double alt, double heading,
                                        const AircraftCareSnapshot &care, double ambient_temp_c, bool on_runway) {
    owned_mode_ = true;
    starter_held_ = false;
    if (care.engine_running) systems_.reset_to_running_default();
    else systems_.reset_cold_and_dark();

    systems_.set_tank_gallons(care.left_fuel_gal, care.right_fuel_gal);
    systems_.set_oil_state(care.oil_quarts, care.oil_hours);
    systems_.set_battery_soc(care.battery_soc);
    systems_.set_wear_state(care.spark_fouling, care.shock_cooling, care.cylinder_wear);
    systems_.set_sump_water(care.sump_water);
    systems_.set_pitot_cover(care.pitot_cover_on);
    systems_.set_master_battery(care.master_on);
    systems_.set_master_alternator(care.master_on);
    systems_.set_avionics_master(care.avionics_on);
    systems_.set_light_switch(0, care.master_on);
    systems_.set_magnetos(care.magnetos);
    systems_.set_fuel_selector(care.fuel_selector);
    systems_.set_flaps_immediate_deg(care.flaps_deg);
    systems_.set_carb_heat(care.carb_heat);
    systems_.clear_failures();
    systems_.set_engine_running_state(care.engine_running, ambient_temp_c);

    damage_ = care.airframe_damage;
    tire_wear_ = care.tire_wear;
    brake_wear_ = care.brake_wear;
    gear_alignment_ = care.gear_alignment;
    prop_nicks_ = care.prop_nicks;
    windshield_dirt_ = care.windshield_dirt;
    windshield_crack_ = care.windshield_crack;
    dmg_nose_ = care.dmg_nose;
    dmg_wing_l_ = care.dmg_wing_l;
    dmg_wing_r_ = care.dmg_wing_r;
    dmg_tail_ = care.dmg_tail;
    chocks_on_ = care.chocks_on;
    tie_downs_on_ = care.tie_downs_on;

    st_.aileron = st_.elevator = st_.rudder = st_.trim = 0;
    st_.throttle = 0.0;
    st_.mixture = std::clamp(care.mixture, 0.0, 1.0);
    st_.view_mode = 0;
    st_.parking_brake = true;
    st_.slew_fast = false;
    reset_flight(lat, lon, alt, heading, 0, true);
    departure_lat_ = lat;
    departure_lon_ = lon;
    departure_heading_ = heading;
    st_.runway_tracking = on_runway;
    st_.paused = st_.menu_open = false;
}

void AircraftAndHud::sync_care_snapshot(AircraftCareSnapshot &care) const {
    care.left_fuel_gal = systems_.get_left_tank_gal();
    care.right_fuel_gal = systems_.get_right_tank_gal();
    care.oil_quarts = systems_.get_oil_quarts();
    care.oil_hours = systems_.get_oil_hours();
    care.battery_soc = systems_.get_battery_soc();
    care.spark_fouling = systems_.get_spark_fouling();
    care.shock_cooling = systems_.get_shock_cooling_wear();
    care.cylinder_wear = systems_.get_cylinder_wear();
    care.sump_water = systems_.get_sump_water();
    care.pitot_cover_on = systems_.is_pitot_cover_on();
    care.master_on = systems_.get_master_battery();
    care.avionics_on = systems_.get_avionics_master();
    care.magnetos = std::min(3, systems_.get_magnetos());
    care.fuel_selector = systems_.get_fuel_selector();
    care.mixture = st_.mixture;
    care.flaps_deg = systems_.get_flaps_target_deg();
    care.windshield_crack = std::max(care.windshield_crack, windshield_crack_);
    care.dmg_nose = std::max(care.dmg_nose, dmg_nose_);
    care.dmg_wing_l = std::max(care.dmg_wing_l, dmg_wing_l_);
    care.dmg_wing_r = std::max(care.dmg_wing_r, dmg_wing_r_);
    care.dmg_tail = std::max(care.dmg_tail, dmg_tail_);
    care.airframe_damage = std::max(care.airframe_damage, damage_);
    care.prop_nicks = std::max(care.prop_nicks, prop_nicks_);
    care.tire_wear = std::max(care.tire_wear, tire_wear_);
    if (std::abs(gear_alignment_) > std::abs(care.gear_alignment)) care.gear_alignment = gear_alignment_;
    care.carb_heat = systems_.get_carb_heat();
    care.engine_running = systems_.is_engine_running();
}

void AircraftAndHud::sync_walkaround_damage(const AircraftCareSnapshot &care) {
    damage_ = care.airframe_damage;
    tire_wear_ = care.tire_wear;
    brake_wear_ = care.brake_wear;
    gear_alignment_ = care.gear_alignment;
    prop_nicks_ = care.prop_nicks;
    windshield_dirt_ = care.windshield_dirt;
    windshield_crack_ = care.windshield_crack;
    dmg_nose_ = care.dmg_nose;
    dmg_wing_l_ = care.dmg_wing_l;
    dmg_wing_r_ = care.dmg_wing_r;
    dmg_tail_ = care.dmg_tail;
    if (damage_ < 0.05 && prop_nicks_ < 0.05) {
        broken_parts_.clear();
        broken_wing_l_ = broken_wing_r_ = broken_tail_ = broken_prop_ = false;
        broken_gear_n_ = broken_gear_l_ = broken_gear_r_ = false;
        airframe_destroyed_ = false;
    }
}

void AircraftAndHud::quick_start_or_shutdown() {
    if (systems_.is_engine_running()) {
        // Clean shutdown: idle-cutoff -> mags off -> avionics & master off
        st_.throttle = 0.0;
        st_.mixture = 0.0;
        systems_.set_magnetos(0);
        systems_.set_avionics_master(false);
        systems_.set_master_battery(false);
        systems_.set_master_alternator(false);
        systems_.set_light_switch(0, false);
        systems_.set_carb_heat(0.0);
        systems_.set_pitot_heat_switch(false);
        systems_.set_engine_running_state(false, last_air_.oat_c);
        return;
    }
    const double total_fuel = systems_.get_left_tank_gal() + systems_.get_right_tank_gal();
    if (total_fuel < 0.05 || systems_.get_battery_soc() < 0.06 ||
        systems_.get_oil_quarts() < (systems_.is_rotax_912() ? 2.1 : 2.3) || damage_ >= 0.85 ||
        systems_.has_overtemp_failure() || systems_.has_oil_starvation_failure()) {
        return; // Cannot quick-start an unserviceable / dead-battery / dry aircraft!
    }
    systems_.set_master_battery(true);
    systems_.set_master_alternator(true);
    systems_.set_avionics_master(true);
    systems_.set_light_switch(0, true);
    systems_.set_fuel_selector(nspain::FUEL_SEL_BOTH);
    systems_.set_magnetos(3);
    systems_.set_carb_heat(0.0);
    st_.mixture = 1.0;
    st_.throttle = std::max(st_.throttle, 0.04);
    systems_.set_engine_running_state(true, last_air_.oat_c);
}

void AircraftAndHud::hud_rect(float x, float y, float w, float h, float r, float g, float b, float a) {
    HudVert v0{x, y, -1.0f, -1.0f, r, g, b, a}, v1{x + w, y, -1.0f, -1.0f, r, g, b, a};
    HudVert v2{x + w, y + h, -1.0f, -1.0f, r, g, b, a}, v3{x, y + h, -1.0f, -1.0f, r, g, b, a};
    hud_verts_.push_back(v0); hud_verts_.push_back(v1); hud_verts_.push_back(v2);
    hud_verts_.push_back(v0); hud_verts_.push_back(v2); hud_verts_.push_back(v3);
}

void AircraftAndHud::hud_border(float x, float y, float w, float h, float t, float r, float g, float b, float a) {
    hud_rect(x, y, w, t, r, g, b, a);
    hud_rect(x, y + h - t, w, t, r, g, b, a);
    hud_rect(x, y, t, h, r, g, b, a);
    hud_rect(x + w - t, y, t, h, r, g, b, a);
}

void AircraftAndHud::hud_text(float x, float y, float font_h, const char *text, float r, float g, float b, float a) {
    if (!text || !*text) return;
    // Transliterate Spanish UTF-8 accents cleanly into ASCII 32..126 for crisp TrueType monospace atlas
    char ascii[512];
    size_t out_i = 0;
    for (size_t i = 0; text[i] && out_i + 1 < sizeof(ascii); i++) {
        uint8_t c = static_cast<uint8_t>(text[i]);
        if (c == 0xC3 && text[i + 1]) {
            uint8_t n = static_cast<uint8_t>(text[++i]);
            char repl = ' ';
            if (n == 0xA1 || n == 0xA0) repl = 'a';
            else if (n == 0xA9 || n == 0xA8) repl = 'e';
            else if (n == 0xAD || n == 0xAC) repl = 'i';
            else if (n == 0xB3 || n == 0xB2) repl = 'o';
            else if (n == 0xBA || n == 0xBC) repl = 'u';
            else if (n == 0xB1) repl = 'n';
            else if (n == 0x81) repl = 'A';
            else if (n == 0x89) repl = 'E';
            else if (n == 0x8D) repl = 'I';
            else if (n == 0x93) repl = 'O';
            else if (n == 0x9A) repl = 'U';
            else if (n == 0x91) repl = 'N';
            ascii[out_i++] = repl;
        } else if (c >= 32 && c < 127) {
            ascii[out_i++] = static_cast<char>(c);
        }
    }
    ascii[out_i] = '\0';

    constexpr float du = 1.0f / 16.0f;
    constexpr float dv = 1.0f / 6.0f;
    const float cell_w = font_h * (64.0f / 96.0f);
    const float adv = font_h * 0.56f;
    float cx = x;
    for (size_t i = 0; i < out_i; i++) {
        int idx = static_cast<int>(ascii[i]) - 32;
        if (idx > 0 && idx < 95) {
            int col = idx & 15;
            int row = idx >> 4;
            float u0 = col * du + 0.001f, u1 = (col + 1) * du - 0.001f;
            float v0 = row * dv + 0.001f, v1 = (row + 1) * dv - 0.001f;
            float x0 = cx - (cell_w - adv) * 0.5f;
            float x1 = x0 + cell_w;
            float y0 = y, y1 = y + font_h;
            hud_verts_.push_back({x0, y0, u0, v0, r, g, b, a});
            hud_verts_.push_back({x1, y0, u1, v0, r, g, b, a});
            hud_verts_.push_back({x1, y1, u1, v1, r, g, b, a});
            hud_verts_.push_back({x0, y0, u0, v0, r, g, b, a});
            hud_verts_.push_back({x1, y1, u1, v1, r, g, b, a});
            hud_verts_.push_back({x0, y1, u0, v1, r, g, b, a});
        }
        cx += adv;
    }
}

void AircraftAndHud::render_hud(
    int win_w, int win_h,
    const AtmosphereState &atmo,
    const RegionalAtmosphere &reg_atmo,
    const StreamStats &st, const CdlodDrawStats &cd,
    int quality, int total_bldgs,
    double fps, double avg_ms, double p95_ms,
    const WeatherSnapshot *wx_snap,
    const char *regime_name,
    const char *wx_provenance,
    bool show_diagnostics, const DebugOverlayView *debug
) {
    hud_verts_.clear();
    const float wf = static_cast<float>(win_w), hf = static_cast<float>(win_h);
    static const char *kQNames[3] = {"BALANCED", "HIGH", "ULTRA"};
    static const char *kVNames[3] = {"COCKPIT", "CHASE", "FREE CAM"};

    // HiDPI-aware & portrait-aware sizing: crisp text on both 16:9 desktop and 9:16 portrait captures!
    const bool portrait = (wf < hf);
    const float ui = portrait
        ? std::clamp(wf / 1080.0f, 0.78f, 1.50f)
        : std::clamp(std::min(hf / 1080.0f, wf / 1920.0f), 0.78f, 2.30f);
    const float margin = 16.0f * ui;
    const float pad_x  = 16.0f * ui;
    const float pad_y  = 12.0f * ui;

    double agl = st_.alt_msl_m - st_.ground_m;
    double kt = st_.speed_mps * 1.94384;
    const nspain::FlightState &fs = fdm_.state();
    const char *wtag = last_air_.in_lee_rotor ? "ROTOR!" : (last_air_.in_storm_cell ? "STORM!" : (last_air_.in_thermal ? "THERMAL" : reg_atmo.regime_short()));

    char L[6][160];
    std::snprintf(L[0], sizeof(L[0]), "POS  %.5f N  %.5f E  [%s]", st_.lat_deg, st_.lon_deg, st_.slew_fast ? "350KT STRESS" : (st_.paused ? "PAUSED" : "JSBSIM"));
    std::snprintf(L[1], sizeof(L[1]), "ALT  %4.0f m MSL | AGL %4.0f m | GND %4.0f m | %s", st_.alt_msl_m, agl, st_.ground_m, last_air_.layer_name());
    std::snprintf(L[2], sizeof(L[2]), "SPD  %3.0f KT | HDG %03d | VSI %+4.0f fpm | OAT %+.0fC", kt, static_cast<int>(std::round(st_.heading_deg)) % 360, st_.vsi_mps * 196.85, last_air_.oat_c);
    std::snprintf(L[3], sizeof(L[3]), "WIND %03.0f/%2.0fkt G%+.0f | AIR %+.1fm/s (R%+.1f W%+.1f T%+.1f) %s",
        last_air_.from_dir_deg(), last_air_.speed_kt(), last_air_.gust_mps * 1.94384, last_air_.wind_up_mps,
        last_air_.ridge_lift_mps, last_air_.wave_lift_mps, last_air_.thermal_lift_mps, wtag);
    std::snprintf(L[4], sizeof(L[4]), "AERO AoA %+.1f | %.1fG | FLP %.0f | RPM %.0f | QNH %.0f", fs.alpha_deg, fs.g_load, systems_.get_flaps_actual_deg(), fs.rpm, last_air_.qnh_hpa);
    std::snprintf(L[5], sizeof(L[5]), "KEYS C:View R:Center RMB:Look Y:Yoke Esc:Controls F1-3:Quality");

    double ap_d = 0.0;
    const AirportInfo *near_ap = pack_->find_nearest_airport(st_.lat_deg, st_.lon_deg, &ap_d);
    char R[6][192];
    if (near_ap) {
        std::snprintf(R[0], sizeof(R[0]), "NEAR %s - %.1f km | %s", near_ap->id.c_str(), ap_d / 1000.0, near_ap->name.c_str());
    } else {
        std::snprintf(R[0], sizeof(R[0]), "OPENSKY VFR | REGIONAL WEATHER FIELD");
    }
    std::snprintf(R[1], sizeof(R[1]), "%s", atmo.hud_wx_line.c_str());
    if (wx_snap && !wx_snap->summary.empty()) {
        std::snprintf(R[2], sizeof(R[2]), "WX %s", wx_snap->summary.c_str());
        std::snprintf(R[3], sizeof(R[3]), "%s | cov %.0f%% base %.0fm vis %.0fkm",
                      wx_snap->label.c_str(), wx_snap->cloud_cov * 100.0f, wx_snap->cloud_base_m, wx_snap->visibility_m / 1000.0f);
    } else {
        std::snprintf(R[2], sizeof(R[2]), "WX SYNTHETIC FORCING | no live observation");
        std::snprintf(R[3], sizeof(R[3]), "%s", regime_name ? regime_name : reg_atmo.regime_name());
    }
    std::snprintf(R[4], sizeof(R[4]), "PERF %.1f FPS (avg %.1fms p95 %.1fms) | %s | %s",
                  fps, avg_ms, p95_ms, kQNames[std::clamp(quality, 0, 2)], kVNames[st_.view_mode]);
    std::snprintf(R[5], sizeof(R[5]), "CDLOD %d(L%d) | CACHE %d/%d | WORLD %d bldgs | CANOPY SHADE | %s %d hits / %d new",
                  cd.visible_nodes, cd.max_active_lod, st.resident_pages, st.max_pages,
                  total_bldgs, pack_->online_provider_name(), pack_->online_tiles_used(), pack_->online_tiles_fetched());

    size_t max_l = 0, max_r = 0;
    for (int i = 0; i < 6; i++) max_l = std::max(max_l, std::strlen(L[i]));
    for (int i = 0; i < 6; i++) max_r = std::max(max_r, std::strlen(R[i]));
    const bool promo_custom = debug && debug->promo_mode != PromoInspectMode::None;
    float max_panel_w = portrait ? (wf - 2.0f * margin) : (wf * 0.475f);
    float fh = (portrait ? 18.0f : 22.5f) * ui;
    float need_w = static_cast<float>(std::max(max_l, max_r)) * (fh * 0.56f) + pad_x * 2.2f;
    if (need_w > max_panel_w) fh *= (max_panel_w / need_w);
    const float adv = fh * 0.56f;
    const float row_h = fh * 1.24f;

    const float lh = pad_y * 2.0f + 6.0f * row_h;
    if (show_diagnostics && !st_.menu_open && !promo_custom) {
    // Top-left Flight Telemetry Glass Panel
    const float lw = std::min(max_panel_w, static_cast<float>(max_l) * adv + pad_x * 2.1f);
    hud_rect(margin, margin, lw, lh, 0.035f, 0.060f, 0.095f, 0.82f);
    hud_border(margin, margin, lw, lh, std::max(1.0f, 1.5f * ui), 0.36f, 0.62f, 0.85f, 0.55f);
    hud_rect(margin, margin, lw, std::max(2.0f, 3.0f * ui), 0.32f, 0.78f, 0.98f, 0.90f);

    hud_text(margin + pad_x, margin + pad_y + 0.0f * row_h, fh, L[0], 0.96f, 0.98f, 1.00f, 1.0f);
    hud_text(margin + pad_x, margin + pad_y + 1.0f * row_h, fh, L[1], 0.92f, 0.96f, 1.00f, 1.0f);
    hud_text(margin + pad_x, margin + pad_y + 2.0f * row_h, fh, L[2], 0.92f, 0.96f, 1.00f, 1.0f);
    hud_text(margin + pad_x, margin + pad_y + 3.0f * row_h, fh, L[3],
        last_air_.in_lee_rotor ? 1.00f : 0.55f, last_air_.in_lee_rotor ? 0.54f : 0.96f, last_air_.in_lee_rotor ? 0.34f : 0.92f, 1.0f);
    hud_text(margin + pad_x, margin + pad_y + 4.0f * row_h, fh, L[4], 0.80f, 0.95f, 0.86f, 1.0f);
    hud_text(margin + pad_x, margin + pad_y + 5.0f * row_h, fh * 0.92f, L[5], 0.74f, 0.84f, 0.94f, 0.96f);

    // Top-right Engine, Weather & 10-TOD Telemetry Glass Panel (stacks cleanly beneath L in portrait)
    const float rw = std::min(max_panel_w, static_cast<float>(max_r) * adv + pad_x * 2.1f);
    const float rh = pad_y * 2.0f + 6.0f * row_h;
    const float rx = portrait ? margin : (wf - rw - margin);
    const float ry = portrait ? (margin + lh + 10.0f * ui) : margin;
    hud_rect(rx, ry, rw, rh, 0.035f, 0.060f, 0.095f, 0.82f);
    hud_border(rx, ry, rw, rh, std::max(1.0f, 1.5f * ui), 0.36f, 0.62f, 0.85f, 0.55f);
    hud_rect(rx, ry, rw, std::max(2.0f, 3.0f * ui), 0.96f, 0.78f, 0.36f, 0.92f);

    hud_text(rx + pad_x, ry + pad_y + 0.0f * row_h, fh, R[0], 1.00f, 0.95f, 0.78f, 1.0f);
    hud_text(rx + pad_x, ry + pad_y + 1.0f * row_h, fh, R[1], 0.86f, 0.94f, 1.00f, 1.0f);
    hud_text(rx + pad_x, ry + pad_y + 2.0f * row_h, fh, R[2], 0.86f, 0.94f, 1.00f, 1.0f);
    hud_text(rx + pad_x, ry + pad_y + 3.0f * row_h, fh, R[3], 0.80f, 0.90f, 0.96f, 1.0f);
    hud_text(rx + pad_x, ry + pad_y + 4.0f * row_h, fh, R[4], 0.42f, 0.98f, 0.64f, 1.0f);
    hud_text(rx + pad_x, ry + pad_y + 5.0f * row_h, fh * 0.94f, R[5], 0.82f, 0.88f, 0.94f, 0.96f);

    } else if (!st_.menu_open && !promo_custom) {
        char flight[128];
        const char *season_tag = wx_snap ? weather_season_name(wx_snap->season) : "AUTO";
        std::snprintf(flight, sizeof(flight), "%.0f KT  %.0f FT MSL  HDG %03d  %s",
                      kt, st_.alt_msl_m * 3.28084, static_cast<int>(std::round(st_.heading_deg)) % 360, season_tag);
        const float band = 365.0f * ui;
        const float footer = hf - 48.0f * ui;
        hud_rect(margin, footer, band, 36.0f * ui, 0.026f, 0.048f, 0.070f, 0.84f);
        hud_text(margin + 12.0f * ui, footer + 6.0f * ui, 19.0f * ui, flight, 0.93f, 0.97f, 1.0f, 1.0f);
        if (!portrait) {
            hud_text(wf - 480.0f * ui, footer + 6.0f * ui, 16.0f * ui,
                     "ESC Menu   F5 Profile   F7 Physics", 0.94f, 0.97f, 1.0f, 1.0f);
        }
    }

    if (collision_msg_s_ > 0.0 && !collision_msg_.empty() && !st_.menu_open) {
        const float bw = 540.0f * ui;
        const float bx = 0.5f * (wf - bw);
        const float by = margin + 96.0f * ui;
        hud_rect(bx, by, bw, 38.0f * ui, 0.38f, 0.05f, 0.04f, 0.88f);
        hud_border(bx, by, bw, 38.0f * ui, 1.5f * ui, 1.0f, 0.42f, 0.25f, 0.95f);
        hud_text(bx + 16.0f * ui, by + 8.0f * ui, 19.0f * ui, collision_msg_.c_str(), 1.0f, 0.88f, 0.72f, 1.0f);
    }

    const float debug_top = margin + (show_diagnostics && !promo_custom ? (portrait ? (lh * 2.0f + 20.0f * ui) : (lh + 10.0f * ui)) : 0.0f);
    if (debug && !st_.menu_open)
        render_debug_overlays(wf, hf, debug_top, reg_atmo, *debug);

    flush_hud(wf, hf);

    // Render live GPU windshield PDE buffer PiP cleanly on top of its bottom card frame in Weather Video 3
    if (debug && debug->promo_mode == PromoInspectMode::WeatherCloudsWindshield &&
        st_.view_mode == 0 && win_sim_valid_[0] && windshield_sim_tex_[0][win_sim_ping_[0]] != 0) {
        const float ps = portrait ? std::clamp(wf / 1080.0f, 0.78f, 1.35f) : std::min(wf / 1920.0f, hf / 1080.0f);
        const float pip_x = 42.0f * ps;
        const float pip_y = hf - 294.0f * ps;
        const float pip_w = 400.0f * ps;
        const float pip_h = 250.0f * ps;
        draw_hud_texture_pip(windshield_sim_tex_[0][win_sim_ping_[0]], 1, pip_x, pip_y, pip_w, pip_h, wf, hf, 1.0f);
        hud_verts_.clear();
        hud_border(pip_x, pip_y, pip_w, pip_h, 2.5f * ps, 0.28f, 0.90f, 1.0f, 0.95f);
        hud_rect(pip_x + 0.14f * pip_w - 5.0f * ps, pip_y + 0.85f * pip_h - 5.0f * ps, 10.0f * ps, 10.0f * ps, 1.0f, 0.78f, 0.25f, 1.0f);
        hud_rect(pip_x + 0.56f * pip_w - 5.0f * ps, pip_y + 0.84f * pip_h - 5.0f * ps, 10.0f * ps, 10.0f * ps, 1.0f, 0.78f, 0.25f, 1.0f);
        hud_text(pip_x + 10.0f * ps, pip_y + 10.0f * ps, 18.0f * ps, "GPU FLUID PDE", 0.96f, 0.98f, 1.0f, 0.95f);
        flush_hud(wf, hf);
    }
}


void AircraftAndHud::flush_hud(float wf, float hf, GLuint font, int tex_mode) {
    if (hud_verts_.empty()) return;
    if (hud_verts_.size() > hud_vbo_cap_) {
        while (hud_vbo_cap_ < hud_verts_.size()) hud_vbo_cap_ = std::max<size_t>(32768, hud_vbo_cap_ * 2);
        glNamedBufferData(hud_vbo_, static_cast<GLsizeiptr>(hud_vbo_cap_ * sizeof(HudVert)), nullptr, GL_STREAM_DRAW);
    }
    const size_t max_v = hud_verts_.size();
    glNamedBufferSubData(hud_vbo_, 0, static_cast<GLsizeiptr>(max_v * sizeof(HudVert)), hud_verts_.data());

    // Keep glViewport synchronized to logical HUD framebuffer dimensions without changing active FBO.
    glViewport(0, 0, static_cast<GLsizei>(wf), static_cast<GLsizei>(hf));
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(hud_prog_);
    glUniform2f(u_hud_scr_, wf, hf);
    if (u_hud_tex_mode_ >= 0) glUniform1i(u_hud_tex_mode_, tex_mode);
    glBindTextureUnit(0, font ? font : (hud_font_tex_ ? hud_font_tex_ : white_tex_));
    glBindVertexArray(hud_vao_);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(max_v));
    glBindVertexArray(0);
    if (u_hud_tex_mode_ >= 0 && tex_mode != 0) glUniform1i(u_hud_tex_mode_, 0);
    glDisable(GL_BLEND);
}

void AircraftAndHud::draw_hud_texture_pip(GLuint tex, int mode, float x, float y, float w, float h, float wf, float hf, float alpha) {
    if (!tex) return;
    hud_verts_.clear();
    hud_verts_.push_back({x,     y,     0.0f, 0.0f, 1.0f, 1.0f, 1.0f, alpha});
    hud_verts_.push_back({x + w, y,     1.0f, 0.0f, 1.0f, 1.0f, 1.0f, alpha});
    hud_verts_.push_back({x + w, y + h, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, alpha});
    hud_verts_.push_back({x,     y,     0.0f, 0.0f, 1.0f, 1.0f, 1.0f, alpha});
    hud_verts_.push_back({x + w, y + h, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, alpha});
    hud_verts_.push_back({x,     y + h, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, alpha});
    flush_hud(wf, hf, tex, mode);
    hud_verts_.clear();
}

} // namespace nsim
