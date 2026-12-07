#include "aircraft_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

namespace {
// Compact 5x7 ASCII glyph rows (MSB=left) for crisp live 3D cockpit AvionicsStack LCD updates.
struct Glyph5x7 { char ch; uint8_t r[7]; };
static constexpr Glyph5x7 kAvnFont[] = {
    {' ',{0,0,0,0,0,0,0}}, {'.',{0,0,0,0,0,12,12}}, {':',{0,12,12,0,12,12,0}},
    {'-',{0,0,0,30,0,0,0}}, {'+',{0,4,4,31,4,4,0}}, {'/',{1,2,4,8,16,0,0}},
    {'%',{24,25,2,4,8,19,3}}, {'_',{0,0,0,0,0,0,31}}, {'=',{0,0,31,0,31,0,0}},
    {'>',{16,8,4,2,4,8,16}}, {'|',{4,4,4,4,4,4,4}},
    {'0',{14,17,19,21,25,17,14}}, {'1',{4,12,4,4,4,4,14}}, {'2',{14,17,1,6,8,16,31}},
    {'3',{30,1,1,14,1,1,30}}, {'4',{2,6,10,18,31,2,2}}, {'5',{31,16,30,1,1,17,14}},
    {'6',{14,16,30,17,17,17,14}}, {'7',{31,1,2,4,8,8,8}}, {'8',{14,17,17,14,17,17,14}},
    {'9',{14,17,17,15,1,1,14}},
    {'A',{14,17,17,31,17,17,17}}, {'B',{30,17,17,30,17,17,30}}, {'C',{14,17,16,16,16,17,14}},
    {'D',{28,18,17,17,17,18,28}}, {'E',{31,16,16,30,16,16,31}}, {'F',{31,16,16,30,16,16,16}},
    {'G',{14,17,16,23,17,17,15}}, {'H',{17,17,17,31,17,17,17}}, {'I',{14,4,4,4,4,4,14}},
    {'J',{7,2,2,2,18,18,12}}, {'K',{17,18,20,24,20,18,17}}, {'L',{16,16,16,16,16,16,31}},
    {'M',{17,27,21,21,17,17,17}}, {'N',{17,25,21,19,17,17,17}}, {'O',{14,17,17,17,17,17,14}},
    {'P',{30,17,17,30,16,16,16}}, {'Q',{14,17,17,17,21,18,13}}, {'R',{30,17,17,30,20,18,17}},
    {'S',{15,16,16,14,1,1,30}}, {'T',{31,4,4,4,4,4,4}}, {'U',{17,17,17,17,17,17,14}},
    {'V',{17,17,17,17,17,10,4}}, {'W',{17,17,17,21,21,27,17}}, {'X',{17,17,10,4,10,17,17}},
    {'Y',{17,17,10,4,4,4,4}}, {'Z',{31,1,2,4,8,16,31}},
};

inline void avn_rect(std::vector<uint8_t> &buf, int W, int H, int x, int y, int w, int h,
                     uint8_t r, uint8_t g, uint8_t b) {
    const int x0 = std::max(0, x), y0 = std::max(0, y);
    const int x1 = std::min(W, x + w), y1 = std::min(H, y + h);
    for (int py = y0; py < y1; ++py) {
        uint8_t *row = buf.data() + static_cast<size_t>(py * W + x0) * 4u;
        for (int px = x0; px < x1; ++px, row += 4) {
            row[0] = r; row[1] = g; row[2] = b; row[3] = 255;
        }
    }
}

void avn_text(std::vector<uint8_t> &buf, int W, int H, int cx, int cy, int scale,
              const char *txt, uint8_t r, uint8_t g, uint8_t b, bool centered = true) {
    if (!txt || !*txt || scale < 1) return;
    const int len = static_cast<int>(std::strlen(txt));
    const int adv = 6 * scale;
    const int x0 = centered ? (cx - (len * adv - scale) / 2) : cx;
    const int y0 = centered ? (cy - (7 * scale) / 2) : cy;
    for (int ci = 0; ci < len; ++ci) {
        char c = txt[ci];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        const Glyph5x7 *gl = nullptr;
        for (const auto &g_it : kAvnFont) {
            if (g_it.ch == c) { gl = &g_it; break; }
        }
        if (!gl) continue;
        for (int ry = 0; ry < 7; ++ry) {
            for (int rx = 0; rx < 5; ++rx) {
                if (gl->r[ry] & (16 >> rx))
                    avn_rect(buf, W, H, x0 + ci * adv + rx * scale, y0 + ry * scale, scale, scale, r, g, b);
            }
        }
    }
}

struct AvnClip { int x0, y0, x1, y1; };

inline void avn_px(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
                   int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    if (x < c.x0 || x >= c.x1 || y < c.y0 || y >= c.y1 || x < 0 || x >= W || y < 0 || y >= H) return;
    uint8_t *p = buf.data() + static_cast<size_t>(y * W + x) * 4u;
    if (a >= 250) {
        p[0] = r; p[1] = g; p[2] = b; p[3] = 255;
    } else {
        const int ia = 255 - a;
        p[0] = static_cast<uint8_t>((int(r) * a + int(p[0]) * ia) >> 8);
        p[1] = static_cast<uint8_t>((int(g) * a + int(p[1]) * ia) >> 8);
        p[2] = static_cast<uint8_t>((int(b) * a + int(p[2]) * ia) >> 8);
        p[3] = 255;
    }
}

void avn_rect_clip(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
                   int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    const int x0 = std::max({0, c.x0, x});
    const int y0 = std::max({0, c.y0, y});
    const int x1 = std::min({W, c.x1, x + w});
    const int y1 = std::min({H, c.y1, y + h});
    for (int py = y0; py < y1; ++py) {
        uint8_t *row = buf.data() + static_cast<size_t>(py * W + x0) * 4u;
        if (a >= 250) {
            for (int px = x0; px < x1; ++px, row += 4) {
                row[0] = r; row[1] = g; row[2] = b; row[3] = 255;
            }
        } else {
            const int ia = 255 - a;
            for (int px = x0; px < x1; ++px, row += 4) {
                row[0] = static_cast<uint8_t>((int(r) * a + int(row[0]) * ia) >> 8);
                row[1] = static_cast<uint8_t>((int(g) * a + int(row[1]) * ia) >> 8);
                row[2] = static_cast<uint8_t>((int(b) * a + int(row[2]) * ia) >> 8);
                row[3] = 255;
            }
        }
    }
}

void avn_text_clip(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
                   int cx, int cy, int scale, const char *txt,
                   uint8_t r, uint8_t g, uint8_t b, bool centered = true) {
    if (!txt || !*txt || scale < 1) return;
    const int len = static_cast<int>(std::strlen(txt));
    const int adv = 6 * scale;
    const int x0 = centered ? (cx - (len * adv - scale) / 2) : cx;
    const int y0 = centered ? (cy - (7 * scale) / 2) : cy;
    for (int ci = 0; ci < len; ++ci) {
        char ch = txt[ci];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        const Glyph5x7 *gl = nullptr;
        for (const auto &g_it : kAvnFont) {
            if (g_it.ch == ch) { gl = &g_it; break; }
        }
        if (!gl) continue;
        for (int ry = 0; ry < 7; ++ry) {
            for (int rx = 0; rx < 5; ++rx) {
                if (gl->r[ry] & (16 >> rx))
                    avn_rect_clip(buf, W, H, c, x0 + ci * adv + rx * scale, y0 + ry * scale, scale, scale, r, g, b);
            }
        }
    }
}

void avn_fill_circle(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
                     int cx, int cy, int rad, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    const int r2 = rad * rad;
    const int y0 = std::max({0, c.y0, cy - rad});
    const int y1 = std::min({H - 1, c.y1 - 1, cy + rad});
    for (int py = y0; py <= y1; ++py) {
        const int dy = py - cy;
        const int dx_max = static_cast<int>(std::sqrt(std::max(0, r2 - dy * dy)));
        const int x0 = std::max({0, c.x0, cx - dx_max});
        const int x1 = std::min({W - 1, c.x1 - 1, cx + dx_max});
        for (int px = x0; px <= x1; ++px) avn_px(buf, W, H, c, px, py, r, g, b, a);
    }
}

void avn_circle(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
                int cx, int cy, int rad, int thickness, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    if (rad <= 0) return;
    const int steps = std::max(32, rad * 4);
    for (int i = 0; i < steps; ++i) {
        const double ang = (2.0 * PI_D * i) / steps;
        const int px = cx + static_cast<int>(std::lround(std::cos(ang) * rad));
        const int py = cy + static_cast<int>(std::lround(std::sin(ang) * rad));
        if (thickness <= 1) avn_px(buf, W, H, c, px, py, r, g, b, a);
        else avn_rect_clip(buf, W, H, c, px - thickness / 2, py - thickness / 2, thickness, thickness, r, g, b, a);
    }
}

void avn_line(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
              int x0, int y0, int x1, int y1, int thickness,
              uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    const int dx = x1 - x0;
    const int dy = y1 - y0;
    const int steps = std::max(std::abs(dx), std::abs(dy));
    if (steps == 0) {
        avn_rect_clip(buf, W, H, c, x0 - thickness / 2, y0 - thickness / 2, thickness, thickness, r, g, b, a);
        return;
    }
    const int half = thickness / 2;
    for (int i = 0; i <= steps; ++i) {
        const int px = x0 + (dx * i) / steps;
        const int py = y0 + (dy * i) / steps;
        if (thickness <= 1) avn_px(buf, W, H, c, px, py, r, g, b, a);
        else avn_rect_clip(buf, W, H, c, px - half, py - half, thickness, thickness, r, g, b, a);
    }
}

void avn_fill_tri(std::vector<uint8_t> &buf, int W, int H, const AvnClip &c,
                  int x0, int y0, int x1, int y1, int x2, int y2,
                  uint8_t r, uint8_t g, uint8_t b) {
    const int minx = std::max({0, c.x0, std::min({x0, x1, x2})});
    const int maxx = std::min({W - 1, c.x1 - 1, std::max({x0, x1, x2})});
    const int miny = std::max({0, c.y0, std::min({y0, y1, y2})});
    const int maxy = std::min({H - 1, c.y1 - 1, std::max({y0, y1, y2})});
    const int area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0) return;
    const int sgn = area > 0 ? 1 : -1;
    for (int py = miny; py <= maxy; ++py) {
        for (int px = minx; px <= maxx; ++px) {
            const int w0 = ((x1 - x0) * (py - y0) - (y1 - y0) * (px - x0)) * sgn;
            const int w1 = ((x2 - x1) * (py - y1) - (y2 - y1) * (px - x1)) * sgn;
            const int w2 = ((x0 - x2) * (py - y2) - (y0 - y2) * (px - x2)) * sgn;
            if (w0 >= 0 && w1 >= 0 && w2 >= 0) avn_px(buf, W, H, c, px, py, r, g, b);
        }
    }
}

struct NavVorRef { const char *ident; double freq_mhz; double lat; double lon; };
static constexpr NavVorRef kSpainVors[10] = {
    {"ZAR", 113.00, 41.6581, -1.0314},
    {"HUE", 114.50, 42.0811, -0.3233},
    {"PPN", 112.30, 42.7344, -1.7022},
    {"GRA", 115.80, 42.2010,  0.3420},
    {"LLE", 113.60, 41.7290,  0.5360},
    {"BLB", 115.90, 43.3040, -2.9360},
    {"ASN", 112.50, 43.5530, -6.0340},
    {"STG", 116.40, 42.9270, -8.4250},
    {"VLL", 117.20, 41.7060, -4.8520},
    {"TER", 112.70, 40.4090, -1.2190},
};
static constexpr int kDavX = 1948, kDavY = 231, kDavW = 232, kDavH = 88;
} // namespace

void AircraftAndHud::init_avionics_display_texture() {
    avionics_tex_ = 0;
    panel_face_tex_ = 0;
    steam_dials_tex_ = 0;
    for (const auto &sm : ckpt_mesh_.submeshes) {
        if (sm.material_name == "AvionicsStack" && sm.albedo_tex != 0) avionics_tex_ = sm.albedo_tex;
        else if (sm.material_name == "PanelFace2K" && sm.albedo_tex != 0) panel_face_tex_ = sm.albedo_tex;
        else if (sm.material_name == "SteamDials" && sm.albedo_tex != 0) steam_dials_tex_ = sm.albedo_tex;
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (avionics_tex_) {
        glGetTextureLevelParameteriv(avionics_tex_, 0, GL_TEXTURE_WIDTH, &avionics_tex_w_);
        glGetTextureLevelParameteriv(avionics_tex_, 0, GL_TEXTURE_HEIGHT, &avionics_tex_h_);
        if (avionics_tex_w_ == 1024 && avionics_tex_h_ == 1536) {
            glTextureParameteri(avionics_tex_, GL_TEXTURE_MAX_LEVEL, 4);
            avionics_base_rgba_.resize(1024u * 1536u * 4u);
            glGetTextureImage(avionics_tex_, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                              static_cast<GLsizei>(avionics_base_rgba_.size()), avionics_base_rgba_.data());
            avionics_work_rgba_ = avionics_base_rgba_;
            avionics_last_key_.clear();
            avionics_last_upd_s_ = -1.0f;
        } else {
            avionics_tex_ = 0;
        }
    }
    if (panel_face_tex_) {
        glGetTextureLevelParameteriv(panel_face_tex_, 0, GL_TEXTURE_WIDTH, &panel_face_w_);
        glGetTextureLevelParameteriv(panel_face_tex_, 0, GL_TEXTURE_HEIGHT, &panel_face_h_);
        if (panel_face_w_ == 2560 && panel_face_h_ == 768) {
            glTextureParameteri(panel_face_tex_, GL_TEXTURE_MAX_LEVEL, 4);
            std::vector<uint8_t> full_pf(2560u * 768u * 4u);
            glGetTextureImage(panel_face_tex_, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                              static_cast<GLsizei>(full_pf.size()), full_pf.data());
            davtron_base_rgba_.resize(static_cast<size_t>(kDavW * kDavH) * 4u);
            for (int y = 0; y < kDavH; ++y) {
                std::memcpy(davtron_base_rgba_.data() + static_cast<size_t>(y * kDavW) * 4u,
                            full_pf.data() + static_cast<size_t>((kDavY + y) * 2560 + kDavX) * 4u,
                            static_cast<size_t>(kDavW) * 4u);
            }
            davtron_work_rgba_ = davtron_base_rgba_;
            davtron_last_key_.clear();
            davtron_last_upd_s_ = -1.0f;
        } else {
            panel_face_tex_ = 0;
        }
    }
    if (steam_dials_tex_) {
        glGetTextureLevelParameteriv(steam_dials_tex_, 0, GL_TEXTURE_WIDTH, &steam_dials_w_);
        glGetTextureLevelParameteriv(steam_dials_tex_, 0, GL_TEXTURE_HEIGHT, &steam_dials_h_);
        if (steam_dials_w_ == 1536 && steam_dials_h_ == 1536) {
            glTextureParameteri(steam_dials_tex_, GL_TEXTURE_MAX_LEVEL, 4);
            steam_base_rgba_.resize(1536u * 1536u * 4u);
            glGetTextureImage(steam_dials_tex_, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                              static_cast<GLsizei>(steam_base_rgba_.size()), steam_base_rgba_.data());
            steam_cell_rgba_.resize(512u * 512u * 4u);
            steam_vor_key_.clear();
            steam_eng_key_.clear();
            steam_kol_key_.clear();
            steam_tc_key_.clear();
            steam_hobbs_key_.clear();
            steam_last_upd_s_ = -1.0f;
        } else {
            steam_dials_tex_ = 0;
        }
    }
}

void AircraftAndHud::update_avionics_display_texture(float sim_time_sec, const AtmosphereState &atmo) {
    (void)atmo;
    if (!avionics_tex_ || avionics_base_rgba_.size() != 1024u * 1536u * 4u) return;
    if (avionics_last_upd_s_ >= 0.0f && sim_time_sec >= avionics_last_upd_s_ &&
        (sim_time_sec - avionics_last_upd_s_) < 0.33f) return;

    const bool avn1 = systems_.is_avionics_bus_powered(1);
    const bool avn2 = systems_.is_avionics_bus_powered(2);
    const bool ap_ok = avn1 && systems_.is_circuit_powered(nspain::CB_TURN_COORD);
    const bool volts_w = systems_.get_low_volts_annunciator();
    const bool oil_w = !systems_.is_engine_running() || systems_.get_oil_press_psi() < 25.0 || systems_.get_oil_press_psi() > 115.0;
    const bool fuel_w = systems_.is_fuel_starved() || systems_.get_fuel_selector() == 0 ||
                        systems_.get_left_tank_gal() < 4.0 || systems_.get_right_tank_gal() < 4.0;
    const bool vac_w = systems_.get_vacuum_inhg() < 3.5;
    const bool disc_blink = st_.ap_disconnect_warn_s > 0.0f && std::fmod(sim_time_sec, 0.5f) < 0.25f;
    const int hdg_disp = ((int(std::round(st_.heading_deg)) % 360) + 360) % 360;
    const int ap_hdg = ((int(std::round(st_.ap_hdg_deg)) % 360) + 360) % 360;
    const int ap_alt = std::clamp(int(std::round(st_.ap_alt_ft / 100.0)) * 100, 0, 25000);
    const int ap_vs = std::clamp(int(std::round(st_.ap_vs_fpm / 100.0)) * 100, -1500, 1200);
    const int ind_fl = std::clamp(int(std::round(st_.ind_alt_ft / 100.0)), 0, 300);
    const int baro_i = int(std::round(systems_.get_baro_hpa()));
    const int cdi_q = int(std::round(systems_.get_nav_cdi(1) * 20.0));
    const int dme_q = int(std::round(systems_.get_nav_dme_nm(1) * 10.0));
    const int lat_q = int(std::llround(st_.lat_deg * 1000.0));
    const int lon_q = int(std::llround(st_.lon_deg * 1000.0));
    const int alt_q = int(std::round(st_.alt_msl_m / 15.0));
    const int gs_kt = int(std::round(std::hypot(st_.vel_east_mps, st_.vel_north_mps) * 1.94384));
    const int xpdr_r = (avn1 && systems_.get_xpdr_mode() >= 2 && std::fmod(sim_time_sec, 2.4f) < 0.35f) ? 1 : 0;

    char key[384];
    std::snprintf(key, sizeof(key),
                  "%d:%d:%d:%d%d%d%d:%d:%d%d%d%d%d:%d:%03d:%05d:%+05d:%d:%d:%05d:%05d:%05d:%05d:%03d:%s:%d:%d:%05d:%05d:%05d:%05d:%d:%04d:%d:%d:%03d:%03d:%d:%d:%d:%d:%d:%d:%d:%d:%zu:%s",
                  avn1 ? 1 : 0, avn2 ? 1 : 0, ap_ok ? 1 : 0,
                  volts_w ? 1 : 0, oil_w ? 1 : 0, fuel_w ? 1 : 0, vac_w ? 1 : 0,
                  disc_blink ? 1 : 0,
                  st_.ap_master ? 1 : 0, st_.ap_hdg_hold ? 1 : 0, st_.ap_nav_hold ? 1 : 0,
                  st_.ap_vs_hold ? 1 : 0, st_.ap_alt_hold ? 1 : 0,
                  (st_.ap_alt_arm ? 10 : 0) + (st_.ap_nav_source * 3) + (st_.ap_trim_annunc + 1),
                  ap_hdg, ap_alt, ap_vs, baro_i, st_.ap_nav_valid ? 1 : 0,
                  int(std::round(systems_.get_com_active(1) * 1000.0)),
                  int(std::round(systems_.get_com_standby(1) * 1000.0)),
                  int(std::round(systems_.get_nav_active(1) * 1000.0)),
                  int(std::round(systems_.get_nav_standby(1) * 1000.0)),
                  systems_.get_nav_obs_deg(1), systems_.get_nav_ident(1).c_str(), cdi_q, dme_q,
                  int(std::round(systems_.get_com_active(2) * 1000.0)),
                  int(std::round(systems_.get_com_standby(2) * 1000.0)),
                  int(std::round(systems_.get_nav_active(2) * 1000.0)),
                  int(std::round(systems_.get_nav_standby(2) * 1000.0)),
                  systems_.get_xpdr_mode(), systems_.get_xpdr_squawk(),
                  systems_.is_xpdr_ident_active() ? 1 : 0, xpdr_r,
                  hdg_disp, ind_fl, lat_q, lon_q, alt_q, gs_kt,
                  st_.gps_page, st_.gps_range_idx, st_.gps_north_up ? 1 : 0,
                  int(st_.audio_sel_mask) + (st_.gps_nrst_cursor << 8) + (st_.gps_direct_active ? 4096 : 0),
                  st_.gps_route.size(), st_.gps_direct_label.c_str());
    if (key == avionics_last_key_) return;
    avionics_last_key_ = key;
    avionics_last_upd_s_ = sim_time_sec;

    std::memcpy(avionics_work_rgba_.data(), avionics_base_rgba_.data(), avionics_base_rgba_.size());
    constexpr int W = 1024, H = 1536;
    char txt[64];

    // 1. Annunciator bar (scaled to nominal 14V Rotax or 28V Cessna bus voltage)
    const bool bus_ok = systems_.get_master_battery() && systems_.get_bus_volts() >= aircraft_.bus_voltage * (19.5 / 28.0);
    const struct { const char *lbl; bool warn; bool amber; bool ok_green; } ann[5] = {
        {"VOLTS",  bus_ok && volts_w, false, false},
        {"OIL P",  bus_ok && oil_w,   false, false},
        {"FUEL",   bus_ok && fuel_w,  true,  false},
        {"VAC",    bus_ok && vac_w,   true,  false},
        {st_.ap_disconnect_warn_s > 0.0f ? "AP DISC" : (st_.ap_master ? "AP ON" : "VFR OK"),
         disc_blink, false, !st_.ap_disconnect_warn_s && (st_.ap_master || avn1)},
    };
    for (int i = 0; i < 5; ++i) {
        const int x0 = 40 + i * 192;
        avn_rect(avionics_work_rgba_, W, H, x0, 34, 168, 60, 10, 12, 16);
        uint8_t r = 64, g = 68, b = 74;
        if (bus_ok) {
            if (ann[i].warn) { r = 250; g = ann[i].amber ? 178 : 68; b = ann[i].amber ? 48 : 68; }
            else if (ann[i].ok_green) { r = 68; g = 242; b = 128; }
        }
        avn_text(avionics_work_rgba_, W, H, x0 + 84, 64, 3, ann[i].lbl, r, g, b);
    }

    // 2. GMA 340 Audio Panel LEDs (coupled to live audio_sel_mask & Avionics Bus 1/2 power)
    for (int i = 0; i < 6; ++i) {
        const int bx = 264 + i * 120;
        const bool pwr = (i == 1) ? avn2 : avn1;
        const bool lit = pwr && ((st_.audio_sel_mask & (1u << i)) != 0);
        avn_rect(avionics_work_rgba_, W, H, bx + 16, 162, 68, 16,
                 lit ? 56 : 18, lit ? 242 : 22, lit ? 122 : 26);
    }

    // 3. GNS 430 NAV / GPS 1 Glass Display (Left Radio Column 62..306 + Right Multi-Page MFD 328..812)
    avn_rect(avionics_work_rgba_, W, H, 62, 364, 244, 376, 8, 18, 28);
    constexpr int MX0 = 328, MY0 = 362, MW = 484, MH = 382;
    const AvnClip mclip{MX0, MY0, MX0 + MW, MY0 + MH};
    avn_rect(avionics_work_rgba_, W, H, MX0, MY0, MW, MH, 6, 14, 20);

    if (avn1) {
        // Left COM1 / VLOC1 radio column
        avn_text(avionics_work_rgba_, W, H, 184, 388, 3, "COM 1", 122, 206, 252);
        std::snprintf(txt, sizeof(txt), "%.2f", systems_.get_com_active(1));
        avn_text(avionics_work_rgba_, W, H, 184, 438, 5, txt, 80, 250, 150);
        std::snprintf(txt, sizeof(txt), "%.2f", systems_.get_com_standby(1));
        avn_text(avionics_work_rgba_, W, H, 184, 490, 4, txt, 184, 216, 236);
        avn_rect(avionics_work_rgba_, W, H, 68, 530, 232, 3, 52, 86, 116);
        avn_text(avionics_work_rgba_, W, H, 184, 560, 3, st_.ap_nav_source ? "VLOC 1" : "GPS 1", 122, 206, 252);
        std::snprintf(txt, sizeof(txt), "%.2f", systems_.get_nav_active(1));
        avn_text(avionics_work_rgba_, W, H, 184, 610, 5, txt, 80, 250, 150);
        const std::string id1 = systems_.get_nav_ident(1);
        if (id1 != "---") {
            const char *tf = systems_.get_nav_to_from(1) > 0 ? "TO" : (systems_.get_nav_to_from(1) < 0 ? "FR" : "--");
            std::snprintf(txt, sizeof(txt), "%s %s %dN", id1.c_str(), tf, int(std::round(systems_.get_nav_dme_nm(1))));
            avn_text(avionics_work_rgba_, W, H, 184, 658, 3, txt, 252, 212, 82);
        } else {
            std::snprintf(txt, sizeof(txt), "%.2f", systems_.get_nav_standby(1));
            avn_text(avionics_work_rgba_, W, H, 184, 658, 3, txt, 170, 200, 224);
        }
        std::snprintf(txt, sizeof(txt), "OBS %03d", systems_.get_nav_obs_deg(1));
        avn_text(avionics_work_rgba_, W, H, 184, 694, 3, txt, 190, 224, 240);
        avn_rect(avionics_work_rgba_, W, H, 76, 712, 216, 24,
                 st_.ap_nav_source ? 26 : 36, st_.ap_nav_source ? 62 : 24, st_.ap_nav_source ? 36 : 58);
        avn_text(avionics_work_rgba_, W, H, 184, 724, 2, st_.ap_nav_source ? "CDI: VLOC" : "CDI: GPS",
                 st_.ap_nav_source ? 92 : 250, st_.ap_nav_source ? 248 : 112, st_.ap_nav_source ? 148 : 242);

        // Compute active GPS waypoint (Direct-To overrides planned route leg)
        const double cos_lat = std::max(0.2, std::cos(st_.lat_deg * DEG2RAD_D));
        const double m_per_lat = 111132.0;
        const double m_per_lon = 111320.0 * cos_lat;
        const double trk_deg = (gs_kt > 4)
            ? std::fmod(std::atan2(st_.vel_east_mps, st_.vel_north_mps) * RAD2DEG_D + 360.0, 360.0)
            : st_.heading_deg;
        const int trk_i = ((int(std::round(trk_deg)) % 360) + 360) % 360;

        bool has_wp = false;
        double wp_lat = 0.0, wp_lon = 0.0;
        std::string wp_lbl = "NONE";
        if (st_.gps_direct_active) {
            has_wp = true;
            wp_lat = st_.gps_direct_lat;
            wp_lon = st_.gps_direct_lon;
            wp_lbl = st_.gps_direct_label.empty() ? "DIR" : st_.gps_direct_label;
        } else if (st_.gps_active_leg < st_.gps_route.size()) {
            has_wp = true;
            wp_lat = st_.gps_route[st_.gps_active_leg].lat;
            wp_lon = st_.gps_route[st_.gps_active_leg].lon;
            wp_lbl = st_.gps_route[st_.gps_active_leg].label;
        }
        double wp_brg_deg = st_.ap_nav_brg_deg;
        double wp_dis_nm = 0.0;
        if (has_wp) {
            const double dn = (wp_lat - st_.lat_deg) * m_per_lat;
            const double de = (wp_lon - st_.lon_deg) * m_per_lon;
            wp_dis_nm = std::hypot(de, dn) / 1852.0;
            wp_brg_deg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
        }

        // Gather sorted nearest airfields (used by NRST page & map labels)
        struct NrstEntry { const AirportInfo *ap; double dis_nm; double brg_deg; };
        std::vector<NrstEntry> nearest;
        if (pack_) {
            nearest.reserve(pack_->airports().size());
            for (const auto &ap : pack_->airports()) {
                const double dn = (ap.lat - st_.lat_deg) * m_per_lat;
                const double de = (ap.lon - st_.lon_deg) * m_per_lon;
                const double dis = std::hypot(de, dn) / 1852.0;
                const double brg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
                nearest.push_back({&ap, dis, brg});
            }
            std::sort(nearest.begin(), nearest.end(),
                      [](const NrstEntry &a, const NrstEntry &b) { return a.dis_nm < b.dis_nm; });
        }

        const int page = std::clamp(st_.gps_page, 0, 3);
        const double range_nm = kGpsRangesNm[std::clamp(st_.gps_range_idx, 0, 3)];
        const double cdi = st_.ap_nav_source
            ? systems_.get_nav_cdi(1)
            : (has_wp ? std::clamp(std::remainder(wp_brg_deg - trk_deg, 360.0) / 30.0, -1.0, 1.0) : 0.0);

        if (page == 0 || page == 1) {
            // === PAGE 0: REAL TOPOGRAPHIC MOVING MAP  /  PAGE 1: TAWS TERRAIN CLEARANCE ===
            const int mcx = MX0 + MW / 2;
            const int mcy = MY0 + MH / 2 + 12;
            const double map_rad_px = 148.0;
            const double range_m = range_nm * 1852.0;
            const double px_per_m = map_rad_px / range_m;
            const double m_per_px = range_m / map_rad_px;
            const double rot_deg = st_.gps_north_up ? 0.0 : trk_deg;
            const double rot_rad = rot_deg * DEG2RAD_D;
            const double sr = std::sin(rot_rad), cr = std::cos(rot_rad);

            // 1. Live terrain elevation / TAWS relief rasterized directly from PackReader's resident WorldFrame DEM
            if (pack_) {
                const auto wf = pack_->world_frame();
                const int dw = pack_->corridor_dem_w();
                const int dh = pack_->corridor_dem_h();
                if (wf && dw > 1 && dh > 1 && wf->dem.size() == static_cast<size_t>(dw * dh)) {
                    const double ac_e = (st_.lon_deg - wf->anchor_lon) * wf->metres_lon;
                    const double ac_n = (st_.lat_deg - wf->anchor_lat) * wf->metres_lat;
                    const double inv_se = (dw - 1.0) / std::max(1.0, wf->span_e);
                    const double inv_sn = (dh - 1.0) / std::max(1.0, wf->span_n);
                    const float ac_alt_m = static_cast<float>(st_.alt_msl_m);
                    constexpr int STEP = 4;
                    for (int py = MY0 + 36; py < MY0 + MH - 52; py += STEP) {
                        const double up_m = (mcy - (py + 2)) * m_per_px;
                        for (int px = MX0; px < MX0 + MW; px += STEP) {
                            const double rt_m = ((px + 2) - mcx) * m_per_px;
                            const double de_m = rt_m * cr + up_m * sr;
                            const double dn_m = -rt_m * sr + up_m * cr;
                            const double fx = (ac_e + de_m - wf->min_e) * inv_se;
                            const double fy = (ac_n + dn_m - wf->min_n) * inv_sn;
                            uint8_t r = 10, g = 20, b = 26;
                            if (fx >= 0.0 && fx <= dw - 1.0 && fy >= 0.0 && fy <= dh - 1.0) {
                                const int ix = std::clamp(int(fx), 0, dw - 2);
                                const int iy = std::clamp(int(fy), 0, dh - 2);
                                const float tx = static_cast<float>(fx - ix);
                                const float ty = static_cast<float>(fy - iy);
                                const float h00 = wf->dem[static_cast<size_t>(iy * dw + ix)];
                                const float h10 = wf->dem[static_cast<size_t>(iy * dw + ix + 1)];
                                const float h01 = wf->dem[static_cast<size_t>((iy + 1) * dw + ix)];
                                const float h11 = wf->dem[static_cast<size_t>((iy + 1) * dw + ix + 1)];
                                const float h_m = std::lerp(std::lerp(h00, h10, tx), std::lerp(h01, h11, tx), ty);
                                const float gx = (h10 - h00);
                                const float gy = (h01 - h00);
                                const float shade = std::clamp(0.92f + (gx - gy) * 0.0045f, 0.68f, 1.24f);
                                if (page == 1) {
                                    // TAWS terrain clearance relative to aircraft MSL
                                    const float clr_ft = (ac_alt_m - h_m) * 3.28084f;
                                    if (h_m <= 1.5f) { r = 10; g = 24; b = 46; }
                                    else if (clr_ft <= 100.0f) { r = 198; g = 34; b = 30; }
                                    else if (clr_ft <= 1000.0f) { r = 186; g = 142; b = 24; }
                                    else if (clr_ft <= 2000.0f) { r = 24; g = 74; b = 34; }
                                    else { r = 10; g = 16; b = 18; }
                                } else {
                                    // Aviation VFR hypsometric topographic chart
                                    if (h_m <= 1.5f) {
                                        r = 14; g = 42; b = 78;
                                    } else if (h_m < 450.0f) {
                                        const float t = h_m / 450.0f;
                                        r = static_cast<uint8_t>(std::clamp((18.0f + 16.0f * t) * shade, 0.0f, 255.0f));
                                        g = static_cast<uint8_t>(std::clamp((48.0f + 22.0f * t) * shade, 0.0f, 255.0f));
                                        b = static_cast<uint8_t>(std::clamp((26.0f + 10.0f * t) * shade, 0.0f, 255.0f));
                                    } else if (h_m < 1100.0f) {
                                        const float t = (h_m - 450.0f) / 650.0f;
                                        r = static_cast<uint8_t>(std::clamp((34.0f + 56.0f * t) * shade, 0.0f, 255.0f));
                                        g = static_cast<uint8_t>(std::clamp((70.0f + 12.0f * t) * shade, 0.0f, 255.0f));
                                        b = static_cast<uint8_t>(std::clamp((36.0f - 4.0f * t) * shade, 0.0f, 255.0f));
                                    } else if (h_m < 2100.0f) {
                                        const float t = (h_m - 1100.0f) / 1000.0f;
                                        r = static_cast<uint8_t>(std::clamp((90.0f + 46.0f * t) * shade, 0.0f, 255.0f));
                                        g = static_cast<uint8_t>(std::clamp((82.0f + 18.0f * t) * shade, 0.0f, 255.0f));
                                        b = static_cast<uint8_t>(std::clamp((32.0f + 24.0f * t) * shade, 0.0f, 255.0f));
                                    } else {
                                        const float t = std::clamp((h_m - 2100.0f) / 1200.0f, 0.0f, 1.0f);
                                        r = static_cast<uint8_t>(std::clamp((136.0f + 54.0f * t) * shade, 0.0f, 255.0f));
                                        g = static_cast<uint8_t>(std::clamp((100.0f + 86.0f * t) * shade, 0.0f, 255.0f));
                                        b = static_cast<uint8_t>(std::clamp((56.0f + 130.0f * t) * shade, 0.0f, 255.0f));
                                    }
                                }
                            }
                            avn_rect_clip(avionics_work_rgba_, W, H, mclip, px, py, STEP, STEP, r, g, b);
                        }
                    }
                }
            }

            auto geo_to_map = [&](double lat, double lon, int &ox, int &oy) -> bool {
                const double de = (lon - st_.lon_deg) * m_per_lon;
                const double dn = (lat - st_.lat_deg) * m_per_lat;
                const double up = de * sr + dn * cr;
                const double rt = de * cr - dn * sr;
                ox = mcx + static_cast<int>(std::lround(rt * px_per_m));
                oy = mcy - static_cast<int>(std::lround(up * px_per_m));
                return (ox >= MX0 - 40 && ox <= MX0 + MW + 40 && oy >= MY0 - 40 && oy <= MY0 + MH + 40);
            };

            // 2. Range rings & compass tick marks
            avn_circle(avionics_work_rgba_, W, H, mclip, mcx, mcy, 138, 2, 72, 132, 128, 170);
            avn_circle(avionics_work_rgba_, W, H, mclip, mcx, mcy, 69, 1, 64, 114, 110, 130);
            for (int d = 0; d < 360; d += 30) {
                const double a = (double(d) - rot_deg) * DEG2RAD_D;
                const double sa = std::sin(a), ca = std::cos(a);
                const int r0 = (d % 90 == 0) ? 128 : 132;
                avn_line(avionics_work_rgba_, W, H, mclip,
                         mcx + int(std::lround(sa * r0)), mcy - int(std::lround(ca * r0)),
                         mcx + int(std::lround(sa * 140)), mcy - int(std::lround(ca * 140)),
                         2, 130, 210, 210, 200);
            }
            {
                const double na = -rot_rad;
                const int nx = mcx + int(std::lround(std::sin(na) * 120.0));
                const int ny = mcy - int(std::lround(std::cos(na) * 120.0));
                avn_text_clip(avionics_work_rgba_, W, H, mclip, nx, ny, 2, "N", 252, 214, 86);
            }

            // 3. Real Northern Spain VOR-DME stations
            for (const auto &v : kSpainVors) {
                int vx = 0, vy = 0;
                if (!geo_to_map(v.lat, v.lon, vx, vy)) continue;
                if (vx < MX0 + 8 || vx > MX0 + MW - 8 || vy < MY0 + 40 || vy > MY0 + MH - 56) continue;
                const bool tuned = (systems_.get_nav_ident(1) == v.ident);
                const uint8_t cr_v = tuned ? 96 : 64, cg_v = tuned ? 250 : 210, cb_v = tuned ? 255 : 244;
                avn_circle(avionics_work_rgba_, W, H, mclip, vx, vy, 7, 2, cr_v, cg_v, cb_v);
                avn_fill_circle(avionics_work_rgba_, W, H, mclip, vx, vy, 2, cr_v, cg_v, cb_v);
                avn_text_clip(avionics_work_rgba_, W, H, mclip, vx + 26, vy - 2, 2, v.ident, cr_v, cg_v, cb_v);
            }

            // 4. Real Region Airfields + Oriented Runway Strips from PackReader
            int drawn_ap_labels = 0;
            for (const auto &ne : nearest) {
                if (ne.dis_nm > range_nm * 1.45) break;
                const auto &ap = *ne.ap;
                int ax = 0, ay = 0;
                if (!geo_to_map(ap.lat, ap.lon, ax, ay)) continue;
                if (ax < MX0 + 6 || ax > MX0 + MW - 6 || ay < MY0 + 40 || ay > MY0 + MH - 56) continue;
                const bool is_target = (has_wp && wp_lbl == ap.id);
                const uint8_t ar = is_target ? 255 : 196, ag = is_target ? 110 : 226, ab = is_target ? 245 : 255;
                avn_fill_circle(avionics_work_rgba_, W, H, mclip, ax, ay, 5, ar, ag, ab);
                int rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
                geo_to_map(ap.rwy_lat_a, ap.rwy_lon_a, rx0, ry0);
                geo_to_map(ap.rwy_lat_b, ap.rwy_lon_b, rx1, ry1);
                if (std::hypot(rx1 - rx0, ry1 - ry0) < 10.0) {
                    const double rdn = (ap.rwy_lat_b - ap.rwy_lat_a) * m_per_lat;
                    const double rde = (ap.rwy_lon_b - ap.rwy_lon_a) * m_per_lon;
                    const double rh = std::atan2(rde, rdn) - rot_rad;
                    const int dxr = int(std::lround(std::sin(rh) * 8.0));
                    const int dyr = int(std::lround(std::cos(rh) * 8.0));
                    avn_line(avionics_work_rgba_, W, H, mclip, ax - dxr, ay + dyr, ax + dxr, ay - dyr, 3, 240, 245, 250);
                } else {
                    avn_line(avionics_work_rgba_, W, H, mclip, rx0, ry0, rx1, ry1, 3, 240, 245, 250);
                }
                if (drawn_ap_labels < 9 || is_target) {
                    avn_rect_clip(avionics_work_rgba_, W, H, mclip, ax + 8, ay - 14, static_cast<int>(ap.id.size()) * 12 + 6, 18, 8, 16, 22, 195);
                    avn_text_clip(avionics_work_rgba_, W, H, mclip, ax + 11, ay - 11, 2, ap.id.c_str(),
                                  is_target ? 255 : 248, is_target ? 120 : 226, is_target ? 250 : 96, false);
                    ++drawn_ap_labels;
                }
            }

            // 5. Planned VFR Route Legs (White) + Active Leg / Direct-To Magenta Course Line
            if (!st_.gps_route.empty()) {
                for (size_t i = 0; i + 1 < st_.gps_route.size(); ++i) {
                    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                    geo_to_map(st_.gps_route[i].lat, st_.gps_route[i].lon, x0, y0);
                    geo_to_map(st_.gps_route[i + 1].lat, st_.gps_route[i + 1].lon, x1, y1);
                    const bool active_seg = (!st_.gps_direct_active && i + 1 == st_.gps_active_leg);
                    avn_line(avionics_work_rgba_, W, H, mclip, x0, y0, x1, y1,
                             active_seg ? 4 : 2, active_seg ? 250 : 210, active_seg ? 76 : 220, active_seg ? 242 : 230);
                }
            }
            if (has_wp) {
                int wx = 0, wy = 0;
                geo_to_map(wp_lat, wp_lon, wx, wy);
                avn_line(avionics_work_rgba_, W, H, mclip, mcx, mcy, wx, wy, 4, 252, 82, 244);
                avn_fill_circle(avionics_work_rgba_, W, H, mclip, wx, wy, 5, 255, 110, 250);
            }

            // 6. Ownship Airplane Silhouette
            {
                const double ac_rel = (st_.heading_deg - rot_deg) * DEG2RAD_D;
                const double s = std::sin(ac_rel), c = std::cos(ac_rel);
                auto rot_pt = [&](double rx, double ry, int &ox, int &oy) {
                    ox = mcx + int(std::lround(rx * c + ry * s));
                    oy = mcy - int(std::lround(-rx * s + ry * c));
                };
                int nx, ny, tx, ty, wl_x, wl_y, wr_x, wr_y, tl_x, tl_y, tr_x, tr_y;
                rot_pt(0, 15, nx, ny); rot_pt(0, -13, tx, ty);
                rot_pt(-14, 1, wl_x, wl_y); rot_pt(14, 1, wr_x, wr_y);
                rot_pt(-6, -11, tl_x, tl_y); rot_pt(6, -11, tr_x, tr_y);
                avn_line(avionics_work_rgba_, W, H, mclip, nx, ny, tx, ty, 4, 252, 252, 255);
                avn_line(avionics_work_rgba_, W, H, mclip, wl_x, wl_y, wr_x, wr_y, 4, 252, 252, 255);
                avn_line(avionics_work_rgba_, W, H, mclip, tl_x, tl_y, tr_x, tr_y, 3, 252, 252, 255);
            }

            // 7. Crisp GNS 430 Top & Bottom Telemetry Bars
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0, MW, 36, 10, 20, 28);
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0 + 35, MW, 2, 48, 86, 112);
            std::snprintf(txt, sizeof(txt), "%s %03d  GS %03d", st_.gps_north_up ? "N-UP" : "TRK", trk_i, gs_kt);
            avn_text(avionics_work_rgba_, W, H, MX0 + 8, MY0 + 10, 2, txt, 96, 242, 252, false);
            if (has_wp) {
                std::snprintf(txt, sizeof(txt), "%s %.1fN", wp_lbl.substr(0, 7).c_str(), wp_dis_nm);
                avn_text(avionics_work_rgba_, W, H, MX0 + MW - 8 - int(std::strlen(txt)) * 12, MY0 + 10, 2, txt, 255, 112, 248, false);
            } else {
                const char *mode_tag = (page == 1) ? "TAWS TERR" : "MAP VFR";
                avn_text(avionics_work_rgba_, W, H, MX0 + MW - 8 - int(std::strlen(mode_tag)) * 12, MY0 + 10, 2, mode_tag, 252, 214, 86, false);
            }

            avn_rect(avionics_work_rgba_, W, H, MX0, MY0 + MH - 52, MW, 52, 10, 20, 26);
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0 + MH - 52, MW, 2, 48, 86, 112);
            for (int k = -4; k <= 4; ++k) {
                const int dx = MX0 + MW / 2 + k * 28;
                if (k == 0) avn_rect(avionics_work_rgba_, W, H, dx - 2, MY0 + MH - 46, 4, 16, 220, 236, 242);
                else avn_fill_circle(avionics_work_rgba_, W, H, mclip, dx, MY0 + MH - 38, 3, 150, 180, 195);
            }
            const int cdi_x = MX0 + MW / 2 + int(std::round(cdi * 112.0));
            avn_rect(avionics_work_rgba_, W, H, cdi_x - 3, MY0 + MH - 48, 6, 20,
                     st_.ap_nav_source ? 92 : 252, st_.ap_nav_source ? 248 : 92, st_.ap_nav_source ? 148 : 244);
            std::snprintf(txt, sizeof(txt), "%s RNG %dNM %s %05dFT",
                          (page == 1) ? "TERR" : "MAP", int(range_nm),
                          st_.ap_nav_source ? "VLOC" : "GPS", int(std::round(st_.ind_alt_ft)));
            avn_text(avionics_work_rgba_, W, H, MX0 + MW / 2, MY0 + MH - 14, 2, txt, 96, 240, 252);
        } else if (page == 2) {
            // === PAGE 2: NEAREST AIRPORTS (NRST) ===
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0, MW, 40, 12, 28, 42);
            avn_text(avionics_work_rgba_, W, H, MX0 + MW / 2, MY0 + 20, 3, "NRST AIRPORTS (D->)", 96, 242, 252);
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0 + 40, MW, 2, 56, 110, 146);
            avn_text(avionics_work_rgba_, W, H, MX0 + 16, MY0 + 54, 2, "ICAO     BRG   DIS   FREQ   ELEV", 156, 198, 220, false);
            const int n_show = std::min<int>(5, static_cast<int>(nearest.size()));
            const int sel = (n_show > 0) ? (st_.gps_nrst_cursor % n_show + n_show) % n_show : 0;
            for (int i = 0; i < n_show; ++i) {
                const auto &ne = nearest[static_cast<size_t>(i)];
                const int ry = MY0 + 82 + i * 50;
                const bool hi = (i == sel);
                if (hi) avn_rect(avionics_work_rgba_, W, H, MX0 + 8, ry - 6, MW - 16, 42, 26, 62, 88);
                std::snprintf(txt, sizeof(txt), "%-7s %03d %5.1fN %6.2f %4d",
                              ne.ap->id.substr(0, 7).c_str(),
                              int(std::lround(ne.brg_deg)) % 360,
                              ne.dis_nm, ne.ap->freq_mhz,
                              int(std::lround(ne.ap->elev_m * 3.28084)));
                avn_text(avionics_work_rgba_, W, H, MX0 + 14, ry + 8, 2, txt,
                         hi ? 255 : 226, hi ? 236 : 242, hi ? 96 : 248, false);
            }
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0 + MH - 44, MW, 44, 10, 20, 28);
            avn_text(avionics_work_rgba_, W, H, MX0 + MW / 2, MY0 + MH - 22, 2, "RNG:NEXT  ENT:TUNE  D->:DIRECT", 120, 224, 240);
        } else {
            // === PAGE 3: DIGITAL GLASS HSI / DEFAULT NAV PAGE ===
            avn_rect(avionics_work_rgba_, W, H, MX0, MY0, MW, 38, 12, 28, 42);
            std::snprintf(txt, sizeof(txt), "NAV HSI  %s  %s", st_.ap_nav_source ? "VLOC1" : "GPS", wp_lbl.substr(0, 8).c_str());
            avn_text(avionics_work_rgba_, W, H, MX0 + MW / 2, MY0 + 19, 3, txt, 96, 242, 252);
            const int hcx = MX0 + 150, hcy = MY0 + 206, hrad = 104;
            avn_circle(avionics_work_rgba_, W, H, mclip, hcx, hcy, hrad, 3, 120, 178, 204);
            for (int d = 0; d < 360; d += 30) {
                const double a = (double(d) - st_.heading_deg) * DEG2RAD_D;
                const double sa = std::sin(a), ca = std::cos(a);
                avn_line(avionics_work_rgba_, W, H, mclip,
                         hcx + int(std::lround(sa * (hrad - 12))), hcy - int(std::lround(ca * (hrad - 12))),
                         hcx + int(std::lround(sa * hrad)), hcy - int(std::lround(ca * hrad)),
                         2, 210, 232, 242);
            }
            avn_fill_tri(avionics_work_rgba_, W, H, mclip, hcx, hcy - hrad - 2, hcx - 8, hcy - hrad - 14, hcx + 8, hcy - hrad - 14, 252, 178, 48);
            const double crs_deg = st_.ap_nav_source ? double(systems_.get_nav_obs_deg(1)) : wp_brg_deg;
            const double ca_r = (crs_deg - st_.heading_deg) * DEG2RAD_D;
            const double sc = std::sin(ca_r), cc = std::cos(ca_r);
            const uint8_t cr_c = st_.ap_nav_source ? 88 : 252, cg_c = st_.ap_nav_source ? 248 : 92, cb_c = st_.ap_nav_source ? 148 : 244;
            avn_line(avionics_work_rgba_, W, H, mclip,
                     hcx + int(std::lround(sc * 44)), hcy - int(std::lround(cc * 44)),
                     hcx + int(std::lround(sc * (hrad - 8))), hcy - int(std::lround(cc * (hrad - 8))), 4, cr_c, cg_c, cb_c);
            avn_line(avionics_work_rgba_, W, H, mclip,
                     hcx - int(std::lround(sc * 44)), hcy + int(std::lround(cc * 44)),
                     hcx - int(std::lround(sc * (hrad - 12))), hcy + int(std::lround(cc * (hrad - 12))), 4, cr_c, cg_c, cb_c);
            const double dev_px = cdi * 48.0;
            const double rx = cc * dev_px, ry = -sc * dev_px;
            avn_line(avionics_work_rgba_, W, H, mclip,
                     hcx + int(std::lround(rx + sc * 42)), hcy - int(std::lround(ry + cc * 42)),
                     hcx + int(std::lround(rx - sc * 42)), hcy - int(std::lround(ry - cc * 42)), 5, cr_c, cg_c, cb_c);
            const int dx0 = MX0 + 286;
            std::snprintf(txt, sizeof(txt), "TRK %03d", trk_i);
            avn_text(avionics_work_rgba_, W, H, dx0, MY0 + 78, 3, txt, 240, 248, 255, false);
            std::snprintf(txt, sizeof(txt), "DTK %03d", int(std::lround(crs_deg)) % 360);
            avn_text(avionics_work_rgba_, W, H, dx0, MY0 + 124, 3, txt, cr_c, cg_c, cb_c, false);
            std::snprintf(txt, sizeof(txt), "GS %3dKT", gs_kt);
            avn_text(avionics_work_rgba_, W, H, dx0, MY0 + 170, 3, txt, 96, 242, 252, false);
            std::snprintf(txt, sizeof(txt), "DIS %4.1f", has_wp ? wp_dis_nm : systems_.get_nav_dme_nm(1));
            avn_text(avionics_work_rgba_, W, H, dx0, MY0 + 216, 3, txt, 252, 214, 86, false);
            const int ete_min = (gs_kt > 10 && has_wp) ? std::min(599, int(std::lround((wp_dis_nm / double(gs_kt)) * 60.0))) : 0;
            std::snprintf(txt, sizeof(txt), "ETE %02d:%02d", ete_min / 60, ete_min % 60);
            avn_text(avionics_work_rgba_, W, H, dx0, MY0 + 262, 3, txt, 190, 232, 240, false);
            std::snprintf(txt, sizeof(txt), "ALT %05d", int(std::round(st_.ind_alt_ft)));
            avn_text(avionics_work_rgba_, W, H, dx0, MY0 + 308, 3, txt, 236, 244, 248, false);
        }
    }

    // 4. COM 2 / NAV 2 Screen (148..876, 880..996)
    avn_rect(avionics_work_rgba_, W, H, 148, 880, 728, 116, 20, 10, 8);
    if (avn2) {
        std::snprintf(txt, sizeof(txt), "%.2f %.2f", systems_.get_com_active(2), systems_.get_com_standby(2));
        avn_text(avionics_work_rgba_, W, H, 324, 938, 4, txt, 252, 118, 48);
        std::snprintf(txt, sizeof(txt), "%.2f %.2f", systems_.get_nav_active(2), systems_.get_nav_standby(2));
        avn_text(avionics_work_rgba_, W, H, 700, 938, 4, txt, 252, 118, 48);
    }

    // 5. 2-Axis Autopilot Screen (156..868, 1114..1228)
    avn_rect(avionics_work_rgba_, W, H, 156, 1114, 712, 114, 12, 14, 10);
    if (ap_ok) {
        if (disc_blink) {
            avn_text(avionics_work_rgba_, W, H, 238, 1140, 4, "DISC", 252, 72, 72);
        } else {
            avn_text(avionics_work_rgba_, W, H, 238, 1140, 4, st_.ap_master ? "AP ON" : "STBY",
                     st_.ap_master ? 82 : 165, st_.ap_master ? 248 : 170, st_.ap_master ? 140 : 148);
        }
        const char *lat_s = st_.ap_nav_hold ? (st_.ap_nav_source ? "NAV1" : "GPS") : (st_.ap_hdg_hold ? "HDG" : "ROL");
        avn_text(avionics_work_rgba_, W, H, 420, 1140, 4, lat_s, 252, 206, 74);
        if (st_.ap_alt_arm) avn_text(avionics_work_rgba_, W, H, 578, 1140, 4, "ARM", 84, 242, 148);
        const char *ver_s = st_.ap_alt_hold ? "ALT" : (st_.ap_vs_hold ? "VS" : "PIT");
        avn_text(avionics_work_rgba_, W, H, 720, 1140, 4, ver_s, 252, 206, 74);
        if (st_.ap_trim_annunc != 0) {
            avn_text(avionics_work_rgba_, W, H, 828, 1140, 3, st_.ap_trim_annunc > 0 ? "TRM+" : "TRM-", 252, 144, 52);
        }

        if (st_.ap_nav_hold && st_.ap_nav_source)
            std::snprintf(txt, sizeof(txt), "CRS %03d", systems_.get_nav_obs_deg(1));
        else
            std::snprintf(txt, sizeof(txt), "HDG %03d", ap_hdg);
        avn_text(avionics_work_rgba_, W, H, 286, 1198, 4, txt, 252, 200, 68);

        if (st_.ap_vs_hold)
            std::snprintf(txt, sizeof(txt), "VS %+05d  B%4d", ap_vs, baro_i);
        else
            std::snprintf(txt, sizeof(txt), "ALT %05d B%4d", ap_alt, baro_i);
        avn_text(avionics_work_rgba_, W, H, 650, 1198, 4, txt, 252, 200, 68);
    }

    // 6. Mode C Transponder Screen (156..696, 1336..1416)
    avn_rect(avionics_work_rgba_, W, H, 156, 1336, 540, 80, 18, 14, 10);
    if (avn1) {
        static constexpr const char *kXpdrModes[4] = {"OFF", "STBY", "ON", "ALT"};
        const int xm = std::clamp(systems_.get_xpdr_mode(), 0, 3);
        avn_text(avionics_work_rgba_, W, H, 232, 1362, 4, kXpdrModes[xm], 252, 208, 68);
        if (systems_.is_xpdr_ident_active()) {
            avn_text(avionics_work_rgba_, W, H, 232, 1396, 3, "IDENT", 92, 242, 250);
        } else if (xm == 3) {
            std::snprintf(txt, sizeof(txt), "FL%03d", ind_fl);
            avn_text(avionics_work_rgba_, W, H, 232, 1396, 3, txt, 210, 190, 110);
        }
        if (xpdr_r) avn_text(avionics_work_rgba_, W, H, 336, 1362, 3, "R", 92, 248, 146);
        std::snprintf(txt, sizeof(txt), "%04d", systems_.get_xpdr_squawk());
        avn_text(avionics_work_rgba_, W, H, 504, 1376, 7, txt, 255, 224, 78);
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(avionics_tex_, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, avionics_work_rgba_.data());
    glGenerateTextureMipmap(avionics_tex_);
}

void AircraftAndHud::update_davtron_and_steam_textures(float sim_time_sec, const AtmosphereState &atmo) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    // Stagger mipmapped cockpit canvas regeneration so avionics & steam textures never stack mip rebuilds on one frame.
    if (sim_time_sec >= 0.0f && avionics_last_upd_s_ >= 0.0f && std::abs(sim_time_sec - avionics_last_upd_s_) < 1e-5f) {
        return;
    }

    // 1. Live Davtron M803 Amber OAT / Bus Volts / UTC / QNH Digital Glass Display on PanelFace2K
    if (panel_face_tex_ && davtron_base_rgba_.size() == static_cast<size_t>(kDavW * kDavH) * 4u) {
        if (davtron_last_upd_s_ < 0.0f || sim_time_sec < davtron_last_upd_s_ ||
            (sim_time_sec - davtron_last_upd_s_) >= 0.45f) {
            const bool pwr = systems_.get_master_battery() && systems_.get_bus_volts() >= aircraft_.bus_voltage * 0.50;
            const int oat_c = int(std::lround(last_air_.oat_c));
            const int v10 = int(std::lround(systems_.get_bus_volts() * 10.0));
            const int baro_i = int(std::lround(systems_.get_baro_hpa()));
            const int utc_min = atmo.utc_minute;
            char dkey[64];
            std::snprintf(dkey, sizeof(dkey), "%d|%d|%d|%d|%d", pwr ? 1 : 0, oat_c, v10, utc_min, baro_i);
            if (dkey != davtron_last_key_) {
                davtron_last_key_ = dkey;
                davtron_last_upd_s_ = sim_time_sec;
                std::memcpy(davtron_work_rgba_.data(), davtron_base_rgba_.data(), davtron_base_rgba_.size());
                avn_rect(davtron_work_rgba_, kDavW, kDavH, 8, 7, kDavW - 16, kDavH - 14, 10, 14, 18);
                if (pwr) {
                    char l1[32], l2[32];
                    std::snprintf(l1, sizeof(l1), "OAT %+3dC %4.1fV", oat_c, v10 * 0.1);
                    std::snprintf(l2, sizeof(l2), "UTC %02d:%02d %4d", (utc_min / 60) % 24, utc_min % 60, baro_i);
                    const bool lv = systems_.get_low_volts_annunciator();
                    avn_text(davtron_work_rgba_, kDavW, kDavH, kDavW / 2, 28, 2, l1, 255, lv ? 86 : 196, lv ? 72 : 64);
                    avn_text(davtron_work_rgba_, kDavW, kDavH, kDavW / 2, 60, 2, l2, 255, 196, 64);
                }
                glTextureSubImage2D(panel_face_tex_, 0, kDavX, kDavY, kDavW, kDavH,
                                    GL_RGBA, GL_UNSIGNED_BYTE, davtron_work_rgba_.data());
                glGenerateTextureMipmap(panel_face_tex_);
            }
        }
    }

    // 2. Live Sub-Cell Instrument Displays inside SteamDials (Kollsman, Slip Ball, Hobbs, VOR1 CDI/OBS, Fuel/Oil)
    if (!steam_dials_tex_ || steam_base_rgba_.size() != 1536u * 1536u * 4u) return;
    if (steam_last_upd_s_ >= 0.0f && sim_time_sec >= steam_last_upd_s_ &&
        (sim_time_sec - steam_last_upd_s_) < 0.16f) return;
    steam_last_upd_s_ = sim_time_sec;

    bool any_steam_dirty = false;
    auto copy_base_sub = [&](int sx, int sy, int sw, int sh) {
        steam_cell_rgba_.resize(static_cast<size_t>(sw * sh) * 4u);
        for (int y = 0; y < sh; ++y) {
            std::memcpy(steam_cell_rgba_.data() + static_cast<size_t>(y * sw) * 4u,
                        steam_base_rgba_.data() + static_cast<size_t>((sy + y) * 1536 + sx) * 4u,
                        static_cast<size_t>(sw) * 4u);
        }
    };
    char skey[96], txt[48];

    // 2a. Altimeter Kollsman Baro Window (cell 2,0 -> 1352, 235, 100x42)
    const int baro_i = int(std::lround(systems_.get_baro_hpa()));
    std::snprintf(skey, sizeof(skey), "%d", baro_i);
    if (skey != steam_kol_key_) {
        steam_kol_key_ = skey;
        constexpr int KX = 1352, KY = 235, KW = 100, KH = 42;
        copy_base_sub(KX, KY, KW, KH);
        avn_rect(steam_cell_rgba_, KW, KH, 4, 4, KW - 8, KH - 8, 22, 26, 32);
        std::snprintf(txt, sizeof(txt), "%04d", baro_i);
        avn_text(steam_cell_rgba_, KW, KH, KW / 2, KH / 2, 3, txt, 248, 250, 242);
        glTextureSubImage2D(steam_dials_tex_, 0, KX, KY, KW, KH, GL_RGBA, GL_UNSIGNED_BYTE, steam_cell_rgba_.data());
        any_steam_dirty = true;
    }

    // 2b. Turn Coordinator Inclinometer Slip/Skid Ball (cell 0,1 -> 156, 848, 200x50)
    const double slip_norm = std::clamp(-fdm_.state().beta_deg / 12.0, -1.0, 1.0);
    const int ball_q = int(std::lround(slip_norm * 24.0));
    std::snprintf(skey, sizeof(skey), "%d", ball_q);
    if (skey != steam_tc_key_) {
        steam_tc_key_ = skey;
        constexpr int TX = 156, TY = 848, TW = 200, TH = 50;
        copy_base_sub(TX, TY, TW, TH);
        const AvnClip tc_clip{6, 6, TW - 6, TH - 6};
        avn_rect(steam_cell_rgba_, TW, TH, 8, 8, TW - 16, TH - 16, 224, 228, 214);
        const int bx = TW / 2 + int(std::lround((ball_q / 24.0) * 66.0));
        avn_fill_circle(steam_cell_rgba_, TW, TH, tc_clip, bx, TH / 2, 15, 22, 24, 28);
        avn_fill_circle(steam_cell_rgba_, TW, TH, tc_clip, bx - 4, TH / 2 - 4, 4, 90, 96, 104);
        avn_rect(steam_cell_rgba_, TW, TH, TW / 2 - 22, 6, 4, TH - 12, 24, 28, 32);
        avn_rect(steam_cell_rgba_, TW, TH, TW / 2 + 18, 6, 4, TH - 12, 24, 28, 32);
        glTextureSubImage2D(steam_dials_tex_, 0, TX, TY, TW, TH, GL_RGBA, GL_UNSIGNED_BYTE, steam_cell_rgba_.data());
        any_steam_dirty = true;
    }

    // 2c. Tachometer Mechanical Hobbs Hourmeter (cell 0,2 -> 184, 1355, 144x36)
    const int hobbs10 = std::max(0, int(std::floor(st_.hobbs_hours * 10.0)));
    std::snprintf(skey, sizeof(skey), "%d", hobbs10);
    if (skey != steam_hobbs_key_) {
        steam_hobbs_key_ = skey;
        constexpr int HX = 184, HY = 1355, HW = 144, HH = 36;
        copy_base_sub(HX, HY, HW, HH);
        avn_rect(steam_cell_rgba_, HW, HH, 3, 3, HW - 6, HH - 6, 10, 12, 15);
        std::snprintf(txt, sizeof(txt), "%05d.%d", hobbs10 / 10, hobbs10 % 10);
        avn_text(steam_cell_rgba_, HW, HH, HW / 2, HH / 2, 3, txt, 244, 246, 238);
        glTextureSubImage2D(steam_dials_tex_, 0, HX, HY, HW, HH, GL_RGBA, GL_UNSIGNED_BYTE, steam_cell_rgba_.data());
        any_steam_dirty = true;
    }

    // 2d. VOR1 / GPS CDI Indicator (cell 1,2 -> 512, 1024, 512x512)
    const bool avn1 = systems_.is_avionics_bus_powered(1);
    const int obs_deg = systems_.get_nav_obs_deg(1);
    const int tf_val = st_.ap_nav_source ? systems_.get_nav_to_from(1) : (st_.ap_nav_valid ? 1 : 0);
    const double cdi_val = st_.ap_nav_source
        ? systems_.get_nav_cdi(1)
        : (st_.ap_nav_valid ? std::clamp(std::remainder(st_.ap_nav_brg_deg - st_.heading_deg, 360.0) / 30.0, -1.0, 1.0) : 0.0);
    const int cdi_q = int(std::lround(cdi_val * 24.0));
    std::snprintf(skey, sizeof(skey), "%d|%d|%d|%d|%d", avn1 ? 1 : 0, st_.ap_nav_source, obs_deg, tf_val, cdi_q);
    if (skey != steam_vor_key_) {
        steam_vor_key_ = skey;
        constexpr int VX = 512, VY = 1024, VS = 512;
        copy_base_sub(VX, VY, VS, VS);
        const AvnClip vc{0, 0, VS, VS};
        constexpr int CX = 256, CY = 256;
        avn_fill_circle(steam_cell_rgba_, VS, VS, vc, CX, CY, 224, 16, 18, 22);
        for (int d = 0; d < 360; d += 10) {
            const double a = (double(d - obs_deg) - 90.0) * DEG2RAD_D;
            const double ca = std::cos(a), sa = std::sin(a);
            const int r0 = (d % 30 == 0) ? 186 : 202;
            avn_line(steam_cell_rgba_, VS, VS, vc,
                     CX + int(std::lround(ca * r0)), CY + int(std::lround(sa * r0)),
                     CX + int(std::lround(ca * 218)), CY + int(std::lround(sa * 218)),
                     (d % 30 == 0) ? 4 : 2, 236, 240, 234);
            if (d % 30 == 0) {
                const char *lbl = (d == 0) ? "N" : (d == 90) ? "E" : (d == 180) ? "S" : (d == 270) ? "W" : nullptr;
                char nb[8];
                if (!lbl) { std::snprintf(nb, sizeof(nb), "%d", d / 10); lbl = nb; }
                const uint8_t cr = (d % 90 == 0) ? 252 : 238, cg = (d % 90 == 0) ? 204 : 242, cb = (d % 90 == 0) ? 74 : 236;
                avn_text_clip(steam_cell_rgba_, VS, VS, vc,
                              CX + int(std::lround(ca * 158)), CY + int(std::lround(sa * 158)), 3, lbl, cr, cg, cb);
            }
        }
        avn_fill_tri(steam_cell_rgba_, VS, VS, vc, CX, CY - 188, CX - 12, CY - 216, CX + 12, CY - 216, 252, 132, 28);
        for (int k = -4; k <= 4; ++k) {
            avn_fill_circle(steam_cell_rgba_, VS, VS, vc, CX + k * 27, CY, 5, 236, 240, 234);
        }
        if (!avn1 || tf_val == 0) {
            avn_rect_clip(steam_cell_rgba_, VS, VS, vc, CX + 34, CY - 46, 66, 30, 198, 42, 38);
            avn_text_clip(steam_cell_rgba_, VS, VS, vc, CX + 67, CY - 31, 2, "NAV", 252, 248, 244);
        } else if (tf_val > 0) {
            avn_fill_tri(steam_cell_rgba_, VS, VS, vc, CX + 56, CY - 50, CX + 38, CY - 22, CX + 74, CY - 22, 246, 246, 234);
            avn_text_clip(steam_cell_rgba_, VS, VS, vc, CX + 56, CY + 36, 2, "TO", 210, 224, 234);
        } else {
            avn_fill_tri(steam_cell_rgba_, VS, VS, vc, CX + 56, CY + 50, CX + 38, CY + 22, CX + 74, CY + 22, 246, 246, 234);
            avn_text_clip(steam_cell_rgba_, VS, VS, vc, CX + 56, CY - 36, 2, "FR", 210, 224, 234);
        }
        avn_text_clip(steam_cell_rgba_, VS, VS, vc, CX - 64, CY - 34, 2, st_.ap_nav_source ? "VOR" : "GPS",
                      st_.ap_nav_source ? 96 : 250, st_.ap_nav_source ? 236 : 112, st_.ap_nav_source ? 160 : 242);
        const int nx = CX + (avn1 ? int(std::lround((cdi_q / 24.0) * 108.0)) : 0);
        avn_rect_clip(steam_cell_rgba_, VS, VS, vc, nx - 4, CY - 116, 8, 232,
                      st_.ap_nav_source ? 248 : 252, st_.ap_nav_source ? 248 : 112, st_.ap_nav_source ? 242 : 244);
        glTextureSubImage2D(steam_dials_tex_, 0, VX, VY, VS, VS, GL_RGBA, GL_UNSIGNED_BYTE, steam_cell_rgba_.data());
        any_steam_dirty = true;
    }

    // 2e. Dual Engine Cluster FUEL L/R & OIL T/P (cell 2,2 -> 1024, 1024, 512x512)
    const bool bus_ok = systems_.get_master_battery() && systems_.get_bus_volts() >= aircraft_.bus_voltage * 0.50;
    const double cap_l = std::max(1.0, systems_.configuration().left_tank_capacity_gal);
    const double cap_r = std::max(1.0, systems_.configuration().right_tank_capacity_gal);
    const int fl_q = bus_ok ? int(std::lround(std::clamp(systems_.get_left_tank_gal() / cap_l, 0.0, 1.0) * 100.0)) : 0;
    const int fr_q = bus_ok ? int(std::lround(std::clamp(systems_.get_right_tank_gal() / cap_r, 0.0, 1.0) * 100.0)) : 0;
    const int ot_q = bus_ok ? int(std::lround(std::clamp((systems_.get_oil_temp_f() - 60.0) / 190.0, 0.0, 1.0) * 100.0)) : 0;
    const int op_q = bus_ok ? int(std::lround(std::clamp(systems_.get_oil_press_psi() / 115.0, 0.0, 1.0) * 100.0)) : 0;
    std::snprintf(skey, sizeof(skey), "%d|%d|%d|%d|%d", bus_ok ? 1 : 0, fl_q, fr_q, ot_q, op_q);
    if (skey != steam_eng_key_) {
        steam_eng_key_ = skey;
        constexpr int EX = 1024, EY = 1024, ES = 512;
        copy_base_sub(EX, EY, ES, ES);
        constexpr int CX = 256, CY = 256;
        auto draw_dual_bar = [&](int center_x, int q0, bool warn0, bool crit0, int q1, bool warn1, bool crit1) {
            constexpr int BY0 = CY - 68, BH = 152, BW = 20;
            avn_rect(steam_cell_rgba_, ES, ES, center_x - 32, BY0 - 4, 64, BH + 8, 16, 18, 22);
            auto one_bar = [&](int bx, int q, bool warn, bool crit) {
                avn_rect(steam_cell_rgba_, ES, ES, bx, BY0, BW, BH, 28, 32, 38);
                avn_rect(steam_cell_rgba_, ES, ES, bx + 2, BY0 + 2, BW - 4, BH - 4, 18, 20, 24);
                const int fill_h = (std::clamp(q, 0, 100) * (BH - 8)) / 100;
                if (fill_h > 0) {
                    const uint8_t r = crit ? 242 : (warn ? 246 : 42);
                    const uint8_t g = crit ? 54 : (warn ? 186 : 204);
                    const uint8_t b = crit ? 48 : (warn ? 42 : 94);
                    avn_rect(steam_cell_rgba_, ES, ES, bx + 4, BY0 + BH - 4 - fill_h, BW - 8, fill_h, r, g, b);
                }
            };
            one_bar(center_x - 24, q0, warn0, crit0);
            one_bar(center_x + 4,  q1, warn1, crit1);
        };
        draw_dual_bar(CX - 96,
                      fl_q, systems_.get_left_tank_gal() < 5.0, systems_.get_left_tank_gal() < 2.0,
                      fr_q, systems_.get_right_tank_gal() < 5.0, systems_.get_right_tank_gal() < 2.0);
        draw_dual_bar(CX + 96,
                      ot_q, systems_.get_oil_temp_f() > 220.0 || (systems_.is_engine_running() && systems_.get_oil_temp_f() < 100.0),
                      systems_.get_oil_temp_f() > 240.0,
                      op_q, systems_.is_engine_running() && (systems_.get_oil_press_psi() < 40.0 || systems_.get_oil_press_psi() > 95.0),
                      systems_.is_engine_running() && systems_.get_oil_press_psi() < 25.0);
        glTextureSubImage2D(steam_dials_tex_, 0, EX, EY, ES, ES, GL_RGBA, GL_UNSIGNED_BYTE, steam_cell_rgba_.data());
        any_steam_dirty = true;
    }

    if (any_steam_dirty) {
        glGenerateTextureMipmap(steam_dials_tex_);
    }
}


} // namespace nsim
