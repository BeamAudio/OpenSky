#include "airfield_vegetation.hpp"
#include "regional_scenery.hpp"
#include "../third_party/cgltf.h"
#include "../third_party/stb_image.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace nsim {
namespace {

inline uint32_t mix_bits(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

inline float frac01(uint32_t x) {
    return static_cast<float>(x & 0xFFFFu) * (1.0f / 65536.0f);
}

constexpr int kMaritimePine = 8;
constexpr int kCorkOak = 9;
constexpr int kWillow = 10;
constexpr int kDeltaScrub = 11;
constexpr int kPalm = 12;
constexpr int kPlaneTree = 13;
constexpr double kBatchFadeSeconds = 1.15;

struct VegTierConfig {
    int r0_m, r1_m, r2_m;
    float sp0, sp1, sp2;
    float sh_spacing;
    int sh_radius_m;
    int cap;
    float near_cut;
    float dist_lo;
    float dist_hi;
    float agl_lo;
    float agl_hi;
    float max_upd_agl;
    float refresh_dist;
    float fwd_bias;
};

VegTierConfig veg_tier_config(int veg_detail) {
    if (veg_detail <= 0) {
        return {300, 820, 1450, 11.0f, 18.0f, 28.0f, 8.5f, 180, 2800, 0.0f, 1000.0f, 1450.0f, 500.0f, 780.0f, 810.0f, 320.0f, 300.0f};
    }
    if (veg_detail == 1) {
        return {360, 1100, 2100, 8.5f, 14.5f, 23.0f, 7.5f, 210, 6000, 0.0f, 1450.0f, 2100.0f, 650.0f, 980.0f, 1010.0f, 330.0f, 400.0f};
    }
    if (veg_detail == 2) {
        return {380, 1250, 2500, 6.8f, 13.0f, 21.5f, 6.8f, 220, 11000, 0.0f, 1800.0f, 2500.0f, 820.0f, 1220.0f, 1250.0f, 360.0f, 500.0f};
    }
    return {560, 1900, 5000, 4.6f, 10.0f, 18.5f, 5.8f, 260, 64000, 0.0f, 3800.0f, 5000.0f, 1600.0f, 2200.0f, 2300.0f, 520.0f, 950.0f};
}

int catalan_crown(double lat, double lon, float elevation, float north_drop, float pick) {
    if (kPoblenou.contains(lat, lon) && elevation < 22.0f && pick < 0.64f) return kPalm;
    if (kBarcelonaEixample.contains(lat, lon) && elevation < 160.0f) {
        return pick < 0.63f ? kPlaneTree : (pick < 0.90f ? 4 : 0);
    }
    if (kEbroDelta.contains(lat, lon) && elevation < 22.0f) {
        // Eligible riverside trees keep their surveyed locations. Smaller,
        // lower crowns give way to a sparser coastal scrub silhouette.
        const float willow_share = lon > 0.79 ? 0.68f : 0.42f;
        return pick < willow_share ? kWillow : 2;
    }
    if (kCatalanHighCountry.contains(lat, lon) && elevation >= 780.0f) {
        const float sheltered = std::clamp(north_drop / 3.5f, 0.0f, 1.0f);
        const float subalpine = std::clamp((elevation - 1050.0f) / 550.0f, 0.0f, 1.0f);
        const float treeline = std::clamp((elevation - 2020.0f) / 330.0f, 0.0f, 1.0f);
        const float mountain_pine = subalpine * (0.54f + 0.40f * treeline - 0.14f * sheltered * (1.0f - treeline));
        const float fir = subalpine * (1.0f - treeline) * (0.22f + 0.17f * sheltered);
        if (pick < mountain_pine) return 6;
        if (pick < mountain_pine + fir) return 7;
        const float montane = 1.0f - subalpine;
        if (pick < mountain_pine + fir + montane * (0.27f + 0.25f * sheltered)) return 5;
        if (pick < mountain_pine + fir + montane * 0.62f) return 4;
        return 1;
    }
    if (in_catalan_maritime_woodland(lat, lon, elevation)) {
        const float pine_share = elevation < 135.0f ? 0.62f : 0.42f;
        if (pick < pine_share) return kMaritimePine;
        return pick < pine_share + 0.25f ? kCorkOak : 0;
    }
    if (elevation > 780.0f) return pick < 0.63f ? 1 : 0;
    return pick < 0.67f ? 0 : (pick < 0.83f ? kCorkOak : kMaritimePine);
}

bool load_tree_glb_append(const std::string &path, std::vector<float> &verts,
                          std::vector<uint32_t> &indices, uint32_t &out_first, uint32_t &out_count) {
    cgltf_options opts{};
    cgltf_data *data = nullptr;
    if (cgltf_parse_file(&opts, path.c_str(), &data) != cgltf_result_success) {
        std::fprintf(stderr, "[VEG-3D] Failed parse: %s\n", path.c_str());
        return false;
    }
    if (cgltf_load_buffers(&opts, data, path.c_str()) != cgltf_result_success) {
        cgltf_free(data);
        std::fprintf(stderr, "[VEG-3D] Failed load buffers: %s\n", path.c_str());
        return false;
    }
    out_first = static_cast<uint32_t>(indices.size());
    for (size_t mi = 0; mi < data->meshes_count; ++mi) {
        const cgltf_mesh &m = data->meshes[mi];
        for (size_t pi = 0; pi < m.primitives_count; ++pi) {
            const cgltf_primitive &pr = m.primitives[pi];
            const cgltf_accessor *pos_a = nullptr, *nrm_a = nullptr, *uv_a = nullptr;
            for (size_t ai = 0; ai < pr.attributes_count; ++ai) {
                if (pr.attributes[ai].type == cgltf_attribute_type_position) pos_a = pr.attributes[ai].data;
                else if (pr.attributes[ai].type == cgltf_attribute_type_normal) nrm_a = pr.attributes[ai].data;
                else if (pr.attributes[ai].type == cgltf_attribute_type_texcoord) uv_a = pr.attributes[ai].data;
            }
            if (!pos_a) continue;
            const uint32_t base_v = static_cast<uint32_t>(verts.size() / 8);
            const size_t vc = pos_a->count;
            for (size_t v = 0; v < vc; ++v) {
                float p[3] = {0, 0, 0}, n[3] = {0, 1, 0}, t[2] = {0, 0};
                cgltf_accessor_read_float(pos_a, v, p, 3);
                if (nrm_a) cgltf_accessor_read_float(nrm_a, v, n, 3);
                if (uv_a) cgltf_accessor_read_float(uv_a, v, t, 2);
                verts.insert(verts.end(), {p[0], p[1], p[2], n[0], n[1], n[2], t[0], t[1]});
            }
            if (pr.indices) {
                const size_t ic = pr.indices->count;
                for (size_t i = 0; i < ic; ++i) {
                    indices.push_back(base_v + static_cast<uint32_t>(cgltf_accessor_read_index(pr.indices, i)));
                }
            } else {
                for (size_t i = 0; i < vc; ++i) indices.push_back(base_v + static_cast<uint32_t>(i));
            }
        }
    }
    out_count = static_cast<uint32_t>(indices.size()) - out_first;
    cgltf_free(data);
    return out_count > 0;
}

} // namespace

AirfieldVegetation::~AirfieldVegetation() {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        stop_ = true;
    }
    generation_.fetch_add(1, std::memory_order_acq_rel);
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    for (GLuint &b : ssbo_) { if (b) { glDeleteBuffers(1, &b); b = 0; } }
    for (GLuint &b : vol_idx_ssbo_) { if (b) { glDeleteBuffers(1, &b); b = 0; } }
    if (vao_) glDeleteVertexArrays(1, &vao_);
    for (GLuint &b : tree3d_idx_ssbo_) { if (b) { glDeleteBuffers(1, &b); b = 0; } }
    if (tree3d_ebo_) glDeleteBuffers(1, &tree3d_ebo_);
    if (tree3d_vbo_) glDeleteBuffers(1, &tree3d_vbo_);
    if (tree3d_vao_) glDeleteVertexArrays(1, &tree3d_vao_);
    if (tree3d_prog_) glDeleteProgram(tree3d_prog_);
    if (leaf_albedo_) glDeleteTextures(1, &leaf_albedo_);
    if (leaf_normal_) glDeleteTextures(1, &leaf_normal_);
    if (bark_albedo_) glDeleteTextures(1, &bark_albedo_);
    if (prog_) glDeleteProgram(prog_);
}

GLuint AirfieldVegetation::load_tex2d(const std::string &path, bool srgb) {
    int w = 0, h = 0, ch = 0;
    unsigned char *pix = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!pix || w <= 0 || h <= 0) {
        std::fprintf(stderr, "[VEG] Failed to load texture: %s\n", path.c_str());
        if (pix) stbi_image_free(pix);
        return 0;
    }
    int mips = 1;
    for (int m = std::max(w, h); m > 1; m >>= 1) ++mips;
    GLuint tex = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureStorage2D(tex, mips, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, w, h);
    glTextureSubImage2D(tex, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    stbi_image_free(pix);
    glGenerateTextureMipmap(tex);
    glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTextureParameterf(tex, GL_TEXTURE_MAX_ANISOTROPY, 4.0f);
    return tex;
}

bool AirfieldVegetation::init(const std::string &assets, const std::string &shaders) {
    prog_ = compile_program_files(shaders + "/airfield_trees.vert", shaders + "/airfield_trees.frag");
    if (!prog_) return false;

    u_vp_       = glGetUniformLocation(prog_, "u_vp");
    u_cam_      = glGetUniformLocation(prog_, "u_camera");
    u_agl_      = glGetUniformLocation(prog_, "u_cam_agl");
    u_time_     = glGetUniformLocation(prog_, "u_sway_phase");
    u_wind_     = glGetUniformLocation(prog_, "u_wind_en");
    u_batch_fade_ = glGetUniformLocation(prog_, "u_batch_fade");
    u_sun_      = glGetUniformLocation(prog_, "u_sun");
    u_cool_     = glGetUniformLocation(prog_, "u_haze_cool");
    u_warm_     = glGetUniformLocation(prog_, "u_haze_warm");
    u_haze_     = glGetUniformLocation(prog_, "u_haze_density");
    u_season_   = glGetUniformLocation(prog_, "u_season");
    u_snowline_ = glGetUniformLocation(prog_, "u_snowline_m");
    u_near_cut_ = glGetUniformLocation(prog_, "u_near_cut_m");
    u_veg_q_    = glGetUniformLocation(prog_, "u_veg_quality");
    u_mb_       = glGetUniformLocation(prog_, "u_mtn_bounds");
    u_cam_en_   = glGetUniformLocation(prog_, "u_cam_en");
    u_db_       = glGetUniformLocation(prog_, "u_dem_bounds");
    u_dem_en_   = glGetUniformLocation(prog_, "u_dem_enabled");
    u_veg_fade_ = glGetUniformLocation(prog_, "u_veg_fade");

    leaf_albedo_ = load_tex2d(assets + "/pbr/foliage_cluster_albedo.png", true);
    leaf_normal_ = load_tex2d(assets + "/pbr/foliage_cluster_normal.png", false);
    bark_albedo_ = load_tex2d(assets + "/pbr/bark_src_albedo.jpg", true);
    if (!leaf_albedo_ || !leaf_normal_ || !bark_albedo_) return false;

    glCreateVertexArrays(1, &vao_);
    glCreateBuffers(2, ssbo_);
    glCreateBuffers(3, vol_idx_ssbo_);
    for (int i = 0; i < 2; ++i) {
        glNamedBufferStorage(ssbo_[i], static_cast<GLsizeiptr>(sizeof(TreeVolGpu) * max_instances),
                             nullptr, GL_DYNAMIC_STORAGE_BIT);
    }
    for (int i = 0; i < 3; ++i) {
        glNamedBufferStorage(vol_idx_ssbo_[i], static_cast<GLsizeiptr>(sizeof(uint32_t) * max_instances),
                             nullptr, GL_DYNAMIC_STORAGE_BIT);
    }

    tree3d_prog_ = compile_program_files(shaders + "/trees_3d.vert", shaders + "/trees_3d.frag");
    if (tree3d_prog_) {
        u3_vp_       = glGetUniformLocation(tree3d_prog_, "u_vp");
        u3_cam_      = glGetUniformLocation(tree3d_prog_, "u_camera");
        u3_time_     = glGetUniformLocation(tree3d_prog_, "u_sway_phase");
        u3_wind_     = glGetUniformLocation(tree3d_prog_, "u_wind_en");
        u3_batch_fade_ = glGetUniformLocation(tree3d_prog_, "u_batch_fade");
        u3_base_     = glGetUniformLocation(tree3d_prog_, "u_base_offset");
        u3_near_cut_ = glGetUniformLocation(tree3d_prog_, "u_near_cut_m");
        u3_sun_      = glGetUniformLocation(tree3d_prog_, "u_sun");
        u3_cool_     = glGetUniformLocation(tree3d_prog_, "u_haze_cool");
        u3_warm_     = glGetUniformLocation(tree3d_prog_, "u_haze_warm");
        u3_haze_     = glGetUniformLocation(tree3d_prog_, "u_haze_density");
        u3_season_   = glGetUniformLocation(tree3d_prog_, "u_season");
        u3_snowline_ = glGetUniformLocation(tree3d_prog_, "u_snowline_m");
        u3_mb_       = glGetUniformLocation(tree3d_prog_, "u_mtn_bounds");
        u3_f3_       = glGetUniformLocation(tree3d_prog_, "u_f3_traced_light");
        u3_db_       = glGetUniformLocation(tree3d_prog_, "u_dem_bounds");
        u3_dem_en_   = glGetUniformLocation(tree3d_prog_, "u_dem_enabled");
        u3_cam_agl_  = glGetUniformLocation(tree3d_prog_, "u_cam_agl");
        u3_veg_fade_ = glGetUniformLocation(tree3d_prog_, "u_veg_fade");

        static const char *kTreeGlbs[kTree3dTypes] = {
            "/models/vegetation/catalan_oak_3d.glb",
            "/models/vegetation/catalan_stone_pine_3d.glb",
            "/models/vegetation/catalan_conifer_3d.glb",
            "/models/vegetation/catalan_plane_3d.glb",
            "/models/vegetation/catalan_palm_3d.glb",
            "/models/vegetation/catalan_willow_3d.glb",
        };
        std::vector<float> tverts;
        std::vector<uint32_t> tidx;
        bool ok3d = true;
        for (int t = 0; t < kTree3dTypes; ++t) {
            if (!load_tree_glb_append(assets + kTreeGlbs[t], tverts, tidx,
                                      tree3d_meshes_[t].first_index, tree3d_meshes_[t].index_count)) {
                ok3d = false;
                break;
            }
        }
        if (ok3d && !tverts.empty() && !tidx.empty()) {
            glCreateVertexArrays(1, &tree3d_vao_);
            glCreateBuffers(1, &tree3d_vbo_);
            glCreateBuffers(1, &tree3d_ebo_);
            glCreateBuffers(3, tree3d_idx_ssbo_);
            glNamedBufferStorage(tree3d_vbo_, static_cast<GLsizeiptr>(tverts.size() * sizeof(float)), tverts.data(), 0);
            glNamedBufferStorage(tree3d_ebo_, static_cast<GLsizeiptr>(tidx.size() * sizeof(uint32_t)), tidx.data(), 0);
            for (int i = 0; i < 3; ++i) {
                glNamedBufferStorage(tree3d_idx_ssbo_[i], static_cast<GLsizeiptr>(max_instances * sizeof(uint32_t)),
                                     nullptr, GL_DYNAMIC_STORAGE_BIT);
            }
            glVertexArrayVertexBuffer(tree3d_vao_, 0, tree3d_vbo_, 0, 8 * sizeof(float));
            glVertexArrayElementBuffer(tree3d_vao_, tree3d_ebo_);
            glEnableVertexArrayAttrib(tree3d_vao_, 0);
            glVertexArrayAttribFormat(tree3d_vao_, 0, 3, GL_FLOAT, GL_FALSE, 0);
            glVertexArrayAttribBinding(tree3d_vao_, 0, 0);
            glEnableVertexArrayAttrib(tree3d_vao_, 1);
            glVertexArrayAttribFormat(tree3d_vao_, 1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float));
            glVertexArrayAttribBinding(tree3d_vao_, 1, 0);
            glEnableVertexArrayAttrib(tree3d_vao_, 2);
            glVertexArrayAttribFormat(tree3d_vao_, 2, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float));
            glVertexArrayAttribBinding(tree3d_vao_, 2, 0);
            tree3d_loaded_ = true;
        }
    } else {
        std::fprintf(stderr, "[VEG-3D] trees_3d shader unavailable; using volumetric fallback.\n");
    }

    stop_ = false;
    worker_ = std::thread(&AirfieldVegetation::worker_loop, this);
    return true;
}

Vec4 AirfieldVegetation::fade_params(int veg_detail) {
    const VegTierConfig cfg = veg_tier_config(veg_detail);
    return {cfg.dist_lo, cfg.dist_hi, cfg.agl_lo, cfg.agl_hi};
}

void AirfieldVegetation::invalidate() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lk(mtx_);
    job_queued_ = false;
    ready_upload_ = false;
    ready_data_.clear();
    active_trees_.clear();
    batch_fade_start_ = -2.0;
    prepared_ = false;
    req_pending_coords_ = false;
    prepared_veg_detail_ = -1;
    req_veg_detail_ = -1;
    count_ = 0;
}

void AirfieldVegetation::worker_loop() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    while (true) {
        const PackReader *pack = nullptr;
        std::shared_ptr<const PackReader::WorldFrame> frame;
        double lat = 0.0, lon = 0.0;
        int veg_detail = 2;
        uint64_t gen = 0;
        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait(lk, [&]() { return stop_ || job_queued_; });
            if (stop_) break;
            job_queued_ = false;
            job_running_ = true;
            pack = worker_pack_;
            frame = pack ? pack->world_frame() : nullptr;
            lat = job_lat_;
            lon = job_lon_;
            veg_detail = job_veg_detail_;
            gen = job_gen_;
        }
        std::vector<TreeVolGpu> upload;
        if (pack && frame && gen == generation_.load(std::memory_order_acquire)) {
            prepare_at(*pack, *frame, lat, lon, veg_detail, nullptr, &upload, gen);
        }
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (pack && frame && gen == generation_.load(std::memory_order_acquire)) {
                ready_centre_ = {
                    static_cast<float>((lon - frame->anchor_lon) * frame->metres_lon),
                    static_cast<float>((lat - frame->anchor_lat) * frame->metres_lat)
                };
                ready_veg_detail_ = veg_detail;
                ready_data_ = std::move(upload);
                ready_upload_ = true;
            }
            job_running_ = false;
        }
        cv_.notify_all();
    }
}

void AirfieldVegetation::prepare(const PackReader &pack, const AirportInfo &airport, int veg_detail) {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::unique_lock<std::mutex> lk(mtx_);
        job_queued_ = false;
        ready_upload_ = false;
        cv_.wait(lk, [&]() { return !job_running_; });
    }
    const auto frame = pack.world_frame();
    if (frame) prepare_at(pack, *frame, airport.lat, airport.lon, veg_detail, airport.id.c_str(), nullptr, 0);
}

void AirfieldVegetation::update_around(const PackReader &pack, double lat_deg, double lon_deg, float agl,
                                       int veg_detail, float fwd_e, float fwd_n) {
    const VegTierConfig cfg = veg_tier_config(veg_detail);
    if (!prog_ || agl > cfg.max_upd_agl) return;

    double target_lat = lat_deg;
    double target_lon = lon_deg;
    if (agl > 15.0f) {
        const float f_len = std::hypot(fwd_e, fwd_n);
        if (f_len > 1e-3f) {
            const double bias = static_cast<double>(cfg.fwd_bias);
            target_lon += (fwd_e / f_len) * bias / pack.anchor_m_lon();
            target_lat += (fwd_n / f_len) * bias / pack.anchor_m_lat();
        }
    }

    Vec2 cur{static_cast<float>((target_lon - pack.anchor_lon()) * pack.anchor_m_lon()),
             static_cast<float>((target_lat - pack.anchor_lat()) * pack.anchor_m_lat())};
    if (prepared_ && prepared_veg_detail_ == veg_detail &&
        std::hypot(cur.x - centre_.x, cur.y - centre_.y) < cfg.refresh_dist) return;

    std::lock_guard<std::mutex> lk(mtx_);
    if (req_pending_coords_ && req_veg_detail_ == veg_detail &&
        std::hypot(cur.x - req_centre_.x, cur.y - req_centre_.y) < cfg.refresh_dist) return;
    worker_pack_ = &pack;
    job_lat_ = target_lat;
    job_lon_ = target_lon;
    job_veg_detail_ = veg_detail;
    job_gen_ = generation_.load(std::memory_order_acquire);
    job_queued_ = true;
    req_centre_ = cur;
    req_veg_detail_ = veg_detail;
    req_pending_coords_ = true;
    cv_.notify_one();
}

void AirfieldVegetation::prepare_at(const PackReader &pack, const PackReader::WorldFrame &frame,
                                    double center_lat, double center_lon, int veg_detail, const char *label,
                                    std::vector<TreeVolGpu> *out_upload, uint64_t expected_gen) {
    struct Candidate {
        TreeVolGpu gpu;
        float dist_sq;
        int species;
        uint32_t seed;
    };
    const VegTierConfig cfg = veg_tier_config(veg_detail);
    std::vector<Candidate> cands;
    cands.reserve(static_cast<size_t>(cfg.cap));

    const Vec2 local_centre{static_cast<float>((center_lon - frame.anchor_lon) * frame.metres_lon),
                            static_cast<float>((center_lat - frame.anchor_lat) * frame.metres_lat)};
    if (!out_upload) {
        centre_ = local_centre;
        req_centre_ = local_centre;
        prepared_ = true;
        prepared_veg_detail_ = veg_detail;
        req_veg_detail_ = veg_detail;
        req_pending_coords_ = false;
    }

    const double dlat_45 = 4.5 / frame.metres_lat;
    const double dlon_45 = 4.5 / frame.metres_lon;
    auto has_water_nearby = [&](double lat, double lon, const Vec3 &surf_c) -> bool {
        if (surf_c.z > 0.08f) return true;
        if (pack.sample_surface(lat, lon + dlon_45).z > 0.14f) return true;
        if (pack.sample_surface(lat, lon - dlon_45).z > 0.14f) return true;
        if (pack.sample_surface(lat + dlat_45, lon).z > 0.14f) return true;
        if (pack.sample_surface(lat - dlat_45, lon).z > 0.14f) return true;
        return false;
    };

    // 1. Interlocking woodland groves & hedgerow trees across 3 concentric LiDAR-first rings
    //    with feathered radial overlap bands (ZERO concentric ring seams).
    auto smooth01 = [](float e0, float e1, float x) -> float {
        const float t = std::clamp((x - e0) / std::max(1.0f, e1 - e0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    const float band0 = static_cast<float>(cfg.r0_m) * 0.16f;
    const float band1 = static_cast<float>(cfg.r1_m) * 0.16f;
    auto sample_ring = [&](int r_min_m, int r_max_m, float spacing, int ring_idx) {
        const float inner_lim = (ring_idx == 1) ? std::max(0.0f, float(r_min_m) - band0)
                              : ((ring_idx == 2) ? std::max(0.0f, float(r_min_m) - band1) : 0.0f);
        const float outer_lim = (ring_idx == 0) ? float(r_max_m) + band0
                              : ((ring_idx == 1) ? float(r_max_m) + band1 : float(r_max_m));
        const float r_min2 = (inner_lim > 0.0f) ? inner_lim * inner_lim : -1.0f;
        const float r_max2 = outer_lim * outer_lim;
        const int steps = static_cast<int>(outer_lim / spacing) + 1;
        const double cell_base_e = std::floor(local_centre.x / spacing) * spacing;
        const double cell_base_n = std::floor(local_centre.y / spacing) * spacing;

        for (int gy = -steps; gy <= steps; ++gy) {
            if (expected_gen != 0 && expected_gen != generation_.load(std::memory_order_acquire)) return;
            for (int gx = -steps; gx <= steps; ++gx) {
                const double grid_e = cell_base_e + gx * spacing;
                const double grid_n = cell_base_n + gy * spacing;
                const double rel_e0 = grid_e - local_centre.x;
                const double rel_n0 = grid_n - local_centre.y;
                const double d2_0 = rel_e0 * rel_e0 + rel_n0 * rel_n0;
                if (d2_0 > r_max2 || (r_min2 > 0.0f && d2_0 < r_min2)) continue;

                // World-locked deterministic hash so trees never pop/shift when recentering!
                const int32_t ix = static_cast<int32_t>(std::llround(grid_e / spacing));
                const int32_t iy = static_cast<int32_t>(std::llround(grid_n / spacing));
                const uint32_t seed = mix_bits(static_cast<uint32_t>(ix) * 0x9e3779b9u ^
                                               static_cast<uint32_t>(iy) * 0x85ebca6bu ^
                                               static_cast<uint32_t>(ring_idx * 0x9e3779b1u));
                const double east = grid_e + (frac01(seed) - 0.5) * spacing * 0.94;
                const double north = grid_n + (frac01(seed >> 11) - 0.5) * spacing * 0.94;
                const float d_m = static_cast<float>(std::hypot(east - local_centre.x, north - local_centre.y));
                if (ring_idx == 0 && d_m > float(cfg.r0_m) - band0) {
                    if (frac01(seed >> 5) <= smooth01(float(cfg.r0_m) - band0, float(cfg.r0_m) + band0, d_m)) continue;
                } else if (ring_idx == 1) {
                    if (d_m < float(cfg.r0_m) + band0 &&
                        frac01(seed >> 5) > smooth01(float(cfg.r0_m) - band0, float(cfg.r0_m) + band0, d_m)) continue;
                    if (d_m > float(cfg.r1_m) - band1 &&
                        frac01(seed >> 7) <= smooth01(float(cfg.r1_m) - band1, float(cfg.r1_m) + band1, d_m)) continue;
                } else if (ring_idx == 2 && d_m < float(cfg.r1_m) + band1) {
                    if (frac01(seed >> 7) > smooth01(float(cfg.r1_m) - band1, float(cfg.r1_m) + band1, d_m)) continue;
                }
                const double lat = frame.anchor_lat + north / frame.metres_lat;
                const double lon = frame.anchor_lon + east / frame.metres_lon;

                // Early-reject on LiDAR canopy height BEFORE surface/road/building/elevation queries.
                // Preserves exact zero-canopy LiDAR invariant.
                int veg_z = 0;
                const auto lidar = pack.sample_canopy_height(lat, lon, &veg_z);
                const bool in_poblenou = (ring_idx == 0) && kPoblenou.contains(lat, lon);
                const float min_h = in_poblenou ? 1.8f : 2.4f;
                if (lidar && *lidar < min_h) continue;

                const Vec3 surf = pack.sample_surface(lat, lon);
                const float eff_h = lidar.value_or(surf.x > 0.55f ? (4.8f + surf.x * 6.0f) : 0.0f);
                if (eff_h < min_h) continue;

                if (ring_idx == 0) {
                    if (has_water_nearby(lat, lon, surf)) continue;
                } else {
                    if (surf.z > 0.08f) continue;
                }
                if (pack.is_excluded_for_vegetation(frame, lat, lon)) continue;

                const uint32_t s2 = mix_bits(seed ^ 0x517cc1b7u);
                const float min_hc = (ring_idx == 2) ? 5.0f : (ring_idx == 1 ? 4.5f : 4.0f);
                const float max_h  = (veg_detail >= 3) ? 13.5f : ((ring_idx == 2) ? 15.0f : (ring_idx == 1 ? 14.5f : 14.0f));
                const float height_scale = (veg_detail >= 3) ? (0.88f + frac01(s2) * 0.38f)
                                                              : (0.68f + frac01(s2) * 0.66f);
                const float height = std::clamp(eff_h * height_scale, min_hc, max_h);
                const double bldg_clr = (ring_idx == 2) ? 3.5 : (in_poblenou ? 2.0 : std::max(3.6, 0.26 * static_cast<double>(height)));
                const double road_clr = (ring_idx == 2) ? 3.5 : (in_poblenou ? 2.0 : 3.4);
                if (pack.is_near_building(frame, lat, lon, bldg_clr) ||
                    pack.is_near_road(frame, lat, lon, road_clr)) continue;

                const float ground = static_cast<float>(pack.sample_elevation(lat, lon));
                const bool in_delta = kEbroDelta.contains(lat, lon);
                if (ground <= (in_delta ? 0.08f : 0.35f)) continue;

                float g_n = ground;
                float base_y = ground - 0.65f;
                if (ring_idx == 0) {
                    const float g_e = static_cast<float>(pack.sample_elevation(lat, lon + dlon_45));
                    const float g_w = static_cast<float>(pack.sample_elevation(lat, lon - dlon_45));
                    g_n = static_cast<float>(pack.sample_elevation(lat + dlat_45, lon));
                    const float g_s = static_cast<float>(pack.sample_elevation(lat - dlat_45, lon));
                    const float slope = std::hypot(g_e - g_w, g_n - g_s) / 9.0f;
                    if (slope > 1.05f) continue;
                    const float g_min = std::min({ground, g_e, g_w, g_n, g_s});
                    base_y = std::max(ground - 2.0f, std::min(ground - 0.28f, 0.55f * ground + 0.45f * g_min - 0.16f));
                } else if (ring_idx == 1) {
                    const float g_e = static_cast<float>(pack.sample_elevation(lat, lon + dlon_45));
                    g_n = static_cast<float>(pack.sample_elevation(lat + dlat_45, lon));
                    const float slope = std::hypot(g_e - ground, g_n - ground) / 4.5f;
                    if (slope > 1.15f) continue;
                    base_y = ground - 0.45f;
                }

                const Vec3 pnoa = pack.sample_imagery_rgb(lat, lon, veg_detail >= 2);
                if (veg_z > 0 && veg_z <= 13 && eff_h < 6.0f) {
                    const float luma = pnoa.x * 0.2126f + pnoa.y * 0.7152f + pnoa.z * 0.0722f;
                    if (luma > 0.34f && pnoa.y <= pnoa.x * 1.03f && surf.x < 0.15f) continue;
                }

                int species = 0;
                const auto *region = pack.find_region_at(lat, lon);
                const int custom_sp = (region && region->style.loaded)
                    ? region->style.resolve_species(lat, lon, ground, frac01(s2 >> 12))
                    : -1;
                if (custom_sp >= 0) {
                    species = custom_sp;
                } else if (region && region->region_id == "es_navarra_euskadi" && in_basque_atlantic_zone(lat, lon)) {
                    const float beech_share = std::clamp((ground - 250.0f) / 650.0f, 0.12f, 0.82f);
                    species = frac01(s2 >> 12) < beech_share ? 5 : 4;
                    if (ground < 110.0f && eff_h >= 8.2f && ((s2 >> 20) & 7u) == 0) species = 2;
                } else if (region && is_catalan_scenery_pack(region->region_id)) {
                    species = catalan_crown(lat, lon, ground, ground - g_n, frac01(s2 >> 12));
                } else if (ground > 820.0f && ((s2 >> 18) & 3u) != 0) species = 1;
                else if (eff_h >= 8.2f && ((s2 >> 20) & 3u) == 0) species = 2;
                else if (((s2 >> 22) & 7u) == 0) species = 1;

                const float sp_seed = static_cast<float>(species) + std::clamp(frac01(s2 >> 8), 0.001f, 0.995f);
                const float de = static_cast<float>(east - local_centre.x);
                const float dn = static_cast<float>(north - local_centre.y);
                cands.push_back({
                    {static_cast<float>(east), base_y, static_cast<float>(north), height,
                     pnoa.x, pnoa.y, pnoa.z, sp_seed},
                    de * de + dn * dn, species, seed
                });
            }
        }
    };
    sample_ring(0, cfg.r0_m, cfg.sp0, 0);
    sample_ring(cfg.r0_m, cfg.r1_m, cfg.sp1, 1);
    sample_ring(cfg.r1_m, cfg.r2_m, cfg.sp2, 2);
    if (expected_gen != 0 && expected_gen != generation_.load(std::memory_order_acquire)) return;

    // 2. Low maquis bushes & woodland-margin shrubs around airstrip perimeters.
    const float sh_spacing = cfg.sh_spacing;
    const int sh_radius = cfg.sh_radius_m;
    const int sh_steps = static_cast<int>(sh_radius / sh_spacing);
    const double sb_e = std::floor(local_centre.x / sh_spacing) * sh_spacing;
    const double sb_n = std::floor(local_centre.y / sh_spacing) * sh_spacing;

    for (int gy = -sh_steps; gy <= sh_steps; ++gy) {
        if (expected_gen != 0 && expected_gen != generation_.load(std::memory_order_acquire)) return;
        for (int gx = -sh_steps; gx <= sh_steps; ++gx) {
            const double grid_e = sb_e + gx * sh_spacing;
            const double grid_n = sb_n + gy * sh_spacing;
            const double rel_e0 = grid_e - local_centre.x;
            const double rel_n0 = grid_n - local_centre.y;
            if (rel_e0 * rel_e0 + rel_n0 * rel_n0 > double(sh_radius) * sh_radius) continue;

            const int32_t ix = static_cast<int32_t>(std::llround(grid_e / sh_spacing));
            const int32_t iy = static_cast<int32_t>(std::llround(grid_n / sh_spacing));
            const uint32_t seed = mix_bits(static_cast<uint32_t>(ix) * 0x27d4eb2du ^
                                           static_cast<uint32_t>(iy) * 0x165667b1u);
            const double east = grid_e + (frac01(seed) - 0.5) * sh_spacing * 0.80;
            const double north = grid_n + (frac01(seed >> 11) - 0.5) * sh_spacing * 0.80;
            const double lat = frame.anchor_lat + north / frame.metres_lat;
            const double lon = frame.anchor_lon + east / frame.metres_lon;

            int veg_z = 0;
            const auto lidar = pack.sample_canopy_height(lat, lon, &veg_z);
            const Vec3 surf = pack.sample_surface(lat, lon);
            const bool is_shrub = lidar ? (*lidar >= 1.0f && *lidar < 2.4f) :
                                 (surf.y >= 0.22f && surf.y <= 0.46f && ((seed >> 24) & 3u) == 0);
            if (!is_shrub || has_water_nearby(lat, lon, surf) ||
                pack.is_excluded_for_vegetation(frame, lat, lon) ||
                pack.is_near_building(frame, lat, lon, 2.4) ||
                pack.is_near_road(frame, lat, lon, 2.4)) continue;

            const float ground = static_cast<float>(pack.sample_elevation(lat, lon));
            const bool in_delta = kEbroDelta.contains(lat, lon);
            if (ground <= (in_delta ? 0.08f : 0.35f)) continue;
            const float g_e = static_cast<float>(pack.sample_elevation(lat, lon + dlon_45));
            const float g_w = static_cast<float>(pack.sample_elevation(lat, lon - dlon_45));
            const float g_n = static_cast<float>(pack.sample_elevation(lat + dlat_45, lon));
            const float g_s = static_cast<float>(pack.sample_elevation(lat - dlat_45, lon));
            const float slope = std::hypot(g_e - g_w, g_n - g_s) / 9.0f;
            if (slope > 1.20f) continue;

            const Vec3 pnoa = pack.sample_imagery_rgb(lat, lon, veg_detail >= 2);
            if (veg_z > 0 && veg_z <= 13) {
                const float luma = pnoa.x * 0.2126f + pnoa.y * 0.7152f + pnoa.z * 0.0722f;
                if (luma > 0.34f && pnoa.y <= pnoa.x * 1.03f && surf.x < 0.15f) continue;
            }
            const float g_min = std::min({ground, g_e, g_w, g_n, g_s});
            const float base_y = std::max(ground - 1.5f, std::min(ground - 0.14f, 0.60f * ground + 0.40f * g_min - 0.10f));

            const uint32_t s2 = mix_bits(seed ^ 0x7f4a7c15u);
            const float height = std::clamp(lidar ? *lidar * 1.15f : (1.35f + frac01(s2) * 1.35f), 1.3f, 2.9f);
            const auto *region = in_delta && ground < 22.0f ? pack.find_region_at(lat, lon) : nullptr;
            const int species = region && is_catalan_scenery_pack(region->region_id) ? kDeltaScrub : 3;
            const float sp_seed = static_cast<float>(species) + std::clamp(frac01(s2 >> 8), 0.001f, 0.995f);
            const float de = static_cast<float>(east - local_centre.x);
            const float dn = static_cast<float>(north - local_centre.y);
            cands.push_back({
                {static_cast<float>(east), base_y, static_cast<float>(north), height,
                 pnoa.x, pnoa.y, pnoa.z, sp_seed},
                de * de + dn * dn, species, seed
            });
        }
    }

    // Smooth monotonically decreasing distance-decay thinning when over cap (zero step discontinuity!).
    std::sort(cands.begin(), cands.end(), [](const Candidate &a, const Candidate &b) {
        return a.dist_sq < b.dist_sq;
    });
    if (static_cast<int>(cands.size()) > cfg.cap) {
        const float ramp_lo = static_cast<float>(cfg.r0_m) * 0.65f;
        const float ramp_hi = static_cast<float>(cfg.r2_m);
        auto keep_prob = [&](const Candidate &c, float min_p) -> float {
            const float d = std::sqrt(c.dist_sq);
            const float dt = smooth01(ramp_lo, ramp_hi, d);
            const float ht = smooth01(5.5f, 13.5f, c.gpu.height);
            return std::clamp((1.0f - dt) + dt * min_p + 0.18f * ht * dt, 0.0f, 1.0f);
        };
        float lo = 0.0f, hi = 1.0f;
        for (int it = 0; it < 10; ++it) {
            const float mid = 0.5f * (lo + hi);
            int kept = 0;
            for (const auto &c : cands) {
                if (frac01(c.seed >> 3) <= keep_prob(c, mid)) ++kept;
            }
            if (kept > cfg.cap) hi = mid;
            else lo = mid;
        }
        size_t write = 0;
        for (size_t i = 0; i < cands.size() && static_cast<int>(write) < cfg.cap; ++i) {
            if (frac01(cands[i].seed >> 3) <= keep_prob(cands[i], lo)) {
                cands[write++] = cands[i];
            }
        }
        cands.resize(write);
    }

    std::vector<TreeVolGpu> upload;
    upload.reserve(cands.size());
    std::array<int, kPlaneTree + 1> sp_counts{};
    for (const auto &c : cands) {
        upload.push_back(c.gpu);
        sp_counts[c.species]++;
    }
    if (out_upload) {
        *out_upload = std::move(upload);
        return;
    }
    count_ = static_cast<int>(upload.size());
    active_trees_ = upload;
    batch_fade_start_ = -2.0;
    if (!upload.empty()) {
        const int dst = 1 - active_ssbo_;
        glNamedBufferSubData(ssbo_[dst], 0, static_cast<GLsizeiptr>(upload.size() * sizeof(TreeVolGpu)), upload.data());
        active_ssbo_ = dst;
    }
    if (label) {
        std::printf("[VEG] %s: %d crowns | oak=%d pine=%d poplar=%d shrub=%d "
                    "broadleaf oak=%d beech=%d mountain pine=%d fir=%d "
                    "Mediterranean pine=%d cork oak=%d willow=%d delta scrub=%d palm=%d plane=%d\n",
                    label, count_, sp_counts[0], sp_counts[1], sp_counts[2], sp_counts[3],
                    sp_counts[4], sp_counts[5], sp_counts[6], sp_counts[7],
                    sp_counts[kMaritimePine], sp_counts[kCorkOak], sp_counts[kWillow], sp_counts[kDeltaScrub],
                    sp_counts[kPalm], sp_counts[kPlaneTree]);
    }
}

void AirfieldVegetation::draw(const Mat4 &vp, Vec3 camera_enu, const AtmosphereState &atmo,
                              float agl, float sway_phase, double transition_time, Vec2 wind_en, int season, float snowline_m,
                              int veg_detail, float density_scale,
                              GLuint mtn_gi_tex, Vec4 mtn_gi_bounds,
                              GLuint dem_tex, const Vec4 &dem_bounds,
                              const Frustum *frustum) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (ready_upload_ && (veg_detail < 3 || transition_time - batch_fade_start_ >= kBatchFadeSeconds)) {
            std::vector<TreeVolGpu> upload = std::move(ready_data_);
            active_trees_.resize(count_);
            const int next_count = static_cast<int>(upload.size());
            const bool crossfade = veg_detail >= 3 && ready_veg_detail_ == veg_detail;
            if (crossfade) {
                // Stable world coordinates identify trees that survive a recenter.
                const auto tree_key = [](const TreeVolGpu &t) {
                    return (static_cast<uint64_t>(std::bit_cast<uint32_t>(t.east)) << 32)
                        | std::bit_cast<uint32_t>(t.north);
                };
                std::unordered_set<uint64_t> old_keys, next_keys;
                old_keys.reserve(active_trees_.size());
                next_keys.reserve(upload.size());
                for (const auto &t : active_trees_) old_keys.insert(tree_key(t));
                for (auto &t : upload) {
                    const uint64_t key = tree_key(t);
                    next_keys.insert(key);
                    if (!old_keys.contains(key)) t.species_seed += 16.0f;
                }
                // Use unused slots in the existing buffer for the departing trees.
                // The new foreground retains priority even when the buffer is full.
                const size_t limit = std::min<size_t>(max_instances, upload.size() + 4096);
                for (auto t : active_trees_) {
                    if (upload.size() >= limit) break;
                    if (next_keys.contains(tree_key(t))) continue;
                    t.species_seed += 32.0f;
                    upload.push_back(t);
                }
                batch_fade_start_ = transition_time;
            } else {
                batch_fade_start_ = -2.0;
            }
            centre_ = ready_centre_;
            prepared_ = true;
            prepared_veg_detail_ = ready_veg_detail_;
            req_pending_coords_ = false;
            ready_upload_ = false;
            count_ = next_count;
            if (!upload.empty()) {
                const int dst = 1 - active_ssbo_;
                glNamedBufferSubData(ssbo_[dst], 0, static_cast<GLsizeiptr>(upload.size() * sizeof(TreeVolGpu)), upload.data());
                active_ssbo_ = dst;
            }
            if (crossfade) {
                for (auto &t : upload) {
                    if (t.species_seed >= 32.0f) t.species_seed -= 32.0f;
                    else if (t.species_seed >= 16.0f) t.species_seed -= 16.0f;
                }
            }
            active_trees_ = std::move(upload);
        }
    }
    const VegTierConfig cfg = veg_tier_config(veg_detail);
    const float batch_fade = static_cast<float>(std::clamp((transition_time - batch_fade_start_) / kBatchFadeSeconds, 0.0, 1.0));
    const int retiring = batch_fade < 1.0f ? static_cast<int>(active_trees_.size()) - count_ : 0;
    if (!prog_ || count_ + retiring <= 0 || agl > cfg.agl_hi + 20.0f) return;
    if (std::hypot(camera_enu.x - centre_.x, camera_enu.z - centre_.y) > cfg.r2_m + 350.0f) return;
    // Ultra keeps the complete spatial tree population. The frame budget lowers
    // impostor raymarch quality instead of cutting away the outer forest.
    const int draw_count = (veg_detail >= 3)
        ? count_
        : std::max(1, static_cast<int>(count_ * std::clamp(density_scale, 0.45f, 1.0f)));
    const int render_quality = (veg_detail >= 3)
        ? (density_scale >= 0.88f ? 3 : (density_scale >= 0.68f ? 2 : 1))
        : veg_detail;
    const Vec4 vfade{cfg.dist_lo, cfg.dist_hi, cfg.agl_lo, cfg.agl_hi};
    frame_ring_ = (frame_ring_ + 1) % 3;

    glDisable(GL_CULL_FACE);
    glBindTextureUnit(0, leaf_albedo_);
    glBindTextureUnit(1, leaf_normal_);
    glBindTextureUnit(2, bark_albedo_);
    if (mtn_gi_tex) glBindTextureUnit(3, mtn_gi_tex);
    // F3-only near-ground traced lighting: DEM at unit 5 (units 0-3 = foliage/bark/mtn GI).
    // Do not touch unit 5 on F1/F2 so other passes' bindings are left alone.
    if (dem_tex) glBindTextureUnit(5, dem_tex);
    const int f3_traced = (veg_detail >= 3 && dem_tex != 0) ? 1 : 0;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo_[active_ssbo_]);

    // Single CPU pass: distance + frustum cull into 3D GLB buckets & volumetric/impostor index list.
    const float near_cut = cfg.near_cut;
    const bool do_3d = (near_cut > 1.0f && tree3d_prog_ && tree3d_loaded_);
    if (do_3d) {
        for (auto &b : tree3d_buckets_) b.clear();
    }
    vol_vis_idx_.clear();
    const int n_current = std::min(draw_count, count_);
    const int n_avail = n_current + retiring;
    const float ramp_start = cfg.dist_lo * 0.42f;
    const float fade_span = std::clamp((cfg.dist_hi - ramp_start) * 0.22f, 220.0f, 750.0f);
    const float near_hi2 = (near_cut + 25.0f) * (near_cut + 25.0f);
    const float near_lo2 = (near_cut > 30.0f) ? (near_cut - 30.0f) * (near_cut - 30.0f) : 0.0f;
    for (int draw_i = 0; draw_i < n_avail; ++draw_i) {
        const int i = draw_i < n_current ? draw_i : count_ + draw_i - n_current;
        const TreeVolGpu &t = active_trees_[i];
        const float dx = t.east - camera_enu.x;
        const float dy = t.ground_y - camera_enu.y;
        const float dz = t.north - camera_enu.z;
        const float dist2 = dx * dx + dy * dy + dz * dz;
        const float seed = t.species_seed - std::floor(t.species_seed);
        const float macro_u = 0.5f + 0.5f * std::sin(t.east * 0.0017f + std::sin(t.north * 0.0013f) * 1.4f)
                                          * std::cos(t.north * 0.0019f - std::cos(t.east * 0.0011f) * 1.2f);
        float h_bias = std::clamp((t.height - 5.0f) / 9.0f, 0.0f, 1.0f);
        h_bias = h_bias * h_bias * (3.0f - 2.0f * h_bias) * 0.28f;
        float s_frac = seed * 7.131f + 0.13f;
        s_frac -= std::floor(s_frac);
        const float keep_u = std::clamp(s_frac * 0.68f + macro_u * 0.22f + h_bias, 0.0f, 1.0f);
        const float tree_hi = ramp_start + fade_span + (cfg.dist_hi - (ramp_start + fade_span)) * keep_u;
        const float tree_max_d = tree_hi + 20.0f;
        if (dist2 > tree_max_d * tree_max_d) continue;
        if (frustum) {
            const float r = t.height * 1.15f;
            const Vec3 ctr{dx, dy + t.height * 0.5f, -dz};
            bool vis = true;
            for (int p = 0; p < 5; ++p) {
                const Vec4 &pl = frustum->planes[p];
                if (pl.x * ctr.x + pl.y * ctr.y + pl.z * ctr.z + pl.w < -r) {
                    vis = false;
                    break;
                }
            }
            if (!vis) continue;
        }
        const int sp = static_cast<int>(std::floor(t.species_seed));
        const bool low_shrub = (sp == 3 || sp == 11);
        if (do_3d && !low_shrub && dist2 <= near_hi2) {
            int archetype = 0;
            if (sp == 8) archetype = 1;
            else if (sp == 1 || sp == 6 || sp == 7) archetype = 2;
            else if (sp == 4 || sp == 5 || sp == 13) archetype = 3;
            else if (sp == 12) archetype = 4;
            else if (sp == 2 || sp == 10) archetype = 5;
            tree3d_buckets_[archetype].push_back(static_cast<uint32_t>(i));
        }
        if (near_cut <= 1.0f || low_shrub || dist2 >= near_lo2) {
            vol_vis_idx_.push_back(static_cast<uint32_t>(i));
        }
    }

    if (do_3d) {
        tree3d_flat_idx_.clear();
        for (int t = 0; t < kTree3dTypes; ++t) {
            tree3d_flat_idx_.insert(tree3d_flat_idx_.end(), tree3d_buckets_[t].begin(), tree3d_buckets_[t].end());
        }
        if (!tree3d_flat_idx_.empty()) {
            glNamedBufferSubData(tree3d_idx_ssbo_[frame_ring_], 0,
                                 static_cast<GLsizeiptr>(tree3d_flat_idx_.size() * sizeof(uint32_t)),
                                 tree3d_flat_idx_.data());
            glUseProgram(tree3d_prog_);
            glUniformMatrix4fv(u3_vp_, 1, GL_FALSE, vp.m);
            glUniform3f(u3_cam_, camera_enu.x, camera_enu.y, camera_enu.z);
            glUniform1f(u3_time_, sway_phase);
            glUniform2f(u3_wind_, wind_en.x, wind_en.y);
            glUniform1f(u3_batch_fade_, batch_fade);
            glUniform1f(u3_near_cut_, near_cut);
            glUniform3f(u3_sun_, atmo.sun_dir.x, atmo.sun_dir.y, atmo.sun_dir.z);
            glUniform3f(u3_cool_, atmo.haze_cool.x, atmo.haze_cool.y, atmo.haze_cool.z);
            glUniform3f(u3_warm_, atmo.haze_warm.x, atmo.haze_warm.y, atmo.haze_warm.z);
            glUniform1f(u3_haze_, atmo.haze_density);
            glUniform1i(u3_season_, std::clamp(season, 0, 3));
            glUniform1f(u3_snowline_, snowline_m);
            if (u3_mb_ >= 0) glUniform4f(u3_mb_, mtn_gi_bounds.x, mtn_gi_bounds.y, mtn_gi_bounds.z, mtn_gi_bounds.w);
            if (u3_f3_ >= 0) glUniform1i(u3_f3_, f3_traced);
            if (u3_dem_en_ >= 0) glUniform1i(u3_dem_en_, f3_traced);
            if (u3_db_ >= 0) glUniform4f(u3_db_, dem_bounds.x, dem_bounds.y, dem_bounds.z, dem_bounds.w);
            if (u3_cam_agl_ >= 0) glUniform1f(u3_cam_agl_, agl);
            if (u3_veg_fade_ >= 0) glUniform4f(u3_veg_fade_, vfade.x, vfade.y, vfade.z, vfade.w);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tree3d_idx_ssbo_[frame_ring_]);
            glBindVertexArray(tree3d_vao_);
            int offset = 0;
            for (int t = 0; t < kTree3dTypes; ++t) {
                const int cnt = static_cast<int>(tree3d_buckets_[t].size());
                if (cnt > 0 && tree3d_meshes_[t].index_count > 0) {
                    glUniform1i(u3_base_, offset);
                    glDrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(tree3d_meshes_[t].index_count),
                                            GL_UNSIGNED_INT,
                                            reinterpret_cast<const void *>(static_cast<size_t>(tree3d_meshes_[t].first_index) * sizeof(uint32_t)),
                                            cnt);
                    offset += cnt;
                }
            }
        }
    }

    if (!vol_vis_idx_.empty()) {
        glNamedBufferSubData(vol_idx_ssbo_[frame_ring_], 0,
                             static_cast<GLsizeiptr>(vol_vis_idx_.size() * sizeof(uint32_t)),
                             vol_vis_idx_.data());
        glUseProgram(prog_);
        glUniformMatrix4fv(u_vp_, 1, GL_FALSE, vp.m);
        glUniform3f(u_cam_, camera_enu.x, camera_enu.y, camera_enu.z);
        glUniform1f(u_agl_, agl);
        glUniform1f(u_time_, sway_phase);
        glUniform2f(u_wind_, wind_en.x, wind_en.y);
        glUniform1f(u_batch_fade_, batch_fade);
        glUniform3f(u_sun_, atmo.sun_dir.x, atmo.sun_dir.y, atmo.sun_dir.z);
        glUniform3f(u_cool_, atmo.haze_cool.x, atmo.haze_cool.y, atmo.haze_cool.z);
        glUniform3f(u_warm_, atmo.haze_warm.x, atmo.haze_warm.y, atmo.haze_warm.z);
        glUniform1f(u_haze_, atmo.haze_density);
        glUniform1i(u_season_, std::clamp(season, 0, 3));
        glUniform1f(u_snowline_, snowline_m);
        if (u_near_cut_ >= 0) glUniform1f(u_near_cut_, near_cut);
        if (u_veg_q_ >= 0) glUniform1i(u_veg_q_, render_quality);
        if (u_mb_ >= 0) glUniform4f(u_mb_, mtn_gi_bounds.x, mtn_gi_bounds.y, mtn_gi_bounds.z, mtn_gi_bounds.w);
        if (u_cam_en_ >= 0) glUniform2f(u_cam_en_, camera_enu.x, camera_enu.z);
        if (u_dem_en_ >= 0) glUniform1i(u_dem_en_, f3_traced);
        if (u_db_ >= 0) glUniform4f(u_db_, dem_bounds.x, dem_bounds.y, dem_bounds.z, dem_bounds.w);
        if (u_veg_fade_ >= 0) glUniform4f(u_veg_fade_, vfade.x, vfade.y, vfade.z, vfade.w);

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, vol_idx_ssbo_[frame_ring_]);
        // 1 single instanced draw call: 4 verts (2 tris) per visible volumetric/impostor tree!
        glBindVertexArray(vao_);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(vol_vis_idx_.size()));
        glBindVertexArray(0);
    }
    glEnable(GL_CULL_FACE);
}

} // namespace nsim
