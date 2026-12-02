#include "airfield_vegetation.hpp"
#include "regional_scenery.hpp"
#include "../third_party/cgltf.h"
#include "../third_party/stb_image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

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
    if (ssbo_) glDeleteBuffers(1, &ssbo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (tree3d_idx_ssbo_) glDeleteBuffers(1, &tree3d_idx_ssbo_);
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
    u_time_     = glGetUniformLocation(prog_, "u_time");
    u_wind_     = glGetUniformLocation(prog_, "u_wind_en");
    u_sun_      = glGetUniformLocation(prog_, "u_sun");
    u_cool_     = glGetUniformLocation(prog_, "u_haze_cool");
    u_warm_     = glGetUniformLocation(prog_, "u_haze_warm");
    u_haze_     = glGetUniformLocation(prog_, "u_haze_density");
    u_season_   = glGetUniformLocation(prog_, "u_season");
    u_snowline_ = glGetUniformLocation(prog_, "u_snowline_m");
    u_near_cut_ = glGetUniformLocation(prog_, "u_near_cut_m");
    u_veg_q_    = glGetUniformLocation(prog_, "u_veg_quality");
    u_mb_       = glGetUniformLocation(prog_, "u_mtn_bounds");

    leaf_albedo_ = load_tex2d(assets + "/pbr/foliage_cluster_albedo.png", true);
    leaf_normal_ = load_tex2d(assets + "/pbr/foliage_cluster_normal.png", false);
    bark_albedo_ = load_tex2d(assets + "/pbr/bark_src_albedo.jpg", true);
    if (!leaf_albedo_ || !leaf_normal_ || !bark_albedo_) return false;

    glCreateVertexArrays(1, &vao_);
    glCreateBuffers(1, &ssbo_);
    glNamedBufferStorage(ssbo_, static_cast<GLsizeiptr>(sizeof(TreeVolGpu) * max_instances),
                         nullptr, GL_DYNAMIC_STORAGE_BIT);

    tree3d_prog_ = compile_program_files(shaders + "/trees_3d.vert", shaders + "/trees_3d.frag");
    if (tree3d_prog_) {
        u3_vp_       = glGetUniformLocation(tree3d_prog_, "u_vp");
        u3_cam_      = glGetUniformLocation(tree3d_prog_, "u_camera");
        u3_time_     = glGetUniformLocation(tree3d_prog_, "u_time");
        u3_wind_     = glGetUniformLocation(tree3d_prog_, "u_wind_en");
        u3_base_     = glGetUniformLocation(tree3d_prog_, "u_base_offset");
        u3_near_cut_ = glGetUniformLocation(tree3d_prog_, "u_near_cut_m");
        u3_sun_      = glGetUniformLocation(tree3d_prog_, "u_sun");
        u3_cool_     = glGetUniformLocation(tree3d_prog_, "u_haze_cool");
        u3_warm_     = glGetUniformLocation(tree3d_prog_, "u_haze_warm");
        u3_haze_     = glGetUniformLocation(tree3d_prog_, "u_haze_density");
        u3_season_   = glGetUniformLocation(tree3d_prog_, "u_season");
        u3_snowline_ = glGetUniformLocation(tree3d_prog_, "u_snowline_m");
        u3_mb_       = glGetUniformLocation(tree3d_prog_, "u_mtn_bounds");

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
            glCreateBuffers(1, &tree3d_idx_ssbo_);
            glNamedBufferStorage(tree3d_vbo_, static_cast<GLsizeiptr>(tverts.size() * sizeof(float)), tverts.data(), 0);
            glNamedBufferStorage(tree3d_ebo_, static_cast<GLsizeiptr>(tidx.size() * sizeof(uint32_t)), tidx.data(), 0);
            glNamedBufferStorage(tree3d_idx_ssbo_, static_cast<GLsizeiptr>(max_instances * sizeof(uint32_t)),
                                 nullptr, GL_DYNAMIC_STORAGE_BIT);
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

void AirfieldVegetation::invalidate() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lk(mtx_);
    job_queued_ = false;
    ready_upload_ = false;
    ready_data_.clear();
    active_trees_.clear();
    prepared_ = false;
    req_pending_coords_ = false;
    count_ = 0;
}

void AirfieldVegetation::worker_loop() {
    while (true) {
        const PackReader *pack = nullptr;
        std::shared_ptr<const PackReader::WorldFrame> frame;
        double lat = 0.0, lon = 0.0;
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
            gen = job_gen_;
        }
        std::vector<TreeVolGpu> upload;
        if (pack && frame && gen == generation_.load(std::memory_order_acquire)) {
            prepare_at(*pack, *frame, lat, lon, nullptr, &upload, gen);
        }
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (pack && frame && gen == generation_.load(std::memory_order_acquire)) {
                ready_centre_ = {
                    static_cast<float>((lon - frame->anchor_lon) * frame->metres_lon),
                    static_cast<float>((lat - frame->anchor_lat) * frame->metres_lat)
                };
                ready_data_ = std::move(upload);
                ready_upload_ = true;
            }
            job_running_ = false;
        }
        cv_.notify_all();
    }
}

void AirfieldVegetation::prepare(const PackReader &pack, const AirportInfo &airport) {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::unique_lock<std::mutex> lk(mtx_);
        job_queued_ = false;
        ready_upload_ = false;
        cv_.wait(lk, [&]() { return !job_running_; });
    }
    const auto frame = pack.world_frame();
    if (frame) prepare_at(pack, *frame, airport.lat, airport.lon, airport.id.c_str(), nullptr, 0);
}

void AirfieldVegetation::update_around(const PackReader &pack, double lat_deg, double lon_deg, float agl, int veg_detail) {
    const float max_upd_agl = (veg_detail >= 2) ? 380.0f : 260.0f;
    const float free_agl = (veg_detail >= 2) ? 350.0f : 185.0f;
    if (!prog_ || agl > max_upd_agl) return;
    double ap_dist = 1e9;
    const AirportInfo *nearest = pack.find_nearest_airport(lat_deg, lon_deg, &ap_dist);
    if ((!nearest || ap_dist > 1800.0) && agl > free_agl) return;

    Vec2 cur{static_cast<float>((lon_deg - pack.anchor_lon()) * pack.anchor_m_lon()),
             static_cast<float>((lat_deg - pack.anchor_lat()) * pack.anchor_m_lat())};
    if (prepared_ && std::hypot(cur.x - centre_.x, cur.y - centre_.y) < 340.0f) return;

    std::lock_guard<std::mutex> lk(mtx_);
    if (req_pending_coords_ && std::hypot(cur.x - req_centre_.x, cur.y - req_centre_.y) < 340.0f) return;
    worker_pack_ = &pack;
    job_lat_ = lat_deg;
    job_lon_ = lon_deg;
    job_gen_ = generation_.load(std::memory_order_acquire);
    job_queued_ = true;
    req_centre_ = cur;
    req_pending_coords_ = true;
    cv_.notify_one();
}

void AirfieldVegetation::prepare_at(const PackReader &pack, const PackReader::WorldFrame &frame,
                                    double center_lat, double center_lon, const char *label,
                                    std::vector<TreeVolGpu> *out_upload, uint64_t expected_gen) {
    struct Candidate {
        TreeVolGpu gpu;
        float dist_sq;
        int species;
    };
    std::vector<Candidate> cands;
    cands.reserve(4096);

    const Vec2 local_centre{static_cast<float>((center_lon - frame.anchor_lon) * frame.metres_lon),
                            static_cast<float>((center_lat - frame.anchor_lat) * frame.metres_lat)};
    if (!out_upload) {
        centre_ = local_centre;
        req_centre_ = local_centre;
        prepared_ = true;
        req_pending_coords_ = false;
    }

    // 1. Interlocking woodland groves & hedgerow trees from IGN PNOA-LiDAR canopy heights.
    constexpr float spacing = 10.0f;
    constexpr int radius_m = 700;
    const int steps = static_cast<int>(radius_m / spacing);
    const double cell_base_e = std::floor(local_centre.x / spacing) * spacing;
    const double cell_base_n = std::floor(local_centre.y / spacing) * spacing;

    for (int gy = -steps; gy <= steps; ++gy) {
        if (expected_gen != 0 && expected_gen != generation_.load(std::memory_order_acquire)) return;
        for (int gx = -steps; gx <= steps; ++gx) {
            const double grid_e = cell_base_e + gx * spacing;
            const double grid_n = cell_base_n + gy * spacing;
            const double rel_e0 = grid_e - local_centre.x;
            const double rel_n0 = grid_n - local_centre.y;
            if (rel_e0 * rel_e0 + rel_n0 * rel_n0 > double(radius_m) * radius_m) continue;

            // World-locked deterministic hash so trees never pop/shift when recentering!
            const int32_t ix = static_cast<int32_t>(std::llround(grid_e / spacing));
            const int32_t iy = static_cast<int32_t>(std::llround(grid_n / spacing));
            const uint32_t seed = mix_bits(static_cast<uint32_t>(ix) * 0x9e3779b9u ^
                                           static_cast<uint32_t>(iy) * 0x85ebca6bu);
            const double east = grid_e + (frac01(seed) - 0.5) * spacing * 0.82;
            const double north = grid_n + (frac01(seed >> 11) - 0.5) * spacing * 0.82;
            const double lat = frame.anchor_lat + north / frame.metres_lat;
            const double lon = frame.anchor_lon + east / frame.metres_lon;

            const Vec3 surf = pack.sample_surface(lat, lon);
            const bool in_poblenou = kPoblenou.contains(lat, lon);
            // A valid zero is observed bare ground. Land-cover fallback is
            // for gaps in the canopy survey, not adjacent streets or roofs.
            const float eff_h = pack.sample_canopy_height(lat, lon).value_or(
                surf.x > 0.55f ? (4.8f + surf.x * 6.0f) : 0.0f);
            const float min_h = in_poblenou ? 1.8f : 2.4f;
            const double clr_m = in_poblenou ? 1.8 : 3.2;
            if (eff_h < min_h || surf.z > 0.22f ||
                pack.is_excluded_for_vegetation(frame, lat, lon) ||
                pack.is_near_building(frame, lat, lon, clr_m) ||
                pack.is_near_road(frame, lat, lon, clr_m)) continue;

            const float ground = static_cast<float>(pack.sample_elevation(lat, lon));
            // Embed root slightly deeper on steep mountain cliffs so trees never float above coarser LOD triangles.
            const float g_e = static_cast<float>(pack.sample_elevation(lat, lon + 5.0 / frame.metres_lon));
            const float g_n = static_cast<float>(pack.sample_elevation(lat + 5.0 / frame.metres_lat, lon));
            const float slope_drop = std::min(1.6f, std::hypot(g_e - ground, g_n - ground) * 0.45f);
            const uint32_t s2 = mix_bits(seed ^ 0x517cc1b7u);
            const float height = std::clamp(eff_h * (0.86f + frac01(s2) * 0.28f), 4.5f, 13.5f);

            // Existing LiDAR and exclusion masks choose the tree positions.
            // Regional habitat only selects the crown, never the placement.
            int species = 0;
            const auto *region = pack.find_region_at(lat, lon);
            if (region && region->region_id == "es_navarra_euskadi" && in_basque_atlantic_zone(lat, lon)) {
                const float beech_share = std::clamp((ground - 250.0f) / 650.0f, 0.12f, 0.82f);
                species = frac01(s2 >> 12) < beech_share ? 5 : 4;
                if (ground < 110.0f && eff_h >= 8.2f && ((s2 >> 20) & 7u) == 0) species = 2;
            } else if (region && is_catalan_scenery_pack(region->region_id)) {
                species = catalan_crown(lat, lon, ground, ground - g_n, frac01(s2 >> 12));
            } else if (ground > 820.0f && ((s2 >> 18) & 3u) != 0) species = 1;
            else if (eff_h >= 8.2f && ((s2 >> 20) & 3u) == 0) species = 2;
            else if (((s2 >> 22) & 7u) == 0) species = 1;

            const Vec3 pnoa = pack.sample_imagery_rgb(lat, lon);
            const float sp_seed = static_cast<float>(species) + std::clamp(frac01(s2 >> 8), 0.001f, 0.995f);
            const float de = static_cast<float>(east - local_centre.x);
            const float dn = static_cast<float>(north - local_centre.y);
            cands.push_back({
                {static_cast<float>(east), ground - 0.22f - slope_drop, static_cast<float>(north), height,
                 pnoa.x, pnoa.y, pnoa.z, sp_seed},
                de * de + dn * dn, species
            });
        }
    }

    // 2. Low maquis bushes & woodland-margin shrubs around airstrip perimeters.
    constexpr float sh_spacing = 7.5f;
    constexpr int sh_radius = 400;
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

            const auto lidar = pack.sample_canopy_height(lat, lon);
            const Vec3 surf = pack.sample_surface(lat, lon);
            const bool is_shrub = lidar ? *lidar >= 1.0f && *lidar < 2.4f :
                                 surf.y >= 0.22f && surf.y <= 0.46f && ((seed >> 24) & 3u) == 0;
            if (!is_shrub || surf.z > 0.18f ||
                pack.is_excluded_for_vegetation(frame, lat, lon) ||
                pack.is_near_building(frame, lat, lon, 3.2) ||
                pack.is_near_road(frame, lat, lon, 3.2)) continue;

            const float ground = static_cast<float>(pack.sample_elevation(lat, lon));
            const uint32_t s2 = mix_bits(seed ^ 0x7f4a7c15u);
            const float height = std::clamp(lidar ? *lidar * 1.15f : (1.35f + frac01(s2) * 1.35f), 1.3f, 2.9f);
            const Vec3 pnoa = pack.sample_imagery_rgb(lat, lon);
            const auto *region = kEbroDelta.contains(lat, lon) && ground < 22.0f ? pack.find_region_at(lat, lon) : nullptr;
            const int species = region && is_catalan_scenery_pack(region->region_id) ? kDeltaScrub : 3;
            const float sp_seed = static_cast<float>(species) + std::clamp(frac01(s2 >> 8), 0.001f, 0.995f);
            const float de = static_cast<float>(east - local_centre.x);
            const float dn = static_cast<float>(north - local_centre.y);
            cands.push_back({
                {static_cast<float>(east), ground - 0.12f, static_cast<float>(north), height,
                 pnoa.x, pnoa.y, pnoa.z, sp_seed},
                de * de + dn * dn, species
            });
        }
    }

    // Sort front-to-back from airfield center so Reverse-Z conservative Hi-Z culls background volumes early!
    std::sort(cands.begin(), cands.end(), [](const Candidate &a, const Candidate &b) {
        return a.dist_sq < b.dist_sq;
    });
    if (static_cast<int>(cands.size()) > max_instances) cands.resize(max_instances);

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
    if (!upload.empty()) {
        glNamedBufferSubData(ssbo_, 0, static_cast<GLsizeiptr>(upload.size() * sizeof(TreeVolGpu)), upload.data());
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
                              float agl, float time_sec, Vec2 wind_en, int season, float snowline_m,
                              int veg_detail, float density_scale,
                              GLuint mtn_gi_tex, Vec4 mtn_gi_bounds) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (ready_upload_) {
            centre_ = ready_centre_;
            prepared_ = true;
            req_pending_coords_ = false;
            ready_upload_ = false;
            count_ = static_cast<int>(ready_data_.size());
            active_trees_ = ready_data_;
            if (!ready_data_.empty()) {
                glNamedBufferSubData(ssbo_, 0, static_cast<GLsizeiptr>(ready_data_.size() * sizeof(TreeVolGpu)), ready_data_.data());
            }
            ready_data_.clear();
        }
    }
    const float max_agl = (veg_detail >= 3) ? 520.0f : (veg_detail <= 0 ? 220.0f : (veg_detail == 1 ? 420.0f : 365.0f));
    if (!prog_ || count_ <= 0 || agl > max_agl) return;
    if (std::hypot(camera_enu.x - centre_.x, camera_enu.z - centre_.y) > 920.0f) return;
    int draw_count = count_;
    if (veg_detail <= 0) draw_count = std::max(1, count_ / 4);
    else if (veg_detail == 1) draw_count = std::max(1, (count_ * 4) / 5);
    draw_count = std::max(1, static_cast<int>(draw_count * std::clamp(density_scale, 0.35f, 1.0f)));

    glDisable(GL_CULL_FACE);
    glBindTextureUnit(0, leaf_albedo_);
    glBindTextureUnit(1, leaf_normal_);
    glBindTextureUnit(2, bark_albedo_);
    if (mtn_gi_tex) glBindTextureUnit(3, mtn_gi_tex);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo_);

    // High/Ultra dGPU: real 3D multi-species botanical GLB meshes in the near field;
    // Balanced/Low iGPU keeps near_cut == 0 so this pass is completely skipped.
    const float near_cut = (veg_detail >= 3) ? 360.0f : ((veg_detail == 2) ? 240.0f : 0.0f);
    if (near_cut > 1.0f && tree3d_prog_ && tree3d_loaded_ && !active_trees_.empty()) {
        for (auto &b : tree3d_buckets_) b.clear();
        const int n_avail = std::min(draw_count, static_cast<int>(active_trees_.size()));
        const float max_r2 = (near_cut + 20.0f) * (near_cut + 20.0f);
        for (int i = 0; i < n_avail; ++i) {
            const TreeVolGpu &t = active_trees_[i];
            const int sp = static_cast<int>(std::floor(t.species_seed));
            if (sp == 3 || sp == 11) continue;
            const float dx = t.east - camera_enu.x;
            const float dy = t.ground_y - camera_enu.y;
            const float dz = t.north - camera_enu.z;
            if (dx * dx + dy * dy + dz * dz > max_r2) continue;
            int archetype = 0;
            if (sp == 8) archetype = 1;
            else if (sp == 1 || sp == 6 || sp == 7) archetype = 2;
            else if (sp == 4 || sp == 5 || sp == 13) archetype = 3;
            else if (sp == 12) archetype = 4;
            else if (sp == 2 || sp == 10) archetype = 5;
            tree3d_buckets_[archetype].push_back(static_cast<uint32_t>(i));
        }
        tree3d_flat_idx_.clear();
        for (int t = 0; t < kTree3dTypes; ++t) {
            tree3d_flat_idx_.insert(tree3d_flat_idx_.end(), tree3d_buckets_[t].begin(), tree3d_buckets_[t].end());
        }
        if (!tree3d_flat_idx_.empty()) {
            glNamedBufferSubData(tree3d_idx_ssbo_, 0,
                                 static_cast<GLsizeiptr>(tree3d_flat_idx_.size() * sizeof(uint32_t)),
                                 tree3d_flat_idx_.data());
            glUseProgram(tree3d_prog_);
            glUniformMatrix4fv(u3_vp_, 1, GL_FALSE, vp.m);
            glUniform3f(u3_cam_, camera_enu.x, camera_enu.y, camera_enu.z);
            glUniform1f(u3_time_, time_sec);
            glUniform2f(u3_wind_, wind_en.x, wind_en.y);
            glUniform1f(u3_near_cut_, near_cut);
            glUniform3f(u3_sun_, atmo.sun_dir.x, atmo.sun_dir.y, atmo.sun_dir.z);
            glUniform3f(u3_cool_, atmo.haze_cool.x, atmo.haze_cool.y, atmo.haze_cool.z);
            glUniform3f(u3_warm_, atmo.haze_warm.x, atmo.haze_warm.y, atmo.haze_warm.z);
            glUniform1f(u3_haze_, atmo.haze_density);
            glUniform1i(u3_season_, std::clamp(season, 0, 3));
            glUniform1f(u3_snowline_, snowline_m);
            if (u3_mb_ >= 0) glUniform4f(u3_mb_, mtn_gi_bounds.x, mtn_gi_bounds.y, mtn_gi_bounds.z, mtn_gi_bounds.w);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tree3d_idx_ssbo_);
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

    glUseProgram(prog_);
    glUniformMatrix4fv(u_vp_, 1, GL_FALSE, vp.m);
    glUniform3f(u_cam_, camera_enu.x, camera_enu.y, camera_enu.z);
    glUniform1f(u_agl_, agl);
    glUniform1f(u_time_, time_sec);
    glUniform2f(u_wind_, wind_en.x, wind_en.y);
    glUniform3f(u_sun_, atmo.sun_dir.x, atmo.sun_dir.y, atmo.sun_dir.z);
    glUniform3f(u_cool_, atmo.haze_cool.x, atmo.haze_cool.y, atmo.haze_cool.z);
    glUniform3f(u_warm_, atmo.haze_warm.x, atmo.haze_warm.y, atmo.haze_warm.z);
    glUniform1f(u_haze_, atmo.haze_density);
    glUniform1i(u_season_, std::clamp(season, 0, 3));
    glUniform1f(u_snowline_, snowline_m);
    if (u_near_cut_ >= 0) glUniform1f(u_near_cut_, near_cut);
    if (u_veg_q_ >= 0) glUniform1i(u_veg_q_, veg_detail);
    if (u_mb_ >= 0) glUniform4f(u_mb_, mtn_gi_bounds.x, mtn_gi_bounds.y, mtn_gi_bounds.z, mtn_gi_bounds.w);

    // 1 single instanced draw call: 4 verts (2 tris) per volumetric tree!
    glBindVertexArray(vao_);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, draw_count);
    glBindVertexArray(0);
    glEnable(GL_CULL_FACE);
}

} // namespace nsim
