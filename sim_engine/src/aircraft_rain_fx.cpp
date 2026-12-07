#include "aircraft_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

void AircraftAndHud::init_wiper_mesh() {
    wiper_ws_tris_.clear();
    if (ckpt_mesh_.cpu_verts.empty() || ckpt_mesh_.cpu_indices.empty()) return;
    const std::string ws_name = visual_node_name(ckpt_mesh_, "Windshield");
    auto wi = ckpt_mesh_.node_index.find(ws_name);
    if (wi == ckpt_mesh_.node_index.end()) return;

    const auto &vf = ckpt_mesh_.cpu_verts;
    const auto &idxs = ckpt_mesh_.cpu_indices;
    const size_t nverts = vf.size() / 12;

    // Compute exact aircraft-space AABB of all canopy glazing (Windshield + Cabin glazing)
    // for seamless 360-degree continuous canopy rain coordinates.
    {
        const size_t nn = ckpt_mesh_.nodes.size();
        std::vector<Mat4> world_m(nn, Mat4::identity());
        std::vector<uint8_t> done(nn, 0);
        auto eval_n = [&](auto &&self, size_t idx) -> const Mat4 & {
            if (done[idx]) return world_m[idx];
            int p = ckpt_mesh_.nodes[idx].parent;
            world_m[idx] = (p >= 0 && static_cast<size_t>(p) < nn)
                ? (self(self, static_cast<size_t>(p)) * ckpt_mesh_.nodes[idx].base_local)
                : ckpt_mesh_.nodes[idx].base_local;
            done[idx] = 1;
            return world_m[idx];
        };
        for (size_t idx = 0; idx < nn; ++idx) eval_n(eval_n, idx);
        const std::string glz_name = visual_node_name(ckpt_mesh_, "Cabin glazing");
        auto gi = ckpt_mesh_.node_index.find(glz_name);
        Vec3 bmin{1e9f, 1e9f, 1e9f}, bmax{-1e9f, -1e9f, -1e9f};
        bool any_glz = false;
        for (const auto &sm : ckpt_mesh_.submeshes) {
            if (sm.node_idx != wi->second && (gi == ckpt_mesh_.node_index.end() || sm.node_idx != gi->second)) continue;
            const Mat4 &xf = (sm.node_idx >= 0 && static_cast<size_t>(sm.node_idx) < nn) ? world_m[sm.node_idx] : Mat4::identity();
            const size_t end_idx = std::min(idxs.size(), static_cast<size_t>(sm.first_index) + sm.index_count);
            for (size_t k = sm.first_index; k < end_idx; ++k) {
                const int64_t vi = static_cast<int64_t>(idxs[k]) + sm.base_vertex;
                if (vi < 0 || static_cast<size_t>(vi) >= nverts) continue;
                const float *d = &vf[static_cast<size_t>(vi) * 12];
                const Vec4 wp = xf.mul({d[0], d[1], d[2], 1.0f});
                bmin = {std::min(bmin.x, wp.x), std::min(bmin.y, wp.y), std::min(bmin.z, wp.z)};
                bmax = {std::max(bmax.x, wp.x), std::max(bmax.y, wp.y), std::max(bmax.z, wp.z)};
                any_glz = true;
            }
        }
        if (any_glz) {
            canopy_center_ac_ = {(bmin.x + bmax.x) * 0.5f, (bmin.y + bmax.y) * 0.5f, (bmin.z + bmax.z) * 0.5f};
            canopy_inv_ext_ac_ = {
                1.0f / std::max(0.15f, (bmax.x - bmin.x) * 0.5f),
                1.0f / std::max(0.15f, (bmax.y - bmin.y) * 0.5f),
                1.0f / std::max(0.15f, (bmax.z - bmin.z) * 0.5f)
            };
        }
    }

    for (const auto &sm : ckpt_mesh_.submeshes) {
        if (sm.node_idx != wi->second) continue;
        const size_t end_idx = std::min(idxs.size(), static_cast<size_t>(sm.first_index) + sm.index_count);
        for (size_t k = sm.first_index; k + 2 < end_idx; k += 3) {
            auto push_v = [&](size_t ii, Vec3 &p, Vec3 &n, Vec2 &uv) -> bool {
                const int64_t vi = static_cast<int64_t>(idxs[ii]) + sm.base_vertex;
                if (vi < 0 || static_cast<size_t>(vi) >= nverts) return false;
                const float *d = &vf[static_cast<size_t>(vi) * 12];
                p = {d[0], d[1], d[2]};
                n = {d[3], d[4], d[5]};
                uv = {d[10], d[11]};
                return true;
            };
            Vec3 p0, p1, p2, n0, n1, n2;
            Vec2 uv0, uv1, uv2;
            if (push_v(k, p0, n0, uv0) && push_v(k + 1, p1, n1, uv1) && push_v(k + 2, p2, n2, uv2)) {
                wiper_ws_tris_.push_back({p0, p1, p2, n0, n1, n2, uv0, uv1, uv2});
            }
        }
    }
    ckpt_mesh_.cpu_verts.clear();
    ckpt_mesh_.cpu_verts.shrink_to_fit();
    ckpt_mesh_.cpu_indices.clear();
    ckpt_mesh_.cpu_indices.shrink_to_fit();
    if (wiper_ws_tris_.empty()) return;

    glCreateVertexArrays(1, &wiper_vao_);
    glCreateBuffers(1, &wiper_vbo_);
    glCreateBuffers(1, &wiper_ebo_);
    glNamedBufferData(wiper_vbo_, 1024 * 12 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glNamedBufferData(wiper_ebo_, 4096 * sizeof(uint32_t), nullptr, GL_STREAM_DRAW);
    glVertexArrayVertexBuffer(wiper_vao_, 0, wiper_vbo_, 0, 12 * sizeof(float));
    glVertexArrayElementBuffer(wiper_vao_, wiper_ebo_);
    glEnableVertexArrayAttrib(wiper_vao_, 0); glVertexArrayAttribFormat(wiper_vao_, 0, 3, GL_FLOAT, GL_FALSE, 0); glVertexArrayAttribBinding(wiper_vao_, 0, 0);
    glEnableVertexArrayAttrib(wiper_vao_, 1); glVertexArrayAttribFormat(wiper_vao_, 1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float)); glVertexArrayAttribBinding(wiper_vao_, 1, 0);
    glEnableVertexArrayAttrib(wiper_vao_, 2); glVertexArrayAttribFormat(wiper_vao_, 2, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float)); glVertexArrayAttribBinding(wiper_vao_, 2, 0);
    glEnableVertexArrayAttrib(wiper_vao_, 3); glVertexArrayAttribFormat(wiper_vao_, 3, 2, GL_FLOAT, GL_FALSE, 10 * sizeof(float)); glVertexArrayAttribBinding(wiper_vao_, 3, 0);
    wiper_mesh_dirty_ = true;
}

void AircraftAndHud::update_wipers(float rdt, float rain_mm) {
    // Keep water-film simulation active while disabling the blade/sweep model when has_wipers == false.
    if (!aircraft_.has_wipers) {
        st_.wiper_mode = 0;
        wiper_phase_ = wiper_freq_ = wiper_pos_ = wiper_prev_pos_ = 0.0f;
        wiper_park_age_s_ = 20.0f;
        return;
    }
    const bool bus_ok = (systems_.get_bus_volts() >= aircraft_.bus_voltage * (16.0 / 28.0)) || st_.slew_fast || (st_.visual_rpm_override >= 0.0);
    float tgt_freq = 0.0f;
    if (bus_ok) {
        if (st_.wiper_mode == 1) {
            if (rain_mm >= 11.0f) tgt_freq = 1.28f;
            else if (rain_mm >= 4.0f) tgt_freq = 0.88f;
            else if (rain_mm >= 1.5f) tgt_freq = 0.58f;
        } else if (st_.wiper_mode == 2) {
            tgt_freq = 0.82f;
        } else if (st_.wiper_mode == 3) {
            tgt_freq = 1.32f;
        }
    }

    const float prev_pos = wiper_pos_;
    if (tgt_freq > 0.0f) {
        wiper_freq_ = std::lerp(wiper_freq_, tgt_freq, std::min(1.0f, rdt * 6.0f));
        wiper_phase_ += 2.0f * PI_F * wiper_freq_ * rdt;
        if (wiper_phase_ > 628.3185f) wiper_phase_ = 12.56637f + std::fmod(wiper_phase_, 2.0f * PI_F);
        wiper_park_age_s_ = 0.0f;
    } else if (bus_ok && wiper_pos_ > 0.015f) {
        const float mod_before = std::fmod(wiper_phase_, 2.0f * PI_F);
        const float step = 2.0f * PI_F * 0.72f * rdt;
        if (mod_before + step >= 2.0f * PI_F) {
            wiper_phase_ = std::ceil(wiper_phase_ / (2.0f * PI_F)) * (2.0f * PI_F);
            wiper_freq_ = 0.0f;
        } else {
            wiper_phase_ += step;
        }
        wiper_park_age_s_ = 0.0f;
    } else {
        wiper_freq_ = 0.0f;
        wiper_park_age_s_ = std::min(20.0f, wiper_park_age_s_ + rdt);
        if (wiper_park_age_s_ > 4.5f) wiper_phase_ = 0.0f;
    }
    wiper_pos_ = 0.5f - 0.5f * std::cos(wiper_phase_);
    if (!wiper_mesh_dirty_ && std::abs(wiper_pos_ - prev_pos) < 0.0005f) return;
    if (wiper_ws_tris_.empty() || !wiper_vbo_ || !wiper_ebo_) return;
    wiper_mesh_dirty_ = false;

    auto eval_surface = [&](float u, float v, Vec3 &out_p, Vec3 &out_n) {
        const float uc = std::clamp(u, 0.02f, 0.98f);
        const float vc = std::clamp(v, 0.08f, 0.995f);
        float best_d2 = 1e9f;
        const WiperSurfaceTri *best_t = &wiper_ws_tris_[0];
        for (const auto &tr : wiper_ws_tris_) {
            const float dv1x = tr.uv1.x - tr.uv0.x, dv1y = tr.uv1.y - tr.uv0.y;
            const float dv2x = tr.uv2.x - tr.uv0.x, dv2y = tr.uv2.y - tr.uv0.y;
            const float den = dv1x * dv2y - dv2x * dv1y;
            if (std::abs(den) > 1e-8f) {
                const float qx = uc - tr.uv0.x, qy = vc - tr.uv0.y;
                const float w1 = (qx * dv2y - dv2x * qy) / den;
                const float w2 = (dv1x * qy - qx * dv1y) / den;
                const float w0 = 1.0f - w1 - w2;
                if (w0 >= -0.02f && w1 >= -0.02f && w2 >= -0.02f) {
                    out_p = tr.p0 * w0 + tr.p1 * w1 + tr.p2 * w2;
                    out_n = normalize(tr.n0 * w0 + tr.n1 * w1 + tr.n2 * w2);
                    if (out_n.z > 0.0f) out_n = {-out_n.x, -out_n.y, -out_n.z};
                    return;
                }
            }
            const float cu = (tr.uv0.x + tr.uv1.x + tr.uv2.x) * (1.0f / 3.0f) - uc;
            const float cv = (tr.uv0.y + tr.uv1.y + tr.uv2.y) * (1.0f / 3.0f) - vc;
            const float d2 = cu * cu + cv * cv;
            if (d2 < best_d2) { best_d2 = d2; best_t = &tr; }
        }
        out_p = (best_t->p0 + best_t->p1 + best_t->p2) * (1.0f / 3.0f);
        out_n = normalize(best_t->n0 + best_t->n1 + best_t->n2);
        if (out_n.z > 0.0f) out_n = {-out_n.x, -out_n.y, -out_n.z};
    };

    struct WVert { float px, py, pz, nx, ny, nz, r, g, b, a, u, v; };
    thread_local std::vector<WVert> vbuf;
    thread_local std::vector<uint32_t> ibuf;
    vbuf.clear();
    ibuf.clear();

    auto add_beam = [&](const std::vector<Vec3> &pts, const std::vector<Vec3> &nrms,
                        float half_w, float base_off, float top_off, Vec4 col) {
        const size_t n = pts.size();
        if (n < 2) return;
        const uint32_t base_vi = static_cast<uint32_t>(vbuf.size());
        for (size_t i = 0; i < n; ++i) {
            const Vec3 &p = pts[i];
            const Vec3 &nm = nrms[i];
            const Vec3 fwd = normalize(i + 1 < n ? (pts[i + 1] - p) : (p - pts[i - 1]));
            Vec3 side = cross(fwd, nm);
            if (length(side) < 0.1f) side = {1.0f, 0.0f, 0.0f};
            else side = normalize(side);
            const Vec3 pb = p + nm * base_off;
            const Vec3 pt = p + nm * top_off;
            const Vec3 c0 = pb - side * half_w;
            const Vec3 c1 = pb + side * half_w;
            const Vec3 c2 = pt + side * half_w;
            const Vec3 c3 = pt - side * half_w;
            vbuf.push_back({c0.x, c0.y, c0.z, nm.x, nm.y, nm.z, col.x, col.y, col.z, col.w, 0.5f, 0.5f});
            vbuf.push_back({c1.x, c1.y, c1.z, nm.x, nm.y, nm.z, col.x, col.y, col.z, col.w, 0.5f, 0.5f});
            vbuf.push_back({c2.x, c2.y, c2.z, nm.x, nm.y, nm.z, col.x, col.y, col.z, col.w, 0.5f, 0.5f});
            vbuf.push_back({c3.x, c3.y, c3.z, nm.x, nm.y, nm.z, col.x, col.y, col.z, col.w, 0.5f, 0.5f});
        }
        for (size_t i = 0; i + 1 < n; ++i) {
            const uint32_t a = base_vi + static_cast<uint32_t>(i * 4);
            const uint32_t b = a + 4;
            for (uint32_t f = 0; f < 4; ++f) {
                const uint32_t nf = (f + 1) & 3;
                ibuf.push_back(a + f); ibuf.push_back(b + f); ibuf.push_back(b + nf);
                ibuf.push_back(a + f); ibuf.push_back(b + nf); ibuf.push_back(a + nf);
            }
        }
    };

    const float ang = -0.02f + wiper_pos_ * 1.40f;
    const float ca = std::cos(ang), sa = std::sin(ang);
    static constexpr float kAx = 2.25f;
    static constexpr float kPivots[2][2] = {{0.18f, 1.02f}, {0.54f, 1.02f}};

    for (int side = 0; side < 2; ++side) {
        const float pu = kPivots[side][0], pv = kPivots[side][1];
        auto uv_at = [&](float r, float perp_off = 0.0f) -> Vec2 {
            return {pu + (r * ca - perp_off * sa) / kAx, pv - (r * sa + perp_off * ca)};
        };

        // 1. Slim tapered black anodized spring arm (parks flush below cowl sill when idle)
        std::vector<Vec3> a_pts(6), a_nrms(6);
        for (int i = 0; i < 6; ++i) {
            const Vec2 uv = uv_at(0.36f * (static_cast<float>(i) / 5.0f), 0.0f);
            eval_surface(uv.x, uv.y, a_pts[i], a_nrms[i]);
        }
        add_beam(a_pts, a_nrms, 0.0036f, 0.011f, 0.0155f, {0.013f, 0.014f, 0.017f, 1.0f});

        // 2. Pantograph parallel tie rod
        std::vector<Vec3> p_pts(4), p_nrms(4);
        for (int i = 0; i < 4; ++i) {
            const Vec2 uv = uv_at(0.02f + 0.32f * (static_cast<float>(i) / 3.0f), 0.016f);
            eval_surface(uv.x, uv.y, p_pts[i], p_nrms[i]);
        }
        add_beam(p_pts, p_nrms, 0.0018f, 0.011f, 0.0140f, {0.015f, 0.016f, 0.019f, 1.0f});

        // 3. Conforming articulated squeegee spine + velvety charcoal rubber lip flush with glass!
        std::vector<Vec3> b_pts(10), b_nrms(10);
        for (int i = 0; i < 10; ++i) {
            const float r = 0.135f + (0.625f - 0.135f) * (static_cast<float>(i) / 9.0f);
            const Vec2 uv = uv_at(r, 0.0f);
            eval_surface(uv.x, uv.y, b_pts[i], b_nrms[i]);
        }
        add_beam(b_pts, b_nrms, 0.0028f, 0.0052f, 0.0090f, {0.012f, 0.013f, 0.016f, 1.0f});
        add_beam(b_pts, b_nrms, 0.0014f, 0.0016f, 0.0052f, {0.008f, 0.0085f, 0.010f, 1.0f});
    }

    glNamedBufferSubData(wiper_vbo_, 0, static_cast<GLsizeiptr>(vbuf.size() * sizeof(WVert)), vbuf.data());
    glNamedBufferSubData(wiper_ebo_, 0, static_cast<GLsizeiptr>(ibuf.size() * sizeof(uint32_t)), ibuf.data());
    wiper_idx_count_ = static_cast<GLsizei>(ibuf.size());
}

void AircraftAndHud::update_windshield_sim_buffers() {
    if (!win_sim_prog_) return;
    const int quality = std::clamp(graphics_settings_.windshield_fx_quality, 0, kWindshieldFxPresetCount - 1);
    if (quality == win_sim_requested_quality_) return;
    win_sim_requested_quality_ = quality;
    if (quality == win_sim_quality_) return;

    const auto &next = windshield_fx_preset(quality);
    const auto &old = windshield_fx_preset(win_sim_quality_);
    GLuint textures[3][2]{}, framebuffers[3][2]{};
    constexpr float clear[4]{};
    bool complete = true;
    for (int pane = 0; pane < 3; ++pane) {
        const int divisor = pane == 2 ? 2 : 1;
        glCreateTextures(GL_TEXTURE_2D, 2, textures[pane]);
        glCreateFramebuffers(2, framebuffers[pane]);
        for (int i = 0; i < 2; ++i) {
            const GLuint texture = textures[pane][i];
            const GLuint framebuffer = framebuffers[pane][i];
            if (!texture || !framebuffer) {
                complete = false;
                continue;
            }
            glTextureStorage2D(texture, 1, GL_RGBA16F, next.width / divisor, next.height / divisor);
            glTextureParameteri(texture, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTextureParameteri(texture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTextureParameteri(texture, GL_TEXTURE_WRAP_S, pane == 1 ? GL_REPEAT : GL_CLAMP_TO_EDGE);
            glTextureParameteri(texture, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glNamedFramebufferTexture(framebuffer, GL_COLOR_ATTACHMENT0, texture, 0);
            if (glCheckNamedFramebufferStatus(framebuffer, GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
                glClearTexImage(texture, 0, GL_RGBA, GL_FLOAT, clear);
            else
                complete = false;
        }
    }
    if (complete) {
        for (int pane = 0; pane < 3; ++pane) {
            const int divisor = pane == 2 ? 2 : 1;
            if (win_sim_valid_[pane] && windshield_sim_fbo_[pane][win_sim_ping_[pane]]) {
                // Resize the wet layer without restarting the rain or wiper state.
                glBlitNamedFramebuffer(windshield_sim_fbo_[pane][win_sim_ping_[pane]], framebuffers[pane][0],
                                       0, 0, old.width / divisor, old.height / divisor,
                                       0, 0, next.width / divisor, next.height / divisor,
                                       GL_COLOR_BUFFER_BIT, GL_LINEAR);
            }
            for (int i = 0; i < 2; ++i) {
                std::swap(windshield_sim_tex_[pane][i], textures[pane][i]);
                std::swap(windshield_sim_fbo_[pane][i], framebuffers[pane][i]);
            }
            win_sim_ping_[pane] = 0;
        }
        win_sim_quality_ = quality;
        std::printf("[GLASS-FX] %s | windshield and sides %dx%d, rear %dx%d\n",
                    next.name, next.width, next.height, next.width / 2, next.height / 2);
    } else {
        std::fprintf(stderr, "[GLASS-FX] Could not allocate %dx%d buffers\n", next.width, next.height);
    }
    for (int pane = 0; pane < 3; ++pane) {
        glDeleteFramebuffers(2, framebuffers[pane]);
        glDeleteTextures(2, textures[pane]);
    }
}

void AircraftAndHud::step_windshield_sim(int pane, float rdt, float rain_mm, float relative_airspeed,
                                        float sim_time_sec, float defrost_clear,
                                        const Vec2 &flow_vel, float cross_mps, float propwash) {
    const int p = std::clamp(pane, 0, 2);
    if (!win_sim_prog_ || !windshield_sim_fbo_[p][0] || !win_sim_vao_) return;
    const bool was_valid = win_sim_valid_[p];
    if (rain_mm >= 0.20f) {
        win_sim_dry_s_[p] = 0.0f;
        win_sim_valid_[p] = true;
    } else if (win_sim_valid_[p]) {
        win_sim_dry_s_[p] += rdt;
        if (win_sim_dry_s_[p] >= 8.0f) {
            static const float kZero4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            glClearTexImage(windshield_sim_tex_[p][0], 0, GL_RGBA, GL_FLOAT, kZero4);
            glClearTexImage(windshield_sim_tex_[p][1], 0, GL_RGBA, GL_FLOAT, kZero4);
            win_sim_valid_[p] = false;
            wiper_prev_pos_ = wiper_pos_;
            return;
        }
    } else {
        wiper_prev_pos_ = wiper_pos_;
        return;
    }

    GLint prev_fbo = 0;
    GLint prev_vp[4]{0, 0, 1280, 720};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_vp);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glUseProgram(win_sim_prog_);
    glBindVertexArray(win_sim_vao_);
    if (u_ws_env_ >= 0) glUniform4f(u_ws_env_, relative_airspeed, p == 0 ? defrost_clear : 0.0f, cross_mps, propwash);
    if (u_ws_pane_ >= 0) glUniform1i(u_ws_pane_, p);

    // Only the windshield has wipers and a defroster; side/rear panes use the
    // same PDE with their own flow and no wipe holes.
    const int n_steps = (!was_valid && rain_mm >= 4.0f) ? 32 : 1;
    const auto &size = windshield_fx_preset(win_sim_quality_);
    const int divisor = p == 2 ? 2 : 1;
    for (int s = 0; s < n_steps; ++s) {
        const float step_dt = (n_steps > 1) ? 0.028f : std::clamp(rdt, 0.002f, 0.040f);
        const float step_t = (n_steps > 1) ? (sim_time_sec - static_cast<float>(n_steps - 1 - s) * 0.028f) : sim_time_sec;
        const float wp0 = (n_steps > 1) ? (wiper_pos_ * static_cast<float>(s) / static_cast<float>(n_steps)) : wiper_prev_pos_;
        const float wp1 = (n_steps > 1) ? (wiper_pos_ * static_cast<float>(s + 1) / static_cast<float>(n_steps)) : wiper_pos_;
        const int dst = 1 - win_sim_ping_[p];
        glBindFramebuffer(GL_FRAMEBUFFER, windshield_sim_fbo_[p][dst]);
        glViewport(0, 0, size.width / divisor, size.height / divisor);
        if (u_ws_flow_ >= 0) glUniform4f(u_ws_flow_, flow_vel.x, flow_vel.y, step_dt, rain_mm);
        if (u_ws_wiper_ >= 0) glUniform4f(u_ws_wiper_, wp0, wp1, p == 0 ? wiper_park_age_s_ : 999.0f, step_t);
        glBindTextureUnit(0, windshield_sim_tex_[p][win_sim_ping_[p]]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        win_sim_ping_[p] = dst;
    }
    wiper_prev_pos_ = wiper_pos_;

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
}

void AircraftAndHud::draw_wipers(const Mat4 &vp, const Mat4 &root_world, const Mat4 &root_cam_rel) const {
    if (!wiper_vao_ || wiper_idx_count_ <= 0) return;
    const Mat4 mvp = vp * root_world;
    glUniformMatrix4fv(u_ac_mvp_, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(u_ac_model_, 1, GL_FALSE, root_cam_rel.m);
    if (u_ac_node_ >= 0) {
        const Mat4 id = Mat4::identity();
        glUniformMatrix4fv(u_ac_node_, 1, GL_FALSE, id.m);
    }
    if (u_ac_dmg_zones_ >= 0) glUniform4f(u_ac_dmg_zones_, 0.0f, 0.0f, 0.0f, 0.0f);
    glBindTextureUnit(0, white_tex_);
    glBindTextureUnit(1, white_tex_);
    glBindTextureUnit(2, white_tex_);
    glUniform4f(u_ac_tint_, 1.0f, 1.0f, 1.0f, 1.0f);
    glUniform4f(u_ac_pbr_, 0.08f, 0.65f, 0.0f, 0.0f);
    glUniform3f(u_ac_em_, 0.0f, 0.0f, 0.0f);
    glUniform1f(u_ac_alpha_, 1.0f);
    glUniform1f(u_ac_livery_, 0.0f);
    glUniform1i(u_ac_unlit_, 0);
    glUniform1f(u_ac_baked_reflection_, 0.0f);
    glUniform1i(u_ac_cabin_glass_, 0);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(wiper_vao_);
    glDrawElements(GL_TRIANGLES, wiper_idx_count_, GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(ckpt_mesh_.vao);
}


void AircraftAndHud::render_precip_streaks(const Mat4 &vp, const Vec3 &cam_world_en_alt,
                                           const Vec3 &cam_right, const Vec3 &cam_up,
                                           const AtmosphereState &atmo, float sim_time_sec, bool walking) {
    if (!precip_prog_ || !precip_vao_) return;
    const float dmg_smoke = static_cast<float>(std::clamp(
        std::max({damage_ * 0.9, dmg_nose_, systems_.has_overtemp_failure() ? 1.0 : 0.0}) +
        (impact_fx_s_ > 0.05f ? 0.45f : 0.0f), 0.0, 1.0));
    const float rate = static_cast<float>(std::max(0.0, last_air_.precipitation_mm_hr));
    if (rate < 0.12f && dmg_smoke < 0.18f) return;

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glUseProgram(precip_prog_);
    glUniformMatrix4fv(u_pr_vp_, 1, GL_FALSE, vp.m);
    glUniform3f(u_pr_right_, cam_right.x, cam_right.y, cam_right.z);
    glUniform3f(u_pr_up_, cam_up.x, cam_up.y, cam_up.z);
    glUniform1f(u_pr_time_, sim_time_sec);
    glBindVertexArray(precip_vao_);

    if (rate >= 0.12f) {
        const float intensity = std::clamp(rate / 16.0f, 0.05f, 1.0f);
        Vec3 rel_vel{
            static_cast<float>(last_air_.wind_east_mps - (walking ? 0.0 : st_.vel_east_mps)),
            static_cast<float>(last_air_.wind_up_mps - (walking ? 0.0 : st_.vsi_mps)),
            static_cast<float>(-(last_air_.wind_north_mps - (walking ? 0.0 : st_.vel_north_mps)))
        };
        const float day = std::clamp((atmo.sun_dir.y + 0.10f) / 0.25f, 0.0f, 1.0f);
        const float fl = last_air_.lightning_flash;
        const float sn = last_air_.snow_factor;
        const Vec3 rain_c = {(0.55f * day + 0.14f) + fl * 0.45f, (0.62f * day + 0.16f) + fl * 0.52f, (0.70f * day + 0.20f) + fl * 0.72f};
        const Vec3 snow_c = {(0.84f * day + 0.18f) + fl * 0.35f, (0.88f * day + 0.20f) + fl * 0.40f, (0.94f * day + 0.24f) + fl * 0.50f};
        const Vec3 col = {std::lerp(rain_c.x, snow_c.x, sn), std::lerp(rain_c.y, snow_c.y, sn), std::lerp(rain_c.z, snow_c.z, sn)};
        glUniform3f(u_pr_cam_, cam_world_en_alt.x, cam_world_en_alt.y, cam_world_en_alt.z);
        glUniform3f(u_pr_vel_, rel_vel.x, rel_vel.y, rel_vel.z);
        glUniform1f(u_pr_snow_, sn);
        glUniform1f(u_pr_int_, intensity);
        glUniform3f(u_pr_col_, col.x, col.y, col.z);
        glDrawArrays(GL_TRIANGLES, 0, 240 * 6);
    }

    // Exterior/walkaround engine & impact smoke / sparks plume cleanly trailing nose cowling
    if (dmg_smoke >= 0.18f && (st_.view_mode != 0 || walking)) {
        const double hdg_r = st_.heading_deg * DEG2RAD_D;
        Vec3 cowl_off{static_cast<float>(std::sin(hdg_r) * 1.45), 0.15f, static_cast<float>(-std::cos(hdg_r) * 1.45)};
        if (walking) cowl_off = {0.0f, 0.0f, 0.0f}; // offset unused in walking unless parked spot known; keep plume over nose when flying/chase
        if (!walking) {
            const float dday = std::clamp((atmo.sun_dir.y + 0.08f) / 0.24f, 0.15f, 1.0f);
            const float sparks = std::clamp(impact_fx_s_ * 0.7f, 0.0f, 1.0f);
            Vec3 smoke_col = {
                std::lerp(0.14f, 0.95f, sparks) * dday,
                std::lerp(0.14f, 0.42f, sparks) * dday,
                std::lerp(0.16f, 0.10f, sparks) * dday
            };
            Vec3 plume_vel{
                static_cast<float>(last_air_.wind_east_mps - st_.vel_east_mps) * 0.45f,
                static_cast<float>(1.6 - st_.vsi_mps * 0.45),
                static_cast<float>(-(last_air_.wind_north_mps - st_.vel_north_mps)) * 0.45f
            };
            glUniform3f(u_pr_cam_, cowl_off.x, cowl_off.y, cowl_off.z);
            glUniform3f(u_pr_vel_, plume_vel.x, plume_vel.y, plume_vel.z);
            glUniform1f(u_pr_snow_, 2.0f);
            glUniform1f(u_pr_int_, dmg_smoke);
            glUniform3f(u_pr_col_, smoke_col.x, smoke_col.y, smoke_col.z);
            glDrawArrays(GL_TRIANGLES, 0, 28 * 6);
        }
    }

    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glDisable(GL_BLEND);
}


} // namespace nsim
